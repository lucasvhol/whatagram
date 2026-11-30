//! One linked WhatsApp account: the protocol client, its encrypted archive,
//! and the translation between them.
//!
//! Threading: a dedicated worker thread owns all mutable state (the store
//! writer, id maps, pending sends). Protocol events and UI commands both
//! arrive on one channel, so state changes are applied in a single, ordered
//! place. Network calls run on the shared tokio runtime and report back on
//! the same channel. The UI is told *what changed* (ids), then re-reads the
//! store, so its view is always derived from one source of truth.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::time::{Duration, Instant, SystemTime};

use anyhow::{Context, Result, anyhow, bail};
use whatsapp_rust::prelude::*;
use whatsapp_rust::wacore::history_sync::HistorySyncStream;
use whatsapp_rust::wacore::iq::{spec::IqSpec, usync::UserInfoSpec};
use whatsapp_rust::wacore::request::InfoQuery;
use whatsapp_rust::wacore::store::DevicePropsOverride;
use whatsapp_rust::waproto::whatsapp as wa;
use whatsapp_rust::wacore::types::presence::{ChatActivity, PresenceStatus, ReceiptType};
use whatsapp_rust::{EditRequest, MessageId, MessageRef, PresencePolicy, SendOptions, Server};
use whatsapp_rust::wacore_binary::{JidExt, NodeRef};

use crate::actions::{self, Action};
use crate::content::{self, Classified};
use crate::media::{self, MediaCache};
use crate::store::{self, NewMessage, Reader, Store, StoreKey, chat_kind, status};

const MAX_HISTORY_DECOMPRESSED: u64 = 512 * 1024 * 1024;
const OLDER_BATCH: i32 = 50;
/// A profile picture is looked up again after a day (or when it changes).
const PICTURE_TTL_SECS: i64 = 24 * 3600;
const PICTURES_IN_FLIGHT: usize = 3;
/// Messages older than this when they arrive (an offline backlog) update
/// the chat but do not notify.
const NOTIFY_MAX_AGE_SECS: i64 = 10 * 60;
/// Largest media file downloaded into the cache (memory-held for now).
const MAX_MEDIA_BYTES: u64 = 200 * 1024 * 1024;
/// History sync types (`HistorySync.HistorySyncType`) that answer a request
/// for older messages. They carry stale chat metadata (unread, pin, mute),
/// which must not overwrite what is stored.
const SYNC_ON_DEMAND: i32 = 6;
const SYNC_RECENT_ON_DEMAND: i32 = 9;
/// A failed send is retried this many times (on reconnect, or after a delay
/// while connected) before the message shows as failed.
const MAX_SEND_ATTEMPTS: u32 = 3;
/// The sleep/resume watchdog ticks this often; a longer wall-clock gap
/// between ticks means the process was suspended.
const WATCHDOG_TICK: Duration = Duration::from_secs(5);
const SUSPEND_GAP: Duration = Duration::from_secs(30);
const PURGE_EVERY: Duration = Duration::from_secs(30);

fn business_identity(
    certificate: Option<&whatsapp_rust::wacore::stanza::business::VerifiedName>,
    level: Option<&str>,
) -> (Option<String>, Option<bool>) {
    let name = certificate.and_then(|cert| cert.name.clone().filter(|name| !name.trim().is_empty()));
    let verified = match level {
        Some("high") => Some(true),
        Some("low") => Some(false),
        _ if certificate.and_then(|cert| cert.issuer.as_deref()) == Some("ent") => Some(true),
        _ => None,
    };
    (name, verified)
}

// UserInfo preserves the verified name certificate but drops the verification
// level on its enclosing server node. Keep that field for badge decisions.
struct BusinessVerificationSpec(UserInfoSpec);

impl IqSpec for BusinessVerificationSpec {
    type Response = HashMap<Jid, bool>;
    type Error = std::convert::Infallible;

    fn build_iq(&self) -> InfoQuery<'static> {
        self.0.build_iq().with_timeout(Duration::from_secs(10))
    }

    fn parse_response(&self, response: &NodeRef<'_>) -> Result<Self::Response, Self::Error> {
        let mut levels = HashMap::new();
        if let Some(list) = response.get_optional_child_by_tag(&["usync", "list"]) {
            for user in list.get_children_by_tag("user") {
                let Some(verified_name) = user.get_optional_child_by_tag(&["business", "verified_name"]) else {
                    continue;
                };
                if verified_name.get_optional_child("error").is_some() {
                    continue;
                }
                let level = verified_name.attrs().optional_string("verified_level");
                let Some(verified) = business_identity(None, level.as_deref()).1 else {
                    continue;
                };
                let mut attrs = user.attrs();
                let lid = user.get_optional_child("lid").and_then(|node| node.attrs().optional_jid("val"));
                for id in [attrs.optional_jid("jid"), attrs.optional_jid("pn_jid"), lid].into_iter().flatten() {
                    levels.insert(id.to_non_ad(), verified);
                }
            }
        }
        Ok(levels)
    }
}

async fn lookup_business_levels(client: &Client, jids: Vec<Jid>) -> HashMap<Jid, bool> {
    let jids: Vec<_> = jids.into_iter().filter(|jid| !jid.is_psa()).collect();
    if jids.is_empty() {
        return HashMap::new();
    }
    let sid = client.generate_message_id().into_string();
    client.execute(BusinessVerificationSpec(UserInfoSpec::new(jids, sid)))
        .await
        .unwrap_or_default()
}

#[cfg(test)]
mod business_verification_tests {
    use super::*;
    use whatsapp_rust::NodeBuilder;

    #[test]
    fn lookup_keeps_explicit_verification_and_maps_the_alternate_address() {
        let verified = Jid::pn("12025550101");
        let low = Jid::pn("12025550102");
        let missing = Jid::pn("12025550103");
        let lid: Jid = "100000001@lid".parse().unwrap();
        let user = |jid: &Jid, level: &str| {
            NodeBuilder::new("user").attr("jid", jid).children([
                NodeBuilder::new("business").children([
                    NodeBuilder::new("verified_name").attr("verified_level", level).build(),
                ]).build(),
            ]).build()
        };
        let response = NodeBuilder::new("iq").children([
            NodeBuilder::new("usync").children([
                NodeBuilder::new("list").children([
                    NodeBuilder::new("user").attr("jid", &lid).attr("pn_jid", &verified).children([
                        NodeBuilder::new("business").children([
                            NodeBuilder::new("verified_name").attr("verified_level", "high").build(),
                        ]).build(),
                    ]).build(),
                    user(&low, "low"),
                    user(&missing, "unknown"),
                ]).build(),
            ]).build(),
        ]).build();
        let spec = BusinessVerificationSpec(UserInfoSpec::new(vec![verified.clone(), low.clone(), missing.clone()], "test"));
        let levels = spec.parse_response(&response.as_node_ref()).unwrap();
        assert_eq!(levels.get(&verified), Some(&true));
        assert_eq!(levels.get(&lid), Some(&true));
        assert_eq!(levels.get(&low), Some(&false));
        assert!(!levels.contains_key(&missing));
    }
}

/// Connection / linking state shown by the UI.
#[derive(Debug, Clone, PartialEq)]
pub enum LinkState {
    Starting,
    /// Not linked: show this QR payload.
    Qr(String),
    /// Not linked: the code to type on the phone ("Link with phone number").
    PairCode(String),
    Connecting,
    Connected,
    Disconnected,
    LoggedOut,
    Failed(String),
}

/// What changed, for the UI to re-read.
#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    Link(LinkState),
    /// The chat list (order, previews, unread counts) changed.
    ChatsChanged,
    /// Messages in `chat` were added or changed. Empty `ids` = reload the chat.
    MessagesChanged { chat: String, ids: Vec<String> },
    Typing { chat: String, sender: String, active: bool },
    /// A new message from someone else, in a chat that is not muted, worth
    /// a desktop notification (the UI decides whether to show it).
    Incoming { chat: String, id: String },
    /// Details for the chat info panel: a contact's "about", or a group's
    /// description and members (`(jid, role)`; role 0 member, 1 admin,
    /// 2 owner).
    /// Groups: `my_role` as members' (-1: we are not a member or it is
    /// unknown) and `settings`, `group_setting` bits.
    ChatInfo { chat: String, about: String, members: Vec<(String, i64)>, my_role: i64, settings: i64, me: String },
    /// Open this chat (a group we just created or joined).
    OpenChat { chat: String },
    /// A group's link to join it.
    InviteLink { chat: String, link: String },
    /// A full-size profile photo arrived (its media cache name; empty:
    /// none, or hidden by the person's privacy).
    FullPicture { jid: String, name: String },
    /// A group's pending requests to join: (JID, unix seconds asked).
    JoinRequests { chat: String, requests: Vec<(String, i64)> },
    /// A group's subject, members or settings changed: refetch its details.
    GroupChanged { chat: String },
    /// The blocklist changed (re-read it from the store).
    BlockedChanged,
    /// Favorite or recent stickers changed (re-read the lists).
    StickersChanged,
    /// Our profile: push name, About and JID.
    Profile { name: String, about: String, jid: String },
    /// Privacy settings as (category, value) wire names.
    Privacy(Vec<(String, String)>),
    /// The call changed: `state` is incoming, calling, ringing, connecting,
    /// active, ended or missed; `since` (unix seconds) when it became active;
    /// `reason` says why it ended.
    Call { id: String, peer: String, state: String, video: bool, muted: bool, since: i64, reason: String, media: CallVideo },
    /// A picture of the peer's video waits (`Account::video().take_remote()`).
    CallVideoFrame,
    /// A chat's scheduled messages changed.
    ScheduledChanged { chat: String },
    /// A media download moved on: `done` of `total` bytes. `done < 0`: it
    /// ended without the file (cancelled or failed).
    MediaProgress { chat: String, id: String, done: i64, total: i64 },
    /// Answer to CheckNumber: the account's JID, or empty if the number is
    /// not on WhatsApp (or the check failed).
    NumberChecked { query: String, jid: String },
    /// A contact's or group's picture is now cached (or changed).
    PictureChanged { jid: String },
    /// A watched contact went online or offline. `last_seen` is a unix
    /// time, or 0 when hidden by their privacy settings or unknown.
    Presence { chat: String, online: bool, last_seen: i64 },
    /// Initial history sync progress, 0..=100.
    SyncProgress(u32),
    /// A non-fatal problem worth showing.
    Error(String),
}

#[derive(Debug, Clone)]
pub enum Command {
    /// `reply_to`: id of a stored message in `chat` to quote.
    /// `mentions`: (text as typed, e.g. "@Ada", and the JID it names).
    /// `preview`: a link preview made by the UI (sent with the text).
    SendText {
        chat: String,
        text: String,
        reply_to: Option<String>,
        mentions: Vec<(String, String)>,
        preview: Option<content::LinkPreview>,
    },
    /// Edit one of our text messages (WhatsApp allows about 15 minutes).
    Edit { chat: String, id: String, text: String },
    /// Delete for everyone: our message, or another's as a group admin.
    Revoke { chat: String, id: String },
    /// Delete on this device (synced to our other devices).
    DeleteForMe { chat: String, id: String },
    /// Set our reaction; an empty emoji removes it.
    React { chat: String, id: String, emoji: String },
    /// Send a failed message of ours again.
    Retry { chat: String, id: String },
    /// Stop a media transfer: a download stops; an upload stops and the
    /// unsent message is removed (as tdesktop's cancel).
    CancelTransfer { chat: String, id: String },
    /// Several photos / videos as one album (header, then each item).
    SendAlbum { chat: String, items: Vec<OutgoingMedia>, reply_to: Option<String> },
    /// Show "recording audio..." to the chat (or stop showing it).
    SetRecording { chat: String, recording: bool },
    /// We listened to a voice note.
    MarkPlayed { chat: String, id: String },
    /// Disappearing messages for a chat: seconds (0 = off).
    SetEphemeral { chat: String, secs: u32 },
    /// Star or unstar a message.
    Star { chat: String, id: String, starred: bool },
    /// Vote in a poll (no options: retract).
    PollVote { chat: String, id: String, options: Vec<String> },
    /// A business message's reply button `index` was clicked (or, for a
    /// list, its option `row` picked): send the reply WhatsApp sends.
    ButtonReply { chat: String, id: String, index: usize, row: Option<usize> },
    /// Link with a phone number instead of the QR code (digits with the
    /// country code); Link(PairCode) follows, or an Error.
    PairWithCode { phone: String },
    /// Add a sticker (a message's, or a favorite's: FAVORITE_STICKERS and
    /// its hash) to our favorites, or remove it; synced to the phone.
    FavoriteSticker { chat: String, id: String, favorite: bool },
    /// Read again everything the phone keeps in sync (pinned, muted and
    /// archived chats, stars, contacts' names, favorite stickers…).
    SyncWithPhone,
    /// Pin a chat on this computer only (beyond WhatsApp's 3 pins).
    LocalPin { chat: String, pinned: bool },
    /// The full-size profile photo of a person or group (FullPicture follows).
    FetchFullPicture { jid: String },
    /// Share a contact (`jid`, shown as `name`) as a contact card.
    SendContact { chat: String, jid: String, name: String },
    /// Share a place as a location message.
    SendLocation { chat: String, latitude: f64, longitude: f64, name: String, address: String },
    /// Create a poll; `multiple` lets voters pick several options.
    CreatePoll { chat: String, name: String, options: Vec<String>, multiple: bool },
    /// Pin a message for `secs` (24 h, 7 or 30 days; 0 unpins).
    PinMessage { chat: String, id: String, secs: u32 },
    /// Save (or, when empty, drop) the chat's unsent text.
    SetDraft { chat: String, text: String, reply_to: Option<String> },
    /// Is this phone number on WhatsApp? (NumberChecked follows.)
    CheckNumber { phone: String },
    /// Ask the server for a chat's details (ChatInfo follows).
    FetchChatInfo { chat: String },
    /// A group request (online only): see `GroupOp`.
    Group { chat: String, op: GroupOp },
    /// Block or unblock a contact (online only).
    Block { jid: String, blocked: bool },
    /// Our profile (Profile follows) and changes to it (online only).
    FetchProfile,
    SetProfileName(String),
    SetAbout(String),
    /// A square JPEG; empty removes the photo.
    SetProfilePhoto(Vec<u8>),
    /// Privacy settings (Privacy follows) and one change, by wire names.
    FetchPrivacy,
    SetPrivacy { category: String, value: String },
    /// Default disappearing-messages timer for new chats (0 = off).
    SetDefaultTimer(u32),
    /// Unlink this device; its data is wiped on the next start.
    Logout,
    /// Fetch a favorite sticker's file into the cache.
    DownloadFavorite { hash: String },
    /// Calls (one at a time): place, answer, decline, hang up, mute.
    StartCall { peer: String, video: bool },
    AcceptCall,
    RejectCall,
    EndCall,
    MuteCall(bool),
    /// Turn our camera on (accepting the peer's request to switch to video,
    /// if any) or off.
    SetCallVideo(bool),
    /// Fetch a contact's or group's profile picture (no-op when fresh).
    FetchPicture { jid: String },
    /// Fetch a message's media into the encrypted cache.
    Download { chat: String, id: String },
    /// Send a photo (`kind::IMAGE`, already compressed by the UI) or a file
    /// (`kind::DOCUMENT`). Shown at once from the cache, uploaded, then sent.
    SendMedia(Box<OutgoingMedia>),
    /// Send a sticker seen in `from_chat` (message `from_id`) to `chat`:
    /// its cached file is uploaded afresh, so an expired original works too.
    SendSticker { chat: String, from_chat: String, from_id: String, reply_to: Option<String> },
    /// Send a copy of a stored message to other chats, marked forwarded.
    Forward { chat: String, id: String, to: Vec<String> },
    Pin { chat: String, pinned: bool },
    /// `until`: unix seconds, -1 = always, 0 = unmute.
    Mute { chat: String, until: i64 },
    /// Uses the same expiry convention but only changes this archive.
    MuteLocally { chat: String, until: i64 },
    Archive { chat: String, archived: bool },
    MarkRead { chat: String },
    /// Mark a chat unread (or read), synced to our other devices.
    MarkUnread { chat: String, unread: bool },
    /// Clear a chat's history, or delete the chat (synced).
    ClearChat { chat: String },
    DeleteChat { chat: String },
    SetComposing { chat: String, composing: bool },
    /// Ask the phone for messages older than the oldest stored one.
    LoadOlder { chat: String },
    /// The window gained or lost focus. While inactive we announce
    /// `unavailable`, so the phone keeps notifying the user (the server
    /// treats an available device as the one being read).
    SetActive(bool),
    /// Queue a message to send at `at` (zapfastX's scheduled messages):
    /// the text alone, or files with it as the first one's caption.
    Schedule {
        chat: String,
        at: i64,
        text: String,
        reply_to: Option<String>,
        mentions: Vec<(String, String)>,
        files: Vec<OutgoingMedia>,
    },
    CancelScheduled(i64),
    SendScheduledNow(i64),
    /// zapfastX: reading a group here sends it no read receipts (WhatsApp's
    /// apps always send them in groups); the phone keeps it unread.
    SetPrivateGroupReads(bool),
    /// Messages others delete for everyone (zapfastX): 0 removed, 1 kept
    /// and marked deleted, 2 kept but covered (the chat list hides them).
    SetKeepDeleted(u8),
    /// Follow this chat's online/last-seen state (the open chat).
    WatchPresence { chat: String },
    Shutdown,
}

pub trait EventSink: Send + Sync + 'static {
    fn emit(&self, account: u32, event: Event);
}

#[derive(Debug, Clone, Default)]
pub struct OutgoingMedia {
    pub chat: String,
    pub kind: i64,
    pub bytes: Vec<u8>,
    pub file_name: String,
    pub mime: String,
    pub width: u32,
    pub height: u32,
    /// Small JPEG preview (photos, videos; optional for files).
    pub thumbnail: Vec<u8>,
    /// Videos and voice notes.
    pub duration_secs: u32,
    /// Voice notes: loudness bars (0..100) shown by every client.
    pub waveform: Vec<u8>,
    /// Part of an album: the album header's message id.
    pub album: Option<String>,
    pub caption: String,
    pub reply_to: Option<String>,
}

/// A server-accepted action to mirror in the archive.
#[derive(Debug)]
enum Applied {
    Pin { chat: String, pinned_at: i64 },
    Mute { chat: String, until: i64 },
    Archive { chat: String, archived: bool },
    Edit { chat: String, id: String, text: String },
    Revoke { chat: String, id: String, author: String, any_author: bool },
    React { chat: String, id: String, emoji: String, ts_ms: i64 },
}

/// Per-account files.
#[derive(Debug, Clone)]
pub struct AccountDirs {
    pub root: PathBuf,
}

impl AccountDirs {
    pub fn session_db(&self) -> PathBuf {
        self.root.join("session.db")
    }
    pub fn archive_db(&self) -> PathBuf {
        self.root.join("archive.db")
    }
    pub fn media_dir(&self) -> PathBuf {
        self.root.join("media")
    }
}

pub struct AccountConfig {
    pub id: u32,
    pub dirs: AccountDirs,
    /// Shown in the phone's Linked Devices list.
    pub device_name: String,
    /// Do not connect (tests, demos, reading the archive without network).
    pub offline: bool,
}

enum Input {
    /// Business identities returned by a contact lookup.
    BusinessNames(Vec<(String, Option<String>, Option<bool>)>),
    Cmd(Command),
    Wa(Arc<whatsapp_rust::types::events::Event>),
    SendDone { chat: String, id: String, error: Option<String> },
    BotReady(Result<(Arc<Client>, BotHandle), String>),
    /// Re-send whatever is in the outbox and not in flight.
    FlushOutbox,
    Downloaded { chat: String, id: String, name: String, error: Option<String> },
    Uploaded { chat: String, id: String, message: Box<wa::Message> },
    UploadFailed { chat: String, id: String, error: String },
    PictureFetched { jid: String, pic_id: String, cache_name: String },
    ChatInfoFetched {
        chat: String,
        subject: Option<String>,
        about: String,
        /// Raw member JIDs (canonicalized by the worker) and roles.
        members: Vec<(Jid, i64)>,
        settings: i64,
    },
    /// A group request finished.
    GroupDone { chat: String, outcome: GroupOutcome },
    /// A picture changed: fetch it again.
    PictureStale { jid: String },
    /// A favorite sticker's download ended (cached or not; `gone`: the
    /// server no longer has the file).
    FavoriteDownloaded { name: String, gone: bool },
    /// Our call has its handle (placed or answered), or could not start.
    CallStarted(Arc<whatsapp_rust::voip::CallHandle>),
    CallFailed(String),
    /// The call's phase moved on (Debug name of the engine's phase).
    CallPhase { id: String, phase: String },
    /// Time to send scheduled messages that came due.
    ScheduledTick,
    /// The peer's video changed (`token`: they ask us to switch to video).
    PeerVideo { id: String, on: bool, token: Option<whatsapp_rust::voip::VideoUpgradeToken>, ended: bool },
    /// Turning our camera on or off failed.
    CallVideoFailed { id: String },
    /// Every group we are in, with its details: (id, subject, about, raw
    /// members and roles, settings).
    GroupsSynced(Vec<(String, Option<String>, String, Vec<(Jid, i64)>, i64)>),
    /// The server's blocklist (raw JIDs), or one change we made.
    Blocklist(Vec<Jid>),
    BlockDone { jid: String, blocked: bool, error: Option<String> },
    /// The phone re-uploaded expired media: keep the new download path.
    MediaRefreshed { chat: String, id: String, raw: Vec<u8> },
    /// An event produced off the worker thread, emitted in order.
    Emit(Event),
    /// Time to delete disappearing messages whose time is up.
    PurgeExpired,
    /// Send the next queued user action, if any.
    PumpActions,
    /// A poll vote opened: (chat, poll id, voter, option hashes, ms).
    PollVoteDecrypted { chat: String, poll_id: String, voter: String, options: Vec<Vec<u8>>, ts_ms: i64 },
    /// A poll we created was sent: store it as our message.
    PollCreated { chat: String, id: String, raw: Vec<u8>, name: String },
    /// The server answered a queued user action.
    ActionDone { seq: i64, chat: String, target: String, action: Action, error: Option<String> },
    /// An edit of ours went out under its own message id.
    EditSent { chat: String, edit_id: String, target: String },
    /// The process was suspended (sleep/hibernate): the socket is likely dead.
    Resumed,
}

/// An error's kind for the log (no paths or long payloads).
fn short_error(e: &str) -> String {
    e.chars().take(120).collect()
}

/// Favorite stickers are addressed as (this, hash) where a message would be
/// (chat, id): to show, download and send them.
pub const FAVORITE_STICKERS: &str = "telezap:favorite-stickers";

/// A synced sticker's file hash (base64) as the media cache names it (hex).
fn sticker_hash_hex(filehash: &str) -> Option<String> {
    use base64::Engine as _;
    let bytes = base64::engine::general_purpose::STANDARD.decode(filehash).ok()?;
    (!bytes.is_empty()).then(|| bytes.iter().map(|b| format!("{b:02x}")).collect())
}

fn hex_bytes(hex: &str) -> Option<Vec<u8>> {
    (0..hex.len())
        .step_by(2)
        .map(|i| hex.get(i..i + 2).and_then(|h| u8::from_str_radix(h, 16).ok()))
        .collect()
}

/// The call in progress.
struct ActiveCall {
    /// Empty until an outgoing call has its handle.
    id: String,
    peer: String,
    video: bool,
    state: &'static str,
    muted: bool,
    /// Unix seconds when it became active (0 before).
    since: i64,
    outgoing: bool,
    /// An incoming call still ringing here.
    incoming: Option<Box<whatsapp_rust::types::call::IncomingCall>>,
    handle: Option<Arc<whatsapp_rust::voip::CallHandle>>,
    end_reason: Option<String>,
    media: CallVideo,
    /// Unix seconds when it began ringing (the entry's time in the chat).
    created: i64,
    /// We declined it.
    declined: bool,
    /// The peer's pending request to switch to video.
    video_token: Option<whatsapp_rust::voip::VideoUpgradeToken>,
    /// Our video was on at some point (a re-add then is a resume).
    video_ever: bool,
}

/// Video in a call, as the UI shows it.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct CallVideo {
    /// Our camera is sent.
    pub camera: bool,
    /// The peer sends video.
    pub peer: bool,
    /// The peer asks to switch to video.
    pub requested: bool,
}

/// Bits of `Event::ChatInfo::settings` for groups.
pub mod group_setting {
    /// Only admins edit the group's info.
    pub const LOCKED: i64 = 1;
    /// Only admins send messages.
    pub const ANNOUNCE: i64 = 2;
    /// Admins approve new members.
    pub const APPROVAL: i64 = 4;
    /// Every member may add members.
    pub const ALL_ADD: i64 = 8;
}

/// Members as (address, role): the phone number when the group names a
/// privacy id (the worker maps the rest).
fn meta_members(meta: &whatsapp_rust::features::GroupMetadata) -> Vec<(Jid, i64)> {
    use whatsapp_rust::features::ParticipantType as P;
    meta.participants
        .iter()
        .map(|p| {
            let role = match p.participant_type {
                P::SuperAdmin => 2,
                P::Admin => 1,
                _ => 0,
            };
            (p.phone_number.clone().unwrap_or_else(|| p.jid.clone()), role)
        })
        .collect()
}

fn group_settings(meta: &whatsapp_rust::features::GroupMetadata) -> i64 {
    use whatsapp_rust::features::MemberAddMode;
    let mut bits = 0;
    if meta.is_locked {
        bits |= group_setting::LOCKED;
    }
    if meta.is_announcement {
        bits |= group_setting::ANNOUNCE;
    }
    if meta.membership_approval {
        bits |= group_setting::APPROVAL;
    }
    if matches!(meta.member_add_mode, Some(MemberAddMode::AllMemberAdd)) {
        bits |= group_setting::ALL_ADD;
    }
    bits
}

/// Member changes in a group.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MemberChange {
    Add,
    Remove,
    Promote,
    Demote,
}

/// Group requests. They need the server's answer, so they run only online.
#[derive(Debug, Clone)]
pub enum GroupOp {
    /// `chat` is ignored; OpenChat follows with the new group.
    Create { name: String, members: Vec<String> },
    Subject(String),
    /// Empty: remove the description.
    Description(String),
    Members { members: Vec<String>, change: MemberChange },
    /// One `group_setting` bit on or off.
    Setting { setting: i64, on: bool },
    /// InviteLink follows; `reset` revokes the old link first.
    Invite { reset: bool },
    Leave,
    /// A chat.whatsapp.com link or its code; `chat` is ignored.
    Join(String),
    /// A group invite message's invitation (from `admin`); `chat` is ignored.
    JoinInvite { group: String, code: String, expiration: i64, admin: String },
    /// A square JPEG; empty removes the photo.
    Photo(Vec<u8>),
    /// JoinRequests follows with the pending requests.
    Requests,
    /// Approve (or reject) requests to join; JoinRequests follows.
    AnswerRequests { members: Vec<String>, approve: bool },
}

#[derive(Debug, Clone)]
pub enum GroupOutcome {
    Failed(String),
    Changed,
    Created { name: String },
    Joined,
    Picture,
    Invite(String),
    Requests(Vec<(String, i64)>),
    /// Members the change did not apply to: (JID, server error code).
    Members { change: MemberChange, failed: Vec<(String, String)> },
}

/// Handle owned by the UI side.
pub struct Account {
    id: u32,
    tx: mpsc::Sender<Input>,
    archive: PathBuf,
    key: StoreKey,
    media: Arc<MediaCache>,
    video: Arc<crate::video::VideoShared>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Account {
    pub fn start(
        runtime: tokio::runtime::Handle,
        config: AccountConfig,
        key: StoreKey,
        sink: Arc<dyn EventSink>,
    ) -> Result<Self> {
        std::fs::create_dir_all(&config.dirs.root)
            .with_context(|| format!("create {}", config.dirs.root.display()))?;
        let archive = config.dirs.archive_db();
        // Open (and migrate) the archive before the UI opens readers on it.
        let store = Store::open(&archive, &key)?;
        spawn_integrity_check(archive.clone(), key.clone_key());
        let (tx, rx) = mpsc::channel();
        let id = config.id;
        let worker_tx = tx.clone();
        let media = Arc::new(MediaCache::new(config.dirs.media_dir(), &key));
        let worker_media = media.clone();
        let video = Arc::new(crate::video::VideoShared::default());
        let worker_video = video.clone();
        let thread = std::thread::Builder::new()
            .name(format!("tz-account-{id}"))
            .spawn(move || {
                let mut worker = Worker::new(config, store, runtime, sink, worker_tx, worker_media);
                worker.video = worker_video;
                worker.run(rx);
            })?;
        Ok(Self { id, tx, archive, key, media, video, thread: Some(thread) })
    }

    pub fn id(&self) -> u32 {
        self.id
    }

    pub fn send(&self, command: Command) {
        let _ = self.tx.send(Input::Cmd(command));
    }

    /// Call video: camera pictures in, the peer's pictures out.
    pub fn video(&self) -> Arc<crate::video::VideoShared> {
        self.video.clone()
    }

    /// The encrypted media cache (read by the UI, filled by the worker).
    pub fn media(&self) -> Arc<MediaCache> {
        self.media.clone()
    }

    /// A new read-only view of this account's archive.
    pub fn reader(&self) -> Result<Reader> {
        Reader::open(&self.archive, &self.key)
    }

    pub fn shutdown(&mut self) {
        let _ = self.tx.send(Input::Cmd(Command::Shutdown));
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

impl Drop for Account {
    fn drop(&mut self) {
        self.shutdown();
    }
}

struct Worker {
    config: AccountConfig,
    store: Store,
    runtime: tokio::runtime::Handle,
    sink: Arc<dyn EventSink>,
    tx: mpsc::Sender<Input>,
    client: Option<Arc<Client>>,
    bot: Option<BotHandle>,
    /// LID user → PN user.
    lids: HashMap<String, String>,
    me_pn: Option<String>,
    me_lid: Option<String>,
    /// Our sent message id → chat, until the server acks it.
    awaiting_ack: HashMap<String, String>,
    /// Message ids whose `send` call has not returned yet.
    in_flight: HashSet<String>,
    /// Failed send attempts per message id (this run only).
    attempts: HashMap<String, u32>,
    /// Running media downloads by message id: (cache name, task).
    download_tasks: HashMap<String, (String, tokio::task::AbortHandle)>,
    /// Running media uploads by message id.
    upload_tasks: HashMap<String, tokio::task::AbortHandle>,
    /// The queued user action being sent (its sequence number).
    action_in_flight: Option<i64>,
    /// After a failure the queue waits before trying again.
    action_backoff_until: Option<Instant>,
    /// Chats read while offline: their receipts go out once connected.
    pending_reads: BTreeSet<String>,
    /// The call in progress, if any.
    call: Option<ActiveCall>,
    /// Downloads started in the background (sticker prefetch): their
    /// failures are not shown.
    quiet_downloads: HashSet<String>,
    /// Last known presence per chat: (online, last seen). The server sends
    /// it once per subscription, so reopening a chat replays it from here.
    presence: HashMap<String, (bool, i64)>,
    /// When every group's details were last fetched (this run).
    groups_synced: Option<Instant>,
    connected: bool,
    /// The window has focus (see `Command::SetActive`).
    active: bool,
    /// The chat whose presence is followed.
    watched: Option<String>,
    /// Set when the worker exits; background tasks poll it.
    stop: Arc<AtomicBool>,
    media: Arc<MediaCache>,
    video: Arc<crate::video::VideoShared>,
    /// Cache names being downloaded.
    downloading: HashSet<String>,
    /// Ids of our media messages being uploaded.
    uploading: HashSet<String>,
    /// Profile pictures: waiting and in-flight lookups (a few at a time).
    picture_queue: std::collections::VecDeque<String>,
    picture_pending: HashSet<String>,
    pictures_in_flight: usize,
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

fn chat_kind_of(jid: &Jid) -> i64 {
    match jid.server {
        Server::Group => chat_kind::GROUP,
        Server::Broadcast => chat_kind::BROADCAST,
        Server::Newsletter => chat_kind::NEWSLETTER,
        _ => chat_kind::USER,
    }
}

/// Reply/forward metadata with the quoted sender in canonical form.
#[derive(Debug, Clone, Default)]
struct OwnedContext {
    reply_id: Option<String>,
    reply_sender: Option<String>,
    reply_kind: i64,
    reply_text: Option<String>,
    forwarded: bool,
}

impl OwnedContext {
    fn apply<'a>(&'a self, m: NewMessage<'a>) -> NewMessage<'a> {
        NewMessage {
            reply_id: self.reply_id.as_deref(),
            reply_sender: self.reply_sender.as_deref(),
            reply_kind: self.reply_kind,
            reply_text: self.reply_text.as_deref(),
            forwarded: self.forwarded,
            ..m
        }
    }
}

/// The quoted copy sent inside a reply: the original protobuf when stored,
/// else its text.
fn quoted_message(info: &store::MessageInfo) -> wa::Message {
    use whatsapp_rust::waproto::buffa::Message as _;
    if let Some(Ok(message)) = info.raw.as_deref().map(wa::Message::decode_from_slice) {
        return message;
    }
    let mut message = wa::Message::default();
    message.conversation = Some(info.text.clone().unwrap_or_default());
    message
}

/// A stored message re-sent as a forward: the original protobuf (so media
/// keeps its keys and needs no re-upload), marked forwarded, without the
/// original's reply quote.
fn forwarded_copy(info: &store::MessageInfo) -> wa::Message {
    use whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
    let mut message = quoted_message(info);
    let score = message.context_info().and_then(|c| c.forwarding_score).unwrap_or(0);
    if let Some(text) = message.conversation.take() {
        // A bare text has no context; WhatsApp sends forwards as extended text.
        let mut context = wa::ContextInfo::default();
        context.is_forwarded = Some(true);
        context.forwarding_score = Some(score + 1);
        return wa::Message::text_with_context(text, context);
    }
    if let Some(context) = context_info_mut(&mut message) {
        context.is_forwarded = Some(true);
        context.forwarding_score = Some(score + 1);
        context.stanza_id = None;
        context.participant = None;
        context.quoted_message = Default::default();
        context.remote_jid = None;
    }
    message
}

/// Collects a download in memory and reports how far it got, at most
/// every 100 ms (the UI draws tdesktop's progress ring from it).
struct ProgressWriter {
    data: std::io::Cursor<Vec<u8>>,
    tx: mpsc::Sender<Input>,
    chat: String,
    id: String,
    total: i64,
    last: Instant,
}

impl ProgressWriter {
    fn new(tx: mpsc::Sender<Input>, chat: String, id: String, total: i64) -> Self {
        let capacity = usize::try_from(total).unwrap_or(0).min(64 << 20);
        Self {
            data: std::io::Cursor::new(Vec::with_capacity(capacity)),
            tx,
            chat,
            id,
            total,
            last: Instant::now(),
        }
    }

    fn into_bytes(self) -> Vec<u8> {
        self.data.into_inner()
    }
}

impl std::io::Write for ProgressWriter {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let n = self.data.write(buf)?;
        if self.last.elapsed() >= Duration::from_millis(100) {
            self.last = Instant::now();
            let _ = self.tx.send(Input::Emit(Event::MediaProgress {
                chat: self.chat.clone(),
                id: self.id.clone(),
                done: self.data.get_ref().len() as i64,
                total: self.total,
            }));
        }
        Ok(n)
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

impl std::io::Seek for ProgressWriter {
    fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
        self.data.seek(pos)
    }
}

impl whatsapp_rust::download::DownloadWriter for ProgressWriter {
    fn truncate(&mut self, len: u64) -> std::io::Result<()> {
        self.data.get_mut().truncate(len as usize);
        if self.data.position() > len {
            self.data.set_position(len);
        }
        Ok(())
    }
}

/// Throttled progress reports for one transfer (at most every 100 ms).
struct ProgressSink {
    tx: Mutex<mpsc::Sender<Input>>,
    chat: String,
    id: String,
    last: Mutex<Instant>,
}

impl ProgressSink {
    fn new(tx: mpsc::Sender<Input>, chat: String, id: String) -> Self {
        Self { tx: Mutex::new(tx), chat, id, last: Mutex::new(Instant::now()) }
    }

    fn report(&self, done: u64, total: u64) {
        let mut last = self.last.lock().unwrap();
        if last.elapsed() < Duration::from_millis(100) && done < total {
            return;
        }
        *last = Instant::now();
        let _ = self.tx.lock().unwrap().send(Input::Emit(Event::MediaProgress {
            chat: self.chat.clone(),
            id: self.id.clone(),
            done: done as i64,
            total: total as i64,
        }));
    }
}

/// Encrypted media to upload, read through a counting reader.
struct ProgressSource {
    data: Arc<[u8]>,
    progress: Arc<ProgressSink>,
}

impl whatsapp_rust::wacore::upload::UploadSource for ProgressSource {
    fn len(&self) -> u64 {
        self.data.len() as u64
    }

    fn reader_from(&self, offset: u64) -> std::io::Result<Box<dyn std::io::Read + Send>> {
        let mut cursor = std::io::Cursor::new(Arc::clone(&self.data));
        cursor.set_position(offset.min(self.len()));
        Ok(Box::new(CountingReader { inner: cursor, total: self.len(), progress: Arc::clone(&self.progress) }))
    }
}

struct CountingReader {
    inner: std::io::Cursor<Arc<[u8]>>,
    total: u64,
    progress: Arc<ProgressSink>,
}

impl std::io::Read for CountingReader {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let n = self.inner.read(buf)?;
        self.progress.report(self.inner.position(), self.total);
        Ok(n)
    }
}

/// Performs a queued user action on the server.
async fn run_action(client: &Client, chat: &str, target: &str, action: &Action, edit_id: &std::sync::Mutex<Option<String>>) -> Result<(), String> {
    let jid: Jid = chat.parse().map_err(|e| format!("bad chat id: {e:?}"))?;
    let id = || target.parse::<MessageId>().map_err(|e| format!("bad message id: {e:?}"));
    // MessageRef borrows the sender, so each message action parses it here.
    let sender_jid = |sender: &Option<String>| sender.as_ref().and_then(|s| s.parse::<Jid>().ok());
    let actions = client.chat_actions();
    match action {
        Action::Edit { text, .. } => {
            let mut content = wa::Message::default();
            content.conversation = Some(text.clone());
            let target = MessageRef::new(&jid, id()?, None, true).map_err(|e| format!("{e}"))?;
            let sent = client.edit_message(EditRequest::new(target, content)).await.map_err(|e| format!("{e}"))?;
            // Receipts for the edit's own id count for the message.
            *edit_id.lock().unwrap() = Some(sent.message_id.to_string());
            Ok(())
        }
        Action::React { emoji, sender, from_me, .. } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
            client.send_reaction(&target, emoji).await.map(|_| ()).map_err(|e| format!("{e}"))
        }
        Action::Revoke { sender, from_me, .. } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
            client.revoke_message(&target).await.map(|_| ()).map_err(|e| format!("{e}"))
        }
        Action::DeleteForMe { sender, from_me, ts } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
            actions.delete_message_for_me(&target, true, Some(*ts)).await.map_err(|e| format!("{e:?}"))
        }
        Action::PollVote { options, creator, secret, .. } => {
            let creator: Jid = creator.parse().map_err(|e| format!("bad poll creator: {e:?}"))?;
            client.polls().vote_raw(jid.clone(), target, &creator, secret, options).await.map(|_| ()).map_err(|e| format!("{e}"))
        }
        Action::PinMessage { secs, sender, from_me, .. } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
            let duration = match *secs {
                0 => None,
                s if s <= 86_400 => Some(whatsapp_rust::PinDuration::Hours24),
                s if s <= 604_800 => Some(whatsapp_rust::PinDuration::Days7),
                _ => Some(whatsapp_rust::PinDuration::Days30),
            };
            match duration {
                Some(d) => client.pin_message(&target, d).await.map(|_| ()).map_err(|e| format!("{e}")),
                None => client.unpin_message(&target).await.map(|_| ()).map_err(|e| format!("{e}")),
            }
        }
        Action::Star { starred, sender, from_me } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
            let actions = client.chat_actions();
            if *starred { actions.star_message(&target).await } else { actions.unstar_message(&target).await }
                .map_err(|e| format!("{e:?}"))
        }
        Action::Played { sender } => {
            let sender = sender_jid(sender);
            let target = MessageRef::new(&jid, id()?, sender.as_ref(), false).map_err(|e| format!("{e}"))?;
            client.mark_message_played(&target).await.map_err(|e| format!("{e}"))
        }
        Action::Ephemeral { secs, .. } => {
            if jid.server == Server::Group {
                client.groups().set_ephemeral(jid.clone(), *secs).await.map_err(|e| format!("{e:?}"))
            } else {
                client.set_chat_disappearing_timer(jid.clone(), *secs).await.map(|_| ()).map_err(|e| format!("{e}"))
            }
        }
        Action::Pin { pinned, .. } => if *pinned { actions.pin_chat(&jid).await } else { actions.unpin_chat(&jid).await }
            .map_err(|e| format!("{e:?}")),
        Action::Mute { until, .. } => match *until {
            0 => actions.unmute_chat(&jid).await,
            u if u < 0 => actions.mute_chat(&jid).await,
            u => actions.mute_chat_until(&jid, u * 1000).await,
        }
        .map_err(|e| format!("{e:?}")),
        Action::Archive { archived, .. } => {
            if *archived { actions.archive_chat(&jid, None).await } else { actions.unarchive_chat(&jid, None).await }
                .map_err(|e| format!("{e:?}"))
        }
        Action::MarkUnread { unread, newest, .. } => {
            let range = message_range_of(&jid, newest)?;
            actions.mark_chat_as_read(&jid, !*unread, range).await.map_err(|e| format!("{e:?}"))
        }
        Action::ClearChat { newest } => {
            let range = message_range_of(&jid, newest)?;
            actions
                .clear_chat_with_options(&jid, whatsapp_rust::ClearChatOptions::default(), range)
                .await
                .map_err(|e| format!("{e:?}"))
        }
        Action::DeleteChat { newest } => {
            let range = message_range_of(&jid, newest)?;
            actions.delete_chat(&jid, false, range).await.map_err(|e| format!("{e:?}"))
        }
    }
}

/// The app-state message range naming a chat's newest message (other
/// devices apply clear/delete/mark up to it).
fn message_range_of(
    chat: &Jid,
    newest: &Option<(String, String, bool, i64)>,
) -> Result<Option<whatsapp_rust::SyncActionMessageRange>, String> {
    let Some((id, sender, from_me, ts)) = newest else { return Ok(None) };
    let sender: Option<Jid> = (!*from_me && chat.server == Server::Group).then(|| sender.parse().ok()).flatten();
    let id = id.parse::<MessageId>().map_err(|e| format!("bad message id: {e:?}"))?;
    let reference = MessageRef::new(chat, id, sender.as_ref(), *from_me).map_err(|e| format!("{e}"))?;
    Ok(Some(whatsapp_rust::message_range(*ts, None, std::iter::once((reference, *ts)))))
}

fn now_ms() -> i64 {
    SystemTime::now().duration_since(SystemTime::UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0)
}

/// The message stamped with a disappearing-messages timer.
fn with_expiration(mut message: wa::Message, secs: u32) -> wa::Message {
    use whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
    if let Some(text) = message.conversation.take() {
        // A bare text has no context: send it as extended text.
        let mut context = wa::ContextInfo::default();
        context.expiration = Some(secs);
        return wa::Message::text_with_context(text, context);
    }
    if let Some(context) = context_info_mut(&mut message) {
        context.expiration = Some(secs);
    }
    message
}

/// The context of the message body that carries one.
fn context_info_mut(message: &mut wa::Message) -> Option<&mut wa::ContextInfo> {
    macro_rules! field {
        ($($name:ident),*) => {
            $(if let Some(m) = message.$name.as_option_mut() {
                return Some(m.context_info.get_or_insert_default());
            })*
        };
    }
    field!(
        extended_text_message,
        image_message,
        video_message,
        audio_message,
        document_message,
        sticker_message,
        location_message,
        contact_message
    );
    None
}

/// Mute end from WhatsApp (ms in app state, sometimes seconds in history
/// sync; -1 = always) as unix seconds, -1 = always, 0 = not muted.
fn mute_until_secs(value: i64) -> i64 {
    match value {
        v if v < 0 => -1,
        v if v > 100_000_000_000 => v / 1000,
        v => v,
    }
}

/// Reaction time in ms: the sender's clock if given, else the message's.
fn reaction_ts(ts_ms: i64, message_ts_secs: i64) -> i64 {
    if ts_ms > 0 { ts_ms } else { message_ts_secs * 1000 }
}

fn history_status(s: Option<wa::web_message_info::Status>) -> i64 {
    use wa::web_message_info::Status as S;
    match s {
        Some(S::ERROR) => status::FAILED,
        Some(S::PENDING) => status::PENDING,
        Some(S::SERVER_ACK) => status::SENT,
        Some(S::DELIVERY_ACK) => status::DELIVERED,
        Some(S::READ) | Some(S::PLAYED) => status::READ,
        _ => status::NONE,
    }
}

#[cfg(test)]
mod mute_tests {
    use super::*;
    use whatsapp_rust::types::events::{BatchOrigin, Event as ProtocolEvent, InboundMessage, MessageBatch, MuteUpdate};
    use whatsapp_rust::types::message::{MessageInfo, MessageSource};
    use whatsapp_rust::wacore::time::now_utc;

    #[derive(Default)]
    struct IncomingLog(Mutex<Vec<String>>);

    impl EventSink for IncomingLog {
        fn emit(&self, _: u32, event: Event) {
            if let Event::Incoming { id, .. } = event {
                self.0.lock().unwrap().push(id);
            }
        }
    }

    #[test]
    fn local_and_phone_mutes_independently_suppress_incoming_notifications() -> Result<()> {
        let runtime = tokio::runtime::Builder::new_current_thread().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([42; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };
        let sink = Arc::new(IncomingLog::default());
        let mut worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), mpsc::channel().0, media);
        let chat = "120363000000000001@g.us";
        let jid = chat.parse::<Jid>()?;
        let from_phone = |muted, until| {
            let mut action = wa::sync_action_value::MuteAction::default();
            action.muted = Some(muted);
            action.mute_end_timestamp = Some(until);
            ProtocolEvent::MuteUpdate(MuteUpdate::builder()
                .jid(jid.clone())
                .timestamp(now_utc())
                .action(Box::new(action))
                .from_full_sync(false)
                .build())
        };
        let message = |id: &str| {
            let info = MessageInfo {
                id: id.into(),
                timestamp: now_utc(),
                source: MessageSource {
                    chat: jid.clone(),
                    sender: "15550000002@s.whatsapp.net".parse().unwrap(),
                    is_group: true,
                    ..Default::default()
                },
                ..Default::default()
            };
            let mut payload = wa::Message::default();
            payload.conversation = Some("Test message".into());
            MessageBatch::builder()
                .messages(Arc::from([InboundMessage::builder().info(Arc::new(info)).message(Arc::new(payload)).build()]))
                .origin(BatchOrigin::Live)
                .build()
        };

        // App state can arrive before the group appears in history.
        worker.protocol_event(&from_phone(true, -1))?;
        worker.store.batch(|b| b.set_archived(chat, true))?;
        worker.messages(&message("phone-muted"))?;
        worker.command(Command::MuteLocally { chat: chat.into(), until: -1 })?;
        worker.protocol_event(&from_phone(false, 0))?;
        worker.messages(&message("desktop-muted"))?;
        assert_eq!(worker.store.chat_mutes(chat)?, store::ChatMutes { local_until: -1, synced_until: 0 });
        assert!(worker.store.next_action()?.is_none());

        worker.command(Command::Mute { chat: chat.into(), until: -1 })?;
        assert!(worker.store.next_action()?.is_some());
        worker.command(Command::MuteLocally { chat: chat.into(), until: 0 })?;
        worker.messages(&message("still-phone-muted"))?;
        worker.protocol_event(&from_phone(false, 0))?;
        worker.messages(&message("both-unmuted"))?;
        assert_eq!(*sink.0.lock().unwrap(), ["both-unmuted"]);
        assert_eq!(worker.store.chat_state(chat)?, Some((0, 0, true)));
        Ok(())
    }
}

impl Worker {
    fn new(
        config: AccountConfig,
        store: Store,
        runtime: tokio::runtime::Handle,
        sink: Arc<dyn EventSink>,
        tx: mpsc::Sender<Input>,
        media: Arc<MediaCache>,
    ) -> Self {
        let lids = store.lid_map().unwrap_or_default();
        let me_pn = store.meta("me_pn").ok().flatten();
        let me_lid = store.meta("me_lid").ok().flatten();
        Self {
            config,
            store,
            runtime,
            sink,
            tx,
            client: None,
            bot: None,
            lids,
            me_pn,
            me_lid,
            awaiting_ack: HashMap::new(),
            in_flight: HashSet::new(),
            attempts: HashMap::new(),
            action_in_flight: None,
            download_tasks: HashMap::new(),
            upload_tasks: HashMap::new(),
            action_backoff_until: None,
            pending_reads: BTreeSet::new(),
            groups_synced: None,
            call: None,
            presence: HashMap::new(),
            quiet_downloads: HashSet::new(),
            connected: false,
            active: false,
            watched: None,
            stop: Arc::new(AtomicBool::new(false)),
            media,
            video: Arc::new(crate::video::VideoShared::default()),
            downloading: HashSet::new(),
            uploading: HashSet::new(),
            picture_queue: std::collections::VecDeque::new(),
            picture_pending: HashSet::new(),
            pictures_in_flight: 0,
        }
    }

    fn emit(&self, event: Event) {
        self.sink.emit(self.config.id, event);
    }

    fn run(&mut self, rx: mpsc::Receiver<Input>) {
        self.emit(Event::Link(LinkState::Starting));
        // What earlier builds could not show and this one can.
        match self.store.batch(|b| b.reclassify_unsupported()) {
            Ok(0) => {}
            Ok(n) => {
                log::info!("{n} unsupported messages can now be shown");
                self.emit(Event::ChatsChanged);
            }
            Err(e) => log::warn!("reclassifying messages failed: {e:#}"),
        }
        // Business buttons used to be written into the text (once).
        if self.store.meta("business_buttons").ok().flatten().is_none() {
            match self.store.batch(|b| {
                let n = b.reclassify_business()?;
                b.set_meta("business_buttons", "1")?;
                Ok(n)
            }) {
                Ok(0) => {}
                Ok(n) => {
                    log::info!("{n} business messages now show their buttons");
                    self.emit(Event::ChatsChanged);
                }
                Err(e) => log::warn!("reclassifying business messages failed: {e:#}"),
            }
        }
        if !self.config.offline {
            self.start_bot();
            self.start_watchdog();
        }
        while let Ok(input) = rx.recv() {
            match input {
                Input::Cmd(Command::Shutdown) => break,
                Input::Cmd(cmd) => {
                    if let Err(e) = self.command(cmd) {
                        log::warn!("command failed: {e:#}");
                        self.emit(Event::Error(format!("{e:#}")));
                    }
                }
                Input::Wa(event) => {
                    if let Err(e) = self.protocol_event(&event) {
                        log::warn!("event handling failed: {e:#}");
                    }
                }
                Input::SendDone { chat, id, error } => self.send_done(chat, id, error),
                Input::BotReady(Ok((client, bot))) => {
                    self.client = Some(client);
                    self.bot = Some(bot);
                }
                Input::BotReady(Err(e)) => self.emit(Event::Link(LinkState::Failed(e))),
                Input::Uploaded { chat, id, message } => {
                    self.uploading.remove(&id);
                    self.upload_tasks.remove(&id);
                    use whatsapp_rust::waproto::buffa::Message as _;
                    if let Err(e) = self.store.batch(|b| b.set_raw(&chat, &id, &message.encode_to_vec())) {
                        log::warn!("saving uploaded media failed: {e:#}");
                    }
                    self.dispatch(chat, id, *message);
                }
                Input::UploadFailed { chat, id, error } => {
                    self.uploading.remove(&id);
                    log::warn!("media upload failed: {error}");
                    if self.store.batch(|b| b.advance_status(&chat, &id, status::FAILED)).unwrap_or(false) {
                        self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::Error("Could not send the file.".into()));
                }
                Input::BusinessNames(names) => {
                    let names: Vec<_> = names.into_iter()
                        .map(|(jid, name, verified)| (self.canonical_str(&jid), name, verified))
                        .collect();
                    let changed = self.store.batch(|b| {
                        let mut changed = false;
                        for (jid, name, verified) in &names {
                            changed |= b.set_business_name(jid, name.as_deref(), *verified)?;
                        }
                        Ok(changed)
                    });
                    match changed {
                        Ok(true) => self.emit(Event::ChatsChanged),
                        Ok(false) => {}
                        Err(e) => log::warn!("saving business names failed: {e:#}"),
                    }
                }
                Input::GroupsSynced(groups) => {
                    let me = self.me();
                    let count = groups.len();
                    let groups: Vec<(String, Option<String>, store::GroupInfo)> = groups
                        .into_iter()
                        .map(|(chat, subject, about, members, settings)| {
                            let members: Vec<(String, i64)> =
                                members.iter().map(|(j, r)| (self.canonical(j), *r)).collect();
                            let my_role = members.iter().find(|(j, _)| *j == me).map_or(-1, |(_, r)| *r);
                            (chat, subject, store::GroupInfo { description: about, settings, my_role, members })
                        })
                        .collect();
                    let result = self.store.batch(|b| {
                        for (chat, subject, info) in &groups {
                            if let Some(subject) = subject.as_deref().filter(|s| !s.is_empty()) {
                                b.set_chat_name(chat, subject)?;
                            }
                            b.set_group_info(chat, info)?;
                        }
                        Ok(())
                    });
                    match result {
                        Ok(()) => {
                            log::info!("group details synced: {count} groups");
                            self.emit(Event::ChatsChanged);
                        }
                        Err(e) => log::warn!("saving group details failed: {e:#}"),
                    }
                }
                Input::Blocklist(jids) => {
                    let jids: Vec<String> = jids.iter().map(|j| self.canonical(j)).collect();
                    match self.store.batch(|b| b.set_blocklist(&jids)) {
                        Ok(()) => self.emit(Event::BlockedChanged),
                        Err(e) => log::warn!("saving the blocklist failed: {e:#}"),
                    }
                }
                Input::BlockDone { jid, blocked, error } => match error {
                    Some(e) => {
                        let what = if blocked { "block" } else { "unblock" };
                        self.emit(Event::Error(format!("Could not {what} the contact: {e}")));
                    }
                    None => {
                        if let Err(e) = self.store.batch(|b| b.set_blocked(&jid, blocked)) {
                            log::warn!("saving the blocklist failed: {e:#}");
                        }
                        self.emit(Event::BlockedChanged);
                    }
                },
                Input::CallStarted(handle) => self.call_started(handle),
                Input::CallFailed(reason) => {
                    log::warn!("call failed: {reason}");
                    self.end_call_state("failed", &reason);
                }
                Input::CallPhase { id, phase } => self.call_phase(&id, &phase),
                Input::ScheduledTick => self.send_due_scheduled(),
                Input::PeerVideo { id, on, token, ended } => {
                    if let Some(call) = self.call.as_mut().filter(|c| c.id == id) {
                        if token.is_some() {
                            call.video_token = token;
                        } else if ended {
                            call.video_token = None;
                        }
                        call.media.peer = on;
                        call.media.requested = call.video_token.is_some();
                        if on || call.media.camera {
                            call.video = true;
                        }
                        self.emit_call();
                    }
                }
                Input::CallVideoFailed { id } => {
                    if let Some(call) = self.call.as_mut().filter(|c| c.id == id) {
                        call.media.camera = false;
                        self.video.camera_off();
                        self.emit_call();
                        self.emit(Event::Error("Couldn't turn the camera on in this call.".into()));
                    }
                }
                Input::FavoriteDownloaded { name, gone } => {
                    self.downloading.remove(&name);
                    if gone {
                        if let Err(e) = self.store.batch(|b| b.set_sticker_unavailable(&name)) {
                            log::warn!("saving sticker state failed: {e:#}");
                        }
                    }
                    self.emit(Event::StickersChanged);
                }
                Input::PictureStale { jid } => {
                    if self.picture_pending.insert(jid.clone()) {
                        self.picture_queue.push_back(jid);
                        self.pump_pictures();
                    }
                }
                Input::GroupDone { chat, outcome } => {
                    if let Err(e) = self.group_done(chat, outcome) {
                        log::warn!("group result: {e:#}");
                    }
                }
                Input::ChatInfoFetched { chat, subject, about, members, settings } => {
                    if let Some(subject) = subject.filter(|s| !s.is_empty()) {
                        // Group names otherwise only come from history sync.
                        if self.store.batch(|b| b.set_chat_name(&chat, &subject)).is_ok() {
                            self.emit(Event::ChatsChanged);
                        }
                    }
                    let members: Vec<(String, i64)> =
                        members.iter().map(|(jid, role)| (self.canonical(jid), *role)).collect();
                    let me = self.me();
                    let my_role = members.iter().find(|(j, _)| *j == me).map_or(-1, |(_, r)| *r);
                    if chat.ends_with("@g.us") && !members.is_empty() {
                        let info = store::GroupInfo {
                            description: about.clone(),
                            settings,
                            my_role,
                            members: members.clone(),
                        };
                        if let Err(e) = self.store.batch(|b| b.set_group_info(&chat, &info)) {
                            log::warn!("saving group details failed: {e:#}");
                        }
                    }
                    self.emit(Event::ChatInfo { chat, about, members, my_role, settings, me });
                }
                Input::Emit(event) => self.emit(event),
                Input::PictureFetched { jid, pic_id, cache_name } => {
                    self.pictures_in_flight = self.pictures_in_flight.saturating_sub(1);
                    self.picture_pending.remove(&jid);
                    let changed = !cache_name.is_empty();
                    if let Err(e) = self.store.batch(|b| b.set_picture(&jid, &pic_id, &cache_name, now_secs())) {
                        log::warn!("saving picture failed: {e:#}");
                    }
                    if changed {
                        self.emit(Event::PictureChanged { jid });
                    }
                    self.pump_pictures();
                }
                Input::MediaRefreshed { chat, id, raw } => {
                    if let Err(e) = self.store.batch(|b| b.set_raw(&chat, &id, &raw)) {
                        log::warn!("saving refreshed media path failed: {e:#}");
                    }
                }
                Input::Downloaded { chat, id, name, error } => {
                    self.downloading.remove(&name);
                    self.download_tasks.remove(&id);
                    // A sticker's sound changes its sticker message.
                    let id = id.strip_suffix("#audio").map(str::to_owned).unwrap_or(id);
                    if self.quiet_downloads.remove(&id) {
                        // A sticker fetched ahead of time.
                        match error {
                            None => {
                                self.emit(Event::StickersChanged);
                                self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                            }
                            Some(e) => log::warn!("sticker prefetch failed: {}", short_error(&e)),
                        }
                        continue;
                    }
                    if error.is_some() {
                        self.emit(Event::MediaProgress { chat: chat.clone(), id: id.clone(), done: -1, total: 0 });
                    }
                    match error {
                        None => self.emit(Event::MessagesChanged { chat, ids: vec![id] }),
                        Some(e) => {
                            log::warn!("media download failed: {e}");
                            let text = if e.contains("no longer has") {
                                "This file is no longer available on WhatsApp or on your phone."
                            } else {
                                "Could not download the file. Try again later."
                            };
                            self.emit(Event::Error(text.into()));
                        }
                    }
                }
                Input::FlushOutbox => {
                    if let Err(e) = self.flush_outbox() {
                        log::warn!("outbox flush failed: {e:#}");
                    }
                }
                Input::PumpActions => self.pump_actions(),
                Input::PollVoteDecrypted { chat, poll_id, voter, options, ts_ms } => {
                    match self.store.batch(|b| b.set_poll_vote(&chat, &poll_id, &voter, &options, ts_ms)) {
                        Ok(true) => self.emit(Event::MessagesChanged { chat, ids: vec![poll_id] }),
                        Ok(false) => {}
                        Err(e) => log::warn!("storing a poll vote failed: {e:#}"),
                    }
                }
                Input::PollCreated { chat, id, raw, name } => {
                    let me = self.me();
                    let stored = self.store.batch(|b| {
                        b.upsert_message(&NewMessage {
                            chat: &chat,
                            id: &id,
                            sender: &me,
                            from_me: true,
                            ts: now_secs(),
                            kind: content::kind::POLL,
                            text: Some(&name),
                            status: status::SENT,
                            raw: Some(&raw),
                            ..Default::default()
                        })
                    });
                    if let Err(e) = stored {
                        log::warn!("storing a created poll failed: {e:#}");
                    }
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                    self.emit(Event::ChatsChanged);
                }
                Input::ActionDone { seq, chat, target, action, error } => {
                    self.action_done(seq, chat, target, action, error);
                }
                Input::EditSent { chat, edit_id, target } => {
                    match self.store.batch(|b| b.map_edit(&chat, &edit_id, &target)) {
                        Ok(true) => self.emit(Event::MessagesChanged { chat, ids: vec![target] }),
                        Ok(false) => {}
                        Err(e) => log::warn!("remembering an edit failed: {e:#}"),
                    }
                }
                Input::PurgeExpired => {
                    if let Err(e) = self.purge_expired() {
                        log::warn!("purging expired messages failed: {e:#}");
                    }
                }
                Input::Resumed => {
                    // Keepalive would notice the dead socket eventually; after
                    // a sleep, reconnect now instead of in a minute or two.
                    log::info!("resumed from suspend, reconnecting");
                    if let Some(client) = self.client.clone() {
                        self.runtime.spawn(async move { client.reconnect_immediately().await });
                    }
                }
            }
        }
        self.stop.store(true, Ordering::Release);
        if let Some(bot) = self.bot.take() {
            let _ = self.runtime.block_on(async {
                tokio::time::timeout(Duration::from_secs(3), bot.shutdown()).await
            });
        }
    }

    fn start_bot(&self) {
        let tx = self.tx.clone();
        let session = self.config.dirs.session_db();
        let device = self.config.device_name.clone();
        self.runtime.spawn(async move {
            let result = async {
                let path = session.to_str().ok_or_else(|| anyhow!("non-UTF-8 data path"))?.to_owned();
                let store = SqliteStore::open(&path).await.map_err(|e| anyhow!("open session store: {e}"))?;
                let events = tx.clone();
                let bot = Bot::builder()
                    .with_backend(store)
                    .with_device_props(
                        DevicePropsOverride::new()
                            .with_os(device)
                            .with_platform_type(wa::device_props::PlatformType::DESKTOP),
                    )
                    // We announce availability from window focus ourselves.
                    .with_presence_policy(PresencePolicy::Manual)
                    .on_event(move |event, _client| {
                        let _ = events.send(Input::Wa(event));
                        async {}
                    })
                    .build()
                    .await
                    .map_err(|e| anyhow!("start protocol client: {e}"))?;
                let handle = bot.spawn();
                let client = handle.client();
                Ok::<_, anyhow::Error>((client, handle))
            }
            .await;
            let _ = tx.send(Input::BotReady(result.map_err(|e| format!("{e:#}"))));
        });
    }

    /// Detects process suspension: a wall-clock gap between ticks far longer
    /// than the tick. Ends when the worker stops.
    fn start_watchdog(&self) {
        let tx = self.tx.clone();
        let stop = self.stop.clone();
        self.runtime.spawn(async move {
            let mut last = SystemTime::now();
            // Disappearing messages are checked at start and about every
            // half minute (WATCHDOG_TICK is shorter).
            let _ = tx.send(Input::PurgeExpired);
            let mut since_purge = Duration::ZERO;
            while !stop.load(Ordering::Acquire) {
                tokio::time::sleep(WATCHDOG_TICK).await;
                let now = SystemTime::now();
                let gap = now.duration_since(last).unwrap_or_default();
                last = now;
                if gap > SUSPEND_GAP && tx.send(Input::Resumed).is_err() {
                    break;
                }
                if tx.send(Input::ScheduledTick).is_err() {
                    break;
                }
                since_purge += gap;
                if since_purge >= PURGE_EVERY {
                    since_purge = Duration::ZERO;
                    if tx.send(Input::PurgeExpired).is_err() {
                        break;
                    }
                }
            }
        });
    }

    /// Sends the scheduled messages that came due (while connected; one
    /// that came due while Telezap was closed goes once it is back).
    fn send_due_scheduled(&mut self) {
        if !self.connected {
            return;
        }
        let due = match self.store.batch(|b| b.due_scheduled(now_secs())) {
            Ok(due) => due,
            Err(e) => {
                log::warn!("reading scheduled messages failed: {e:#}");
                return;
            }
        };
        for sid in due {
            match self.store.batch(|b| b.take_scheduled(sid)) {
                Ok(Some(entry)) => {
                    let chat = entry.chat.clone();
                    self.send_scheduled(entry);
                    self.emit(Event::ScheduledChanged { chat });
                }
                Ok(None) => {}
                Err(e) => log::warn!("taking a scheduled message failed: {e:#}"),
            }
        }
    }

    /// Sends a scheduled message as the composer would have.
    fn send_scheduled(&mut self, entry: crate::store::Scheduled) {
        let chat = entry.chat.clone();
        let command = if entry.files.is_empty() {
            Command::SendText {
                chat: chat.clone(),
                text: entry.text,
                reply_to: entry.reply_to,
                mentions: entry.mentions,
                preview: None,
            }
        } else {
            let mut items: Vec<OutgoingMedia> = entry
                .files
                .into_iter()
                .map(|(meta, bytes, thumbnail)| OutgoingMedia {
                    chat: chat.clone(),
                    kind: meta.kind,
                    bytes,
                    file_name: meta.file_name,
                    mime: meta.mime,
                    width: meta.width,
                    height: meta.height,
                    thumbnail,
                    duration_secs: meta.duration_secs,
                    waveform: Vec::new(),
                    album: None,
                    caption: meta.caption,
                    reply_to: None,
                })
                .collect();
            if items.len() == 1 {
                let mut one = items.remove(0);
                one.reply_to = entry.reply_to;
                Command::SendMedia(Box::new(one))
            } else {
                Command::SendAlbum { chat: chat.clone(), items, reply_to: entry.reply_to }
            }
        };
        if let Err(e) = self.command(command) {
            log::warn!("sending a scheduled message failed: {e:#}");
            self.emit(Event::Error("A scheduled message could not be sent.".into()));
        }
    }

    /// Deletes disappearing messages whose time is up and tells the UI.
    fn purge_expired(&mut self) -> Result<()> {
        let expired = self.store.batch(|b| b.purge_expired(now_secs()))?;
        if expired.is_empty() {
            return Ok(());
        }
        log::info!("disappearing messages: {} expired", expired.len());
        let mut by_chat: BTreeMap<String, Vec<String>> = BTreeMap::new();
        for (chat, id) in expired {
            by_chat.entry(chat).or_default().push(id);
        }
        self.emit(Event::ChatsChanged);
        for (chat, ids) in by_chat {
            // The UI drops ids the store no longer has.
            self.emit(Event::MessagesChanged { chat, ids });
        }
        Ok(())
    }

    // ---- identity

    fn canonical(&self, jid: &Jid) -> String {
        if jid.is_lid() {
            if let Some(pn) = self.lids.get(jid.user_base()) {
                return format!("{pn}@s.whatsapp.net");
            }
        }
        jid.to_non_ad_string()
    }

    fn canonical_str(&self, id: &str) -> String {
        id.parse::<Jid>().map(|j| self.canonical(&j)).unwrap_or_else(|_| id.to_owned())
    }

    fn owned_context(&self, message: &wa::Message) -> OwnedContext {
        let context = content::context(message);
        let quote = context.quote;
        OwnedContext {
            reply_sender: quote.as_ref().and_then(|q| q.sender.as_deref()).map(|s| self.canonical_str(s)),
            reply_kind: quote.as_ref().map_or(0, |q| q.kind),
            reply_text: quote.as_ref().and_then(|q| q.text.clone()),
            reply_id: quote.map(|q| q.id),
            forwarded: context.forwarded,
        }
    }

    fn me(&self) -> String {
        self.me_pn.clone().or_else(|| self.me_lid.clone()).unwrap_or_else(|| "me".into())
    }

    /// Records a LID↔PN pair seen on the wire (e.g. a message's sender and
    /// its alternate address).
    fn learn_pair(&mut self, a: &Jid, b: &Jid) -> Result<bool> {
        let (lid, pn) = match (a.server, b.server) {
            (Server::Lid, Server::Pn) => (a, b),
            (Server::Pn, Server::Lid) => (b, a),
            _ => return Ok(false),
        };
        let (l, p) = (lid.user_base().to_owned(), pn.user_base().to_owned());
        if self.lids.get(&l) == Some(&p) {
            return Ok(false);
        }
        let merged = self.store.batch(|b| {
            b.set_lid(&l, &p)?;
            b.merge_lid(&l, &p)
        })?;
        self.lids.insert(l, p);
        if merged {
            self.emit(Event::ChatsChanged);
        }
        Ok(true)
    }

    fn remember_identity(&mut self) -> Result<()> {
        let Some(client) = &self.client else { return Ok(()) };
        let pn = client.pn().map(|j| j.to_non_ad_string());
        let lid = client.lid().map(|j| j.to_non_ad_string());
        self.store.batch(|b| {
            if let Some(pn) = &pn {
                b.set_meta("me_pn", pn)?;
            }
            if let Some(lid) = &lid {
                b.set_meta("me_lid", lid)?;
            }
            Ok(())
        })?;
        if let (Some(pn), Some(lid)) = (&pn, &lid) {
            if let (Ok(p), Ok(l)) = (pn.parse::<Jid>(), lid.parse::<Jid>()) {
                self.learn_pair(&l, &p)?;
            }
        }
        self.me_pn = pn.or(self.me_pn.take());
        self.me_lid = lid.or(self.me_lid.take());
        Ok(())
    }

    // ---- stickers

    /// Favorite stickers came in the first sync, before Telezap kept them:
    /// replay that sync collection once so they arrive again.
    fn replay_sticker_sync(&mut self) {
        const KEY: &str = "favorite_stickers_replayed";
        if self.store.meta(KEY).ok().flatten().is_some() {
            return;
        }
        let Some(client) = self.client.clone() else { return };
        let _ = self.store.batch(|b| b.set_meta(KEY, "1"));
        self.runtime.spawn(async move {
            use whatsapp_rust::features::AppStateResyncMode;
            match client
                .resync_app_state([whatsapp_rust::WAPatchName::RegularLow], AppStateResyncMode::Snapshot)
                .await
            {
                Ok(_) => log::info!("sticker sync replayed"),
                Err(e) => log::warn!("sticker sync replay failed: {e:?}"),
            }
        });
    }

    /// Favorites and recent stickers download in the background, so the
    /// sticker panel opens with them ready.
    fn prefetch_stickers(&mut self) {
        let Ok((favorites, recents)) = self.store.stickers_to_prefetch(60) else { return };
        let mut started = 0;
        let missing: HashSet<String> = favorites
            .iter()
            .filter_map(|(hash, raw)| media::meta(raw, FAVORITE_STICKERS, hash))
            .map(|meta| meta.cache_name)
            .filter(|name| !self.media.contains(name))
            .collect();
        // A chat's copy of the same file first: its link can be renewed by
        // the phone, a favorite's cannot.
        let copies = self.store.sticker_messages_for(&missing).unwrap_or_default();
        for (hash, _) in favorites {
            if !missing.contains(&hash) {
                continue;
            }
            if let Some((chat, id)) = copies.get(&hash).cloned() {
                self.quiet_downloads.insert(id.clone());
                if self.command(Command::Download { chat, id }).is_ok() {
                    started += 1;
                }
            } else if self.download_favorite(hash).is_ok() {
                started += 1;
            }
        }
        for (chat, id, name) in recents {
            if !self.media.contains(&name) {
                self.quiet_downloads.insert(id.clone());
                if self.command(Command::Download { chat, id }).is_ok() {
                    started += 1;
                }
            }
        }
        if started > 0 {
            log::info!("prefetching {started} stickers");
        }
    }

    fn download_favorite(&mut self, hash: String) -> Result<()> {
        let Some(raw) = self.store.favorite_sticker(&hash)? else { return Ok(()) };
        if !self.media.contains(&hash) && !self.downloading.contains(&hash) {
            let wanted = HashSet::from([hash.clone()]);
            if let Some((chat, id)) = self.store.sticker_messages_for(&wanted)?.remove(&hash) {
                self.quiet_downloads.insert(id.clone());
                return self.command(Command::Download { chat, id });
            }
        }
        let Some(meta) = media::meta(&raw, FAVORITE_STICKERS, &hash) else { return Ok(()) };
        if self.media.contains(&meta.cache_name) {
            self.emit(Event::StickersChanged);
            return Ok(());
        }
        if !self.downloading.insert(meta.cache_name.clone()) {
            return Ok(());
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            self.downloading.remove(&meta.cache_name);
            return Ok(());
        };
        use whatsapp_rust::waproto::buffa::Message as _;
        let message = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("decode: {e:?}"))?;
        let cache = self.media.clone();
        let tx = self.tx.clone();
        let name = meta.cache_name;
        self.runtime.spawn(async move {
            let result = async {
                let source = media::downloadable(&message).ok_or_else(|| anyhow!("no media"))?;
                let limits = whatsapp_rust::download::DownloadLimits::new(MAX_MEDIA_BYTES, MAX_MEDIA_BYTES);
                let bytes = client.download(source, limits).await.map_err(|e| anyhow!("{e:?}"))?;
                cache.put(&name, &bytes)
            }
            .await;
            let gone = match &result {
                Err(e) => {
                    let text = format!("{e:#}");
                    log::warn!("favorite sticker download failed: {}", short_error(&text));
                    text.contains("ReferenceRejected")
                }
                Ok(()) => false,
            };
            let _ = tx.send(Input::FavoriteDownloaded { name, gone });
        });
        Ok(())
    }

    // ---- calls

    fn emit_call(&self) {
        if let Some(call) = &self.call {
            self.emit(Event::Call {
                id: call.id.clone(),
                peer: call.peer.clone(),
                state: call.state.into(),
                video: call.video,
                muted: call.muted,
                since: call.since,
                reason: String::new(),
                media: call.media,
            });
        }
    }

    fn end_call_state(&mut self, state: &str, reason: &str) {
        self.video.reset();
        if let Some(call) = self.call.take() {
            let secs = if call.since > 0 { (now_secs() - call.since).max(1) } else { 0 };
            let id = if call.id.is_empty() { format!("{}", call.created) } else { call.id.clone() };
            let missed = !call.outgoing && secs == 0;
            self.record_call(&call.peer, &id, call.outgoing, call.video, call.created, secs, missed && !call.declined, call.declined);
            self.emit(Event::Call {
                id: call.id,
                peer: call.peer,
                state: state.into(),
                video: call.video,
                muted: call.muted,
                since: call.since,
                reason: reason.into(),
                media: CallVideo::default(),
            });
        }
    }

    fn incoming_call(&mut self, call: &whatsapp_rust::types::call::IncomingCall) {
        use whatsapp_rust::types::call::CallAction as C;
        match &call.action {
            C::Offer { call_id, call_creator, caller_pn, is_video, group_jid, .. } => {
                if group_jid.is_some() {
                    log::info!("group call offer ignored (not supported yet)");
                    return;
                }
                if self.call.is_some() {
                    // Busy: let our other devices take it.
                    log::info!("call offer while in a call: not ringing here");
                    return;
                }
                let peer = self.canonical(caller_pn.as_ref().unwrap_or(call_creator));
                self.call = Some(ActiveCall {
                    id: call_id.clone(),
                    peer,
                    video: *is_video,
                    state: "incoming",
                    muted: false,
                    since: 0,
                    incoming: Some(Box::new(call.clone())),
                    handle: None,
                    outgoing: false,
                    end_reason: None,
                    media: CallVideo::default(),
                    created: now_secs(),
                    declined: false,
                    video_token: None,
                    video_ever: false,
                });
                self.emit_call();
            }
            C::Terminate { call_id, reason, .. } | C::Reject { call_id, reason, .. } => {
                let Some(current) = &self.call else { return };
                if current.id != *call_id {
                    return;
                }
                let rejected = matches!(call.action, C::Reject { .. });
                // A device of the callee that is busy or cannot decrypt is
                // not the callee declining: the others keep ringing.
                if rejected && reason.as_deref().is_some_and(|r| r == "busy" || r == "enc") {
                    return;
                }
                let reason = match (rejected, reason.as_deref()) {
                    (true, _) => "declined",
                    (false, Some("accepted_elsewhere")) => "answered on another device",
                    (false, Some("rejected_elsewhere")) => "declined on another device",
                    (false, Some("timeout")) if current.handle.is_none() => "missed",
                    (false, _) if current.handle.is_none() && !current.outgoing => "missed",
                    _ => "",
                };
                // With a handle the engine ends it too; without one it was
                // only ringing here.
                if current.handle.is_none() {
                    let state = if reason == "missed" { "missed" } else { "ended" };
                    self.end_call_state(state, reason);
                } else if !reason.is_empty() {
                    if let Some(call) = &mut self.call {
                        call.end_reason = Some(reason.into());
                    }
                }
            }
            _ => {}
        }
    }

    fn start_call(&mut self, peer: String, video: bool) {
        if self.call.is_some() {
            self.emit(Event::Error("You are already in a call.".into()));
            return;
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            self.emit(Event::Error("You are offline. Try again when connected.".into()));
            return;
        };
        let Ok(jid) = peer.parse::<Jid>() else { return };
        self.call = Some(ActiveCall {
            id: String::new(),
            peer,
            video,
            state: "calling",
            muted: false,
            since: 0,
            incoming: None,
            handle: None,
            outgoing: true,
            end_reason: None,
            media: CallVideo { camera: video, peer: false, requested: false },
            created: now_secs(),
            declined: false,
            video_token: None,
            video_ever: video,
        });
        self.emit_call();
        let tx = self.tx.clone();
        let runtime = self.runtime.clone();
        let endpoints = video.then(|| self.video_endpoints());
        self.runtime.spawn(async move {
            let result = async {
                let mic = crate::calls::spawn_mic(&runtime)?;
                let speaker = crate::calls::spawn_speaker(&runtime)?;
                let voip = client.voip();
                let mut builder = voip.call(&jid).audio(mic, speaker);
                if let Some((source, sink)) = endpoints {
                    builder = builder.video(source, sink);
                }
                builder.start().await.map_err(|e| anyhow!("{e}"))
            }
            .await;
            let _ = tx.send(match result {
                Ok(handle) => Input::CallStarted(Arc::new(handle)),
                Err(e) => Input::CallFailed(format!("{e:#}")),
            });
        });
    }

    fn accept_call(&mut self) {
        let Some(call) = &mut self.call else { return };
        let Some(incoming) = call.incoming.take() else { return };
        let Some(client) = self.client.clone() else { return };
        call.state = "connecting";
        // A video call is answered with our camera on, as on the phone.
        let video = call.video;
        if video {
            call.media = CallVideo { camera: true, peer: true, requested: false };
            call.video_ever = true;
        }
        self.emit_call();
        let tx = self.tx.clone();
        let runtime = self.runtime.clone();
        let endpoints = video.then(|| self.video_endpoints());
        self.runtime.spawn(async move {
            let result = async {
                let mic = crate::calls::spawn_mic(&runtime)?;
                let speaker = crate::calls::spawn_speaker(&runtime)?;
                let voip = client.voip();
                let mut builder = voip.accept(&incoming).audio(mic, speaker);
                if let Some((source, sink)) = endpoints {
                    builder = builder.video(source, sink);
                }
                builder.start().await.map_err(|e| anyhow!("{e}"))
            }
            .await;
            match result {
                Ok(handle) => {
                    let _ = tx.send(Input::CallStarted(Arc::new(handle)));
                }
                Err(e) => {
                    // Tell the caller rather than leave them ringing.
                    let _ = client.voip().reject(&incoming).await;
                    let _ = tx.send(Input::CallFailed(format!("{e:#}")));
                }
            }
        });
    }

    fn reject_call(&mut self) {
        let Some(call) = &mut self.call else { return };
        if let (Some(incoming), Some(client)) = (call.incoming.take(), self.client.clone()) {
            self.runtime.spawn(async move {
                if let Err(e) = client.voip().reject(&incoming).await {
                    log::warn!("reject failed: {e}");
                }
            });
        }
        if let Some(call) = &mut self.call {
            call.declined = true;
        }
        self.end_call_state("ended", "declined");
    }

    fn end_call(&mut self) {
        let Some(call) = &self.call else { return };
        if call.incoming.is_some() {
            self.reject_call();
            return;
        }
        match call.handle.clone() {
            Some(handle) => {
                self.runtime.spawn(async move {
                    let _ = handle.terminate().await;
                });
                // The monitor reports the end.
            }
            None => {
                // Still placing it: nothing to hang up yet.
                self.end_call_state("ended", "");
            }
        }
    }

    fn call_started(&mut self, handle: Arc<whatsapp_rust::voip::CallHandle>) {
        let Some(call) = &mut self.call else {
            // Hung up while it was starting.
            self.runtime.spawn(async move {
                let _ = handle.terminate().await;
            });
            return;
        };
        call.id = handle.call_id().to_owned();
        call.handle = Some(handle.clone());
        let id = call.id.clone();
        self.video.set_handle(Some(handle.clone()));
        self.follow_call_events(&handle, id);
        let Some(call) = &mut self.call else { return };
        if call.muted {
            let h = handle.clone();
            self.runtime.spawn(async move {
                let _ = h.set_muted(true).await;
            });
        }
        // Follow the phase until the call ends.
        let tx = self.tx.clone();
        let id = call.id.clone();
        self.runtime.spawn(async move {
            let mut last = String::new();
            loop {
                let phase = handle.phase().map(|p| format!("{p:?}")).unwrap_or_default();
                if phase != last && !phase.is_empty() {
                    let _ = tx.send(Input::CallPhase { id: id.clone(), phase: phase.clone() });
                    last = phase;
                }
                tokio::select! {
                    _ = handle.wait_ended() => break,
                    _ = tokio::time::sleep(Duration::from_millis(250)) => {}
                }
            }
            let _ = tx.send(Input::CallPhase { id, phase: "Ended".into() });
        });
        self.emit_call();
    }

    /// Keeps a call in its chat, as WhatsApp does.
    #[allow(clippy::too_many_arguments)]
    fn record_call(&mut self, peer: &str, call_id: &str, outgoing: bool, video: bool, ts: i64, secs: i64, missed: bool, declined: bool) {
        if peer.is_empty() || peer.ends_with("@g.us") {
            return;
        }
        let what = if video { "video call" } else { "voice call" };
        let title = if missed {
            format!("Missed {what}")
        } else if declined {
            format!("Declined {what}")
        } else if outgoing {
            format!("Outgoing {what}")
        } else {
            format!("Incoming {what}")
        };
        let text = format!("{title}	{secs}");
        let id = format!("CALL-{call_id}");
        let sender = if outgoing { self.me() } else { peer.to_owned() };
        let chat = peer.to_owned();
        let result = self.store.batch(|b| {
            b.ensure_chat(&chat, 0)?;
            let (_, inserted) = b.upsert_message(&NewMessage {
                chat: &chat,
                id: &id,
                sender: &sender,
                from_me: outgoing,
                ts,
                kind: crate::content::kind::CALL,
                text: Some(&text),
                status: status::READ,
                raw: None,
                reply_id: None,
                reply_sender: None,
                reply_kind: 0,
                reply_text: None,
                forwarded: false,
            })?;
            // A missed call counts as unread, as on the phone.
            if inserted && missed {
                b.add_unread(&chat, 1)?;
            }
            Ok(())
        });
        match result {
            Ok(()) => {
                self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id] });
                self.emit(Event::ChatsChanged);
            }
            Err(e) => log::warn!("recording the call failed: {e:#}"),
        }
    }

    /// Our camera and the peer's: endpoints for one video session.
    fn video_endpoints(
        &self,
    ) -> (async_channel::Receiver<Vec<u8>>, async_channel::Sender<whatsapp_rust::voip::VideoFrame>) {
        let sink = self.sink.clone();
        let account = self.config.id;
        (
            crate::video::source(&self.video),
            crate::video::sink(&self.video, move || sink.emit(account, Event::CallVideoFrame)),
        )
    }

    /// The engine's call events: the peer's video and keyframe requests.
    fn follow_call_events(&self, handle: &Arc<whatsapp_rust::voip::CallHandle>, id: String) {
        use whatsapp_rust::voip::{CallEvent, VideoState as V};
        let Some(mut events) = handle.take_events() else { return };
        let tx = self.tx.clone();
        let video = self.video.clone();
        self.runtime.spawn(async move {
            while let Ok(event) = events.recv().await {
                match event {
                    CallEvent::VideoKeyframeNeeded => video.request_keyframe(),
                    CallEvent::PeerVideoStateChanged { state, upgrade_token, .. } => {
                        let (on, token, ended) = match state {
                            V::UpgradeRequest | V::UpgradeRequestV2 => (false, upgrade_token, false),
                            V::Enabled | V::UpgradeAccept => (true, None, false),
                            V::Paused => (false, None, false),
                            _ => (false, None, true),
                        };
                        if matches!(state, V::Enabled | V::UpgradeAccept) {
                            video.request_keyframe();
                        }
                        let _ = tx.send(Input::PeerVideo { id: id.clone(), on, token, ended });
                    }
                    _ => {}
                }
            }
        });
    }

    fn set_call_video(&mut self, on: bool) {
        let Some(call) = &self.call else { return };
        let Some(handle) = call.handle.clone() else {
            // Still ringing: the choice applies when it starts.
            if let Some(call) = &mut self.call {
                if call.incoming.is_some() || !on {
                    call.video = on || call.video;
                }
            }
            return;
        };
        if call.media.camera == on {
            return;
        }
        let id = call.id.clone();
        let token = call.video_token;
        let resume = call.video_ever || call.media.peer;
        let endpoints = on.then(|| self.video_endpoints());
        if !on {
            self.video.camera_off();
        }
        let call = self.call.as_mut().unwrap();
        call.media.camera = on;
        if on {
            call.video = true;
            call.video_ever = true;
            call.video_token = None;
            call.media.requested = false;
        }
        self.emit_call();
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let result = match endpoints {
                None => handle.stop_video().await,
                Some((source, sink)) => match token {
                    Some(token) => handle.accept_video(token, source, sink).await,
                    None if resume => handle.resume_video(source, sink).await,
                    None => handle.start_video(source, sink).await,
                },
            };
            if let Err(e) = result {
                log::warn!("call video {}: {e}", if on { "on" } else { "off" });
                if on {
                    let _ = tx.send(Input::CallVideoFailed { id });
                }
            }
        });
    }

    fn call_phase(&mut self, id: &str, phase: &str) {
        let Some(call) = &mut self.call else { return };
        if call.id != id {
            return;
        }
        let state = match phase {
            "Calling" => "calling",
            "Ringing" => if call.outgoing { "ringing" } else { "connecting" },
            "Connecting" | "WaitingRoom" => "connecting",
            "Active" => "active",
            "Ended" => {
                let reason = call.end_reason.take().unwrap_or_default();
                let missed = call.outgoing && call.since == 0 && reason.is_empty();
                self.end_call_state("ended", if missed { "no answer" } else { &reason });
                return;
            }
            _ => return,
        };
        if state == "active" && call.since == 0 {
            call.since = now_secs();
        }
        if call.state != state {
            call.state = state;
            self.emit_call();
        }
    }

    // ---- our account

    fn account_command(&mut self, cmd: Command) -> Result<()> {
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            if let Command::FetchProfile = cmd {
                // What we know: our number and the name we last saw.
                let jid = self.me();
                let name = self.store.contact_name(&jid).ok().flatten().unwrap_or_default();
                self.emit(Event::Profile { name, about: String::new(), jid });
            } else if !matches!(cmd, Command::FetchPrivacy) {
                self.emit(Event::Error("You are offline. Try again when connected.".into()));
            }
            return Ok(());
        };
        let tx = self.tx.clone();
        let me = self.me();
        let wipe_marker = self.config.dirs.root.join(WIPE_MARKER);
        if let Command::SetProfilePhoto(_) = &cmd {
            // Our new photo replaces the cached one.
            self.store.batch(|b| b.expire_picture(&me))?;
        }
        self.runtime.spawn(async move {
            let emit = |e: Event| {
                let _ = tx.send(Input::Emit(e));
            };
            let fail = |what: &str, e: String| {
                let _ = tx.send(Input::Emit(Event::Error(format!("Could not {what}: {e}"))));
            };
            let profile = || async {
                let about = match me.parse::<Jid>() {
                    Ok(jid) => client
                        .contacts()
                        .get_user_info(std::slice::from_ref(&jid))
                        .await
                        .ok()
                        .and_then(|m| m.values().next().and_then(|i| i.status.clone()))
                        .unwrap_or_default(),
                    Err(_) => String::new(),
                };
                Event::Profile { name: client.push_name(), about, jid: me.clone() }
            };
            let privacy = || async {
                match client.fetch_privacy_settings().await {
                    Ok(settings) => Some(Event::Privacy(
                        settings
                            .settings
                            .iter()
                            .map(|s| (s.category.as_str().to_owned(), s.value.as_str().to_owned()))
                            .collect(),
                    )),
                    Err(e) => {
                        log::debug!("privacy settings failed: {e:?}");
                        None
                    }
                }
            };
            match cmd {
                Command::FetchProfile => emit(profile().await),
                Command::SetProfileName(name) => match client.profile().set_push_name(name.trim()).await {
                    Ok(_) => emit(profile().await),
                    Err(e) => fail("change your name", e.to_string()),
                },
                Command::SetAbout(text) => {
                    let profile_api = client.profile();
                    let result = if text.trim().is_empty() {
                        profile_api.clear_text_status().await
                    } else {
                        profile_api
                            .set_text_status(text.trim(), None, whatsapp_rust::features::TextStatusExpiry::Never)
                            .await
                    };
                    match result {
                        Ok(()) => emit(profile().await),
                        Err(e) => fail("change your About", e.to_string()),
                    }
                }
                Command::SetProfilePhoto(jpeg) => {
                    let result = if jpeg.is_empty() {
                        client.profile().remove_profile_picture().await.map(|_| ())
                    } else {
                        client.profile().set_profile_picture(jpeg).await.map(|_| ())
                    };
                    match result {
                        Ok(()) => {
                            let _ = tx.send(Input::PictureStale { jid: me.clone() });
                        }
                        Err(e) => fail("change your photo", e.to_string()),
                    }
                }
                Command::FetchPrivacy => {
                    if let Some(event) = privacy().await {
                        emit(event);
                    }
                }
                Command::SetPrivacy { category, value } => {
                    use whatsapp_rust::wacore::iq::privacy::{PrivacyCategory, PrivacyValue};
                    let category = PrivacyCategory::from(category.as_str());
                    let value = PrivacyValue::from(value.as_str());
                    match client.set_privacy_setting(category, value).await {
                        Ok(_) => {
                            if let Some(event) = privacy().await {
                                emit(event);
                            }
                        }
                        Err(e) => fail("change the privacy setting", e.to_string()),
                    }
                }
                Command::SetDefaultTimer(secs) => {
                    if let Err(e) = client.set_default_disappearing_mode(secs).await {
                        fail("change the default timer", e.to_string());
                    }
                }
                Command::Logout => {
                    // Wiped on the next start, once nothing has it open.
                    if let Err(e) = std::fs::write(&wipe_marker, b"") {
                        log::warn!("logout marker: {e}");
                    }
                    let report = client.logout().await;
                    log::info!("logged out: {:?}", report.deregistration);
                }
                _ => {}
            }
        });
        Ok(())
    }

    // ---- groups

    fn group_command(&mut self, chat: String, op: GroupOp) -> Result<()> {
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            self.emit(Event::Error("You are offline. Try again when connected.".into()));
            return Ok(());
        };
        let jid: Option<Jid> = chat.parse().ok();
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let (chat, outcome) = run_group_op(&client, chat, jid, op).await;
            let _ = tx.send(Input::GroupDone { chat, outcome });
        });
        Ok(())
    }

    /// Looks up business identities for recent one-to-one chats.
    fn fetch_business_names(&mut self) {
        let Some(client) = self.client.clone() else { return };
        let Ok(chats) = self.store.business_lookup_chats(300) else { return };
        if chats.is_empty() {
            return;
        }
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let jids: Vec<Jid> = chats.iter().filter_map(|c| c.parse().ok()).collect();
            let mut out = Vec::new();
            for chunk in jids.chunks(50) {
                match client.contacts().get_user_info(chunk).await {
                    Ok(info) => {
                        let candidates = info.values()
                            .filter(|i| i.is_business && business_identity(i.verified_name.as_ref(), None).1.is_none())
                            .map(|i| i.jid.clone())
                            .collect();
                        let levels = lookup_business_levels(&client, candidates).await;
                        for jid in chunk {
                            let found = info.get(jid).or_else(|| info.values().find(|i| {
                                i.pn_jid.as_ref() == Some(jid) || i.lid.as_ref() == Some(jid)
                            }));
                            if let Some(found) = found.filter(|i| i.business_error.is_none()) {
                                let (name, verified) = business_identity(found.verified_name.as_ref(), None);
                                let verified = levels.get(&found.jid.to_non_ad()).copied().or(verified);
                                out.push((jid.to_non_ad_string(), name, verified));
                            }
                        }
                    }
                    Err(e) => log::debug!("business names lookup failed: {e:?}"),
                }
            }
            let _ = tx.send(Input::BusinessNames(out));
        });
    }

    /// Fetches every group's details in one batch (members for "groups in
    /// common", roles and settings for the composer), at most every 6 hours.
    fn sync_groups(&mut self) {
        const EVERY: Duration = Duration::from_secs(6 * 3600);
        if self.groups_synced.is_some_and(|at| at.elapsed() < EVERY) {
            return;
        }
        let Some(client) = self.client.clone() else { return };
        self.groups_synced = Some(Instant::now());
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let groups = client.groups();
            let ids: Vec<Jid> = match groups.list_participating().await {
                Ok(list) => list.into_iter().map(|g| g.id).collect(),
                Err(e) => {
                    log::debug!("listing groups failed: {e:?}");
                    return;
                }
            };
            let mut out = Vec::new();
            for chunk in ids.chunks(500) {
                match groups.fetch_metadata_batch(chunk).await {
                    Ok(results) => {
                        for result in results {
                            if let whatsapp_rust::features::GroupLookupResult::Found(meta) = result {
                                out.push((
                                    meta.id.to_non_ad_string(),
                                    meta.subject.clone(),
                                    meta.description.clone().unwrap_or_default(),
                                    meta_members(&meta),
                                    group_settings(&meta),
                                ));
                            }
                        }
                    }
                    Err(e) => log::debug!("group details batch failed: {e:?}"),
                }
            }
            let _ = tx.send(Input::GroupsSynced(out));
        });
    }

    fn group_done(&mut self, chat: String, outcome: GroupOutcome) -> Result<()> {
        match outcome {
            GroupOutcome::Failed(error) => self.emit(Event::Error(error)),
            GroupOutcome::Changed => self.emit(Event::GroupChanged { chat }),
            GroupOutcome::Created { name } => {
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind::GROUP)?;
                    b.set_chat_name(&chat, &name)
                })?;
                self.emit(Event::ChatsChanged);
                self.emit(Event::OpenChat { chat });
            }
            GroupOutcome::Joined => {
                self.store.batch(|b| b.ensure_chat(&chat, chat_kind::GROUP))?;
                self.emit(Event::ChatsChanged);
                self.emit(Event::OpenChat { chat: chat.clone() });
                // The subject comes with the details.
                self.command(Command::FetchChatInfo { chat })?;
            }
            GroupOutcome::Picture => {
                self.store.batch(|b| b.expire_picture(&chat))?;
                if self.picture_pending.insert(chat.clone()) {
                    self.picture_queue.push_back(chat.clone());
                    self.pump_pictures();
                }
                self.emit(Event::GroupChanged { chat });
            }
            GroupOutcome::Invite(link) => self.emit(Event::InviteLink { chat, link }),
            GroupOutcome::Requests(requests) => {
                let requests = requests.into_iter().map(|(jid, at)| (self.canonical_str(&jid), at)).collect();
                self.emit(Event::JoinRequests { chat, requests });
            }
            GroupOutcome::Members { change, failed } => {
                if !failed.is_empty() {
                    let names: Vec<String> = failed
                        .iter()
                        .map(|(jid, _)| {
                            let jid = self.canonical_str(jid);
                            self.store
                                .contact_name(&jid)
                                .ok()
                                .flatten()
                                .unwrap_or_else(|| format!("+{}", jid.split('@').next().unwrap_or_default()))
                        })
                        .collect();
                    let verb = match change {
                        MemberChange::Add => "add",
                        MemberChange::Remove => "remove",
                        MemberChange::Promote => "make admin",
                        MemberChange::Demote => "dismiss",
                    };
                    // 403: their privacy settings allow only an invite.
                    let privacy = failed.iter().any(|(_, e)| e == "403");
                    let mut text = format!("Could not {verb} {}.", names.join(", "));
                    if privacy && change == MemberChange::Add {
                        text.push_str(" Their privacy settings only allow invites by link.");
                    }
                    self.emit(Event::Error(text));
                }
                self.emit(Event::GroupChanged { chat });
            }
        }
        Ok(())
    }

    // ---- protocol events

    fn protocol_event(&mut self, event: &whatsapp_rust::types::events::Event) -> Result<()> {
        use whatsapp_rust::types::events::Event as E;
        match event {
            E::PairingQrCode(qr) => self.emit(Event::Link(LinkState::Qr(qr.code.clone()))),
            E::PairingQrCodesExhausted(_) => {
                // WhatsApp stops issuing codes on this connection; reconnect for fresh ones.
                if let Some(client) = self.client.clone() {
                    self.runtime.spawn(async move { client.reconnect_immediately().await });
                }
            }
            E::PairSuccess(pair) => {
                self.store.batch(|b| {
                    b.set_meta("me_pn", &pair.id.to_non_ad_string())?;
                    b.set_meta("me_lid", &pair.lid.to_non_ad_string())
                })?;
                self.me_pn = Some(pair.id.to_non_ad_string());
                self.me_lid = Some(pair.lid.to_non_ad_string());
                let (lid, pn) = (pair.lid.clone(), pair.id.clone());
                self.learn_pair(&lid, &pn)?;
                self.emit(Event::Link(LinkState::Connecting));
            }
            E::PairError(e) => self.emit(Event::Link(LinkState::Failed(format!("{e:?}")))),
            E::Connected(_) => {
                self.connected = true;
                self.remember_identity()?;
                self.emit(Event::Link(LinkState::Connected));
                // Manual presence policy: the server forgets our state per
                // connection, so restate it.
                self.announce_presence();
                if let Some(chat) = self.watched.clone() {
                    self.watch_presence(chat);
                }
                for chat in std::mem::take(&mut self.pending_reads) {
                    self.command(Command::MarkRead { chat })?;
                }
                self.flush_outbox()?;
                self.action_backoff_until = None;
                self.pump_actions();
                self.pump_pictures();
                self.sync_groups();
                self.fetch_business_names();
                self.replay_sticker_sync();
                self.prefetch_stickers();
                // The blocklist has no change events here: read it per connection.
                if let Some(client) = self.client.clone() {
                    let tx = self.tx.clone();
                    self.runtime.spawn(async move {
                        match client.blocking().get_blocklist().await {
                            Ok(list) => {
                                let _ = tx.send(Input::Blocklist(list.into_iter().map(|e| e.jid).collect()));
                            }
                            Err(e) => log::debug!("blocklist failed: {e:?}"),
                        }
                    });
                }
            }
            E::Disconnected(_) => {
                self.connected = false;
                // Sends in flight will fail or never be acked; they stay in
                // the outbox and go out again on the next connection.
                self.awaiting_ack.clear();
                // Nobody is known to be online while we cannot see it.
                let now = now_secs();
                let mut gone = Vec::new();
                for (chat, (online, seen)) in self.presence.iter_mut() {
                    if *online {
                        *online = false;
                        *seen = now;
                        gone.push(chat.clone());
                    }
                }
                // The chat list's online dots go too.
                for chat in gone {
                    self.emit(Event::Presence { chat, online: false, last_seen: now });
                }
                self.emit(Event::Link(LinkState::Disconnected));
            }
            E::LoggedOut(_) => {
                self.connected = false;
                self.emit(Event::Link(LinkState::LoggedOut));
            }
            E::StreamReplaced(_) => self.emit(Event::Link(LinkState::Failed(
                "Another session with this device's keys connected".into(),
            ))),
            E::TemporaryBan(b) => self.emit(Event::Link(LinkState::Failed(format!("Temporarily banned: {b:?}")))),
            E::ClientOutdated(_) => self.emit(Event::Link(LinkState::Failed("Client outdated".into()))),
            E::HistorySync(lazy) => self.history_sync(lazy)?,
            E::Messages(batch) => self.messages(batch)?,
            E::Receipt(r) => self.receipt(r)?,
            E::ServerAck(ack) => {
                if ack.class.as_deref().is_none_or(|c| c == "message") {
                    if let Some(chat) = self.awaiting_ack.remove(&ack.id) {
                        let st = if ack.error.is_some() { status::FAILED } else { status::SENT };
                        let id = ack.id.clone();
                        if self.store.batch(|b| b.advance_status(&chat, &id, st))? {
                            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                            self.emit(Event::ChatsChanged);
                        }
                    }
                }
            }
            E::Presence(p) => {
                let chat = self.canonical(&p.from);
                let online = matches!(p.status, PresenceStatus::Available);
                let last_seen = p.last_seen.map(|t| t.as_secs()).unwrap_or(0);
                // "Last seen" stays known after they go offline without one.
                let last_seen = if last_seen == 0 && !online {
                    self.presence.get(&chat).map_or(0, |(was_online, seen)| {
                        if *was_online { now_secs() } else { *seen }
                    })
                } else {
                    last_seen
                };
                self.presence.insert(chat.clone(), (online, last_seen));
                self.emit(Event::Presence { chat, online, last_seen });
            }
            E::ChatPresence(p) => {
                let chat = self.canonical(&p.source.chat);
                let sender = self.canonical(&p.source.sender);
                let active = matches!(p.state, ChatActivity::Typing | ChatActivity::RecordingAudio);
                self.emit(Event::Typing { chat, sender, active });
            }
            E::ContactUpdate(c) => {
                if let Some(name) = c.action.full_name.as_ref().filter(|n| !n.is_empty()) {
                    let jid = self.canonical(&c.jid);
                    self.store.batch(|b| b.set_full_name(&jid, name))?;
                    self.emit(Event::ChatsChanged);
                }
            }
            E::PictureUpdate(u) => {
                let jid = self.canonical(&u.jid);
                self.store.batch(|b| b.expire_picture(&jid))?;
                if self.picture_pending.insert(jid.clone()) {
                    self.picture_queue.push_back(jid);
                    self.pump_pictures();
                }
            }
            E::PinUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let at = u.action_timestamp.unwrap_or(u.timestamp).as_secs();
                let pinned_at = if u.action.pinned.unwrap_or(false) { at.max(1) } else { 0 };
                if self.store.batch(|b| b.set_pinned(&chat, pinned_at))? {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::MuteUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let until = if u.action.muted.unwrap_or(false) {
                    mute_until_secs(u.action.mute_end_timestamp.unwrap_or(-1))
                } else {
                    0
                };
                if self.store.batch(|b| {
                    if until < 0 || until > now_secs() {
                        b.ensure_chat(&chat, chat_kind_of(&u.jid))?;
                    }
                    b.set_muted(&chat, until)
                })? {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::StarUpdate(u) => {
                let chat = self.canonical(&u.chat_jid);
                let id = u.message_id.clone();
                let starred = u.action.starred.unwrap_or(false);
                if self.store.batch(|b| b.set_starred(&chat, &id, starred))? {
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                }
            }
            E::ArchiveUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let archived = u.action.archived.unwrap_or(false);
                if self.store.batch(|b| b.set_archived(&chat, archived))? {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::DeleteChatUpdate(u) => {
                let chat = self.canonical(&u.jid);
                if self.store.batch(|b| b.delete_chat(&chat))? {
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
                }
            }
            E::DeleteMessageForMeUpdate(u) => {
                let chat = self.canonical(&u.chat_jid);
                let id = u.message_id.clone();
                if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                }
            }
            E::MarkChatAsReadUpdate(u) => {
                let chat = self.canonical(&u.jid);
                if u.action.read.unwrap_or(false) {
                    self.store.batch(|b| {
                        b.set_unread(&chat, 0)?;
                        b.set_marked_unread(&chat, false)
                    })?;
                } else {
                    self.store.batch(|b| b.set_marked_unread(&chat, true))?;
                }
                self.emit(Event::ChatsChanged);
            }
            E::IncomingCall(call) => self.incoming_call(call),
            E::FavoriteStickerUpdate(u) => {
                let Some(hash) = sticker_hash_hex(&u.filehash) else { return Ok(()) };
                let a = &u.action;
                if a.is_favorite == Some(false) {
                    self.store.batch(|b| b.remove_favorite_sticker(&hash))?;
                } else {
                    use whatsapp_rust::waproto::buffa::Message as _;
                    let mut sticker = wa::message::StickerMessage::default();
                    sticker.url = a.url.clone();
                    sticker.file_sha256 = hex_bytes(&hash);
                    sticker.file_enc_sha256 = a.file_enc_sha256.clone();
                    sticker.media_key = a.media_key.clone();
                    sticker.mimetype = a.mimetype.clone();
                    sticker.height = a.height;
                    sticker.width = a.width;
                    sticker.direct_path = a.direct_path.clone();
                    sticker.file_length = a.file_length;
                    sticker.is_lottie = a.is_lottie;
                    let mut message = wa::Message::default();
                    message.sticker_message = sticker.into();
                    let raw = message.encode_to_vec();
                    let ts = u.timestamp.as_secs();
                    self.store.batch(|b| b.set_favorite_sticker(&hash, &raw, ts))?;
                }
                self.emit(Event::StickersChanged);
            }
            E::RemoveRecentStickerUpdate(u) => {
                let Some(hash) = sticker_hash_hex(&u.filehash) else { return Ok(()) };
                // last_sticker_sent_ts is in milliseconds.
                let until = u.action.last_sticker_sent_ts.map_or(0, |ms| ms / 1000);
                self.store.batch(|b| b.remove_recent_sticker(&hash, until))?;
                self.emit(Event::StickersChanged);
            }
            E::MissedCall(missed) => {
                let peer = self.canonical(&missed.from);
                log::info!("missed call (delivered while offline)");
                let ts = missed.timestamp.as_secs() as i64;
                self.record_call(&peer, &missed.call_id, false, false, ts, 0, true, false);
                self.emit(Event::Call {
                    id: missed.call_id.clone(),
                    peer,
                    state: "missed".into(),
                    video: false,
                    muted: false,
                    since: 0,
                    reason: String::new(),
                    media: CallVideo::default(),
                });
            }
            E::GroupUpdate(u) => {
                use whatsapp_rust::wacore::stanza::groups::GroupNotificationAction as G;
                let chat = u.group_jid.to_non_ad_string();
                if let G::Subject { subject, .. } = u.action.as_ref() {
                    self.store.batch(|b| {
                        b.ensure_chat(&chat, chat_kind::GROUP)?;
                        b.set_chat_name(&chat, subject)
                    })?;
                    self.emit(Event::ChatsChanged);
                }
                // zapfastX: an admin removing us is a leave, as our own is;
                // the notice names us and nothing else marks the group left.
                if let G::Remove { participants, .. } = u.action.as_ref() {
                    let user = |jid: &str| jid.split(['@', ':']).next().unwrap_or_default().to_owned();
                    let mine: Vec<String> = [self.me_pn.as_deref(), self.me_lid.as_deref()]
                        .into_iter()
                        .flatten()
                        .map(user)
                        .collect();
                    let removed_me = participants.iter().any(|p| {
                        mine.contains(&p.jid.user_base().to_owned())
                            || p.phone_number.as_ref().is_some_and(|n| mine.contains(&n.user_base().to_owned()))
                    });
                    if removed_me {
                        log::info!("removed from a group");
                        self.store.batch(|b| b.set_group_left(&chat))?;
                    }
                }
                self.emit(Event::GroupChanged { chat });
            }
            E::ClearChatUpdate(u) => {
                let chat = self.canonical(&u.jid);
                if self.store.batch(|b| b.clear_chat(&chat, u.delete_starred))? {
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn history_sync(&mut self, lazy: &whatsapp_rust::types::events::LazyHistorySync) -> Result<()> {
        let started = std::time::Instant::now();
        let compressed = lazy.compressed_bytes().clone();
        let mut stream = HistorySyncStream::new(&compressed, MAX_HISTORY_DECOMPRESSED);
        let mut conversations = Vec::new();
        while let Some(c) = stream.next_conversation().map_err(|e| anyhow!("history parse: {e}"))? {
            conversations.push(c);
        }
        let rest = stream.remainder().map_err(|e| anyhow!("history parse: {e}"))?;
        // Mappings first, so conversations in this chunk land under canonical ids.
        let mappings: Vec<(String, String)> = rest
            .phone_number_to_lid_mappings
            .iter()
            .filter_map(|m| {
                let lid = m.lid_jid.as_ref()?.parse::<Jid>().ok()?;
                let pn = m.pn_jid.as_ref()?.parse::<Jid>().ok()?;
                Some((lid.user_base().to_owned(), pn.user_base().to_owned()))
            })
            .collect();
        let new_mappings: Vec<(String, String)> = mappings
            .into_iter()
            .filter(|(l, p)| self.lids.get(l) != Some(p))
            .collect();
        for (l, p) in &new_mappings {
            self.lids.insert(l.clone(), p.clone());
        }
        let on_demand = matches!(lazy.sync_type(), SYNC_ON_DEMAND | SYNC_RECENT_ON_DEMAND);
        let me = self.me();
        let mut touched = BTreeSet::new();
        let mut message_count = 0usize;
        // Evidence for how history sync carries edited messages: edits whose
        // record id equals their target, and edits that became stubs.
        let (mut edits, mut self_keyed, mut stubs) = (0usize, 0usize, 0usize);
        // Resolve ids before entering the transaction (canonical() borrows self).
        struct Row {
            chat: String,
            id: String,
            sender: String,
            from_me: bool,
            ts: i64,
            classified: Classified,
            /// Disappearing-messages timer stamped on the message (s).
            expiration: i64,
            album: Option<String>,
            starred: bool,
            /// Polls: votes carried by the record (voter, option hashes, ms).
            poll_votes: Vec<(String, Vec<Vec<u8>>, i64)>,
            status: i64,
            push_name: Option<String>,
            raw: Vec<u8>,
            is_group: bool,
            context: OwnedContext,
            /// Reactions carried on the history record: (reactor, emoji, ts ms).
            reactions: Vec<(String, String, i64)>,
        }
        let mut chats = Vec::new();
        let mut rows = Vec::new();
        let mut timers = Vec::new();
        for c in &conversations {
            let Ok(jid) = c.id.parse::<Jid>() else { continue };
            let chat = self.canonical(&jid);
            if let Some(secs) = c.ephemeral_expiration {
                timers.push((chat.clone(), i64::from(secs)));
            }
            let synced_until = c.mute_end_time.map(|until| mute_until_secs(until as i64));
            chats.push((store::ChatRow {
                id: chat.clone(),
                name: c.name.clone().filter(|n| !n.is_empty()),
                kind: chat_kind_of(&jid),
                last_ts: c.conversation_timestamp.or(c.last_msg_timestamp).unwrap_or(0) as i64,
                unread: c.unread_count.unwrap_or(0) as i64,
                pinned: c.pinned.unwrap_or(0) as i64,
                muted_until: synced_until.unwrap_or_default(),
                archived: c.archived.unwrap_or(false),
            }, synced_until));
            for hm in &c.messages {
                let Some(info) = hm.message.as_option() else { continue };
                let Some(key) = info.key.as_option() else { continue };
                let Some(id) = key.id.clone() else { continue };
                let Some(message) = info.message.as_option() else { continue };
                let from_me = key.from_me.unwrap_or(false);
                let sender = if from_me {
                    me.clone()
                } else {
                    let raw = info.participant.as_ref().or(key.participant.as_ref()).unwrap_or(&c.id);
                    self.canonical_str(raw)
                };
                use whatsapp_rust::waproto::buffa::Message as _;
                let reactions = info
                    .reactions
                    .iter()
                    .filter_map(|r| {
                        let key = r.key.as_option()?;
                        let reactor = if key.from_me.unwrap_or(false) {
                            me.clone()
                        } else {
                            self.canonical_str(key.participant.as_deref().unwrap_or(&c.id))
                        };
                        Some((reactor, r.text.clone().unwrap_or_default(), r.sender_timestamp_ms.unwrap_or(0)))
                    })
                    .collect();
                rows.push(Row {
                    context: self.owned_context(message),
                    reactions,
                    chat: chat.clone(),
                    id,
                    sender,
                    from_me,
                    ts: info.message_timestamp.unwrap_or(0) as i64,
                    classified: content::classify(message),
                    expiration: content::expiration(message),
                    album: content::album_parent(message),
                    starred: info.starred.unwrap_or(false),
                    poll_votes: info
                        .poll_updates
                        .iter()
                        .filter_map(|u| {
                            let key = u.poll_update_message_key.as_option()?;
                            let voter = if key.from_me.unwrap_or(false) {
                                me.clone()
                            } else {
                                let raw = key.participant.as_ref().or(key.remote_jid.as_ref())?;
                                self.canonical_str(raw)
                            };
                            let options = u.vote.as_option().map(|v| v.selected_options.clone()).unwrap_or_default();
                            Some((voter, options, u.sender_timestamp_ms.unwrap_or(0)))
                        })
                        .collect(),
                    status: if from_me { history_status(info.status) } else { status::NONE },
                    push_name: info.push_name.clone().filter(|n| !n.is_empty() && !from_me),
                    raw: message.encode_to_vec(),
                    is_group: jid.server == Server::Group,
                });
            }
            touched.insert(chat);
        }
        let push_names: Vec<(String, String)> = rest
            .pushnames
            .iter()
            .filter_map(|p| Some((self.canonical_str(p.id.as_ref()?), p.pushname.clone()?)))
            .collect();
        let merged = self.store.batch(|b| {
            let mut merged = false;
            for (l, p) in &new_mappings {
                b.set_lid(l, p)?;
                merged |= b.merge_lid(l, p)?;
            }
            for (chat, synced_until) in &chats {
                if on_demand {
                    // Only older messages are new here; the chat's state is not.
                    b.ensure_chat(&chat.id, chat.kind)?;
                } else {
                    b.upsert_chat_with_mute(chat, *synced_until)?;
                }
            }
            for (jid, name) in &push_names {
                b.set_push_name(jid, name)?;
            }
            if !on_demand {
                for (chat, secs) in &timers {
                    b.set_ephemeral(chat, *secs)?;
                }
            }
            for r in &rows {
                if let Some(name) = &r.push_name {
                    b.set_push_name(&r.sender, name)?;
                }
                match &r.classified {
                    Classified::Show { kind, text } => {
                        b.upsert_message(&r.context.apply(NewMessage {
                            chat: &r.chat,
                            id: &r.id,
                            sender: &r.sender,
                            from_me: r.from_me,
                            ts: r.ts,
                            kind: *kind,
                            text: text.as_deref(),
                            status: r.status,
                            raw: Some(&r.raw),
                            ..Default::default()
                        }))?;
                        for (reactor, emoji, ts_ms) in &r.reactions {
                            b.set_reaction(&r.chat, &r.id, reactor, emoji, *ts_ms)?;
                        }
                        if r.expiration > 0 {
                            b.set_expiry(&r.chat, &r.id, r.ts + r.expiration)?;
                        }
                        if let Some(album) = &r.album {
                            b.set_album(&r.chat, &r.id, album)?;
                        }
                        if r.starred {
                            b.set_starred(&r.chat, &r.id, true)?;
                        }
                        for (voter, options, ts_ms) in &r.poll_votes {
                            b.set_poll_vote(&r.chat, &r.id, voter, options, *ts_ms)?;
                        }
                        message_count += 1;
                    }
                    Classified::Ephemeral { .. } => {}
                    Classified::Pin { target_id, pinned, secs } => {
                        b.set_pin(&r.chat, target_id, *pinned, r.ts, r.ts + *secs)?;
                    }
                    Classified::PollVote { .. } => {}
                    Classified::React { target_id, emoji, ts_ms } => {
                        b.set_reaction(&r.chat, target_id, &r.sender, emoji, reaction_ts(*ts_ms, r.ts))?;
                    }
                    Classified::Edit { target_id, text } => {
                        edits += 1;
                        self_keyed += usize::from(r.id == *target_id);
                        let existed = b.message_exists(&r.chat, target_id)?;
                        b.edit_or_stub(&r.chat, target_id, &r.sender, r.from_me, text, r.ts, r.status)?;
                        stubs += usize::from(!existed);
                    }
                    Classified::Revoke { target_id } => {
                        b.revoke_message(&r.chat, target_id, &r.sender, r.is_group)?;
                    }
                    Classified::Ignore => {}
                }
            }
            Ok(merged)
        })?;
        if merged {
            log::info!("merged privacy-id chats into phone-number chats");
        }
        log::info!(
            "history sync type={} chunk={:?}: {} chats, {} messages, {} edits ({} self-keyed, {} stubs) in {:?}",
            lazy.sync_type(),
            lazy.chunk_order(),
            chats.len(),
            message_count,
            edits,
            self_keyed,
            stubs,
            started.elapsed()
        );
        if let Some(p) = lazy.progress() {
            self.emit(Event::SyncProgress(p.min(100)));
        }
        self.emit(Event::ChatsChanged);
        for chat in touched {
            self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
        }
        Ok(())
    }

    fn messages(&mut self, batch: &whatsapp_rust::types::events::MessageBatch) -> Result<()> {
        let mut changed: HashMap<String, Vec<String>> = HashMap::new();
        // Poll votes to open once stored polls are known: (chat, poll,
        // voter as sent, payload, iv, ms).
        let mut poll_votes: Vec<(String, String, Jid, Vec<u8>, Vec<u8>, i64)> = Vec::new();
        for m in batch.messages.iter() {
            let src = &m.info.source;
            if let Some(alt) = &src.sender_alt {
                self.learn_pair(&src.sender, alt)?;
            }
            if let Some(alt) = &src.recipient_alt {
                self.learn_pair(&src.chat, alt)?;
            }
            // Statuses (stories): kept a day in a chat of their own, which
            // the chat list leaves out; no unread count, no notification.
            let is_status = m.info.is_status_stanza || src.chat.server == Server::Broadcast && src.chat.user == "status";
            let chat = if is_status { store::STATUS_CHAT.to_owned() } else { self.canonical(&src.chat) };
            let from_me = src.is_from_me;
            let sender = if from_me { self.me() } else { self.canonical(&src.sender) };
            let id = m.info.id.to_string();
            let ts = m.info.timestamp.as_secs();
            let kind = if is_status { chat_kind::STATUS } else { chat_kind_of(&src.chat) };
            let push_name = (!from_me && !m.info.push_name.is_empty()).then(|| m.info.push_name.to_string());
            let (business_name, business_verified) = if !from_me && !is_status {
                business_identity(m.info.verified_name.as_deref(), m.info.verified_level.as_deref())
            } else {
                (None, None)
            };
            let classified = content::classify(&m.message);
            let expiration = content::expiration(&m.message);
            let album = content::album_parent(&m.message);
            let context = self.owned_context(&m.message);
            use whatsapp_rust::waproto::buffa::Message as _;
            let raw = m.message.encode_to_vec();
            let mut notify = false;
            let changed_id = self.store.batch(|b| {
                b.ensure_chat(&chat, kind)?;
                if let Some(name) = &push_name {
                    b.set_push_name(&sender, name)?;
                }
                if business_name.is_some() || business_verified.is_some() {
                    b.set_business_name(&sender, business_name.as_deref(), business_verified)?;
                }
                Ok(match classified {
                    Classified::Show { kind, text } => {
                        let (_, inserted) = b.upsert_message(&context.apply(NewMessage {
                            chat: &chat,
                            id: &id,
                            sender: &sender,
                            from_me,
                            ts,
                            kind,
                            text: text.as_deref(),
                            status: if from_me { status::SENT } else { status::NONE },
                            raw: Some(&raw),
                            ..Default::default()
                        }))?;
                        if is_status {
                            b.set_expiry(&chat, &id, ts + 86_400)?;
                        } else if inserted && !from_me {
                            b.add_unread(&chat, 1)?;
                            notify = true;
                            if kind == content::kind::VOICE {
                                b.set_played(&chat, &id, false)?;
                            }
                        }
                        if let Some(album) = &album {
                            b.set_album(&chat, &id, album)?;
                        }
                        if expiration > 0 && !is_status {
                            // The chat has disappearing messages on (WhatsApp
                            // Web infers the setting the same way).
                            b.set_expiry(&chat, &id, ts + expiration)?;
                            b.set_ephemeral(&chat, expiration)?;
                        }
                        Some(id.clone())
                    }
                    Classified::Ephemeral { secs } => {
                        b.set_ephemeral(&chat, secs)?;
                        None
                    }
                    Classified::Pin { target_id, pinned, secs } => {
                        b.set_pin(&chat, &target_id, pinned, ts, ts + secs)?;
                        Some(target_id)
                    }
                    Classified::PollVote { target_id, enc_payload, enc_iv, ts_ms } => {
                        poll_votes.push((chat.clone(), target_id, src.sender.clone(), enc_payload, enc_iv, ts_ms));
                        None
                    }
                    Classified::Edit { target_id, text } => {
                        if from_me {
                            b.map_edit(&chat, &id, &target_id)?;
                        }
                        b.edit_message(&chat, &target_id, &sender, &text, ts)?.then_some(target_id)
                    }
                    Classified::Revoke { target_id } => {
                        let any_author = kind == chat_kind::GROUP;
                        b.revoke_message(&chat, &target_id, &sender, any_author)?.then_some(target_id)
                    }
                    Classified::React { target_id, emoji, ts_ms } => {
                        b.set_reaction(&chat, &target_id, &sender, &emoji, reaction_ts(ts_ms, ts))?
                            .then_some(target_id)
                    }
                    Classified::Ignore => None,
                })
            })?;
            // Not for a backlog delivered after a long time offline.
            if notify && now_secs() - ts < NOTIFY_MAX_AGE_SECS && !self.chat_muted(&chat) {
                self.emit(Event::Incoming { chat: chat.clone(), id: id.clone() });
            }
            if let Some(id) = changed_id {
                changed.entry(chat).or_default().push(id);
            }
        }
        for (chat, poll_id, voter, enc_payload, enc_iv, ts_ms) in poll_votes {
            self.open_poll_vote(chat, poll_id, voter, enc_payload, enc_iv, ts_ms);
        }
        if !changed.is_empty() {
            self.emit(Event::ChatsChanged);
            for (chat, ids) in changed {
                self.emit(Event::MessagesChanged { chat, ids });
            }
        }
        Ok(())
    }

    fn receipt(&mut self, r: &whatsapp_rust::types::events::Receipt) -> Result<()> {
        let chat = self.canonical(&r.source.chat);
        let ids: Vec<String> = r.message_ids.iter().map(|id| id.to_string()).collect();
        if r.source.is_from_me {
            // Our own other device read this chat, or played a voice note.
            if matches!(r.r#type, ReceiptType::Read | ReceiptType::ReadSelf) {
                self.store.batch(|b| b.set_unread(&chat, 0))?;
                self.emit(Event::ChatsChanged);
            }
            if matches!(r.r#type, ReceiptType::PlayedSelf | ReceiptType::Played) {
                let changed: Vec<String> = self.store.batch(|b| {
                    let mut out = Vec::new();
                    for id in &ids {
                        if b.set_played(&chat, id, true)? {
                            out.push(id.clone());
                        }
                    }
                    Ok(out)
                })?;
                if !changed.is_empty() {
                    self.emit(Event::MessagesChanged { chat, ids: changed });
                }
            }
            return Ok(());
        }
        let st = match r.r#type {
            ReceiptType::Delivered => status::DELIVERED,
            ReceiptType::Read | ReceiptType::Played => status::READ,
            _ => return Ok(()),
        };
        // Per recipient, for message info (in a 1:1 chat, the chat itself).
        let participant = self.canonical(&r.source.sender);
        let kind = if matches!(r.r#type, ReceiptType::Played) { status::READ + 1 } else { st };
        let at = r.timestamp.as_secs();
        // zapfastX: a receipt for one of our edits counts for the message.
        let ids: Vec<String> = self.store.batch(|b| {
            ids.iter()
                .map(|id| Ok(b.edit_target(&chat, id)?.unwrap_or_else(|| id.clone())))
                .collect::<Result<Vec<_>>>()
        })?;
        self.store.batch(|b| {
            for id in &ids {
                b.set_receipt(&chat, id, &participant, kind, at)?;
            }
            Ok(())
        })?;
        let changed: Vec<String> = self.store.batch(|b| {
            let mut out = Vec::new();
            for id in &ids {
                if b.advance_status(&chat, id, st)? {
                    out.push(id.clone());
                }
            }
            Ok(out)
        })?;
        if !changed.is_empty() {
            self.emit(Event::MessagesChanged { chat, ids: changed });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    // ---- commands

    fn command(&mut self, cmd: Command) -> Result<()> {
        match cmd {
            Command::SendText { chat, text, reply_to, mentions, preview } => {
                let text = text.trim().to_owned();
                if text.is_empty() {
                    return Ok(());
                }
                // Mentions: WhatsApp's text says "@" and the number (the
                // privacy id in groups that use them) and lists the JIDs.
                // What we store shows the phone number (shown as a name).
                let group = chat.ends_with("@g.us");
                let mut wire_text = text.clone();
                let mut local_text = text.clone();
                let mut mentioned = Vec::new();
                for (typed, jid) in &mentions {
                    let Some(pn) = jid.strip_suffix("@s.whatsapp.net") else { continue };
                    if !text.contains(typed.as_str()) {
                        continue;
                    }
                    let lid = group
                        .then(|| self.lids.iter().find(|(_, p)| p.as_str() == pn).map(|(l, _)| l.clone()))
                        .flatten();
                    let (wire_user, wire_jid) = match &lid {
                        Some(l) => (l.clone(), format!("{l}@lid")),
                        None => (pn.to_owned(), jid.clone()),
                    };
                    wire_text = wire_text.replacen(typed.as_str(), &format!("@{wire_user}"), 1);
                    local_text = local_text.replacen(typed.as_str(), &format!("@{pn}"), 1);
                    mentioned.push(wire_jid);
                }
                let text = local_text;
                // Ids come from the protocol client; before it exists (the
                // first seconds after start) there is nothing to queue under.
                let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let id = client.generate_message_id().to_string();
                let me = self.me();
                // "group|id": a private reply to a group's message.
                let (reply_chat, reply_to) = match reply_to {
                    Some(r) if r.contains('|') => {
                        let (c, id) = r.split_once('|').unwrap_or_default();
                        (Some(c.to_owned()).filter(|c| *c != chat), Some(id.to_owned()))
                    }
                    r => (None, r),
                };
                let quoted = match &reply_to {
                    Some(target) => self
                        .store
                        .message_info(reply_chat.as_deref().unwrap_or(&chat), target)?
                        .map(|info| (target.clone(), info)),
                    None => None,
                };
                let message = if quoted.is_none() && mentioned.is_empty() && preview.is_none() {
                    let mut message = wa::Message::default();
                    message.conversation = Some(wire_text.clone());
                    message
                } else {
                    use whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
                    let mut context = wa::ContextInfo::default();
                    if let Some((target, info)) = &quoted {
                        context.stanza_id = Some(target.clone());
                        context.participant = Some(info.sender.clone());
                        context.quoted_message = quoted_message(info).into();
                        // Quoted from another chat (WhatsApp's "reply privately").
                        context.remote_jid = reply_chat.clone();
                    }
                    context.mentioned_jid = mentioned;
                    let mut message = wa::Message::text_with_context(wire_text.clone(), context);
                    if let (Some(p), Some(text)) = (&preview, message.extended_text_message.as_option_mut()) {
                        // The preview rides inline (no upload), as WhatsApp
                        // does for small images.
                        text.matched_text = Some(p.url.clone());
                        text.title = Some(p.title.clone());
                        text.description = Some(p.description.clone());
                        if !p.thumbnail.is_empty() {
                            text.jpeg_thumbnail = Some(p.thumbnail.clone());
                        }
                        text.preview_type = Some(wa::message::extended_text_message::PreviewType::NONE);
                    }
                    message
                };
                use whatsapp_rust::waproto::buffa::Message as _;
                let raw = message.encode_to_vec();
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind_of(&jid))?;
                    b.upsert_message(&NewMessage {
                        chat: &chat,
                        id: &id,
                        sender: &me,
                        from_me: true,
                        ts: now_secs(),
                        kind: content::kind::TEXT,
                        text: Some(&text),
                        status: status::PENDING,
                        raw: Some(&raw),
                        reply_id: quoted.as_ref().map(|(t, _)| t.as_str()),
                        reply_sender: quoted.as_ref().map(|(_, i)| i.sender.as_str()),
                        reply_kind: quoted.as_ref().map_or(0, |(_, i)| i.kind),
                        reply_text: quoted.as_ref().and_then(|(_, i)| i.text.as_deref()),
                        forwarded: false,
                    })?;
                    b.set_unread(&chat, 0)
                })?;
                self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                self.emit(Event::ChatsChanged);
                // Stored as pending first: if we are offline, or the app
                // quits before the ack, the outbox sends it later.
                self.dispatch(chat, id, message);
            }
            Command::ButtonReply { chat, id: target, index, row } => {
                let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let info = self.store.message_info(&chat, &target)?.ok_or_else(|| anyhow!("message not found"))?;
                let raw = info.raw.clone().ok_or_else(|| anyhow!("message has no content"))?;
                if let Some((group, code, expiration)) = content::group_invite(&raw) {
                    let admin = info.sender.clone();
                    return self.group_command(chat, GroupOp::JoinInvite { group, code, expiration, admin });
                }
                let mut context = wa::ContextInfo::default();
                context.stanza_id = Some(target.clone());
                context.participant = Some(info.sender.clone());
                context.quoted_message = quoted_message(&info).into();
                let Some((message, text)) = content::button_reply(&raw, index, row, context) else {
                    return Err(anyhow!("this button can't be answered here"));
                };
                let id = client.generate_message_id().to_string();
                let me = self.me();
                use whatsapp_rust::waproto::buffa::Message as _;
                let raw = message.encode_to_vec();
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind_of(&jid))?;
                    b.upsert_message(&NewMessage {
                        chat: &chat,
                        id: &id,
                        sender: &me,
                        from_me: true,
                        ts: now_secs(),
                        kind: content::kind::TEXT,
                        text: Some(&text),
                        status: status::PENDING,
                        raw: Some(&raw),
                        reply_id: Some(target.as_str()),
                        reply_sender: Some(info.sender.as_str()),
                        reply_kind: info.kind,
                        reply_text: info.text.as_deref(),
                        forwarded: false,
                    })?;
                    b.set_unread(&chat, 0)
                })?;
                self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                self.emit(Event::ChatsChanged);
                self.dispatch(chat, id, message);
            }
            Command::PairWithCode { phone } => {
                let digits: String = phone.chars().filter(char::is_ascii_digit).collect();
                if digits.len() < 8 {
                    return Err(anyhow!("Enter your number with its country code."));
                }
                let client = self.client.clone().ok_or_else(|| anyhow!("Still connecting, try again in a moment."))?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    // A new code replaces one asked for earlier.
                    let _ = client.cancel_pair_code().await;
                    let options = whatsapp_rust::pair_code::PairCodeOptions {
                        phone_number: digits,
                        ..Default::default()
                    };
                    let event = match client.pair_with_code(options).await {
                        Ok(code) => Event::Link(LinkState::PairCode(code)),
                        Err(e) => {
                            log::warn!("pair code failed: {e}");
                            Event::Error(format!("Could not get a code: {e}"))
                        }
                    };
                    let _ = tx.send(Input::Emit(event));
                });
            }
            Command::FavoriteSticker { chat, id, favorite } => {
                use whatsapp_rust::waproto::buffa::Message as _;
                let raw = if chat == FAVORITE_STICKERS {
                    self.store.favorite_sticker(&id)?
                } else {
                    self.store.message_info(&chat, &id)?.and_then(|i| i.raw)
                }
                .ok_or_else(|| anyhow!("sticker not found"))?;
                let message = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("bad sticker: {e:?}"))?;
                let sticker = message
                    .get_base_message()
                    .sticker_message
                    .as_option()
                    .cloned()
                    .ok_or_else(|| anyhow!("not a sticker"))?;
                let sha = sticker.file_sha256.clone().filter(|h| !h.is_empty()).ok_or_else(|| anyhow!("sticker without hash"))?;
                let hash: String = sha.iter().map(|b| format!("{b:02x}")).collect();
                let filehash = {
                    use base64::Engine as _;
                    base64::engine::general_purpose::STANDARD.encode(&sha)
                };
                // Kept as favorites are: the sticker alone, no context.
                let mut kept = sticker.clone();
                kept.context_info = Default::default();
                let mut favorite_raw = wa::Message::default();
                favorite_raw.sticker_message = kept.into();
                let favorite_raw = favorite_raw.encode_to_vec();
                self.store.batch(|b| {
                    if favorite {
                        b.set_favorite_sticker(&hash, &favorite_raw, now_secs())
                    } else {
                        b.remove_favorite_sticker(&hash)
                    }
                })?;
                self.emit(Event::StickersChanged);
                // To the phone (and our other devices), as WhatsApp Web does.
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let mut action = wa::sync_action_value::StickerAction::default();
                action.url = sticker.url.clone();
                action.file_enc_sha256 = sticker.file_enc_sha256.clone();
                action.media_key = sticker.media_key.clone();
                action.mimetype = sticker.mimetype.clone();
                action.height = sticker.height;
                action.width = sticker.width;
                action.direct_path = sticker.direct_path.clone();
                action.file_length = sticker.file_length;
                action.is_favorite = Some(favorite);
                action.is_lottie = sticker.is_lottie;
                let mut value = wa::SyncActionValue::default();
                value.sticker_action = action.into();
                value.timestamp = Some(now_secs() * 1000);
                self.runtime.spawn(async move {
                    if let Err(e) = client
                        .send_app_state_action(&whatsapp_rust::schemas::FAVORITE_STICKER, &[filehash.as_str()], &value)
                        .await
                    {
                        log::warn!("favorite sticker sync failed: {e}");
                    }
                });
            }
            Command::LocalPin { chat, pinned } => {
                self.store.batch(|b| b.set_local_pin(&chat, pinned))?;
                self.emit(Event::ChatsChanged);
            }
            Command::SyncWithPhone => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.emit(Event::Error("You are offline. Try again when connected.".into()));
                    return Ok(());
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    use whatsapp_rust::WAPatchName as P;
                    let mut failed = 0;
                    for name in [P::RegularHigh, P::Regular, P::RegularLow, P::CriticalBlock, P::CriticalUnblockLow] {
                        if let Err(e) = client.resync_app_state_collection(name).await {
                            log::warn!("resync failed: {e}");
                            failed += 1;
                        }
                    }
                    let text = if failed == 0 {
                        "Synced with your phone.".to_owned()
                    } else {
                        "Some settings could not be synced. Keep WhatsApp open on your phone and try again.".to_owned()
                    };
                    let _ = tx.send(Input::Emit(Event::Error(text)));
                    let _ = tx.send(Input::Emit(Event::ChatsChanged));
                });
            }
            Command::FetchFullPicture { jid: jid_text } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.emit(Event::FullPicture { jid: jid_text, name: String::new() });
                    return Ok(());
                };
                let jid: Jid = jid_text.parse().map_err(|e| anyhow!("bad id {jid_text}: {e:?}"))?;
                let cache = self.media.clone();
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    use whatsapp_rust::{ProfilePictureLookup as L, ProfilePictureRequest, ProfilePictureTarget, ProfilePictureType};
                    let target = if jid.server == Server::Group {
                        ProfilePictureTarget::Group(&jid)
                    } else {
                        ProfilePictureTarget::Contact(&jid)
                    };
                    let request = ProfilePictureRequest::new(target, ProfilePictureType::Full);
                    let mut name = String::new();
                    if let Ok(L::Found(picture)) = client.pictures().lookup(request).await {
                        let bytes = client
                            .http_client()
                            .execute(whatsapp_rust::wacore::net::HttpRequest::get(picture.url.clone()))
                            .await
                            .ok()
                            .filter(|r| r.status_code == 200 && !r.body.is_empty())
                            .map(|r| r.body);
                        if let Some(bytes) = bytes {
                            let (_, content) = media::content_name(&bytes);
                            if cache.put(&content, &bytes).is_ok() {
                                name = content;
                            }
                        }
                    }
                    let _ = tx.send(Input::Emit(Event::FullPicture { jid: jid_text, name }));
                });
            }
            Command::SendContact { chat, jid, name } => {
                let user = jid.split(['@', ':']).next().unwrap_or_default().to_owned();
                let digits = if jid.ends_with("@lid") {
                    self.lids.get(&user).cloned().unwrap_or_default()
                } else {
                    user
                };
                if digits.is_empty() {
                    return Err(anyhow!("This contact's phone number is not known here."));
                }
                let name = if name.trim().is_empty() { format!("+{digits}") } else { name.trim().to_owned() };
                let mut contact = wa::message::ContactMessage::default();
                contact.display_name = Some(name.clone());
                contact.vcard = Some(format!(
                    "BEGIN:VCARD\nVERSION:3.0\nN:;{name};;;\nFN:{name}\nTEL;type=CELL;type=VOICE;waid={digits}:+{digits}\nEND:VCARD"
                ));
                let mut message = wa::Message::default();
                message.contact_message = contact.into();
                self.send_built(chat, message, content::kind::CONTACT, Some(name))?;
            }
            Command::SendLocation { chat, latitude, longitude, name, address } => {
                let mut location = wa::message::LocationMessage::default();
                location.degrees_latitude = Some(latitude);
                location.degrees_longitude = Some(longitude);
                if !name.trim().is_empty() {
                    location.name = Some(name.trim().to_owned());
                }
                if !address.trim().is_empty() {
                    location.address = Some(address.trim().to_owned());
                }
                let mut message = wa::Message::default();
                message.location_message = location.into();
                let text = Some(name.trim().to_owned()).filter(|n| !n.is_empty());
                self.send_built(chat, message, content::kind::LOCATION, text)?;
            }
            Command::Edit { chat, id, text } => {
                let text = text.trim().to_owned();
                let info = self.own_text(&chat, &id)?;
                if text.is_empty() || info.text.as_deref() == Some(text.as_str()) {
                    return Ok(());
                }
                self.queue_action(chat, id, Action::Edit { text, old: info.text })?;
            }
            Command::Revoke { chat, id } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                if info.revoked {
                    return Ok(());
                }
                let sender = (!info.from_me).then(|| info.sender.clone());
                self.queue_action(chat, id, Action::Revoke {
                    any_author: !info.from_me,
                    author: info.sender,
                    sender,
                    from_me: info.from_me,
                })?;
            }
            Command::DeleteForMe { chat, id } => {
                let info = self.store.message_info(&chat, &id)?;
                if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                    self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                    self.emit(Event::ChatsChanged);
                }
                // Tell our other devices; the local delete stands either way.
                if let Some(info) = info {
                    let sender = (!info.from_me).then(|| info.sender.clone());
                    self.queue_action(chat, id, Action::DeleteForMe { sender, from_me: info.from_me, ts: info.ts })?;
                }
            }
            Command::React { chat, id, emoji } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                let old = self.store.reaction_of(&chat, &id, &self.me())?;
                if old == emoji {
                    return Ok(());
                }
                let sender = (!info.from_me).then(|| info.sender.clone());
                self.queue_action(chat, id, Action::React { emoji, old, sender, from_me: info.from_me })?;
            }
            Command::MarkUnread { chat, unread } => {
                let was = self.store.marked_unread(&chat)?;
                let newest = self.store.newest_message(&chat)?;
                self.queue_action(chat, String::new(), Action::MarkUnread { unread, was, newest })?;
            }
            Command::ClearChat { chat } => {
                let newest = self.store.newest_message(&chat)?;
                self.queue_action(chat, String::new(), Action::ClearChat { newest })?;
            }
            Command::DeleteChat { chat } => {
                let newest = self.store.newest_message(&chat)?;
                self.queue_action(chat, String::new(), Action::DeleteChat { newest })?;
            }
            Command::MarkRead { chat } => {
                // Opening a chat the user marked unread clears the mark.
                if self.store.marked_unread(&chat)? {
                    let newest = self.store.newest_message(&chat)?;
                    self.queue_action(chat.clone(), String::new(), Action::MarkUnread { unread: false, was: true, newest })?;
                }
                let pending = self.store.unread_incoming(&chat, 200)?;
                if pending.is_empty() {
                    return Ok(());
                }
                let private_read = chat.ends_with("@g.us")
                    && self.store.meta("private_group_reads")?.is_some_and(|v| v == "1");
                let Some(client) = self.client.clone().filter(|_| self.connected || private_read) else {
                    // Keep the unread count until the receipts can actually go out.
                    self.pending_reads.insert(chat);
                    return Ok(());
                };
                self.store.batch(|b| b.set_unread(&chat, 0))?;
                self.emit(Event::ChatsChanged);
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let is_group = jid.server == Server::Group;
                if is_group && self.store.meta("private_group_reads")?.is_some_and(|v| v == "1") {
                    // Read here only: no receipts to the group.
                    return Ok(());
                }
                // Group read receipts name the sender of each message.
                let mut by_sender: HashMap<Option<String>, Vec<String>> = HashMap::new();
                for (id, sender) in pending {
                    by_sender.entry(is_group.then_some(sender)).or_default().push(id);
                }
                self.runtime.spawn(async move {
                    for (sender, ids) in by_sender {
                        let sender = sender.and_then(|s| s.parse::<Jid>().ok());
                        let refs: Vec<&str> = ids.iter().map(String::as_str).collect();
                        if let Err(e) = client.mark_as_read(&jid, sender.as_ref(), &refs).await {
                            log::warn!("mark_as_read failed: {e}");
                        }
                    }
                });
            }
            Command::SetRecording { chat, recording } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    let chatstate = client.chatstate();
                    let r = if recording { chatstate.send_recording(&jid).await } else { chatstate.send_paused(&jid).await };
                    if let Err(e) = r {
                        log::debug!("chatstate failed: {e}");
                    }
                });
            }
            Command::SetComposing { chat, composing } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    let chatstate = client.chatstate();
                    let r = if composing { chatstate.send_composing(&jid).await } else { chatstate.send_paused(&jid).await };
                    if let Err(e) = r {
                        log::debug!("chatstate failed: {e}");
                    }
                });
            }
            Command::LoadOlder { chat } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    log::debug!("load older skipped: offline");
                    return Ok(());
                };
                let Some((id, from_me, ts)) = self.store.oldest_message(&chat)? else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    // The phone answers with an on-demand HistorySync event.
                    if let Err(e) = client.fetch_message_history(&jid, &id, from_me, ts, OLDER_BATCH).await {
                        log::warn!("fetch_message_history failed: {e}");
                    }
                });
            }
            Command::SendMedia(media) => self.send_media(*media)?,
            Command::SendAlbum { chat, mut items, reply_to } => {
                // WhatsApp's album: a header saying how many photos and
                // videos follow, then each one naming the header. Offline
                // (the header is not queued) they go as separate messages.
                let client = self.client.clone().filter(|_| self.connected && items.len() > 1);
                let parent = client.map(|c| c.generate_message_id().to_string());
                if let Some(parent) = &parent {
                    let images = items.iter().filter(|m| m.kind == content::kind::IMAGE).count() as u32;
                    let videos = items.iter().filter(|m| m.kind == content::kind::VIDEO).count() as u32;
                    let mut album = wa::message::AlbumMessage::default();
                    album.expected_image_count = Some(images);
                    album.expected_video_count = Some(videos);
                    let mut header = wa::Message::default();
                    header.album_message = album.into();
                    self.dispatch(chat.clone(), parent.clone(), header);
                }
                for (index, item) in items.iter_mut().enumerate() {
                    item.chat = chat.clone();
                    item.album = parent.clone();
                    item.reply_to = if index == 0 { reply_to.clone() } else { None };
                }
                for item in items {
                    self.send_media(item)?;
                }
            }
            Command::PollVote { chat, id, options } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("poll not found"))?;
                let raw = info.raw.ok_or_else(|| anyhow!("poll has no data"))?;
                let secret = content::poll_secret(&raw)
                    .ok_or_else(|| anyhow!("This poll can only be answered on the phone."))?;
                let creator = if info.from_me { self.me_pn.clone().unwrap_or_else(|| self.me()) } else { info.sender };
                let was = self.store.poll_vote(&chat, &id, &self.me())?;
                self.queue_action(chat, id, Action::PollVote { options, creator, secret, was })?;
            }
            Command::CreatePoll { chat, name, options, multiple } => {
                let client = self
                    .client
                    .clone()
                    .filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Polls are created online."))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let selectable = if multiple { 0 } else { 1 };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    match client.polls().create(jid, &name, &options, selectable).await {
                        Ok(created) => {
                            use whatsapp_rust::waproto::buffa::Message as _;
                            let result = created.send_result();
                            let _ = tx.send(Input::PollCreated {
                                chat,
                                id: result.message_id.to_string(),
                                raw: result.message.encode_to_vec(),
                                name,
                            });
                        }
                        Err(e) => {
                            let _ = tx.send(Input::Emit(Event::Error(format!("Could not create the poll: {e}"))));
                        }
                    }
                });
            }
            Command::PinMessage { chat, id, secs } => {
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                let sender = (!info.from_me && chat.ends_with("@g.us")).then(|| info.sender.clone());
                let was = self.store.pin(&chat, &id)?;
                self.queue_action(chat, id, Action::PinMessage { secs, sender, from_me: info.from_me, was })?;
            }
            Command::Star { chat, id, starred } => {
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                let sender = (!info.from_me && chat.ends_with("@g.us")).then(|| info.sender.clone());
                self.queue_action(chat, id, Action::Star { starred, sender, from_me: info.from_me })?;
            }
            Command::SetEphemeral { chat, secs } => {
                let was = self.store.chat_ephemeral(&chat)?;
                if was != i64::from(secs) {
                    self.queue_action(chat, String::new(), Action::Ephemeral { secs, was })?;
                }
            }
            Command::MarkPlayed { chat, id } => {
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                if !self.store.batch(|b| b.set_played(&chat, &id, true))? {
                    return Ok(());
                }
                self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                if !info.from_me {
                    // The sender sees the blue microphone.
                    let sender = chat.ends_with("@g.us").then_some(info.sender);
                    self.queue_action(chat, id, Action::Played { sender })?;
                }
            }
            Command::CancelTransfer { chat, id } => {
                if let Some((name, task)) = self.download_tasks.remove(&id) {
                    task.abort();
                    self.downloading.remove(&name);
                    self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
                } else if let Some(task) = self.upload_tasks.remove(&id) {
                    task.abort();
                    self.uploading.remove(&id);
                    // Never sent: nothing to tell other devices.
                    if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
                }
            }
            Command::Retry { chat, id } => {
                if self.store.batch(|b| b.requeue_failed(&chat, &id))? {
                    self.attempts.remove(&id);
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                    self.emit(Event::ChatsChanged);
                    self.flush_outbox()?;
                }
            }
            Command::SetDraft { chat, text, reply_to } => {
                let changed = self.store.batch(|b| b.set_draft(&chat, &text, reply_to.as_deref(), now_secs()))?;
                if changed {
                    self.emit(Event::ChatsChanged);
                }
            }
            Command::CheckNumber { phone } => {
                let digits: String = phone.chars().filter(char::is_ascii_digit).collect();
                let Some(client) = self.client.clone().filter(|_| self.connected && digits.len() >= 6) else {
                    self.emit(Event::NumberChecked { query: phone, jid: String::new() });
                    return Ok(());
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let jid = Jid::pn(&digits);
                    let found = match client.contacts().is_on_whatsapp(std::slice::from_ref(&jid)).await {
                        Ok(results) => results
                            .into_iter()
                            .find(|r| r.is_registered)
                            .map(|r| r.pn_jid.unwrap_or(r.jid).to_non_ad().to_string())
                            .unwrap_or_default(),
                        Err(e) => {
                            log::debug!("number check failed: {e:?}");
                            String::new()
                        }
                    };
                    let _ = tx.send(Input::Emit(Event::NumberChecked { query: phone, jid: found }));
                });
            }
            Command::FetchChatInfo { chat } => {
                // What we know at once (and all of it offline); the server's
                // answer follows.
                let cached = self.store.group_info(&chat)?;
                let online = self.client.is_some() && self.connected;
                if cached.is_some() || !online {
                    let info = cached.unwrap_or_default();
                    self.emit(Event::ChatInfo {
                        chat: chat.clone(),
                        about: info.description,
                        members: info.members,
                        my_role: info.my_role,
                        settings: info.settings,
                        me: self.me(),
                    });
                }
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    return Ok(());
                };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let fetched = if jid.server == Server::Group {
                        match client.groups().fetch_metadata(&jid).await {
                            Ok(meta) => {
                                use whatsapp_rust::features::ParticipantType as P;
                                let members = meta
                                    .participants
                                    .iter()
                                    .map(|p| {
                                        let role = match p.participant_type {
                                            P::SuperAdmin => 2,
                                            P::Admin => 1,
                                            _ => 0,
                                        };
                                        (p.phone_number.clone().unwrap_or_else(|| p.jid.clone()), role)
                                    })
                                    .collect();
                                Input::ChatInfoFetched {
                                    chat,
                                    subject: meta.subject.clone(),
                                    about: meta.description.clone().unwrap_or_default(),
                                    members,
                                    settings: group_settings(&meta),
                                }
                            }
                            Err(e) => {
                                log::debug!("group metadata failed: {e:?}");
                                Input::ChatInfoFetched {
                                    chat,
                                    subject: None,
                                    about: String::new(),
                                    members: Vec::new(),
                                    settings: 0,
                                }
                            }
                        }
                    } else {
                        let about = match client.contacts().get_user_info(std::slice::from_ref(&jid)).await {
                            Ok(map) => {
                                if let Some(info) = map.get(&jid).or_else(|| map.values().next()) {
                                    let (mut name, mut verified) = business_identity(info.verified_name.as_ref(), None);
                                    let mut has_certificate = info.verified_name.is_some();
                                    let mut is_business = info.is_business;
                                    // The contact's alternate address may expose business
                                    // identity data missing from the primary lookup.
                                    let alternate = info.lid.as_ref().filter(|alt| *alt != &jid)
                                        .or_else(|| info.pn_jid.as_ref().filter(|alt| *alt != &jid));
                                    if verified != Some(true)
                                        && let Some(alternate) = alternate
                                        && let Ok(other) = client.contacts().get_user_info(std::slice::from_ref(alternate)).await
                                        && let Some(peer) = other.get(alternate).or_else(|| other.values().next())
                                        && peer.business_error.is_none()
                                    {
                                        let (alt_name, alt_verified) = business_identity(peer.verified_name.as_ref(), None);
                                        name = name.or(alt_name);
                                        verified = verified.or(alt_verified);
                                        has_certificate |= peer.verified_name.is_some();
                                        is_business |= peer.is_business;
                                    }
                                    let mut level_found = false;
                                    if verified != Some(true) {
                                        let addresses = std::iter::once(jid.clone()).chain(alternate.cloned()).collect();
                                        let levels = lookup_business_levels(&client, addresses).await;
                                        let level = levels.get(&jid.to_non_ad()).or_else(|| {
                                            alternate.and_then(|alt| levels.get(&alt.to_non_ad()))
                                        });
                                        level_found = level.is_some();
                                        verified = level.copied().or(verified);
                                    }
                                    log::info!(
                                        "profile verification lookup: business={is_business}, certificate={has_certificate}, verification_level={level_found}, positive_badge={}, lookup_error={}",
                                        verified == Some(true), info.business_error.is_some()
                                    );
                                    if info.business_error.is_none() || name.is_some() || verified.is_some() {
                                        let _ = tx.send(Input::BusinessNames(vec![(chat.clone(), name, verified)]));
                                    }
                                    info.status.clone().unwrap_or_default()
                                } else {
                                    log::info!("profile verification lookup: no matching contact returned");
                                    String::new()
                                }
                            }
                            Err(e) => {
                                log::debug!("user info failed: {e:?}");
                                String::new()
                            }
                        };
                        Input::ChatInfoFetched { chat, subject: None, about, members: Vec::new(), settings: 0 }
                    };
                    let _ = tx.send(fetched);
                });
            }
            Command::Group { chat, op } => self.group_command(chat, op)?,
            Command::StartCall { peer, video } => self.start_call(peer, video),
            Command::DownloadFavorite { hash } => self.download_favorite(hash)?,
            Command::AcceptCall => self.accept_call(),
            Command::RejectCall => self.reject_call(),
            Command::EndCall => self.end_call(),
            Command::SetCallVideo(on) => self.set_call_video(on),
            Command::MuteCall(muted) => {
                if let Some(call) = &mut self.call {
                    call.muted = muted;
                    if let Some(handle) = call.handle.clone() {
                        self.runtime.spawn(async move {
                            if let Err(e) = handle.set_muted(muted).await {
                                log::warn!("mute failed: {e}");
                            }
                        });
                    }
                }
                self.emit_call();
            }
            Command::FetchProfile
            | Command::SetProfileName(_)
            | Command::SetAbout(_)
            | Command::SetProfilePhoto(_)
            | Command::FetchPrivacy
            | Command::SetPrivacy { .. }
            | Command::SetDefaultTimer(_)
            | Command::Logout => self.account_command(cmd)?,
            Command::Block { jid, blocked } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.emit(Event::Error("You are offline. Try again when connected.".into()));
                    return Ok(());
                };
                let target: Jid = jid.parse().map_err(|e| anyhow!("bad id {jid}: {e:?}"))?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let blocking = client.blocking();
                    let result = if blocked { blocking.block(&target).await } else { blocking.unblock(&target).await };
                    let error = result.err().map(|e| e.to_string());
                    let _ = tx.send(Input::BlockDone { jid, blocked, error });
                });
            }
            Command::FetchPicture { jid } => {
                let fresh = matches!(
                    self.store.picture(&jid)?,
                    Some((_, _, checked)) if now_secs() - checked < PICTURE_TTL_SECS
                );
                if !fresh && self.picture_pending.insert(jid.clone()) {
                    self.picture_queue.push_back(jid);
                    self.pump_pictures();
                }
            }
            Command::SendSticker { chat, from_chat, from_id, reply_to } => {
                self.send_sticker(chat, from_chat, from_id, reply_to)?
            }
            Command::Download { chat, id } => {
                // "id#audio": the sound of a sticker with sound.
                let (base_id, audio) = match id.strip_suffix("#audio") {
                    Some(base) => (base.to_owned(), true),
                    None => (id.clone(), false),
                };
                let Some(info) = self.store.message_info(&chat, &base_id)? else { return Ok(()) };
                let Some(raw) = info.raw else { return Ok(()) };
                let raw = if audio {
                    let Some(audio_raw) = content::sticker_audio_raw(&raw) else { return Ok(()) };
                    audio_raw
                } else {
                    raw
                };
                let Some(meta) = media::meta(&raw, &chat, &id) else { return Ok(()) };
                if self.media.contains(&meta.cache_name) {
                    self.emit(Event::MessagesChanged { chat, ids: vec![base_id] });
                    return Ok(());
                }
                if !self.downloading.insert(meta.cache_name.clone()) {
                    return Ok(());
                }
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.downloading.remove(&meta.cache_name);
                    return Ok(());
                };
                use whatsapp_rust::waproto::buffa::Message as _;
                let mut message = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("decode: {e:?}"))?;
                let cache = self.media.clone();
                let tx = self.tx.clone();
                let name = meta.cache_name;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let message_id = base_id.parse::<MessageId>().map_err(|e| anyhow!("bad message id: {e:?}"))?;
                let sender: Option<Jid> = (!info.from_me).then(|| info.sender.parse().ok()).flatten();
                let from_me = info.from_me;
                let (refresh_chat, refresh_id) = (chat.clone(), id.clone());
                let total = meta.size as i64;
                let progress = {
                    let (tx, chat, id) = (self.tx.clone(), chat.clone(), id.clone());
                    move || ProgressWriter::new(tx.clone(), chat.clone(), id.clone(), total)
                };
                let task_name = name.clone();
                let task_id = id.clone();
                let task = self.runtime.spawn(async move {
                    let result = async {
                        let limits = whatsapp_rust::download::DownloadLimits::new(MAX_MEDIA_BYTES, MAX_MEDIA_BYTES);
                        let first = {
                            let source = media::downloadable(&message).ok_or_else(|| anyhow!("no media"))?;
                            client.download_to_writer(source, progress(), limits).await.map(ProgressWriter::into_bytes)
                        };
                        let bytes = match first {
                            Ok(bytes) => bytes,
                            Err(whatsapp_rust::download::ClientDownloadError::ReferenceRejected(_)) => {
                                // The server dropped the file (WhatsApp expires
                                // media after a few weeks). Ask the phone, which
                                // still has it, to upload it again.
                                let media_key: [u8; 32] = media::downloadable(&message)
                                    .and_then(|d| d.media_key())
                                    .and_then(|k| k.try_into().ok())
                                    .ok_or_else(|| anyhow!("no media key"))?;
                                let target = MessageRef::new(&jid, message_id, sender.as_ref(), from_me)
                                    .map_err(|e| anyhow!("{e:?}"))?;
                                let request = whatsapp_rust::features::MediaReuploadRequest {
                                    target,
                                    media_key: &media_key,
                                };
                                let retry = client
                                    .media_reupload()
                                    .request(&request)
                                    .await
                                    .map_err(|e| anyhow!("phone re-upload failed: {e:?}"))?;
                                let whatsapp_rust::features::MediaRetryResult::Success { direct_path } = retry else {
                                    bail!("the phone no longer has this file ({retry:?})");
                                };
                                media::set_direct_path(&mut message, direct_path)?;
                                // (A sticker's sound is not the stored message.)
                                if !audio {
                                    let _ = tx.send(Input::MediaRefreshed {
                                        chat: refresh_chat,
                                        id: refresh_id,
                                        raw: message.encode_to_vec(),
                                    });
                                }
                                let source = media::downloadable(&message).ok_or_else(|| anyhow!("no media"))?;
                                client
                                    .download_to_writer(source, progress(), limits)
                                    .await
                                    .map(ProgressWriter::into_bytes)
                                    .map_err(|e| anyhow!("after re-upload: {e:?}"))?
                            }
                            Err(e) => return Err(anyhow!("{e:?}")),
                        };
                        cache.put(&name, &bytes)
                    }
                    .await;
                    let _ = tx.send(Input::Downloaded { chat, id, name, error: result.err().map(|e| format!("{e:#}")) });
                });
                self.download_tasks.insert(task_id, (task_name, task.abort_handle()));
            }
            Command::Forward { chat, id, to } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                if info.revoked {
                    return Ok(());
                }
                let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
                let me = self.me();
                for target in to {
                    let Ok(jid) = target.parse::<Jid>() else { continue };
                    let message = forwarded_copy(&info);
                    let new_id = client.generate_message_id().to_string();
                    use whatsapp_rust::waproto::buffa::Message as _;
                    let raw = message.encode_to_vec();
                    self.store.batch(|b| {
                        b.ensure_chat(&target, chat_kind_of(&jid))?;
                        b.upsert_message(&NewMessage {
                            chat: &target,
                            id: &new_id,
                            sender: &me,
                            from_me: true,
                            ts: now_secs(),
                            kind: info.kind,
                            text: info.text.as_deref(),
                            status: status::PENDING,
                            raw: Some(&raw),
                            forwarded: true,
                            ..Default::default()
                        })?;
                        Ok(())
                    })?;
                    self.emit(Event::MessagesChanged { chat: target.clone(), ids: vec![new_id.clone()] });
                    self.dispatch(target, new_id, message);
                }
                self.emit(Event::ChatsChanged);
            }
            Command::Pin { chat, pinned } => {
                let (was, _, _) = self.store.chat_state(&chat)?.unwrap_or_default();
                self.queue_action(chat, String::new(), Action::Pin { pinned, was })?;
            }
            Command::Mute { chat, until } => {
                let (_, was, _) = self.store.chat_state(&chat)?.unwrap_or_default();
                self.queue_action(chat, String::new(), Action::Mute { until, was })?;
            }
            Command::MuteLocally { chat, until } => {
                let chat = self.canonical_str(&chat);
                if self.store.batch(|b| b.set_local_muted(&chat, until))? {
                    self.emit(Event::ChatsChanged);
                }
            }
            Command::Archive { chat, archived } => {
                let (_, _, was) = self.store.chat_state(&chat)?.unwrap_or_default();
                self.queue_action(chat, String::new(), Action::Archive { archived, was })?;
            }
            Command::SetPrivateGroupReads(on) => {
                self.store.batch(|b| b.set_meta("private_group_reads", if on { "1" } else { "0" }))?;
            }
            Command::SetKeepDeleted(mode) => {
                self.store.batch(|b| b.set_meta("keep_revoked", &mode.min(2).to_string()))?;
                self.emit(Event::ChatsChanged);
            }
            Command::Schedule { chat, at, text, reply_to, mentions, files } => {
                let entry = crate::store::Scheduled {
                    sid: 0,
                    chat: chat.clone(),
                    at,
                    text,
                    reply_to,
                    mentions,
                    files: files
                        .into_iter()
                        .map(|m| {
                            (
                                crate::store::ScheduledFile {
                                    kind: m.kind,
                                    file_name: m.file_name,
                                    mime: m.mime,
                                    width: m.width,
                                    height: m.height,
                                    duration_secs: m.duration_secs,
                                    caption: m.caption,
                                },
                                m.bytes,
                                m.thumbnail,
                            )
                        })
                        .collect(),
                };
                self.store.batch(|b| b.add_scheduled(&entry))?;
                self.emit(Event::ScheduledChanged { chat });
                // Already due (a time in the past): at once.
                self.send_due_scheduled();
            }
            Command::CancelScheduled(sid) => {
                if let Some(entry) = self.store.batch(|b| b.take_scheduled(sid))? {
                    self.emit(Event::ScheduledChanged { chat: entry.chat });
                }
            }
            Command::SendScheduledNow(sid) => {
                if let Some(entry) = self.store.batch(|b| b.take_scheduled(sid))? {
                    let chat = entry.chat.clone();
                    self.send_scheduled(entry);
                    self.emit(Event::ScheduledChanged { chat });
                }
            }
            Command::SetActive(active) => {
                if self.active != active {
                    self.active = active;
                    self.announce_presence();
                }
            }
            Command::WatchPresence { chat } => {
                self.watched = Some(chat.clone());
                self.watch_presence(chat);
            }
            Command::Shutdown => {}
        }
        Ok(())
    }

    /// Decrypts a poll vote with the poll's secret (off the worker thread).
    fn open_poll_vote(&mut self, chat: String, poll_id: String, voter: Jid, enc_payload: Vec<u8>, enc_iv: Vec<u8>, ts_ms: i64) {
        let Some(client) = self.client.clone() else { return };
        let Ok(Some(info)) = self.store.message_info(&chat, &poll_id) else {
            log::debug!("poll vote for a poll not stored here");
            return;
        };
        let Some(secret) = info.raw.as_deref().and_then(content::poll_secret) else { return };
        let creator_text = if info.from_me { self.me_pn.clone().unwrap_or_else(|| self.me()) } else { info.sender };
        let Ok(creator) = creator_text.parse::<Jid>() else { return };
        let voter_key = self.canonical(&voter);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let ciphertext = whatsapp_rust::PollVoteCiphertext { enc_payload: &enc_payload, enc_iv: &enc_iv };
            match client.polls().decrypt_vote_raw(ciphertext, &secret, &poll_id, &creator, &voter).await {
                Ok(options) => {
                    let _ = tx.send(Input::PollVoteDecrypted { chat, poll_id, voter: voter_key, options, ts_ms });
                }
                Err(e) => log::debug!("poll vote did not open: {e}"),
            }
        });
    }

    /// Applies a user action locally at once (where it can be undone) and
    /// queues it for the server; see actions.rs.
    fn queue_action(&mut self, chat: String, target: String, action: Action) -> Result<()> {
        self.apply_action(&chat, &target, &action, false)?;
        self.store.batch(|b| b.enqueue_action(&chat, &target, &action.encode(), now_secs()))?;
        self.pump_actions();
        Ok(())
    }

    /// The local side of an action: its optimistic change, or (with
    /// `undo`) putting things back after the server refused it.
    fn apply_action(&mut self, chat: &str, target: &str, action: &Action, undo: bool) -> Result<()> {
        if let Action::PollVote { options, was, .. } = action {
            let hashes: Vec<Vec<u8>> =
                if undo { was.clone() } else { options.iter().map(|o| content::option_hash(o)).collect() };
            let me = self.me();
            self.store.batch(|b| b.set_poll_vote(chat, target, &me, &hashes, now_ms()))?;
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![target.to_owned()] });
            return Ok(());
        }
        if let Action::PinMessage { secs, was, .. } = action {
            let (pinned, at, expires) = match (undo, was) {
                (false, _) => (*secs > 0, now_secs(), now_secs() + i64::from(*secs)),
                (true, Some((at, expires))) => (true, *at, *expires),
                (true, None) => (false, 0, 0),
            };
            self.store.batch(|b| b.set_pin(chat, target, pinned, at, expires))?;
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![target.to_owned()] });
            return Ok(());
        }
        if let Action::Star { starred, .. } = action {
            let value = if undo { !*starred } else { *starred };
            if self.store.batch(|b| b.set_starred(chat, target, value))? {
                self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![target.to_owned()] });
            }
            return Ok(());
        }
        if let Action::MarkUnread { unread, was, .. } = action {
            let value = if undo { *was } else { *unread };
            if self.store.batch(|b| b.set_marked_unread(chat, value))? {
                self.emit(Event::ChatsChanged);
            }
            return Ok(());
        }
        if let Action::ClearChat { .. } | Action::DeleteChat { .. } = action {
            if undo {
                return Ok(()); // the messages are gone here either way
            }
            let deleted = matches!(action, Action::DeleteChat { .. });
            self.store.batch(|b| if deleted { b.delete_chat(chat) } else { b.clear_chat(chat, false) })?;
            self.emit(Event::ChatsChanged);
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: Vec::new() });
            return Ok(());
        }
        if let Action::Ephemeral { secs, was } = action {
            let value = if undo { *was } else { i64::from(*secs) };
            if self.store.batch(|b| b.set_ephemeral(chat, value))? {
                self.emit(Event::ChatsChanged);
            }
            return Ok(());
        }
        let (chat, id) = (chat.to_owned(), target.to_owned());
        let applied = match (action, undo) {
            (Action::Edit { text, .. }, false) => Some(Applied::Edit { chat, id, text: text.clone() }),
            (Action::Edit { old: Some(old), .. }, true) => Some(Applied::Edit { chat, id, text: old.clone() }),
            (Action::React { emoji, .. }, false) => Some(Applied::React { chat, id, emoji: emoji.clone(), ts_ms: now_ms() }),
            (Action::React { old, .. }, true) => Some(Applied::React { chat, id, emoji: old.clone(), ts_ms: now_ms() }),
            (Action::Pin { pinned, .. }, false) => {
                Some(Applied::Pin { chat, pinned_at: if *pinned { now_secs() } else { 0 } })
            }
            (Action::Pin { was, .. }, true) => Some(Applied::Pin { chat, pinned_at: *was }),
            (Action::Mute { until, .. }, false) => Some(Applied::Mute { chat, until: *until }),
            (Action::Mute { was, .. }, true) => Some(Applied::Mute { chat, until: *was }),
            (Action::Archive { archived, .. }, false) => Some(Applied::Archive { chat, archived: *archived }),
            (Action::Archive { was, .. }, true) => Some(Applied::Archive { chat, archived: *was }),
            // A revoke shows once accepted; a delete-for-me is already done.
            _ => None,
        };
        match applied {
            Some(applied) => self.apply(applied),
            None => Ok(()),
        }
    }

    /// Sends the oldest queued action when connected (one at a time, so
    /// e.g. a reaction and its removal reach the server in order).
    fn pump_actions(&mut self) {
        if self.action_in_flight.is_some() || self.action_backoff_until.is_some_and(|t| Instant::now() < t) {
            return;
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let row = match self.store.next_action() {
            Ok(Some(row)) => row,
            Ok(None) => return,
            Err(e) => {
                log::warn!("reading queued actions failed: {e:#}");
                return;
            }
        };
        let Some(action) = Action::decode(&row.payload) else {
            log::warn!("dropping an unreadable queued action");
            let _ = self.store.batch(|b| b.finish_action(row.seq));
            return self.pump_actions();
        };
        self.action_in_flight = Some(row.seq);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let edit_id = std::sync::Mutex::new(None);
            let error = run_action(&client, &row.chat, &row.target, &action, &edit_id).await.err();
            if let Some(edit_id) = edit_id.into_inner().unwrap() {
                let _ = tx.send(Input::EditSent { chat: row.chat.clone(), edit_id, target: row.target.clone() });
            }
            let _ = tx.send(Input::ActionDone { seq: row.seq, chat: row.chat, target: row.target, action, error });
        });
    }

    fn action_done(&mut self, seq: i64, chat: String, target: String, action: Action, error: Option<String>) {
        self.action_in_flight = None;
        let Some(error) = error else {
            let _ = self.store.batch(|b| b.finish_action(seq));
            if let Action::Revoke { author, any_author, .. } = action
                && let Err(e) = self.apply(Applied::Revoke { chat, id: target, author, any_author })
            {
                log::warn!("applying a delete failed: {e:#}");
            }
            return self.pump_actions();
        };
        let attempts = self.store.batch(|b| b.retry_action(seq)).unwrap_or(actions::MAX_ATTEMPTS);
        log::warn!("queued action failed (attempt {attempts}): {error}");
        if attempts >= actions::MAX_ATTEMPTS {
            // The server keeps refusing: give up and undo the local change.
            let _ = self.store.batch(|b| b.finish_action(seq));
            if let Err(e) = self.apply_action(&chat, &target, &action, true) {
                log::warn!("undoing a refused action failed: {e:#}");
            }
            self.emit(Event::Error(format!("Could not {}: {error}", action.what())));
            return self.pump_actions();
        }
        let delay = Duration::from_secs(actions::backoff_secs(attempts));
        self.action_backoff_until = Some(Instant::now() + delay);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            tokio::time::sleep(delay).await;
            let _ = tx.send(Input::PumpActions);
        });
    }

    fn chat_muted(&self, chat: &str) -> bool {
        self.store.chat_mutes(chat).is_ok_and(|mutes| mutes.is_muted(now_secs()))
    }

    /// A connected client and the typed address of a message to act on.
    fn own_text(&self, chat: &str, id: &str) -> Result<store::MessageInfo> {
        let info = self.store.message_info(chat, id)?.ok_or_else(|| anyhow!("message not found"))?;
        if !info.from_me || info.revoked || info.kind != content::kind::TEXT {
            return Err(anyhow!("only your own text messages can be edited"));
        }
        Ok(info)
    }

    fn apply(&mut self, applied: Applied) -> Result<()> {
        let me = self.me();
        let chat_state = match &applied {
            Applied::Pin { chat, pinned_at } => Some(self.store.batch(|b| b.set_pinned(chat, *pinned_at))?),
            Applied::Mute { chat, until } => Some(self.store.batch(|b| b.set_muted(chat, *until))?),
            Applied::Archive { chat, archived } => Some(self.store.batch(|b| b.set_archived(chat, *archived))?),
            _ => None,
        };
        if let Some(changed) = chat_state {
            if changed {
                self.emit(Event::ChatsChanged);
            }
            return Ok(());
        }
        let (chat, id, changed) = match applied {
            Applied::Pin { .. } | Applied::Mute { .. } | Applied::Archive { .. } => unreachable!(),
            Applied::Edit { chat, id, text } => {
                let changed = self.store.batch(|b| b.edit_message(&chat, &id, &me, &text, now_secs()))?;
                (chat, id, changed)
            }
            Applied::Revoke { chat, id, author, any_author } => {
                let changed = self.store.batch(|b| b.revoke_message(&chat, &id, &author, any_author))?;
                (chat, id, changed)
            }
            Applied::React { chat, id, emoji, ts_ms } => {
                let changed = self.store.batch(|b| b.set_reaction(&chat, &id, &me, &emoji, ts_ms))?;
                (chat, id, changed)
            }
        };
        if changed {
            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    fn announce_presence(&self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let status = if self.active { PresenceStatus::Available } else { PresenceStatus::Unavailable };
        self.runtime.spawn(async move {
            if let Err(e) = client.presence().set(status).await {
                log::debug!("presence set failed: {e:?}");
            }
        });
    }

    /// Subscribes to a 1:1 chat's presence; the library renews the
    /// subscription on reconnect. Groups have no presence.
    fn watch_presence(&self, chat: String) {
        // What we know at once; the subscription brings updates.
        if let Some((online, last_seen)) = self.presence.get(&chat).copied() {
            self.emit(Event::Presence { chat: chat.clone(), online: online && self.connected, last_seen });
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(jid) = chat.parse::<Jid>() else { return };
        if jid.server != Server::Pn && jid.server != Server::Lid {
            return;
        }
        self.runtime.spawn(async move {
            if let Err(e) = client.presence().subscribe(jid).await {
                log::debug!("presence subscribe failed: {e:?}");
            }
        });
    }

    /// Sends one outbox message under its stored id, unless offline or
    /// already in flight. Re-sending an id is safe: recipients dedupe by id.
    /// Stores a message we built (pending), then sends it.
    fn send_built(&mut self, chat: String, message: wa::Message, kind: i64, text: Option<String>) -> Result<()> {
        let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let id = client.generate_message_id().to_string();
        let me = self.me();
        use whatsapp_rust::waproto::buffa::Message as _;
        let raw = message.encode_to_vec();
        self.store.batch(|b| {
            b.ensure_chat(&chat, chat_kind_of(&jid))?;
            b.upsert_message(&NewMessage {
                chat: &chat,
                id: &id,
                sender: &me,
                from_me: true,
                ts: now_secs(),
                kind,
                text: text.as_deref(),
                status: status::PENDING,
                raw: Some(&raw),
                reply_id: None,
                reply_sender: None,
                reply_kind: 0,
                reply_text: None,
                forwarded: false,
            })?;
            b.set_unread(&chat, 0)
        })?;
        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
        self.emit(Event::ChatsChanged);
        self.dispatch(chat, id, message);
        Ok(())
    }

    fn dispatch(&mut self, chat: String, id: String, mut message: wa::Message) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        // Disappearing messages: every message carries the chat's timer.
        let ephemeral = self.store.chat_ephemeral(&chat).unwrap_or(0);
        if ephemeral > 0 {
            message = with_expiration(message, ephemeral as u32);
            let expires_at = now_secs() + ephemeral;
            if let Err(e) = self.store.batch(|b| b.set_expiry(&chat, &id, expires_at)) {
                log::warn!("set expiry: {e:#}");
            }
        }
        let Ok(jid) = chat.parse::<Jid>() else { return };
        let Ok(message_id) = id.parse::<MessageId>() else { return };
        if !self.in_flight.insert(id.clone()) {
            return;
        }
        self.awaiting_ack.insert(id.clone(), chat.clone());
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let request = SendRequest::new(&jid, message)
                .with_options(SendOptions::default().with_message_id(message_id));
            let error = client.send(request).await.err().map(|e| e.to_string());
            let _ = tx.send(Input::SendDone { chat, id, error });
        });
    }

    /// Sends every pending message that is not in flight, oldest first.
    fn flush_outbox(&mut self) -> Result<()> {
        if !self.connected {
            return Ok(());
        }
        for row in self.store.outbox()? {
            if self.in_flight.contains(&row.id) {
                continue;
            }
            let message = match row.raw.as_deref().map(<wa::Message as whatsapp_rust::waproto::buffa::Message>::decode_from_slice) {
                Some(Ok(m)) => m,
                _ => {
                    // Text-only fallback (the outbox only holds text so far).
                    let mut m = wa::Message::default();
                    m.conversation = row.text.clone();
                    m
                }
            };
            if message.conversation.is_none() && row.raw.is_none() {
                continue;
            }
            if media::needs_upload(&message) {
                // Queued media: upload first; sending follows the upload.
                self.start_upload(row.chat, row.id);
                continue;
            }
            log::info!("outbox: sending queued message");
            self.dispatch(row.chat, row.id, message);
        }
        Ok(())
    }

    /// Starts queued picture lookups, a few at a time.
    fn pump_pictures(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        while self.pictures_in_flight < PICTURES_IN_FLIGHT {
            let Some(jid_text) = self.picture_queue.pop_front() else { return };
            let Ok(jid) = jid_text.parse::<Jid>() else {
                self.picture_pending.remove(&jid_text);
                continue;
            };
            let known = self.store.picture(&jid_text).ok().flatten();
            let known_id = known.as_ref().map(|(id, _, _)| id.clone()).filter(|id| !id.is_empty());
            let known_name = known.map(|(_, name, _)| name).unwrap_or_default();
            self.pictures_in_flight += 1;
            let cache = self.media.clone();
            let tx = self.tx.clone();
            let client = client.clone();
            self.runtime.spawn(async move {
                use whatsapp_rust::{ProfilePictureRequest, ProfilePictureTarget, ProfilePictureType};
                use whatsapp_rust::ProfilePictureLookup as L;
                let target = if jid.server == Server::Group {
                    ProfilePictureTarget::Group(&jid)
                } else {
                    ProfilePictureTarget::Contact(&jid)
                };
                let request = ProfilePictureRequest::new(target, ProfilePictureType::Preview)
                    .existing_id(known_id.as_deref());
                let (pic_id, cache_name) = match client.pictures().lookup(request).await {
                    Ok(L::Found(picture)) => {
                        let bytes = client
                            .http_client()
                            .execute(whatsapp_rust::wacore::net::HttpRequest::get(picture.url.clone()))
                            .await
                            .ok()
                            .filter(|r| r.status_code == 200 && !r.body.is_empty())
                            .map(|r| r.body);
                        match bytes {
                            Some(bytes) => {
                                let (_, name) = media::content_name(&bytes);
                                match cache.put(&name, &bytes) {
                                    Ok(()) => (picture.id, name),
                                    Err(_) => (String::new(), String::new()),
                                }
                            }
                            None => (String::new(), known_name.clone()),
                        }
                    }
                    Ok(L::Unchanged) => (known_id.clone().unwrap_or_default(), known_name.clone()),
                    Ok(_) => (String::new(), String::new()), // none, or hidden by privacy
                    Err(e) => {
                        log::debug!("picture lookup failed: {e:?}");
                        (known_id.clone().unwrap_or_default(), known_name.clone())
                    }
                };
                let _ = tx.send(Input::PictureFetched { jid: jid_text, pic_id, cache_name });
            });
        }
    }

    fn send_media(&mut self, m: OutgoingMedia) -> Result<()> {
        if m.bytes.is_empty() || m.bytes.len() as u64 > MAX_MEDIA_BYTES {
            return Err(anyhow!("Files up to {} MB can be sent.", MAX_MEDIA_BYTES / (1024 * 1024)));
        }
        let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
        let jid: Jid = m.chat.parse().map_err(|e| anyhow!("bad chat id {}: {e:?}", m.chat))?;
        let id = client.generate_message_id().to_string();
        let me = self.me();
        let (hash, name) = media::content_name(&m.bytes);
        // Shown from the cache at once; the upload reads it from there too
        // (also after a restart).
        self.media.put(&name, &m.bytes)?;

        let quoted = match &m.reply_to {
            Some(target) => self.store.message_info(&m.chat, target)?.map(|info| (target.clone(), info)),
            None => None,
        };
        let context = quoted.as_ref().map(|(target, info)| {
            let mut context = wa::ContextInfo::default();
            context.stanza_id = Some(target.clone());
            context.participant = Some(info.sender.clone());
            context.quoted_message = quoted_message(info).into();
            context
        });
        let caption = (!m.caption.trim().is_empty()).then(|| m.caption.trim().to_owned());
        let mut message = wa::Message::default();
        let mut text = caption.clone();
        let stored_kind = match m.kind {
            content::kind::IMAGE | content::kind::VIDEO | content::kind::VOICE => m.kind,
            _ => content::kind::DOCUMENT,
        };
        if m.kind == content::kind::VIDEO {
            let mut video = wa::message::VideoMessage::default();
            video.width = Some(m.width);
            video.height = Some(m.height);
            video.seconds = Some(m.duration_secs);
            video.mimetype = Some(if m.mime.is_empty() { "video/mp4".into() } else { m.mime.clone() });
            video.jpeg_thumbnail = (!m.thumbnail.is_empty()).then(|| m.thumbnail.clone());
            video.caption = caption.clone();
            video.file_sha256 = Some(hash);
            video.file_length = Some(m.bytes.len() as u64);
            if let Some(context) = context {
                video.context_info = context.into();
            }
            message.video_message = video.into();
        } else if m.kind == content::kind::VOICE {
            // A voice note: WhatsApp plays Opus-in-Ogg push-to-talk audio.
            let mut audio = wa::message::AudioMessage::default();
            audio.ptt = Some(true);
            audio.seconds = Some(m.duration_secs);
            audio.waveform = (!m.waveform.is_empty()).then(|| m.waveform.clone());
            audio.mimetype = Some(if m.mime.is_empty() { "audio/ogg; codecs=opus".into() } else { m.mime.clone() });
            audio.file_sha256 = Some(hash);
            audio.file_length = Some(m.bytes.len() as u64);
            if let Some(context) = context {
                audio.context_info = context.into();
            }
            message.audio_message = audio.into();
            text = None;
        } else if m.kind == content::kind::IMAGE {
            let mut image = wa::message::ImageMessage::default();
            image.width = Some(m.width);
            image.height = Some(m.height);
            image.mimetype = Some(if m.mime.is_empty() { "image/jpeg".into() } else { m.mime.clone() });
            image.jpeg_thumbnail = (!m.thumbnail.is_empty()).then(|| m.thumbnail.clone());
            image.caption = caption.clone();
            image.file_sha256 = Some(hash);
            image.file_length = Some(m.bytes.len() as u64);
            if let Some(context) = context {
                image.context_info = context.into();
            }
            message.image_message = image.into();
        } else {
            let mut doc = wa::message::DocumentMessage::default();
            doc.file_name = Some(m.file_name.clone());
            doc.title = Some(m.file_name.clone());
            doc.mimetype = Some(if m.mime.is_empty() { "application/octet-stream".into() } else { m.mime.clone() });
            doc.jpeg_thumbnail = (!m.thumbnail.is_empty()).then(|| m.thumbnail.clone());
            doc.caption = caption.clone();
            doc.file_sha256 = Some(hash);
            doc.file_length = Some(m.bytes.len() as u64);
            if let Some(context) = context {
                doc.context_info = context.into();
            }
            message.document_message = doc.into();
            // As the classifier does for received files: caption, else name.
            text = text.or_else(|| Some(m.file_name.clone()));
        }
        if let Some(parent) = &m.album {
            use wa::message_association::AssociationType;
            let mut key = wa::MessageKey::default();
            key.remote_jid = Some(m.chat.clone());
            key.from_me = Some(true);
            key.id = Some(parent.clone());
            let mut association = wa::MessageAssociation::default();
            association.association_type = Some(AssociationType::MEDIA_ALBUM);
            association.parent_message_key = key.into();
            let mut context = message.message_context_info.as_option().cloned().unwrap_or_default();
            context.message_association = association.into();
            message.message_context_info = context.into();
        }
        use whatsapp_rust::waproto::buffa::Message as _;
        let raw = message.encode_to_vec();
        let chat = m.chat.clone();
        let album = m.album.clone();
        self.store.batch(|b| {
            b.ensure_chat(&chat, chat_kind_of(&jid))?;
            b.upsert_message(&NewMessage {
                chat: &chat,
                id: &id,
                sender: &me,
                from_me: true,
                ts: now_secs(),
                kind: stored_kind,
                text: text.as_deref(),
                status: status::PENDING,
                raw: Some(&raw),
                reply_id: quoted.as_ref().map(|(t, _)| t.as_str()),
                reply_sender: quoted.as_ref().map(|(_, i)| i.sender.as_str()),
                reply_kind: quoted.as_ref().map_or(0, |(_, i)| i.kind),
                reply_text: quoted.as_ref().and_then(|(_, i)| i.text.as_deref()),
                forwarded: false,
            })?;
            if let Some(album) = &album {
                b.set_album(&chat, &id, album)?;
            }
            b.set_unread(&chat, 0)
        })?;
        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
        self.emit(Event::ChatsChanged);
        self.start_upload(chat, id);
        Ok(())
    }

    fn send_sticker(&mut self, chat: String, from_chat: String, from_id: String, reply_to: Option<String>) -> Result<()> {
        let raw = if from_chat == FAVORITE_STICKERS {
            self.store.favorite_sticker(&from_id)?.ok_or_else(|| anyhow!("sticker not found"))?
        } else {
            let info = self.store.message_info(&from_chat, &from_id)?.ok_or_else(|| anyhow!("sticker not found"))?;
            info.raw.ok_or_else(|| anyhow!("sticker has no data"))?
        };
        let meta = media::meta(&raw, &from_chat, &from_id).ok_or_else(|| anyhow!("not a sticker"))?;
        if !self.media.contains(&meta.cache_name) {
            return Err(anyhow!("The sticker is still downloading. Try again in a moment."));
        }
        use whatsapp_rust::waproto::buffa::Message as _;
        let source = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("decode: {e:?}"))?;
        let mut sticker = {
            use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
            source
                .get_base_message()
                .sticker_message
                .as_option()
                .cloned()
                .ok_or_else(|| anyhow!("not a sticker"))?
        };
        // Keep the look (size, animation flag, file hash); the server
        // fields come from our own upload.
        sticker.url = None;
        sticker.direct_path = None;
        sticker.media_key = None;
        sticker.file_enc_sha256 = None;
        sticker.media_key_timestamp = None;
        sticker.context_info = Default::default();
        let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let quoted = match &reply_to {
            Some(target) => self.store.message_info(&chat, target)?.map(|i| (target.clone(), i)),
            None => None,
        };
        if let Some((target, quoted_info)) = &quoted {
            let mut context = wa::ContextInfo::default();
            context.stanza_id = Some(target.clone());
            context.participant = Some(quoted_info.sender.clone());
            context.quoted_message = quoted_message(quoted_info).into();
            sticker.context_info = context.into();
        }
        let mut message = wa::Message::default();
        message.sticker_message = sticker.into();
        let raw = message.encode_to_vec();
        let id = client.generate_message_id().to_string();
        let me = self.me();
        self.store.batch(|b| {
            b.ensure_chat(&chat, chat_kind_of(&jid))?;
            b.upsert_message(&NewMessage {
                chat: &chat,
                id: &id,
                sender: &me,
                from_me: true,
                ts: now_secs(),
                kind: content::kind::STICKER,
                text: None,
                status: status::PENDING,
                raw: Some(&raw),
                reply_id: quoted.as_ref().map(|(t, _)| t.as_str()),
                reply_sender: quoted.as_ref().map(|(_, i)| i.sender.as_str()),
                reply_kind: quoted.as_ref().map_or(0, |(_, i)| i.kind),
                reply_text: quoted.as_ref().and_then(|(_, i)| i.text.as_deref()),
                forwarded: false,
            })?;
            b.set_unread(&chat, 0)
        })?;
        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
        self.emit(Event::ChatsChanged);
        self.start_upload(chat, id);
        Ok(())
    }

    /// Uploads a queued media message's file from the cache, then sends it.
    /// Offline, it waits: the outbox restarts it on the next connection.
    fn start_upload(&mut self, chat: String, id: String) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        if self.uploading.contains(&id) {
            return;
        }
        let prepared = (|| -> Result<(wa::Message, Vec<u8>)> {
            let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
            let raw = info.raw.ok_or_else(|| anyhow!("no message body"))?;
            use whatsapp_rust::waproto::buffa::Message as _;
            let message = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("decode: {e:?}"))?;
            let meta = media::meta(&raw, &chat, &id).ok_or_else(|| anyhow!("no media"))?;
            let bytes = self
                .media
                .get(&meta.cache_name)?
                .ok_or_else(|| anyhow!("the file to send is no longer in the cache"))?;
            Ok((message, bytes))
        })();
        let (mut message, bytes) = match prepared {
            Ok(x) => x,
            Err(e) => {
                let _ = self.tx.send(Input::UploadFailed { chat, id, error: format!("{e:#}") });
                return;
            }
        };
        self.uploading.insert(id.clone());
        let tx = self.tx.clone();
        let task_id = id.clone();
        let task = self.runtime.spawn(async move {
            let result = async {
                let kind = media::upload_type(&message).ok_or_else(|| anyhow!("not uploadable"))?;
                // Encrypt here, then stream the ciphertext through a reader
                // that reports how much was sent (the progress ring).
                let file_length = bytes.len() as u64;
                let encrypted = tokio::task::spawn_blocking(move || {
                    whatsapp_rust::wacore::upload::encrypt_media_with_key_and_sidecar(&bytes, kind, None, None)
                })
                .await
                .map_err(|e| anyhow!("{e}"))?
                .map_err(|e| anyhow!("{e:?}"))?;
                let info = whatsapp_rust::wacore::upload::EncryptedMediaInfo {
                    media_key: encrypted.media_key,
                    file_sha256: encrypted.file_sha256,
                    file_enc_sha256: encrypted.file_enc_sha256,
                    file_length,
                    streaming_sidecar: encrypted.streaming_sidecar,
                };
                let source = ProgressSource {
                    data: encrypted.data_to_upload.into(),
                    progress: Arc::new(ProgressSink::new(tx.clone(), chat.clone(), id.clone())),
                };
                let up = client.upload_stream(source, info, kind).await.map_err(|e| anyhow!("{e:?}"))?;
                media::apply_upload(&mut message, &up)?;
                Ok::<_, anyhow::Error>(message)
            }
            .await;
            let _ = tx.send(Input::Emit(Event::MediaProgress { chat: chat.clone(), id: id.clone(), done: -1, total: 0 }));
            let _ = tx.send(match result {
                Ok(message) => Input::Uploaded { chat, id, message: Box::new(message) },
                Err(e) => Input::UploadFailed { chat, id, error: format!("{e:#}") },
            });
        });
        self.upload_tasks.insert(task_id, task.abort_handle());
    }

    fn send_done(&mut self, chat: String, id: String, error: Option<String>) {
        self.in_flight.remove(&id);
        let Some(error) = error else { return };
        self.awaiting_ack.remove(&id);
        let attempts = self.attempts.entry(id.clone()).or_insert(0);
        *attempts += 1;
        log::warn!("send failed (attempt {attempts}): {error}");
        if *attempts < MAX_SEND_ATTEMPTS {
            // Stays pending. Offline: the next connection flushes it.
            // Online: retry after a short, growing delay.
            if self.connected {
                let delay = Duration::from_secs(3 * u64::from(*attempts));
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    tokio::time::sleep(delay).await;
                    let _ = tx.send(Input::FlushOutbox);
                });
            }
            return;
        }
        self.attempts.remove(&id);
        if self.store.batch(|b| b.advance_status(&chat, &id, status::FAILED)).unwrap_or(false) {
            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
            self.emit(Event::ChatsChanged);
        }
        self.emit(Event::Error(format!("Message not sent: {error}")));
    }
}

/// Checks the archive's invariants once per start, off the UI thread, and
/// logs counts only. A violation means a sync bug to fix, not user error.
fn spawn_integrity_check(archive: PathBuf, key: StoreKey) {
    let spawned = std::thread::Builder::new().name("tz-integrity".into()).spawn(move || {
        let started = std::time::Instant::now();
        match Reader::open(&archive, &key).and_then(|r| r.integrity()) {
            Ok(i) if i.violations() == 0 => log::info!("archive integrity ok in {:?}: {i:?}", started.elapsed()),
            Ok(i) => log::warn!("archive integrity: {} violations: {i:?}", i.violations()),
            Err(e) => log::warn!("archive integrity check failed: {e:#}"),
        }
    });
    if let Err(e) = spawned {
        log::warn!("could not start integrity check: {e}");
    }
}

/// Directory layout: `<base>/accounts/<id>/`.
/// In an account's folder after logout: wipe the folder on the next start.
pub const WIPE_MARKER: &str = "logged-out";

/// Removes an account's data if it logged out. Call before opening it.
pub fn wipe_if_logged_out(dirs: &AccountDirs) -> std::io::Result<bool> {
    if !dirs.root.join(WIPE_MARKER).exists() {
        return Ok(false);
    }
    std::fs::remove_dir_all(&dirs.root)?;
    Ok(true)
}

pub fn account_dirs(base: &Path, id: u32) -> AccountDirs {
    AccountDirs { root: base.join("accounts").join(id.to_string()) }
}

/// Runs one group request against the server.
async fn run_group_op(
    client: &Arc<whatsapp_rust::Client>,
    chat: String,
    jid: Option<Jid>,
    op: GroupOp,
) -> (String, GroupOutcome) {
    use whatsapp_rust::features::{
        GroupCreateOptions, GroupDescription, GroupParticipantOptions, GroupSubject, MemberAddMode,
        MembershipApprovalMode, PreviousDescription,
    };
    let fail = |chat: String, what: &str, e: String| (chat, GroupOutcome::Failed(format!("Could not {what}: {e}")));
    let parse = |ids: &[String]| -> Vec<Jid> { ids.iter().filter_map(|j| j.parse().ok()).collect() };
    let groups = client.groups();
    match op {
        GroupOp::Create { name, members } => {
            let participants = parse(&members).into_iter().map(GroupParticipantOptions::new).collect();
            let options = GroupCreateOptions::builder().subject(name.clone()).participants(participants).build();
            match groups.create_group(options).await {
                Ok(created) => (created.metadata.id.to_non_ad_string(), GroupOutcome::Created { name }),
                Err(e) => fail(chat, "create the group", e.to_string()),
            }
        }
        GroupOp::JoinInvite { group, code, expiration, admin } => {
            let (Ok(group_jid), Ok(admin_jid)) = (group.parse::<Jid>(), admin.parse::<Jid>()) else {
                return fail(chat, "join the group", "bad invitation".into());
            };
            match groups.join_with_invite_v4(group_jid, &code, expiration, admin_jid).await {
                Ok(joined) => {
                    let outcome = match &joined {
                        whatsapp_rust::features::JoinGroupResult::Joined(_) => GroupOutcome::Joined,
                        whatsapp_rust::features::JoinGroupResult::PendingApproval(_) => {
                            GroupOutcome::Failed("Request sent. An admin must approve it.".into())
                        }
                    };
                    (joined.group_jid().to_non_ad_string(), outcome)
                }
                Err(e) => fail(chat, "join the group", e.to_string()),
            }
        }
        GroupOp::Join(link) => match groups.join_with_invite_code(&link).await {
            Ok(joined) => {
                let outcome = match &joined {
                    whatsapp_rust::features::JoinGroupResult::Joined(_) => GroupOutcome::Joined,
                    whatsapp_rust::features::JoinGroupResult::PendingApproval(_) => {
                        GroupOutcome::Failed("Request sent. An admin must approve it.".into())
                    }
                };
                (joined.group_jid().to_non_ad_string(), outcome)
            }
            Err(e) => fail(chat, "join the group", e.to_string()),
        },
        op => {
            let Some(jid) = jid else {
                return fail(chat, "change the group", "bad group id".into());
            };
            let result: Result<GroupOutcome, String> = async {
                let err = |e: whatsapp_rust::features::GroupError| e.to_string();
                Ok(match op {
                    GroupOp::Subject(subject) => {
                        let subject = GroupSubject::new(subject).map_err(|e| e.to_string())?;
                        groups.set_subject(jid.clone(), subject).await.map_err(err)?;
                        GroupOutcome::Changed
                    }
                    GroupOp::Description(text) => {
                        let text = (!text.trim().is_empty())
                            .then(|| GroupDescription::new(text))
                            .transpose()
                            .map_err(|e| e.to_string())?;
                        groups.set_description(jid.clone(), text, PreviousDescription::Resolve).await.map_err(err)?;
                        GroupOutcome::Changed
                    }
                    GroupOp::Setting { setting, on } => {
                        match setting {
                            group_setting::LOCKED => groups.set_locked(jid.clone(), on).await,
                            group_setting::ANNOUNCE => groups.set_announce(jid.clone(), on).await,
                            group_setting::APPROVAL => {
                                let mode = if on { MembershipApprovalMode::On } else { MembershipApprovalMode::Off };
                                groups.set_membership_approval(jid.clone(), mode).await
                            }
                            _ => {
                                let mode = if on { MemberAddMode::AllMemberAdd } else { MemberAddMode::AdminAdd };
                                groups.set_member_add_mode(jid.clone(), mode).await
                            }
                        }
                        .map_err(err)?;
                        GroupOutcome::Changed
                    }
                    GroupOp::Requests | GroupOp::AnswerRequests { .. } => {
                        if let GroupOp::AnswerRequests { members, approve } = &op {
                            let members = parse(members);
                            if *approve {
                                groups.approve_membership_requests(jid.clone(), &members).await.map_err(err)?;
                            } else {
                                groups.reject_membership_requests(jid.clone(), &members).await.map_err(err)?;
                            }
                        }
                        let requests = groups.get_membership_requests(jid.clone()).await.map_err(err)?;
                        GroupOutcome::Requests(
                            requests
                                .into_iter()
                                .map(|r| (r.jid.to_non_ad_string(), r.request_time.unwrap_or(0) as i64))
                                .collect(),
                        )
                    }
                    GroupOp::Invite { reset } => {
                        let code = groups.get_invite_link(jid.clone(), reset).await.map_err(err)?;
                        let link = if code.starts_with("http") {
                            code
                        } else {
                            format!("https://chat.whatsapp.com/{code}")
                        };
                        GroupOutcome::Invite(link)
                    }
                    GroupOp::Leave => {
                        groups.leave(jid.clone()).await.map_err(err)?;
                        GroupOutcome::Changed
                    }
                    GroupOp::Photo(jpeg) => {
                        if jpeg.is_empty() {
                            groups.remove_profile_picture(jid.clone()).await.map_err(err)?;
                        } else {
                            groups.set_profile_picture(jid.clone(), jpeg).await.map_err(err)?;
                        }
                        GroupOutcome::Picture
                    }
                    GroupOp::Members { members, change } => {
                        let wanted = parse(&members);
                        // Members are named as the group addresses them (a
                        // privacy id in LID groups): look them up.
                        let targets = if change == MemberChange::Add {
                            wanted
                        } else {
                            let meta = groups.fetch_metadata(&jid).await.map_err(err)?;
                            wanted
                                .iter()
                                .map(|w| {
                                    meta.participants
                                        .iter()
                                        .find(|p| {
                                            p.jid.user == w.user
                                                || p.phone_number.as_ref().is_some_and(|pn| pn.user == w.user)
                                                || p.lid.as_ref().is_some_and(|l| l.user == w.user)
                                        })
                                        .map_or_else(|| w.clone(), |p| p.jid.clone())
                                })
                                .collect()
                        };
                        let responses = match change {
                            MemberChange::Add => groups.add_participants(jid.clone(), &targets).await,
                            MemberChange::Remove => groups.remove_participants(jid.clone(), &targets).await,
                            MemberChange::Promote => groups.promote_participants(jid.clone(), &targets).await,
                            MemberChange::Demote => groups.demote_participants(jid.clone(), &targets).await,
                        }
                        .map_err(err)?;
                        let failed = responses
                            .iter()
                            .filter(|r| !r.is_ok())
                            .map(|r| {
                                let who = r.phone_number.as_ref().unwrap_or(&r.jid).to_non_ad_string();
                                (who, r.error.clone().unwrap_or_default())
                            })
                            .collect();
                        GroupOutcome::Members { change, failed }
                    }
                    GroupOp::Create { .. } | GroupOp::Join(_) | GroupOp::JoinInvite { .. } => unreachable!(),
                })
            }
            .await;
            match result {
                Ok(outcome) => (chat, outcome),
                Err(e) => fail(chat, "change the group", e),
            }
        }
    }
}
