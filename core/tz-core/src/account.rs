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

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::mpsc;
use std::time::{Duration, Instant, SystemTime};

use anyhow::{Context, Result, anyhow, bail};
use whatsapp_rust::prelude::*;
use whatsapp_rust::wacore::history_sync::HistorySyncStream;
use whatsapp_rust::wacore::iq::{spec::IqSpec, usync::{UserInfo, UserInfoSpec}};
use whatsapp_rust::wacore::request::{InfoQuery, RequestUtils};
use whatsapp_rust::wacore::store::DevicePropsOverride;
use whatsapp_rust::waproto::whatsapp as wa;
use whatsapp_rust::wacore::types::presence::{ChatActivity, PresenceStatus, ReceiptType};
use whatsapp_rust::{EditRequest, MessageId, MessageRef, PresencePolicy, SendOptions, Server};
use whatsapp_rust::wacore_binary::{JidExt, NodeRef};

use crate::call_history;
use crate::actions::{self, Action};
use crate::content::{self, Classified};
use crate::inbox::{self, Inbox, MAX_HISTORY_DECOMPRESSED};
use crate::media::{self, MediaCache};
use crate::outgoing::Failure as SendFailure;
use crate::privacy::{self, Retention};
use crate::refresh::Refresh;
use crate::store::{self, NewMessage, Reader, Store, StoreKey, chat_kind, status};

const OLDER_BATCH: i32 = 50;
/// A profile picture is looked up again after a day (or when it changes).
const PICTURE_TTL_SECS: i64 = 24 * 3600;
const PICTURES_IN_FLIGHT: usize = 3;
/// Messages older than this when they arrive (an offline backlog) update
/// the chat but do not notify.
const NOTIFY_MAX_AGE_SECS: i64 = 10 * 60;
/// ZF6 caps. Sending is unchanged at 200 MB.
const MAX_SEND_BYTES: u64 = 200 * 1024 * 1024;
/// Downloads nobody clicked (arrival, prefetch, stickers).
const MAX_AUTO_DOWNLOAD_BYTES: u64 = 200 * 1024 * 1024;
/// The app's auto-download size limit for videos and files
/// (`window/auto_download.h` kSizeLimit): larger ones wait for a click.
const AUTO_DOWNLOAD_SIZE_LIMIT: u64 = 16 * 1024 * 1024;
/// A download the user asked for (it streams to disk, never into memory).
const MAX_MANUAL_DOWNLOAD_BYTES: u64 = 2 * 1024 * 1024 * 1024;
/// A transfer with no bytes for this long gives its slot back.
const DOWNLOAD_STALL: Duration = Duration::from_secs(60);
/// Arrival downloads remembered during catch-up (oldest dropped: they
/// download when viewed anyway).
const MAX_DEFERRED_DOWNLOADS: usize = 500;
/// Background (quiet) items waiting in `download_queue`.
const MAX_BACKGROUND_QUEUED: usize = 200;
/// Deferred arrivals refill the queue only up to here, leaving room for
/// sticker prefetch and sticker sounds.
const ARRIVAL_QUEUE_FILL: usize = 150;
/// Meta key: "1" once `media_unavailable` was re-evaluated (ZF6); cleared
/// by a relink so it runs again.
const MEDIA_RECHECK_MARKER: &str = "media_unavailable_recheck_v1";
/// Marks younger than this are kept by the recheck.
const MEDIA_RECHECK_MIN_AGE_SECS: i64 = 7 * 24 * 3600;
const MAX_CONCURRENT_DOWNLOADS: usize = 4;
const MAX_DOWNLOAD_RETRIES: usize = 3;
const DOWNLOAD_RETRY_BACKOFF_MS: [u64; MAX_DOWNLOAD_RETRIES] = [500, 1500, 3500];
/// History sync types (`HistorySync.HistorySyncType`) that do not carry
/// authoritative chat list metadata (pin, archive, mute, unread).
const SYNC_PUSH_NAME: i32 = 4;
/// Meta key: "1" when a new message unarchives its chat (synced setting).
const UNARCHIVE_CHATS: &str = "unarchive_chats";
const SYNC_NON_BLOCKING_DATA: i32 = 5;
const SYNC_ON_DEMAND: i32 = 6;
const SYNC_NO_HISTORY: i32 = 7;
const SYNC_RECENT_ON_DEMAND: i32 = 9;
/// A failed send is retried this many times (on reconnect, or after a delay
/// while connected) before the message shows as failed.
const MAX_SEND_ATTEMPTS: u32 = 3;
/// A new connection's follow-up work runs in this many parts, this far apart.
const CONNECT_STAGES: u8 = 3;
const CONNECT_STAGE_GAP: Duration = Duration::from_secs(2);
/// Chat-list presence: how many recent chats are watched, and how far apart
/// the subscriptions go out.
const PRESENCE_WATCH_CHATS: i64 = 10;
const PRESENCE_WATCH_GAP: Duration = Duration::from_millis(1500);
/// Waited past a temporary restriction's stated end before reconnecting.
const BAN_LIFT_MARGIN: Duration = Duration::from_secs(15);
/// How long one send may take before it is abandoned and retried. A first
/// send to a large group fetches keys for every member device, so cutting
/// it off early only fails the message.
const SEND_CEILING_DIRECT: Duration = Duration::from_secs(45);
const SEND_CEILING_GROUP: Duration = Duration::from_secs(150);
/// After the send went out: how long the server's ack may take.
const ACK_WAIT: Duration = Duration::from_secs(35);
/// A scheduled message this far past its time is held for the user to send
/// or delete, not sent late.
const SCHEDULED_MAX_LATE_SECS: i64 = 3600;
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

/// Why a lookup pass must end: asking again, or for fewer addresses at a
/// time, would only make it worse.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum LookupStop {
    /// The server refused for asking too much, with its own wait if it gave one.
    RateLimited(Option<Duration>),
    /// The connection is gone or doesn't answer.
    Connection,
}

/// `None` for an error about the request itself: a smaller batch may work.
fn lookup_stop(error: &whatsapp_rust::IqError) -> Option<LookupStop> {
    use whatsapp_rust::IqError as I;
    match error {
        I::ServerError { code, text, backoff, .. } if *code == 429 || text.contains("rate-overlimit") => {
            Some(LookupStop::RateLimited(backoff.map(|secs| Duration::from_secs(secs.into()))))
        }
        I::Timeout | I::NotConnected | I::Socket(_) | I::EncryptSend(_) | I::ClientState(_) | I::Disconnected(_)
        | I::InternalChannelClosed => Some(LookupStop::Connection),
        _ => None,
    }
}

/// Verification levels by address (`None`: no answer at all), and why the
/// pass must end, if it must.
async fn lookup_business_levels(client: &Client, jids: Vec<Jid>) -> (Option<HashMap<Jid, bool>>, Option<LookupStop>) {
    let jids: Vec<_> = jids.into_iter().filter(|jid| !jid.is_psa()).collect();
    if jids.is_empty() {
        return (Some(HashMap::new()), None);
    }
    let mut result = HashMap::new();
    let mut any_ok = false;
    for chunk in jids.chunks(50) {
        let sid = client.generate_message_id().into_string();
        match client.execute(BusinessVerificationSpec(UserInfoSpec::new(chunk.to_vec(), sid))).await {
            Ok(levels) => {
                any_ok = true;
                result.extend(levels);
            }
            Err(e) => {
                if let Some(stop) = lookup_stop(&e) {
                    // Half the levels would settle the rest wrongly.
                    return (None, Some(stop));
                }
            }
        }
    }
    (any_ok.then_some(result), None)
}

fn business_info<'a>(map: &'a HashMap<Jid, UserInfo>, jid: &Jid) -> Option<&'a UserInfo> {
    map.get(jid).or_else(|| map.values().find(|info| {
        info.pn_jid.as_ref() == Some(jid) || info.lid.as_ref() == Some(jid)
    }))
}

fn business_alternate<'a>(info: &'a UserInfo, jid: &Jid) -> Option<&'a Jid> {
    info.lid.as_ref().filter(|alt| *alt != jid)
        .or_else(|| info.pn_jid.as_ref().filter(|alt| *alt != jid))
}

/// How long a business whose verification level didn't come back waits
/// before it is asked again (instead of the usual week).
const BUSINESS_RETRY_SECS: i64 = 10 * 60;
/// Addresses one business pass asks about.
const BUSINESS_PASS_LIMIT: i64 = 300;
/// Meta key: when lookups may start again after a rate limit (unix seconds).
const BUSINESS_PAUSED_UNTIL: &str = "business_paused_until";

#[derive(Debug, PartialEq, Eq)]
enum BusinessCheck {
    /// The answer is final: stamp the chat as checked for a week.
    Done,
    /// A business, but its level is unknown: ask again soon.
    Retry,
    /// Nothing came back: leave it for the next pass.
    Unanswered,
}

/// Whether a lookup settled a chat's badge. A business (it has a verified
/// name) is only settled once its level is known; stamping it earlier
/// left fresh installs without badges for a week.
fn business_check_outcome(verified: Option<bool>, level_found: bool, answered: bool, is_business: bool) -> BusinessCheck {
    if verified == Some(true) || level_found {
        BusinessCheck::Done
    } else if !answered {
        BusinessCheck::Unanswered
    } else if is_business {
        BusinessCheck::Retry
    } else {
        BusinessCheck::Done
    }
}

fn merge_verification(first: Option<bool>, second: Option<bool>) -> Option<bool> {
    if first == Some(true) || second == Some(true) {
        Some(true)
    } else {
        first.or(second)
    }
}

/// ZF11: a short, id-free reason for a failed community join, shown on the
/// group's row and logged.
fn join_failure_reason(error: &str) -> &'static str {
    let e = error.to_ascii_lowercase();
    if e.contains("not-authorized") || e.contains("forbidden") || e.contains("401") || e.contains("403") {
        "not allowed"
    } else if e.contains("full") || e.contains("resource-limit") || e.contains("resource_limit") {
        "group is full"
    } else if e.contains("item-not-found") || e.contains("not found") || e.contains("404") || e.contains("gone") {
        "group no longer exists"
    } else if e.contains("timeout") || e.contains("timed out") || e.contains("disconnect") || e.contains("not connected") {
        "no connection, try again"
    } else {
        "try again later"
    }
}

/// ZF11: "group\tmembers\tapproval\tdescription" for the join preview.
fn community_preview_text(group: &str, meta: &whatsapp_rust::features::GroupMetadata) -> String {
    let members = meta.participants.len();
    let approval = u8::from(meta.membership_approval);
    let description = meta.description.as_deref().unwrap_or("");
    format!("{group}\t{members}\t{approval}\t{description}")
}

#[cfg(test)]
mod join_text_tests {
    use super::join_failure_reason;

    #[test]
    fn join_failure_reasons_never_carry_ids() {
        assert_eq!(join_failure_reason("iq error 403 forbidden for 120363000000000001@g.us"), "not allowed");
        assert_eq!(join_failure_reason("resource-limit"), "group is full");
        assert_eq!(join_failure_reason("item-not-found"), "group no longer exists");
        assert_eq!(join_failure_reason("request timed out"), "no connection, try again");
        let other = join_failure_reason("strange 5511999999999@s.whatsapp.net");
        assert_eq!(other, "try again later");
        assert!(!other.contains('@'));
    }
}

#[cfg(test)]
#[path = "bench.rs"]
mod bench;

#[cfg(test)]
#[path = "batch_tests.rs"]
mod batch_tests;

#[cfg(test)]
mod business_verification_tests {
    use super::*;
    use whatsapp_rust::NodeBuilder;

    #[test]
    fn only_conclusive_lookups_stamp_a_chat_for_a_week() {
        use BusinessCheck::*;
        // Verified, or the level came back: settled.
        assert_eq!(business_check_outcome(Some(true), false, true, true), Done);
        assert_eq!(business_check_outcome(Some(false), true, true, true), Done);
        // Not a business at all: settled.
        assert_eq!(business_check_outcome(None, false, true, false), Done);
        // A business whose level is missing: asked again soon.
        assert_eq!(business_check_outcome(None, false, true, true), Retry);
        assert_eq!(business_check_outcome(Some(false), false, true, true), Retry);
        // No answer: left for the next pass.
        assert_eq!(business_check_outcome(None, false, false, true), Unanswered);
    }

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
    PairError(String),
    Connecting,
    Connected,
    Disconnected,
    LoggedOut,
    Failed(String),
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum ProfileField {
    Name = 0,
    About = 1,
    Photo = 2,
}

/// What changed, for the UI to re-read.
#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    Link(LinkState),
    /// The chat list (order, previews, unread counts) changed.
    ChatsChanged,
    IdentityChanged { jid: String, alias: Option<String> },
    /// BIZ-01: a business's profile, as (label, value) rows to show.
    BusinessProfile { jid: String, rows: Vec<(String, String)> },
    /// Messages in `chat` were added or changed. Empty `ids` = reload the chat.
    MessagesChanged { chat: String, ids: Vec<String> },
    Typing { chat: String, sender: String, active: bool },
    /// A new message from someone else, in a chat that is not muted, worth
    /// a desktop notification (the UI decides whether to show it).
    Incoming { chat: String, id: String },
    /// Someone reacted to a message of ours (`id`; for an album its first
    /// photo), in a chat that is not muted: worth a notification too.
    Reaction { chat: String, id: String, sender: String, emoji: String },
    /// A locally sent message received its first server acknowledgement (`SENT`).
    OutgoingAck { chat: String, id: String, is_voice: bool },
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
    Profile { name: String, about: Option<String>, jid: String, revision: i64 },
    ProfileUpdated { field: ProfileField, value: String, error: Option<String> },
    /// Privacy settings as (category, value) wire names.
    Privacy(Vec<(String, String)>),
    SendActivity(bool),
    /// The call changed: `state` is incoming, calling, ringing, connecting,
    /// active, ended or missed; `since` (unix seconds) when it became active;
    /// `reason` says why it ended.
    /// `peer`: the person, or the group of a group call. `caller`: who
    /// started a group call. `participants`: the others in a group call.
    Call { id: String, peer: String, state: String, video: bool, muted: bool, since: i64, reason: String, media: CallVideo, caller: String, participants: Vec<String> },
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
    /// Downloading an attachment failed (`permanent`: server/phone no longer has it).
    MediaFailed { chat: String, id: String, permanent: bool },
    /// Background sync / resync progress (`kind`, `active`, `ok`, user-facing `text`).
    SyncStatus { kind: String, active: bool, ok: bool, text: String },
    /// An on-demand older-history request finished (or timed out).
    OlderHistoryFinished { chat: String, added: usize, remote_state: i64, timed_out: bool },
    /// A non-fatal problem worth showing.
    Error(String),
}

#[derive(Debug, Clone)]
pub enum Command {
    PublishStatus { text: String, color: u32, font: i32, media: Option<Box<OutgoingMedia>> },
    RevokeStatus { id: String },
    MuteStatus { sender: String, muted: bool },
    ReadStatus { id: String },
    ReactStatus { id: String, emoji: String },
    ReplyStatus { id: String, text: String },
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
    /// `mentions` as in SendText.
    Edit { chat: String, id: String, text: String, mentions: Vec<(String, String)> },
    /// Post a text in a channel we run. Answers with `SyncStatus { kind:
    /// "channel_post" }`: sent texts are not kept until the channel has them.
    PostToChannel { chat: String, text: String },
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
    CancelPairCode,
    /// Add a sticker (a message's, or a favorite's: FAVORITE_STICKERS and
    /// its hash) to our favorites, or remove it; synced to the phone.
    FavoriteSticker { chat: String, id: String, favorite: bool },
    /// Put a chat in WhatsApp's Favorites list, or take it out; synced to
    /// the phone.
    FavoriteChat { chat: String, favorite: bool },
    /// Read again everything the phone keeps in sync (pinned, muted and
    /// archived chats, stars, contacts' names, favorite stickers…).
    SyncWithPhone,
    /// Ask the phone for the history the original link never sent (manual,
    /// at most once a day). Answers with `SyncStatus { kind: "full_history" }`.
    RequestFullHistory,
    /// Report the full-history request's state (`SyncStatus "full_history"`).
    FullHistoryStatus,
    /// Download every chat's older messages, page by page (or stop).
    /// Answers with `SyncStatus { kind: "deep_history" }`.
    SetDeepHistory(bool),
    /// Report that download's state (`SyncStatus "deep_history"`).
    DeepHistoryStatus,
    /// Pin a chat on this computer only (beyond WhatsApp's 3 pins).
    LocalPin { chat: String, pinned: bool },
    /// One chat's privacy overrides (`store::chat_privacy` bits).
    SetChatPrivacy { chat: String, flags: i64 },
    /// The full-size profile photo of a person or group (FullPicture follows).
    FetchFullPicture { jid: String },
    /// Share a contact (`jid`, shown as `name`) as a contact card.
    SendContact { chat: String, jid: String, name: String },
    /// Share a place as a location message.
    SendLocation { chat: String, latitude: f64, longitude: f64, name: String, address: String },
    /// Create a poll; `multiple` lets voters pick several options.
    CreatePoll { chat: String, name: String, options: Vec<String>, multiple: bool },
    /// EVT-01: a WhatsApp event (start/end in Unix seconds, 0: none).
    CreateEvent { chat: String, event: NewEvent },
    /// Pin a message for `secs` (24 h, 7 or 30 days; 0 unpins).
    PinMessage { chat: String, id: String, secs: u32 },
    /// Keeps a disappearing message in the chat for everyone, or undoes it
    /// (online only).
    KeepMessage { chat: String, id: String, keep: bool },
    /// Saves (or renames) a contact on every device of the account, and in
    /// the phone's address book when asked; no name removes it (online only).
    SaveContact { jid: String, full_name: String, first_name: String, on_phone: bool },
    /// Save (or, when empty, drop) the chat's unsent text.
    SetDraft {
        chat: String,
        text: String,
        reply_to: Option<String>,
        suppressed_preview: Option<String>,
    },
    /// Is this phone number on WhatsApp? (NumberChecked follows.)
    CheckNumber { phone: String },
    /// Ask the server for a chat's details (ChatInfo follows).
    FetchChatInfo { chat: String },
    /// BIZ-01: description, category, address, hours, email, websites.
    FetchBusinessProfile { jid: String },
    /// A group request (online only): see `GroupOp`.
    Group { chat: String, op: GroupOp },
    /// GRP-01: join a group linked to a community we are in.
    JoinCommunityGroup { community: String, group: String },
    /// A group of a community you're not in: its members, approval mode
    /// and description, for the preview before joining.
    PreviewCommunityGroup { community: String, group: String },
    /// GRP-02: creates a community (with its announcements group).
    CreateCommunity { name: String },
    /// GRP-02 (community admins): a new group inside the community.
    CreateCommunityGroup { community: String, name: String },
    /// GRP-02: links a group we admin to a community, or unlinks it.
    LinkCommunityGroup { community: String, group: String, link: bool },
    /// SY S7: the Communities UI opened (refreshes when stale) or its
    /// Retry was pressed.
    RefreshCommunities,
    /// Adds or removes a WhatsApp label on a chat (synced to the phone).
    SetChatLabel { chat: String, label: String, on: bool },
    /// Block or unblock a contact (online only).
    Block { jid: String, blocked: bool },
    /// Report a chat (its newest incoming messages) or one message
    /// (`message` not empty) to WhatsApp.
    Report { chat: String, message: String },
    /// Our profile (Profile follows) and changes to it (online only).
    FetchProfile { revision: i64 },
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
    /// A photo's or video's sharper server thumbnail (MessagesChanged follows).
    DownloadThumb { chat: String, id: String },
    /// Send a photo (`kind::IMAGE`, already compressed by the UI) or a file
    /// (`kind::DOCUMENT`). Shown at once from the cache, uploaded, then sent.
    SendMedia(Box<OutgoingMedia>),
    /// Send a sticker seen in `from_chat` (message `from_id`) to `chat`:
    /// its cached file is uploaded afresh, so an expired original works too.
    SendSticker { chat: String, from_chat: String, from_id: String, reply_to: Option<String> },
    /// Send a copy of a stored message to other chats, marked forwarded.
    Forward { chat: String, id: String, to: Vec<String> },
    /// Forward multiple visual items as an album (up to 10 per album) to other chats.
    ForwardAlbum { chat: String, ids: Vec<String>, to: Vec<String> },
    Pin { chat: String, pinned: bool },
    /// `until`: unix seconds, -1 = always, 0 = unmute.
    Mute { chat: String, until: i64 },
    /// Uses the same expiry convention but only changes this archive.
    MuteLocally { chat: String, until: i64 },
    Archive { chat: String, archived: bool },
    /// Lock or unlock a chat (synced with the phone).
    Lock { chat: String, locked: bool },
    MarkRead { chat: String },
    /// Mark a chat unread (or read), synced to our other devices.
    MarkUnread { chat: String, unread: bool },
    /// Clear a chat's history, or delete the chat (synced).
    ClearChat { chat: String },
    DeleteChat { chat: String },
    SetComposing { chat: String, composing: bool },
    /// Ask the phone for messages older than the oldest stored one.
    LoadOlder { chat: String },
    /// Ask the phone for messages before a specific archived anchor (gap repair).
    ReloadHistory { chat: String, id: String, from_me: bool, ts: i64 },
    /// Enable or disable conservative background historical prefetch.
    SetBackgroundHistorySync(bool),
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
    SetSyncGroupReads(bool),
    SetArrivalDownloads(u32),
    PrefetchMedia { chat: String, ids: Vec<String> },
    CleanOldMedia,
    QuerySendActivity,
    CancelFailed { chat: String, id: String },
    /// Messages others delete for everyone (zapfastX): 0 removed, 1 kept
    /// and marked deleted, 2 kept but covered (the chat list hides them).
    SetKeepDeleted(u8),
    /// Keep statuses their sender deletes, shown marked deleted until they
    /// would have expired (zapfast-plus "anti-delete status").
    SetKeepDeletedStatus(bool),
    /// Follow this chat's online/last-seen state (the open chat).
    WatchPresence { chat: String },
    Shutdown,
}

pub trait EventSink: Send + Sync + 'static {
    fn emit(&self, account: u32, event: Event);
}

/// A WhatsApp event to create (EVT-01).
#[derive(Debug, Clone, Default)]
pub struct NewEvent {
    pub name: String,
    pub description: String,
    pub location: String,
    /// Unix seconds; 0: none.
    pub start: i64,
    pub end: i64,
    /// A video or voice call link in the event.
    pub call_link: String,
}

impl NewEvent {
    fn params(&self) -> whatsapp_rust::EventCreationParams {
        let text = |s: &str| Some(s.trim().to_owned()).filter(|s| !s.is_empty());
        let location = text(&self.location).map(|name| {
            let mut l = wa::message::LocationMessage::default();
            l.name = Some(name);
            l
        });
        whatsapp_rust::EventCreationParams::builder()
            .name(self.name.trim().to_owned())
            .maybe_description(text(&self.description))
            .maybe_start_time((self.start > 0).then_some(self.start))
            .maybe_end_time((self.end > self.start && self.end > 0).then_some(self.end))
            .maybe_join_link(text(&self.call_link))
            .maybe_location(location)
            .extra_guests_allowed(false)
            .build()
    }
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
    /// Of the caption, as in SendText.
    pub mentions: Vec<(String, String)>,
    pub reply_to: Option<String>,
    /// Photos and videos: "view once" (the recipient opens it once, on
    /// the phone).
    pub view_once: bool,
}

/// Meta key marking a queued photo or video as view once until the
/// server has it (then the row keeps no content, as received ones; the
/// viewer can still open ours, see `finish_view_once_send`).
fn view_once_key(id: &str) -> String {
    format!("view_once_send/{id}")
}

/// The view-once form of a photo or video, as phones send it.
fn wrap_view_once(mut message: wa::Message) -> wa::Message {
    if let Some(image) = message.image_message.as_option_mut() {
        image.view_once = Some(true);
    }
    if let Some(video) = message.video_message.as_option_mut() {
        video.view_once = Some(true);
    }
    let mut inner = wa::message::FutureProofMessage::default();
    inner.message = Some(message).into();
    let mut outer = wa::Message::default();
    outer.view_once_message_v2 = Some(inner).into();
    outer
}

struct QueuedMedia {
    id: String,
    kind: i64,
    text: Option<String>,
    raw: Vec<u8>,
    quoted: Option<(String, store::MessageInfo)>,
    album: Option<String>,
    view_once: bool,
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

/// Inbox records projected per archive transaction (ZapFast #839 uses the same).
const INBOX_BATCH: usize = 200;
/// Live events after the first one that join its archive transaction.
const LIVE_BATCH: usize = 500;
/// Longest an outer archive transaction stays open: the inbox writer, on
/// another connection to the same file, waits for it (busy_timeout 2 s).
const BATCH_WINDOW: Duration = Duration::from_millis(250);

/// What waits for an outer archive transaction to commit.
enum Held {
    Event(Event),
    Download { chat: String, id: String },
    PollVote { chat: String, poll_id: String, voter: Jid, enc_payload: Vec<u8>, enc_iv: Vec<u8>, ts_ms: i64, inbox_seq: Option<i64> },
}

/// One `ChatsChanged` and one `MessagesChanged` per chat, each where it first
/// appeared; everything else in order. Empty ids mean "reload the chat" and
/// absorb the rest.
fn merge_held(held: Vec<Held>) -> Vec<Held> {
    let mut out: Vec<Held> = Vec::with_capacity(held.len());
    let mut chats_changed = false;
    let mut slots: HashMap<String, usize> = HashMap::new();
    for action in held {
        match action {
            Held::Event(Event::ChatsChanged) => {
                if !std::mem::replace(&mut chats_changed, true) {
                    out.push(Held::Event(Event::ChatsChanged));
                }
            }
            Held::Event(Event::MessagesChanged { chat, ids }) => {
                if let Some(&slot) = slots.get(&chat) {
                    if let Held::Event(Event::MessagesChanged { ids: merged, .. }) = &mut out[slot] {
                        if ids.is_empty() {
                            merged.clear();
                        } else if !merged.is_empty() {
                            for id in ids {
                                if !merged.contains(&id) { merged.push(id); }
                            }
                        }
                    }
                } else {
                    slots.insert(chat.clone(), out.len());
                    out.push(Held::Event(Event::MessagesChanged { chat, ids }));
                }
            }
            other => out.push(other),
        }
    }
    out
}

/// Live events that join a batch. History chunks commit on their own and can
/// outlast the window; calls and connection changes are never held back.
fn batchable(event: &whatsapp_rust::types::events::Event) -> bool {
    use whatsapp_rust::types::events::Event as E;
    !matches!(event,
        E::HistorySync(_) | E::IncomingCall(_) | E::CallEndedElsewhere(_) | E::Connected(_) | E::Disconnected(_)
        | E::LoggedOut(_) | E::PairSuccess(_) | E::StreamReplaced(_) | E::OfflineSyncCompleted(_))
}

/// What a one-time app-state replay achieved (SY S1).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum ReplayVerdict {
    /// The collection synced (or the phone was asked to rebuild it): keep the marker.
    Done,
    /// Not synced, a later connection can finish it: leave the marker unset.
    Retry,
    /// The server refused the collection: give up, keep the marker, log it.
    Fatal,
}

/// Reads a replay's verdict from the SDK's per-collection report. A
/// snapshot MAC mismatch counts as done: the library asks the phone for its
/// copy and rebuilds from that.
fn replay_verdict(
    name: whatsapp_rust::WAPatchName,
    result: &std::result::Result<whatsapp_rust::AppStateResyncReport, String>,
) -> ReplayVerdict {
    match result {
        Ok(report) if report.synced.contains(&name) => ReplayVerdict::Done,
        Ok(report) if report.fatal.contains(&name) => ReplayVerdict::Fatal,
        Ok(_) => ReplayVerdict::Retry,
        Err(e) if e.contains("MAC mismatch") => ReplayVerdict::Done,
        Err(_) => ReplayVerdict::Retry,
    }
}

/// One business pass's answers (SY S5).
#[derive(Debug, Default, Clone)]
struct BusinessPass {
    names: Vec<(String, Option<String>, Option<bool>)>,
    usernames: Vec<(String, String)>,
    checked: Vec<String>,
    /// Businesses whose verification level didn't come back: asked again
    /// soon instead of in a week.
    retry: Vec<String>,
    /// Asked for in an answered chunk, but missing from the answer: asked
    /// again after a growing wait.
    missed: Vec<String>,
    /// LID↔PN pairs the lookups returned (`info.lid`/`info.pn_jid`).
    pairs: Vec<(Jid, Jid)>,
    /// Any chunk got an answer; false when the whole pass failed.
    answered: bool,
    /// The server refused the pass for asking too much (its own wait, or zero).
    rate_limited: Option<Duration>,
}

/// Where business lookups go: USync through the client in the app, a mock
/// in tests.
trait BusinessSource: Send + Sync {
    fn lookup(&self, jids: Vec<Jid>) -> std::pin::Pin<Box<dyn std::future::Future<Output = BusinessPass> + Send>>;
}

struct ClientBusiness(Arc<Client>);

impl BusinessSource for ClientBusiness {
    fn lookup(&self, jids: Vec<Jid>) -> std::pin::Pin<Box<dyn std::future::Future<Output = BusinessPass> + Send>> {
        let client = self.0.clone();
        Box::pin(async move {
            let mut names = Vec::new();
            let mut usernames = Vec::new();
            let mut checked = Vec::new();
            let mut retry = Vec::new();
            let mut missed = Vec::new();
                    let mut pairs = Vec::new();
                let mut answered = false;
                let mut stop = None;
                for chunk in jids.chunks(50) {
                    if stop.is_some() {
                        break;
                    }
                    let (primary, failed) = Worker::fetch_user_info_resilient(&client, chunk).await;
                    stop = failed;
                    if primary.is_empty() {
                        continue;
                    }
                    answered = true;
                    for jid in chunk {
                        if let Some(alt) = business_info(&primary, jid).and_then(|info| business_alternate(info, jid)) {
                            pairs.push((jid.to_non_ad(), alt.to_non_ad()));
                        }
                    }
                    let unresolved: Vec<_> = chunk.iter().filter(|jid| {
                        business_info(&primary, jid).is_none_or(|info| {
                            business_identity(info.verified_name.as_ref(), None).1 != Some(true)
                        })
                    }).collect();
                    let alternates: HashSet<_> = unresolved.iter().filter_map(|jid| {
                        business_info(&primary, jid).and_then(|info| business_alternate(info, jid)).cloned()
                    }).collect();
                    let alternate_info = if alternates.is_empty() || stop.is_some() {
                        Some(HashMap::new())
                    } else {
                        let addresses: Vec<_> = alternates.iter().cloned().collect();
                        let (map, failed) = Worker::fetch_user_info_resilient(&client, &addresses).await;
                        stop = failed;
                        Some(map)
                    };
                    let level_addresses = unresolved.into_iter().cloned().chain(alternates).collect::<HashSet<_>>();
                    let levels = if stop.is_some() {
                        None
                    } else {
                        let (levels, failed) = lookup_business_levels(&client, level_addresses.into_iter().collect()).await;
                        stop = failed;
                        levels
                    };
                    for jid in chunk {
                        let info = business_info(&primary, jid);
                        let alternate = info.and_then(|info| business_alternate(info, jid));
                        let other = alternate_info.as_ref().and_then(|map| business_info(map, alternate?));
                        let (mut name, mut verified) = (None, None);
                        // SY S5: an explicit level (low/high) beats a badge
                        // derived from the certificate.
                        let mut explicit: Option<bool> = None;
                        // Inspect primary even when business_error is set (matches profile lookup).
                        if let Some(info) = info {
                            let (candidate, badge) = business_identity(info.verified_name.as_ref(), None);
                            if info.business_error.is_none() || candidate.is_some() || badge.is_some() {
                                name = name.or(candidate);
                                verified = merge_verification(verified, badge);
                            }
                        }
                        if let Some(peer) = other.filter(|peer| peer.business_error.is_none()) {
                            let (candidate, badge) = business_identity(peer.verified_name.as_ref(), None);
                            name = name.or(candidate);
                            verified = merge_verification(verified, badge);
                        }
                        if let Some(levels) = &levels {
                            for address in std::iter::once(jid).chain(alternate) {
                                explicit = merge_verification(explicit, levels.get(&address.to_non_ad()).copied());
                            }
                        }
                        let verified = explicit.or(verified);
                        let has_name = name.is_some();
                        if has_name || verified.is_some() {
                            names.push((jid.to_non_ad_string(), name, verified));
                        }
                        if let Some(username) = info
                            .and_then(|i| i.username.as_deref())
                            .or_else(|| other.and_then(|o| o.username.as_deref()))
                            .map(str::trim)
                            .filter(|u| !u.is_empty())
                        {
                            usernames.push((jid.to_non_ad_string(), format!("@{username}")));
                        }
                        let level_found = levels.as_ref().is_some_and(|levels| {
                            std::iter::once(jid).chain(alternate).any(|a| levels.contains_key(&a.to_non_ad()))
                        });
                        let had_business_error = info.is_some_and(|i| i.business_error.is_some())
                            || other.is_some_and(|o| o.business_error.is_some());
                        match business_check_outcome(
                            verified,
                            level_found,
                            info.is_some() && levels.is_some() && !had_business_error,
                            has_name,
                        ) {
                            BusinessCheck::Done => checked.push(jid.to_non_ad_string()),
                            BusinessCheck::Retry => retry.push(jid.to_non_ad_string()),
                            // The server answered, but not about this address.
                            BusinessCheck::Unanswered if stop.is_none() && levels.is_some() => {
                                missed.push(jid.to_non_ad_string());
                            }
                            BusinessCheck::Unanswered => {}
                        }
                        log::debug!("business lookup {jid}: name={has_name} verified={verified:?} level={level_found}");
                    }
                }
            let rate_limited = match stop {
                Some(LookupStop::RateLimited(wait)) => Some(wait.unwrap_or_default()),
                _ => None,
            };
            BusinessPass { names, usernames, checked, retry, missed, pairs, answered, rate_limited }
        })
    }
}

/// Where LID→PN lookups go: the client's `get_lid_pn_entry` in the app, a
/// fake in tests.
trait LidSource: Send + Sync {
    fn lookup(&self, lid: Jid) -> std::pin::Pin<Box<dyn std::future::Future<Output = std::result::Result<Option<String>, String>> + Send>>;
}

struct ClientLids(Arc<Client>);

impl LidSource for ClientLids {
    fn lookup(&self, lid: Jid) -> std::pin::Pin<Box<dyn std::future::Future<Output = std::result::Result<Option<String>, String>> + Send>> {
        let client = self.0.clone();
        Box::pin(async move {
            client.get_lid_pn_entry(&lid).await
                .map(|entry| entry.map(|e| e.phone_number.to_string()))
                .map_err(|e| format!("{e:?}"))
        })
    }
}

/// A LID with no known phone number, waiting for its next lookup.
#[derive(Debug, Clone, Copy)]
struct LidRetry {
    attempts: usize,
    /// `None` once the backoff ran out: asked again on the next connection.
    next_at: Option<Instant>,
}

/// `replay_verdict`, or with `strict` only a `synced` report counts as
/// done: refusals, errors and MAC mismatches try again (SY S4).
fn replay_verdict_for(
    name: whatsapp_rust::WAPatchName,
    result: &std::result::Result<whatsapp_rust::AppStateResyncReport, String>,
    strict: bool,
) -> ReplayVerdict {
    if !strict {
        return replay_verdict(name, result);
    }
    if result.as_ref().is_ok_and(|report| report.synced.contains(&name)) {
        ReplayVerdict::Done
    } else {
        ReplayVerdict::Retry
    }
}

/// The Favorites list after adding or removing `chat`; None if nothing
/// changes. `raw` keeps the phone's own ids and order (`canonical` tells
/// which chat an id means), and a new favorite goes last as `wire`.
fn favorites_after(
    raw: &[String],
    canonical: impl Fn(&str) -> String,
    chat: &str,
    wire: &str,
    favorite: bool,
) -> Option<Vec<String>> {
    let listed = raw.iter().any(|id| canonical(id) == chat);
    if listed == favorite {
        return None;
    }
    let mut result = raw.to_vec();
    if favorite {
        result.push(wire.to_owned());
    } else {
        result.retain(|id| canonical(id) != chat);
    }
    Some(result)
}

/// How one profile-picture lookup ended, for the sync counters.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
enum PictureOutcome {
    /// Found and downloaded.
    Found,
    Unchanged,
    /// The contact has no picture.
    NotFound,
    /// Hidden from us by privacy.
    NotAuthorized,
    /// The lookup or the download failed: keep what we have, ask again.
    Failed,
}

/// One community from `list_participating`: (jid, name, subgroups), the
/// subgroups `None` when their lookup failed (SY S7).
#[derive(Debug, Clone)]
struct CommunityListing {
    jid: String,
    name: String,
    /// ZF10: from `fetch_participating_metadata`; None after the overview fallback.
    description: Option<String>,
    members: Option<i64>,
    groups: Option<Vec<(String, String, i64, Option<i64>)>>,
}

/// ZF10: a group's link facts as its metadata states them.
fn group_link_of(meta: &whatsapp_rust::features::GroupMetadata) -> store::GroupLink {
    store::GroupLink {
        group: meta.id.to_non_ad_string(),
        parent: meta.parent_group_jid.as_ref().map(Jid::to_non_ad_string),
        is_parent: meta.is_parent_group,
        announcements: meta.is_default_sub_group,
        subject: meta.subject.clone().filter(|s| !s.trim().is_empty()),
    }
}

/// ZF10: the other group named by a `<link>`/`<unlink>`/`<create>` notice.
fn notice_group(raw: &whatsapp_rust::wacore_binary::node::Node) -> Option<(String, Option<String>)> {
    let group = raw.get_optional_child("group")?;
    let mut attrs = group.attrs();
    let jid = attrs.optional_jid("jid")?;
    Some((jid.to_non_ad_string(), attrs.optional_string("subject").map(|s| s.to_string())))
}

/// Meta key and values the Communities UI reads (SY S7). Missing: never
/// listed yet, so the UI says "Loading…".
pub(crate) const COMMUNITIES_STATUS: &str = "communities_status";
pub(crate) const COMMUNITIES_LISTED: &str = "listed";
pub(crate) const COMMUNITIES_FAILED: &str = "failed";

/// Which lookup a picture takes (SY S6): community parents need the
/// Community route, there is no automatic fallback upstream.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum PictureRoute { Contact, Group, Community }

fn picture_route(is_group: bool, is_community_parent: bool) -> PictureRoute {
    match (is_group, is_community_parent) {
        (true, true) => PictureRoute::Community,
        (true, false) => PictureRoute::Group,
        _ => PictureRoute::Contact,
    }
}

/// Per-connection counts for the `scoped sync cycle` log line. Counts only:
/// never names, numbers or JIDs.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
struct SyncCounters {
    business_asked: usize,
    business_checked: usize,
    business_retry: usize,
    business_missed: usize,
    business_unanswered: usize,
    pictures: HashMap<PictureOutcome, usize>,
    pictures_stale: usize,
    communities_ok: usize,
    communities_failed: usize,
    lid_conflicts: usize,
    contact_syncs: usize,
}

impl SyncCounters {
    fn line(&self, unresolved_lid_chats: i64) -> String {
        let pic = |o| self.pictures.get(&o).copied().unwrap_or(0);
        format!(
            "unresolved lid chats={unresolved_lid_chats}, business asked={} checked={} retry={} missed={} unanswered={}, \
             pictures found={} unchanged={} none={} hidden={} failed={} stale={}, communities ok={} failed={}, lid conflicts={}, contact syncs={}",
            self.business_asked, self.business_checked, self.business_retry, self.business_missed, self.business_unanswered,
            pic(PictureOutcome::Found), pic(PictureOutcome::Unchanged), pic(PictureOutcome::NotFound),
            pic(PictureOutcome::NotAuthorized), pic(PictureOutcome::Failed), self.pictures_stale, self.communities_ok, self.communities_failed,
            self.lid_conflicts, self.contact_syncs,
        )
    }
}

enum Input {
    DrainDurable,
    /// Communities and their linked groups (GRP-01); `None` when the
    /// participating list itself failed.
    CommunitiesListed { epoch: u64, run: u64, list: Option<Vec<CommunityListing>> },
    CommunitiesRefresh,
    ChatLabelFailed { chat: String, label: String, on: bool },
    /// Accepted by the server: shown now.
    ContactSaved { jid: String, full_name: String, first_name: String },
    MessageKept { chat: String, id: String, keep: bool },
    EventAnswered { key: String, going: bool },
    CommunityChanged { text: String },
    /// Channels this account follows (CH-01, read-only).
    ChannelsListed(Vec<whatsapp_rust::features::NewsletterMetadata>),
    /// ZF10: link facts from group metadata, fetched under `link_gen`.
    GroupLinksFetched { epoch: u64, link_gen: u64, links: Vec<store::GroupLink> },
    /// SY S7 audit: listing followed channels failed on this connection.
    ChannelsListFailed { epoch: u64 },
    /// A page of one channel's posts, newest first or older than a cursor.
    ChannelMessages { chat: String, messages: Vec<whatsapp_rust::features::NewsletterMessage> },
    /// A phone re-upload that went unanswered: ask again (backoff).
    RetryDownload { chat: String, id: String },
    HistoryReplayFinished,
    OlderSent { request_id: String, result: std::result::Result<(), String> },
    /// The phone answered a history request with nothing in it.
    EmptyHistory(crate::inbox::EmptyHistory),
    /// A LID's phone number from the library's own mapping store (SY S2).
    LidResolved { epoch: u64, lid: String, result: std::result::Result<Option<String>, String> },
    /// The coalesced contact resync the phone asked for ended (SY S4).
    ContactSyncDone { epoch: u64, ok: bool },
    /// A one-time app-state replay ended: `key` is its meta marker.
    ReplayFinished { key: &'static str, verdict: ReplayVerdict },
    PhoneSyncFinished { generation: u64, ok: bool, synced: Vec<String> },
    /// The full-history request could not be sent.
    FullHistorySendFailed { id: String },
    PairCodeDone { generation: u64, result: Result<String, whatsapp_rust::pair_code::PairError> },
    LogoutFinished { confirmed: bool },
    StatusPublished { id: String, message: Box<wa::Message> },
    StatusRevoked { id: String },
    StatusMuteApplied { sender: String, muted: bool },
    /// Business identities returned by a contact lookup.
    BusinessNames(Vec<(String, Option<String>, Option<bool>)>),
    BusinessRefreshDone {
        epoch: u64,
        /// Chats looked up in this pass.
        asked: usize,
        /// More chats are due than one pass takes.
        more: bool,
        pass: BusinessPass,
    },
    Cmd(Command),
    Wa(Arc<whatsapp_rust::types::events::Event>),
    SendDone { chat: String, id: String, epoch: u64, result: Result<(), SendFailure> },
    BotReady(Result<(Arc<Client>, BotHandle), String>),
    Uploaded { chat: String, id: String, message: Box<wa::Message> },
    UploadFailed { chat: String, id: String, error: String },
    PictureFetched {
        epoch: u64, jid: String, pic_id: String, cache_name: String, profile_revision: u64, outcome: PictureOutcome,
        /// Seconds the server asked us to wait (a 429).
        backoff: Option<u32>,
    },
    ChatInfoFetched {
        chat: String,
        subject: Option<String>,
        about: String,
        /// Raw member JIDs (canonicalized by the worker) and roles.
        members: Vec<(Jid, i64)>,
        settings: i64,
    },
    /// LID↔PN pairs learned from group metadata.
    LidPairs(Vec<(Jid, Jid)>),
    /// A group request finished.
    GroupDone { chat: String, outcome: GroupOutcome },
    /// A picture changed: fetch it again.
    ProfilePhotoSaved { jid: String, pic_id: String, jpeg: Vec<u8> },
    FullPictureFetched { jid: String, pic_id: String, cache_name: String, unchanged: bool, profile_revision: u64 },
    /// A favorite sticker's download ended (cached or not; `gone`: the
    /// server no longer has the file).
    FavoriteDownloaded { name: String, gone: bool },
    /// The server did not take our Favorites list: read its copy again.
    FavoritesRefused,
    /// Our call has its handle (placed or answered), or could not start.
    CallStarted(Arc<whatsapp_rust::voip::CallHandle>),
    CallFailed(String),
    /// The call's phase moved on (Debug name of the engine's phase).
    CallPhase { id: String, phase: String },
    /// A group call's connected participants changed.
    CallRoster { id: String, participants: Vec<String> },
    /// Time to send scheduled messages that came due.
    ScheduledTick,
    /// A later part of the work a new connection starts (see `connect_stage`).
    ConnectStage { epoch: u64, stage: u8 },
    /// A temporary restriction's time is up: connecting may be tried again.
    BanLifted,
    /// The peer's video changed (`token`: they ask us to switch to video).
    PeerVideo { id: String, on: bool, token: Option<whatsapp_rust::voip::VideoUpgradeToken>, ended: bool },
    /// Turning our camera on or off failed.
    CallVideoFailed { id: String },
    /// Every group we are in, with its details: (id, subject, about, raw
    /// members and roles, settings).
    GroupInventory { epoch: u64, ids: Option<Vec<Jid>> },
    GroupsSynced { epoch: u64, completed: Vec<Jid>, groups: Vec<GroupSnapshot> },
    /// The server's blocklist (raw JIDs), or one change we made.
    Blocklist { epoch: u64, jids: Option<Vec<Jid>> },
    PrivacyFetched { epoch: u64, values: Option<Vec<(String, String)>> },
    PrivacyInvalidated { epoch: u64, receipts: Option<String> },
    BlockDone { jid: String, blocked: bool, error: Option<String> },
    ReportDone { sent: usize, error: Option<String> },
    /// The phone re-uploaded expired media: keep the new download path.
    MediaRefreshed { chat: String, id: String, raw: Vec<u8> },
    /// Throttled download progress for all consumers of `name`.
    DownloadProgress { name: String, done: i64, total: i64 },
    /// A media download finished (or failed).
    Downloaded { name: String, error: Option<DownloadError> },
    ThumbDownloaded { chat: String, id: String, name: String, error: Option<String> },
    /// An event produced off the worker thread, emitted in order.
    Emit(Event),
    /// Time to delete disappearing messages whose time is up.
    PurgeExpired,
    /// Send the next queued user action, if any.
    PumpActions,
    /// A poll vote opened: (chat, poll id, voter, option hashes, ms).
    PollVoteDecrypted { chat: String, poll_id: String, voter: String, options: Vec<Vec<u8>>, ts_ms: i64, inbox_seq: Option<i64> },
    /// A poll we created was sent: store it as our message.
    PollCreated { chat: String, id: String, raw: Vec<u8>, name: String },
    /// The server answered a queued user action.
    ActionDone { seq: i64, chat: String, target: String, action: Action, epoch: u64, error: Option<ActionFailure> },
    ReadPageDone { seq: i64, sender: Option<String>, through: i64, sent: bool, app_state_only: bool, epoch: u64 },
    /// The process was suspended (sleep/hibernate): the socket is likely dead.
    Resumed,
}

/// An error's kind for the log (no paths or long payloads).
fn short_error(e: &str) -> String {
    e.chars().take(120).collect()
}

/// Favorite stickers are addressed as (this, hash) where a message would be
/// (chat, id): to show, download and send them.
// Stored under its Telezap-era name; kept so saved favorites are found.
pub const FAVORITE_STICKERS: &str = "telezap:favorite-stickers";

/// A synced sticker's file hash (base64) as the media cache names it (hex).
fn sticker_hash_hex(filehash: &str) -> Option<String> {
    use base64::Engine as _;
    let bytes = base64::engine::general_purpose::STANDARD.decode(filehash).ok()?;
    (!bytes.is_empty()).then(|| bytes.iter().map(|b| format!("{b:02x}")).collect())
}

/// A 32-byte key or hash from a synced sticker action. Phones have sent it
/// raw, as base64 text or empty; anything that isn't 32 bytes once decoded is
/// dropped (the download then fails cleanly as "missing" instead of being
/// rejected on every connect).
fn sticker_key32(value: Option<Vec<u8>>) -> Option<Vec<u8>> {
    use base64::Engine as _;
    let value = value?;
    if value.len() == 32 {
        return Some(value);
    }
    let text = std::str::from_utf8(&value).ok()?.trim();
    // 64 hex digits are valid base64 too, so keep whichever reads as 32 bytes.
    [
        (text.len() == 64).then(|| hex_bytes(text)).flatten(),
        base64::engine::general_purpose::STANDARD.decode(text).ok(),
        base64::engine::general_purpose::URL_SAFE.decode(text).ok(),
    ]
    .into_iter()
    .flatten()
    .find(|decoded| decoded.len() == 32)
}

const FAVORITE_STICKERS_REPLAYED: &str = "favorite_stickers_replayed";
/// The Favorites list exactly as the phone last sent it (one id per line).
/// A write replaces the whole list, so its entries go back untouched.
const FAVORITES_RAW: &str = "favorites_raw_v1";
/// Set once that list was read in full: only then may it be written.
const FAVORITES_REPLAYED: &str = "favorites_raw_replayed_v1";
/// SY S4: the contact collection was replayed once for first names.
const CONTACTS_REPLAYED: &str = "contact_names_replayed_v1";

/// A synced favorite sticker may come with only its full `url`; the download
/// needs the path on WhatsApp's media host (other hosts are refused).
fn sticker_direct_path(direct_path: Option<String>, url: Option<&str>) -> Option<String> {
    direct_path.filter(|path| !path.is_empty()).or_else(|| {
        let rest = url?.strip_prefix("https://mmg.whatsapp.net")?;
        rest.starts_with('/').then(|| rest.to_owned())
    })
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
    /// A group call: `peer` is the group (or, ad hoc, the caller).
    group: bool,
    /// Who started it (for a group call; else the peer).
    caller: String,
    /// The others connected to a group call.
    participants: Vec<String>,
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

fn meta_lid_pairs(meta: &whatsapp_rust::features::GroupMetadata) -> Vec<(Jid, Jid)> {
    meta.participants
        .iter()
        .filter_map(|p| Some((p.jid.clone(), p.phone_number.clone()?)))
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
    /// CH-02: a new channel we own; `chat` is ignored, OpenChat follows.
    CreateChannel { name: String, description: String },
    /// CH-02 (admins): the channel's name and description.
    EditChannel { name: String, description: String },
    /// CH-02: stop following the channel (it leaves the list).
    UnfollowChannel,
    /// CH-02 (owner): delete the channel for everyone.
    DeleteChannel,
    /// CH-02: the channel's facts (ChatInfo follows).
    ChannelInfo,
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
    /// The chat is gone from the list (a channel unfollowed or deleted).
    Removed,
    /// A channel's facts, kept for its info and menu.
    Channel(ChannelFacts),
}

/// What a channel's info and menu show.
#[derive(Debug, Clone, Default)]
pub struct ChannelFacts {
    pub name: String,
    pub description: String,
    pub followers: u64,
    /// 2 owner, 1 admin, 0 follower, -1 not following.
    pub role: i64,
}

impl ChannelFacts {
    fn from_metadata(meta: &whatsapp_rust::features::NewsletterMetadata) -> Self {
        use whatsapp_rust::features::NewsletterRole as R;
        Self {
            name: meta.name.trim().to_owned(),
            description: meta.description.clone().unwrap_or_default().trim().to_owned(),
            followers: meta.subscriber_count,
            role: match meta.role {
                Some(R::Owner) => 2,
                Some(R::Admin) => 1,
                Some(R::Subscriber) => 0,
                _ => -1,
            },
        }
    }
}

/// Meta keys of a channel's facts (no schema change).
fn channel_meta_key(chat: &str) -> String {
    format!("channel_facts/{chat}")
}

/// Handle owned by the UI side.
pub struct Account {
    id: u32,
    tx: mpsc::Sender<Input>,
    archive: PathBuf,
    key: StoreKey,
    media: Arc<MediaCache>,
    active_downloads: Arc<Mutex<HashSet<String>>>,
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
        let session_lock = crate::session::lock(&config.dirs.root)?;
        anyhow::ensure!(!config.dirs.root.join(WIPE_MARKER).try_exists()?
            && !config.dirs.root.with_extension(WIPE_MARKER).try_exists()?,
            "logged-out account cleanup is pending");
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
        let active_downloads = Arc::new(Mutex::new(HashSet::new()));
        let worker_active_downloads = active_downloads.clone();
        let video = Arc::new(crate::video::VideoShared::default());
        let worker_video = video.clone();
        let key_for_inbox = key.clone_key();
        let thread = std::thread::Builder::new()
            .name(format!("tz-account-{id}"))
            .spawn(move || {
                log_panic_locations();
                let mut worker = Worker::new(config, store, runtime, sink, worker_tx, worker_media);
                worker.video = worker_video;
                worker.active_download_names = worker_active_downloads;
                // A panic must not leave a dead worker behind a client that
                // still acknowledges messages and a window that looks fine.
                let run = std::panic::AssertUnwindSafe(|| worker.run(rx, session_lock, key_for_inbox));
                if std::panic::catch_unwind(run).is_err() {
                    worker.halt_after_panic();
                }
            })?;
        Ok(Self { id, tx, archive, key, media, active_downloads, video, thread: Some(thread) })
    }

    pub fn active_download_names(&self) -> HashSet<String> {
        self.active_downloads.lock().unwrap().clone()
    }

    pub fn id(&self) -> u32 {
        self.id
    }

    pub fn send(&self, command: Command) {
        self.try_send(command);
    }

    pub fn try_send(&self, command: Command) -> bool {
        self.tx.send(Input::Cmd(command)).is_ok()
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
    inbox_wake: Arc<AtomicBool>,
    /// While an outer archive transaction is open: events and actions that
    /// wait for it to commit (see `begin_batch`).
    held: std::cell::RefCell<Option<Vec<Held>>>,
    replaying_history: bool,
    offline_drained: bool,
    /// App-state collections whose last sync failed (fatal or retryable);
    /// cleared as they resync, so the status can say recovery is complete.
    app_state_failures: std::collections::BTreeSet<String>,
    sync_report: Option<(bool, bool)>,
    expiry_alarm: Option<(i64, tokio::task::AbortHandle)>,
    /// LID user → PN user.
    lids: HashMap<String, String>,
    me_pn: Option<String>,
    me_lid: Option<String>,
    /// Our sent message id → chat, until the server acks it.
    awaiting_ack: HashMap<String, String>,
    ack_deadlines: HashMap<String, Instant>,
    send_backoff: HashMap<String, (String, Instant)>,
    connection_epoch: u64,
    terminal_link: Option<LinkState>,
    link_restricted_until: Option<Instant>,
    logout_requested: bool,
    pair_generation: Arc<AtomicU64>,
    pair_gate: Arc<tokio::sync::Mutex<()>>,
    pair_in_flight: bool,
    pair_code_visible: bool,
    pair_blocked_until: Option<Instant>,
    reachout_restricted: bool,
    /// Message ids whose `send` call has not returned yet.
    in_flight: HashSet<String>,
    /// Failed send attempts per message id (this run only).
    attempts: HashMap<String, u32>,
    /// Running media downloads keyed by cache_name.
    active_downloads: HashMap<String, ActiveDownload>,
    /// Bounded-concurrency queue of pending media downloads.
    download_queue: std::collections::VecDeque<QueuedDownload>,
    /// ZF6: arrival auto-downloads held until the offline backlog drained.
    deferred_downloads: std::collections::VecDeque<(String, String)>,
    /// Shared active cache names protected from media cleanup.
    active_download_names: Arc<Mutex<HashSet<String>>>,
    /// Running media uploads by message id.
    upload_tasks: HashMap<String, tokio::task::AbortHandle>,
    /// The queued user action being sent (its sequence number).
    action_in_flight: Option<i64>,
    action_ack: Option<ActionAck>,
    /// After a failure the queue waits before trying again.
    action_backoff_until: Option<Instant>,
    /// Chats read while offline: their receipts go out once connected.
    arrival_downloads: u32,
    /// The call in progress, if any.
    call: Option<ActiveCall>,
    /// Downloads started in the background (sticker prefetch): their
    /// failures are not shown.
    quiet_downloads: HashSet<String>,
    /// Server thumbnails: waiting, in flight (by cache name), and those that
    /// failed this run (the embedded thumbnail stays), with ok/failed counts.
    thumb_queue: VecDeque<(String, String)>,
    thumbs_active: HashSet<String>,
    thumbs_failed: HashSet<String>,
    /// Unanswered phone re-uploads per message, for the retry backoff.
    reupload_retries: HashMap<(String, String), usize>,
    /// When each channel's newest posts were last fetched.
    channel_refreshed: HashMap<String, Instant>,
    thumb_counts: (u32, u32),
    /// Last known presence per chat: (online, last seen). The server sends
    /// it once per subscription, so reopening a chat replays it from here.
    presence: HashMap<String, (bool, i64)>,
    /// When every group's details were last fetched (this run).
    group_refresh: Refresh,
    group_remaining: Option<Vec<Jid>>,
    privacy_refresh: Refresh,
    blocklist_refresh: Refresh,
    refresh_requests: u32,
    refresh_writes: u32,
    refresh_updates: u32,
    refresh_peak_group_bytes: usize,
    /// SY S1: counts for this connection's `scoped sync cycle` line.
    sync_counters: SyncCounters,
    /// One-time app-state replays already started on this connection.
    replays_attempted: HashSet<&'static str>,
    /// SY S2: LID lookups in flight, and LIDs without a known number.
    lid_source: Option<Arc<dyn LidSource>>,
    lid_in_flight: HashSet<String>,
    lid_unresolved: HashMap<String, LidRetry>,
    lid_unresolved_order: std::collections::VecDeque<String>,
    /// SY S4: the phone asked for a contact resync; one per 30 s window.
    contacts_refresh: Refresh,
    /// SY S7: one communities pass at a time, retried with backoff; `run`
    /// tags each pass so only the latest answer lands.
    communities_refresh: Refresh,
    communities_run: u64,
    communities_failures: u32,
    /// Scheduled messages left in the list this run: too late to send
    /// unasked, or their send failed.
    scheduled_held: HashSet<i64>,
    /// ZF10: bumped by every live link change; a metadata fetch or a
    /// communities pass started before it must not undo it.
    link_generation: u64,
    communities_pass_generation: u64,
    /// SY S7 audit: followed channels, retried with backoff on failure.
    channels_refresh: Refresh,
    channels_failures: u32,
    contact_sync_wanted: bool,
    /// This run linked a new device: its first sync carries first names.
    paired_this_run: bool,
    /// SY S5: one business pass in flight, coalesced like the other scopes.
    business_refresh: Refresh,
    /// Chats first seen this run that still need a lookup: they bypass the
    /// pass throttle.
    business_new: HashSet<String>,
    /// Failed or partly unanswered passes in a row (backoff).
    business_failures: u32,
    /// The user's download of every chat's older messages.
    deep: crate::deep_history::DeepSync,
    deep_reported: String,
    /// Groups whose info was opened: their nameless members are asked next.
    business_groups: Vec<String>,
    /// No business pass before this time (unix seconds): WhatsApp refused one
    /// for asking too much. `business_rate_limits`: refusals in a row.
    business_paused_until: i64,
    business_rate_limits: u32,
    /// The first business sync after a link isn't complete yet.
    business_initial_open: bool,
    business_source: Option<Arc<dyn BusinessSource>>,
    phone_sync_generation: u64,
    phone_sync_task: Option<tokio::task::AbortHandle>,
    connected: bool,
    /// The window has focus (see `Command::SetActive`).
    active: bool,
    /// The chat whose presence is followed.
    watched: Option<String>,
    /// Chat-list 1:1 JIDs already subscribed on the current connection.
    watched_presences: HashSet<String>,
    /// Set when the worker exits; background tasks poll it.
    stop: Arc<AtomicBool>,
    media: Arc<MediaCache>,
    video: Arc<crate::video::VideoShared>,
    /// Ids of our media messages being uploaded.
    uploading: HashSet<String>,
    history: crate::history::HistoryCoordinator,
    /// Profile pictures: waiting and in-flight lookups (a few at a time).
    picture_queue: std::collections::VecDeque<String>,
    picture_pending: HashSet<String>,
    pictures_in_flight: usize,
    /// SY S6: failed lookups waiting to be asked again: (attempts, when).
    picture_retry: HashMap<String, (usize, Instant)>,
    profile_photo_revision: u64,
    newsletter_picture_urls: HashMap<String, String>,
}

type GroupSnapshot = (String, Option<String>, String, Vec<(Jid, i64)>, i64);

struct ActionAck {
    chat: String,
    id: String,
    result: tokio::sync::oneshot::Sender<Result<(), SendFailure>>,
}

enum ActionFailure {
    Send(SendFailure),
    Other(String),
}

pub(crate) fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

fn local_group_reads(always_private: bool, receipts: Option<&str>, sync_when_off: bool) -> bool {
    always_private || (receipts == Some("none") && !sync_when_off)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum ReadPolicy {
    Local,
    AppState,
    Receipts,
}

fn cleanup_due(last: Option<i64>, now: i64) -> bool {
    last.is_none_or(|last| now < last || now - last >= 86_400)
}

fn arrival_download_allowed(mask: u32, kind: i64, group: bool) -> bool {
    let kind_bit = match kind {
        content::kind::IMAGE => 0,
        content::kind::VOICE => 1,
        _ => return false,
    };
    mask & (1 << (kind_bit + if group { 2 } else { 0 })) != 0
}

#[cfg(test)]
mod extras_tests {
    use super::*;

    #[test]
    fn explicitly_private_group_reads_always_win() {
        assert!(local_group_reads(true, Some("all"), true));
        assert!(local_group_reads(false, Some("none"), false));
        assert!(!local_group_reads(false, Some("none"), true));
        assert!(!local_group_reads(false, Some("all"), false));
        assert!(!local_group_reads(false, None, false));
    }

    #[test]
    fn arrival_downloads_follow_media_type_and_chat_scope() {
        assert!(arrival_download_allowed(0b1001, content::kind::IMAGE, false));
        assert!(arrival_download_allowed(0b1001, content::kind::VOICE, true));
        assert!(!arrival_download_allowed(0b1001, content::kind::VOICE, false));
        assert!(!arrival_download_allowed(0b1001, content::kind::IMAGE, true));
        assert!(!arrival_download_allowed(0b1111, content::kind::VIDEO, false));
    }

    #[test]
    fn automatic_cleanup_is_due_at_one_day() {
        assert!(cleanup_due(None, 100));
        assert!(!cleanup_due(Some(100), 86_499));
        assert!(cleanup_due(Some(100), 86_500));
        assert!(cleanup_due(Some(200), 100));
    }
}

fn status_user_jid(s: &str) -> Result<Jid> {
    let jid = s.parse::<Jid>()?;
    anyhow::ensure!(matches!(jid.server, Server::Pn | Server::Lid), "Invalid status recipient.");
    Ok(jid.to_non_ad_string().parse()?)
}

/// A business profile as the phone's business info shows it.
fn business_profile_rows(profile: &whatsapp_rust::wacore::iq::business::BusinessProfile) -> Vec<(String, String)> {
    use whatsapp_rust::wacore::iq::business::{BusinessHourMode as Mode, DayOfWeek as Day};
    let mut rows = Vec::new();
    let mut add = |label: &str, value: String| {
        let value = value.trim().to_owned();
        if !value.is_empty() {
            rows.push((label.to_owned(), value));
        }
    };
    add("Business description", profile.description.clone());
    add("Category", profile.categories.iter().map(|c| c.name.as_str()).filter(|n| !n.is_empty()).collect::<Vec<_>>().join(", "));
    add("Address", profile.address.clone().unwrap_or_default());
    let clock = |minutes: u32| format!("{:02}:{:02}", minutes / 60 % 24, minutes % 60);
    let mut hours: Vec<String> = Vec::new();
    for day in profile.business_hours.business_config.iter().flatten() {
        let name = match day.day_of_week {
            Day::Sunday => "Sun",
            Day::Monday => "Mon",
            Day::Tuesday => "Tue",
            Day::Wednesday => "Wed",
            Day::Thursday => "Thu",
            Day::Friday => "Fri",
            Day::Saturday => "Sat",
            #[allow(unreachable_patterns)]
            _ => continue,
        };
        let when = match (&day.mode, day.open_time, day.close_time) {
            (Mode::Open24H, ..) => "Open 24 hours".to_owned(),
            (Mode::AppointmentOnly, ..) => "By appointment".to_owned(),
            (_, Some(open), Some(close)) => format!("{} \u{2013} {}", clock(open), clock(close)),
            _ => "Closed".to_owned(),
        };
        // Two ranges of one day share a line.
        if let Some(last) = hours.last_mut().filter(|l| l.starts_with(name)) {
            last.push_str(&format!(", {when}"));
        } else {
            hours.push(format!("{name}: {when}"));
        }
    }
    add("Business hours", hours.join("\n"));
    add("Email", profile.email.clone().unwrap_or_default());
    add("Website", profile.website.join("\n"));
    rows
}

fn status_audience_mode(audience: &wa::sync_action_value::StatusPrivacyAction) -> Option<(whatsapp_rust::StatusPrivacySetting, &'static str)> {
    use wa::sync_action_value::status_privacy_action::StatusDistributionMode as Mode;
    use whatsapp_rust::StatusPrivacySetting as Privacy;
    let mode = audience.mode?;
    if audience.modes.iter().any(|other| *other != mode) {
        return None;
    }
    if mode == Mode::CONTACTS {
        Some((Privacy::Contacts, "My contacts"))
    } else if mode == Mode::DENY_LIST {
        Some((Privacy::DenyList, "My contacts except selected contacts"))
    } else if mode == Mode::ALLOW_LIST {
        Some((Privacy::AllowList, "Only selected contacts"))
    } else if mode == Mode::CUSTOM_LIST && audience.custom_lists.iter().any(|list| list.is_selected == Some(true)) {
        Some((Privacy::AllowList, "Selected custom lists"))
    } else {
        None
    }
}

fn chat_kind_of(jid: &Jid) -> i64 {
    if jid.is_status_broadcast() {
        return chat_kind::STATUS;
    }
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
    if info.kind == content::kind::VIEW_ONCE || info.expires_at.is_some() {
        return wa::Message::default();
    }
    use whatsapp_rust::waproto::protobuf::Message as _;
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
    if let Some(mut ctx) = message.message_context_info.as_option().cloned() {
        ctx.message_association = Default::default();
        message.message_context_info = ctx.into();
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

fn attach_album_association(message: &mut wa::Message, chat: &str, parent_id: &str) {
    use wa::message_association::AssociationType;
    let mut key = wa::MessageKey::default();
    key.remote_jid = Some(chat.to_owned());
    key.from_me = Some(true);
    key.id = Some(parent_id.to_owned());
    let mut association = wa::MessageAssociation::default();
    association.association_type = Some(AssociationType::MEDIA_ALBUM);
    association.parent_message_key = key.into();
    let mut context = message.message_context_info.as_option().cloned().unwrap_or_default();
    context.message_association = association.into();
    message.message_context_info = context.into();
}

struct TempDownloadGuard {
    path: PathBuf,
    keep: bool,
}

impl Drop for TempDownloadGuard {
    fn drop(&mut self) {
        if !self.keep {
            let _ = std::fs::remove_file(&self.path);
        }
    }
}

/// ZF6: the size cap of a download: what the user clicked may be large,
/// what downloads on its own is held to the auto-download limits.
fn download_cap(priority: bool) -> u64 {
    if priority { MAX_MANUAL_DOWNLOAD_BYTES } else { MAX_AUTO_DOWNLOAD_BYTES }
}

fn over_download_cap(size: u64, priority: bool) -> bool {
    size > download_cap(priority)
}

/// ZF6: the cap for media downloading on arrival: videos and files follow
/// the app's auto-download size limit, the rest the automatic cap.
fn arrival_download_cap(kind: i64) -> u64 {
    match kind {
        content::kind::VIDEO | content::kind::DOCUMENT => AUTO_DOWNLOAD_SIZE_LIMIT.min(MAX_AUTO_DOWNLOAD_BYTES),
        _ => MAX_AUTO_DOWNLOAD_BYTES,
    }
}

/// ZF6 (ZapFast's ceiling): even a moving transfer ends after
/// 120 s + size at 128 KiB/s.
fn download_ceiling(total: i64) -> Duration {
    Duration::from_secs(120 + total.max(0) as u64 / (128 * 1024))
}

/// Why a running download should stop, if it should: no bytes for
/// `DOWNLOAD_STALL` (not while the phone re-uploads), or past the ceiling.
fn download_verdict(elapsed: Duration, since_progress: Duration, paused: bool, total: i64) -> Option<&'static str> {
    if elapsed >= download_ceiling(total) {
        Some("download timed out")
    } else if !paused && since_progress >= DOWNLOAD_STALL {
        Some("download stalled (no data for a minute)")
    } else {
        None
    }
}

/// When a transfer last moved, in ms since it started; shared between the
/// writer and the watchdog. `paused` while waiting on the phone.
struct TransferClock {
    start: Instant,
    last_ms: std::sync::atomic::AtomicU64,
    paused: std::sync::atomic::AtomicBool,
}

impl TransferClock {
    fn new() -> Arc<Self> {
        Arc::new(Self {
            start: Instant::now(),
            last_ms: std::sync::atomic::AtomicU64::new(0),
            paused: std::sync::atomic::AtomicBool::new(false),
        })
    }

    fn touch(&self) {
        let ms = self.start.elapsed().as_millis() as u64;
        self.last_ms.store(ms, std::sync::atomic::Ordering::Relaxed);
    }

    fn pause(&self, paused: bool) {
        self.paused.store(paused, std::sync::atomic::Ordering::Relaxed);
        self.touch();
    }

    fn verdict(&self, total: i64) -> Option<&'static str> {
        let elapsed = self.start.elapsed();
        let last = Duration::from_millis(self.last_ms.load(std::sync::atomic::Ordering::Relaxed));
        download_verdict(elapsed, elapsed.saturating_sub(last), self.paused.load(std::sync::atomic::Ordering::Relaxed), total)
    }
}

/// Runs `transfer` until it ends or the clock says it stalled or ran too long.
async fn with_download_watchdog<T>(
    clock: Arc<TransferClock>,
    total: i64,
    transfer: impl std::future::Future<Output = Result<T>>,
) -> Result<T> {
    let watchdog = async {
        loop {
            tokio::time::sleep(Duration::from_secs(5)).await;
            if let Some(reason) = clock.verdict(total) {
                return reason;
            }
        }
    };
    tokio::select! {
        result = transfer => result,
        reason = watchdog => Err(anyhow!(reason)),
    }
}

/// The plaintext staging file (`.dlpart`): used when the size is unknown
/// or the message declared it wrongly.
struct StagingFile(std::io::BufWriter<std::fs::File>);

impl StagingFile {
    fn create(path: &std::path::Path) -> std::io::Result<Self> {
        let file = std::fs::File::options()
            .create(true)
            .write(true)
            .read(true)
            .truncate(true)
            .open(path)?;
        Ok(Self(std::io::BufWriter::with_capacity(64 * 1024, file)))
    }
}

impl std::io::Write for StagingFile {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        self.0.write(buf)
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.0.flush()
    }
}

impl std::io::Seek for StagingFile {
    fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
        self.0.seek(pos)
    }
}

impl whatsapp_rust::download::DownloadWriter for StagingFile {
    fn truncate(&mut self, len: u64) -> std::io::Result<()> {
        use std::io::Write as _;
        self.0.flush()?;
        self.0.get_ref().set_len(len)
    }
}

/// Wraps a download's sink: reports progress at most every 100 ms and
/// stamps the transfer clock on every write.
struct StreamingProgressWriter<W> {
    inner: W,
    len: u64,
    pos: u64,
    tx: mpsc::Sender<Input>,
    name: String,
    total: i64,
    last: Instant,
    clock: Arc<TransferClock>,
}

impl<W> StreamingProgressWriter<W> {
    fn new(inner: W, tx: mpsc::Sender<Input>, name: String, total: i64, clock: Arc<TransferClock>) -> Self {
        Self { inner, len: 0, pos: 0, tx, name, total, last: Instant::now(), clock }
    }
}

impl<W: std::io::Write> StreamingProgressWriter<W> {
    fn finish(mut self) -> std::io::Result<W> {
        self.inner.flush()?;
        Ok(self.inner)
    }
}

impl<W: std::io::Write> std::io::Write for StreamingProgressWriter<W> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let n = self.inner.write(buf)?;
        self.pos += n as u64;
        if self.pos > self.len {
            self.len = self.pos;
        }
        if n > 0 {
            self.clock.touch();
        }
        if self.last.elapsed() >= Duration::from_millis(100) {
            self.last = Instant::now();
            let _ = self.tx.send(Input::DownloadProgress {
                name: self.name.clone(),
                done: self.len as i64,
                total: self.total,
            });
        }
        Ok(n)
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.inner.flush()
    }
}

impl<W: std::io::Seek> std::io::Seek for StreamingProgressWriter<W> {
    fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
        let new_pos = self.inner.seek(pos)?;
        self.pos = new_pos;
        Ok(new_pos)
    }
}

impl<W: whatsapp_rust::download::DownloadWriter> whatsapp_rust::download::DownloadWriter for StreamingProgressWriter<W> {
    fn truncate(&mut self, len: u64) -> std::io::Result<()> {
        self.inner.truncate(len)?;
        self.len = len;
        if self.pos > len {
            self.pos = len;
        }
        Ok(())
    }
}

struct ActiveDownload {
    consumers: Vec<(String, String)>,
    abort: tokio::task::AbortHandle,
    last_done: i64,
    last_total: i64,
    /// Asked for by something on screen (not prefetch or stickers).
    priority: bool,
}

struct QueuedDownload {
    /// Largest size accepted (`download_cap`): raised when promoted.
    limit: u64,
    expires_at: Option<i64>,
    cache_name: String,
    chat: String,
    id: String,
    raw: Vec<u8>,
    audio: bool,
    from_me: bool,
    sender: String,
    total: i64,
    consumers: Vec<(String, String)>,
    priority: bool,
}

/// Worth another try after a pause: only network and host trouble. A
/// rejected reference goes to the phone instead; bad metadata, size policy
/// or a local write failure won't change by retrying.
fn is_transient_download_error(err: &whatsapp_rust::download::ClientDownloadError) -> bool {
    use whatsapp_rust::download::ClientDownloadError as E;
    matches!(err, E::HostsUnreachable(_) | E::NoHosts | E::NoHostsAfterRefresh(_))
}

/// The media servers answered, and refused with a server error: a file they
/// have lost or damaged looks like this too.
fn servers_refused(err: &whatsapp_rust::download::ClientDownloadError) -> bool {
    use whatsapp_rust::download::{ClientDownloadError as E, DownloadCause};
    match err {
        E::HostsUnreachable(cause) => match cause.as_ref() {
            DownloadCause::Status { status, .. } => (500..600).contains(&status.status),
            _ => false,
        },
        _ => false,
    }
}

/// Why a download ended without the file (MEDIA-01: typed, not read
/// back out of error text).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum FailKind {
    /// The phone no longer has the file: final until the user asks again.
    Gone,
    /// The phone did not answer (or could not re-upload yet): retried.
    PhoneSilent,
    Other,
}

#[derive(Debug)]
struct MediaFailure(FailKind, &'static str);

impl std::fmt::Display for MediaFailure {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.1)
    }
}

impl std::error::Error for MediaFailure {}

/// A finished download's failure: its kind and the text for the log.
#[derive(Debug, Clone)]
struct DownloadError {
    kind: FailKind,
    text: String,
}

impl DownloadError {
    fn other(text: impl Into<String>) -> Self {
        Self { kind: FailKind::Other, text: text.into() }
    }

    fn from_error(error: &anyhow::Error) -> Self {
        let kind = error.chain()
            .find_map(|cause| cause.downcast_ref::<MediaFailure>().map(|f| f.0))
            .unwrap_or(FailKind::Other);
        Self { kind, text: format!("{error:#}") }
    }
}

/// What a phone re-upload answer means for this download.
fn reupload_outcome(result: whatsapp_rust::features::MediaRetryResult) -> Result<String> {
    use whatsapp_rust::features::MediaRetryResult as R;
    match result {
        R::Success { direct_path, .. } => Ok(direct_path),
        // The only answer that is final: matched as permanent by "no longer has".
        R::NotFound => Err(MediaFailure(FailKind::Gone, "the phone no longer has this file (NotFound)").into()),
        R::GeneralError | R::DecryptionError => Err(anyhow::Error::new(MediaFailure(
            FailKind::PhoneSilent,
            "the phone could not re-upload this file; try again later",
        )).context(format!("{result:?}"))),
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
async fn run_action(client: &Client, chat: &str, target: &str, action: &Action) -> Result<(), String> {
    let jid: Jid = chat.parse().map_err(|e| format!("bad chat id: {e:?}"))?;
    let id = || target.parse::<MessageId>().map_err(|e| format!("bad message id: {e:?}"));
    // MessageRef borrows the sender, so each message action parses it here.
    let sender_jid = |sender: &Option<String>| sender.as_ref().and_then(|s| s.parse::<Jid>().ok());
    let actions = client.chat_actions();
    match action {
        Action::Edit { .. } => Err("an edit requires a tracked operation ID".into()),
        Action::SendAlbumHeader { images, videos } => {
            let mut album = wa::message::AlbumMessage::default();
            album.expected_image_count = Some(*images);
            album.expected_video_count = Some(*videos);
            let mut header = wa::Message::default();
            header.album_message = album.into();
            let message_id = id()?;
            let request = SendRequest::new(&jid, header)
                .with_options(SendOptions::default().with_message_id(message_id));
            client.send(request).await.map(|_| ()).map_err(|e| format!("{e}"))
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
        Action::Lock { locked, .. } => {
            if *locked { actions.lock_chat(&jid).await } else { actions.unlock_chat(&jid).await }.map_err(|e| format!("{e:?}"))
        }
        Action::MarkUnread { unread, newest, .. } => {
            let range = message_range_of(&jid, newest)?;
            actions.mark_chat_as_read(&jid, !*unread, range).await.map_err(|e| format!("{e:?}"))
        }
        Action::ReadReceipts { .. } => Err("read receipts require a durable page".into()),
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

async fn send_edit(client: &Client, chat: &str, target: &str, id: &str, text: &str, raw: Option<&[u8]>) -> Result<(), SendFailure> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let jid: Jid = chat.parse().map_err(|_| SendFailure::Rejected(None))?;
    let message_id = MessageId::new(target).map_err(|_| SendFailure::Rejected(None))?;
    let reference = MessageRef::new(&jid, message_id, None, true).map_err(|_| SendFailure::Rejected(None))?;
    let id = whatsapp_rust::StanzaId::new(id).map_err(|_| SendFailure::Rejected(None))?;
    let content = if let Some(raw) = raw {
        wa::Message::decode_from_slice(raw).map_err(|_| SendFailure::Rejected(None))?
    } else {
        let mut message = wa::Message::default();
        message.conversation = Some(text.to_owned());
        message
    };
    client.edit_message(EditRequest::new(reference, content)
        .with_options(whatsapp_rust::EditOptions::default().with_stanza_id(id)))
        .await.map(|_| ()).map_err(|error| SendFailure::send(&error))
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

fn build_text_message(
    wire_text: &str,
    quoted: Option<(&str, &crate::store::MessageInfo)>,
    reply_chat: Option<&str>,
    mentioned: Vec<String>,
    preview: Option<&content::LinkPreview>,
) -> wa::Message {
    if quoted.is_none() && mentioned.is_empty() && preview.is_none() {
        let mut message = wa::Message::default();
        message.conversation = Some(wire_text.to_owned());
        return message;
    }
    use whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
    let mut context = wa::ContextInfo::default();
    if let Some((target, info)) = quoted {
        context.stanza_id = Some(target.to_owned());
        context.participant = Some(info.sender.clone());
        context.quoted_message = quoted_message(info).into();
        // Quoted from another chat (WhatsApp's "reply privately").
        context.remote_jid = reply_chat.map(str::to_owned);
    }
    context.mentioned_jid = mentioned;
    let mut message = wa::Message::text_with_context(wire_text.to_owned(), context);
    if let (Some(p), Some(text)) = (preview, message.extended_text_message.as_option_mut()) {
        // The preview rides inline (no upload), as WhatsApp does for small images.
        text.matched_text = Some(p.url.clone());
        text.title = Some(p.title.clone());
        text.description = Some(p.description.clone());
        text.preview_type = Some(if p.thumbnail.is_empty() {
            wa::message::extended_text_message::PreviewType::NONE
        } else {
            text.jpeg_thumbnail = Some(p.thumbnail.clone());
            wa::message::extended_text_message::PreviewType::IMAGE
        });
    }
    message
}

#[cfg(test)]
mod sticker_key_tests {
    use super::*;

    #[test]
    fn synced_sticker_keys_are_normalized_to_32_bytes() {
        use base64::Engine as _;
        let raw = vec![0xab; 32];
        assert_eq!(sticker_key32(Some(raw.clone())), Some(raw.clone()));
        let b64 = base64::engine::general_purpose::STANDARD.encode(&raw);
        assert_eq!(b64.len(), 44);
        assert_eq!(sticker_key32(Some(b64.into_bytes())), Some(raw.clone()));
        let hex: String = raw.iter().map(|b| format!("{b:02x}")).collect();
        assert_eq!(sticker_key32(Some(hex.into_bytes())), Some(raw));
        assert_eq!(sticker_key32(Some(Vec::new())), None);
        assert_eq!(sticker_key32(Some(vec![1; 16])), None);
        assert_eq!(sticker_key32(None), None);
    }

    #[test]
    fn business_profiles_show_as_the_phone_shows_them() {
        use whatsapp_rust::wacore::iq::business::{BusinessHourMode as Mode, BusinessHoursConfig as Hours, BusinessProfile, DayOfWeek as Day};
        let mut profile = BusinessProfile::default();
        profile.description = " Bakery ".into();
        profile.address = Some(String::new());
        profile.email = Some("shop@example.org".into());
        profile.website = vec!["https://example.org".into()];
        profile.business_hours.business_config = Some(vec![
            Hours::with_hours(Day::Monday, Mode::SpecificHours, 8 * 60, 12 * 60),
            Hours::with_hours(Day::Monday, Mode::SpecificHours, 14 * 60, 18 * 60 + 30),
            Hours::new(Day::Sunday, Mode::Open24H),
        ]);
        let rows = business_profile_rows(&profile);
        let labels: Vec<&str> = rows.iter().map(|(l, _)| l.as_str()).collect();
        assert_eq!(labels, ["Business description", "Business hours", "Email", "Website"]);
        assert_eq!(rows[0].1, "Bakery");
        assert_eq!(rows[1].1, "Mon: 08:00 \u{2013} 12:00, 14:00 \u{2013} 18:30\nSun: Open 24 hours");
        assert!(business_profile_rows(&BusinessProfile::default()).is_empty());
    }

    #[test]
    fn new_events_send_only_what_was_filled_in() {
        let event = NewEvent {
            name: "  Launch ".into(),
            description: " ".into(),
            location: "Lab".into(),
            start: 1_900_000_000,
            end: 0,
            call_link: String::new(),
        };
        let params = event.params();
        assert_eq!(params.name, "Launch");
        assert_eq!(params.description, None);
        assert_eq!(params.start_time, Some(1_900_000_000));
        assert_eq!(params.end_time, None);
        assert_eq!(params.join_link, None);
        assert_eq!(params.location.as_ref().and_then(|l| l.name.as_deref()), Some("Lab"));
        let none = NewEvent { name: "x".into(), ..Default::default() }.params();
        assert_eq!((none.start_time, none.location.is_none()), (None, true));
    }

    #[test]
    fn view_once_sends_are_wrapped_as_phones_send_them() {
        let mut image = wa::message::ImageMessage::default();
        image.direct_path = Some("/p".into());
        let mut message = wa::Message::default();
        message.image_message = image.into();
        let wrapped = super::wrap_view_once(message);
        let inner = wrapped.view_once_message_v2.as_option().and_then(|w| w.message.as_option()).expect("wrapped");
        assert_eq!(inner.image_message.as_option().and_then(|i| i.view_once), Some(true));
        assert!(crate::privacy::phone_only(&wrapped), "never shown or uploaded again here");
        assert!(!crate::media::needs_upload(&wrapped));
    }

    #[test]
    fn favorite_sticker_direct_path_comes_from_the_media_host_url() {
        let url = "https://mmg.whatsapp.net/v/t62.15575-24/123_456.enc?ccb=11-4&oh=x";
        assert_eq!(sticker_direct_path(None, Some(url)).as_deref(), Some("/v/t62.15575-24/123_456.enc?ccb=11-4&oh=x"));
        assert_eq!(sticker_direct_path(Some("/kept".into()), Some(url)).as_deref(), Some("/kept"));
        assert_eq!(sticker_direct_path(Some(String::new()), Some(url)).as_deref(), Some("/v/t62.15575-24/123_456.enc?ccb=11-4&oh=x"));
        assert_eq!(sticker_direct_path(None, Some("https://evil.example/v/x")), None);
        assert_eq!(sticker_direct_path(None, None), None);
    }

    #[test]
    fn history_on_demand_request_uses_unix_seconds_not_milliseconds() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::waproto::whatsapp as wa;

        let db = tempfile::NamedTempFile::new().unwrap();
        let mut store = crate::store::Store::open(
            db.path(),
            &crate::store::StoreKey::from_bytes([7u8; 32]),
        ).unwrap();
        let chat = "15551234567@s.whatsapp.net";
        let realistic_ts_secs: i64 = 1_733_700_000;
        store.batch(|b| {
            b.ensure_chat(chat, crate::store::chat_kind::USER)?;
            b.upsert_message(&crate::store::NewMessage {
                chat,
                id: "ANCHOR1",
                sender: chat,
                from_me: false,
                ts: realistic_ts_secs,
                kind: crate::content::kind::TEXT,
                text: Some("oldest"),
                status: crate::store::status::NONE,
                raw: None,
                reply_id: None,
                reply_sender: None,
                reply_kind: 0,
                reply_text: None,
                forwarded: false,
            })?;
            Ok(())
        }).unwrap();

        let (id, from_me, anchor_ts) = store.oldest_message(chat).unwrap().unwrap();
        assert_eq!(id, "ANCHOR1");
        assert!(!from_me);
        // `oldest_msg_timestamp_ms` in WhatsApp's PDO proto expects Unix seconds
        // despite the `_ms` suffix (never `ts * 1000`).
        assert_eq!(anchor_ts, realistic_ts_secs);
        assert!(anchor_ts < 10_000_000_000, "anchor must be Unix seconds, not milliseconds");

        let mut req = wa::message::peer_data_operation_request_message::HistorySyncOnDemandRequest::default();
        req.chat_jid = Some(chat.to_owned());
        req.oldest_msg_id = Some(id);
        req.oldest_msg_from_me = Some(from_me);
        req.oldest_msg_timestamp_ms = Some(anchor_ts);
        req.on_demand_msg_count = Some(OLDER_BATCH);
        let encoded = req.encode_to_vec();
        let mut slice = encoded.as_slice();
        let decoded = wa::message::peer_data_operation_request_message::HistorySyncOnDemandRequest::decode(&mut slice).unwrap();
        assert_eq!(decoded.oldest_msg_timestamp_ms, Some(realistic_ts_secs));
    }

    #[test]
    fn only_transport_failures_are_retried_and_only_not_found_is_final() {
        use whatsapp_rust::features::MediaRetryResult as R;
        assert_eq!(reupload_outcome(R::Success { direct_path: "/p".into(), message_secret: None }).unwrap(), "/p");
        assert_eq!(DownloadError::from_error(&reupload_outcome(R::NotFound).unwrap_err()).kind, FailKind::Gone);
        for soft in [R::GeneralError, R::DecryptionError] {
            assert_eq!(DownloadError::from_error(&reupload_outcome(soft).unwrap_err()).kind, FailKind::PhoneSilent);
        }
        assert_eq!(DownloadError::from_error(&anyhow!("network timeout")).kind, FailKind::Other);
        assert!(is_transient_download_error(&whatsapp_rust::download::ClientDownloadError::NoHosts));
    }
}

#[cfg(test)]
mod text_preview_tests {
    use super::*;

    #[test]
    fn suppressed_preview_omits_metadata_while_keeping_url_text() {
        let url_text = "Check https://example.com/article";
        let plain = build_text_message(url_text, None, None, Vec::new(), None);
        assert_eq!(plain.conversation.as_deref(), Some(url_text));
        assert!(plain.extended_text_message.as_option().is_none());

        // Even with mentions/context, suppressing preview must omit matched_text/title/thumbnail.
        let with_mention = build_text_message(
            "@15551234567 https://example.com/article",
            None,
            None,
            vec!["15551234567@s.whatsapp.net".to_owned()],
            None,
        );
        let ext = with_mention.extended_text_message.as_option().expect("extended text");
        assert_eq!(ext.text.as_deref(), Some("@15551234567 https://example.com/article"));
        assert_eq!(ext.matched_text, None);
        assert_eq!(ext.title, None);
        assert_eq!(ext.description, None);
        assert_eq!(ext.jpeg_thumbnail, None);
    }

    #[test]
    fn enabled_preview_populates_extended_text_fields() {
        let preview = content::LinkPreview {
            url: "https://example.com/article".to_owned(),
            title: "Example Article".to_owned(),
            description: "Summary".to_owned(),
            thumbnail: vec![0xff, 0xd8, 0xff],
        };
        let msg = build_text_message("See https://example.com/article", None, None, Vec::new(), Some(&preview));
        let ext = msg.extended_text_message.as_option().expect("extended text");
        assert_eq!(ext.matched_text.as_deref(), Some("https://example.com/article"));
        assert_eq!(ext.title.as_deref(), Some("Example Article"));
        assert_eq!(ext.description.as_deref(), Some("Summary"));
        assert_eq!(ext.jpeg_thumbnail.as_deref(), Some([0xff, 0xd8, 0xff].as_slice()));
        assert_eq!(ext.preview_type, Some(wa::message::extended_text_message::PreviewType::IMAGE.into()));
    }

    /// Offline, the watchdog tick runs no SQLite statement: 60 ticks (five
    /// minutes of 5 s ticks) while disconnected leave the archive untouched.
    /// Before ZF4 each tick read the durable inbox three times.
    #[test]
    fn offline_ticks_run_no_store_queries() -> Result<()> {
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([7; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };
        struct Quiet;
        impl EventSink for Quiet {
            fn emit(&self, _: u32, _: Event) {}
        }
        let mut worker = Worker::new(config, store, runtime.handle().clone(), Arc::new(Quiet), mpsc::channel().0, media);
        assert!(!worker.connected);
        let before = worker.store.counters();

        for _ in 0..60 {
            worker.scheduled_tick();
        }

        let spent = worker.store.counters() - before;
        assert_eq!(spent.statements, 0, "offline ticks ran {spent:?}");
        assert_eq!(spent.commits, 0);
        Ok(())
    }

    /// The first moments after the start, before there is a protocol client:
    /// what is written and forwarded then waits in the outbox. It used to be
    /// refused, with the text already gone from the message field.
    #[test]
    fn sending_before_the_client_is_ready_is_queued() -> Result<()> {
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([7; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };
        struct Quiet;
        impl EventSink for Quiet {
            fn emit(&self, _: u32, _: Event) {}
        }
        let mut worker = Worker::new(config, store, runtime.handle().clone(), Arc::new(Quiet), mpsc::channel().0, media);
        assert!(worker.client.is_none());
        let ada = "15550000001@s.whatsapp.net";
        let grace = "15550000002@s.whatsapp.net";
        let text = |text: &str| Command::SendText {
            chat: ada.into(), text: text.into(), reply_to: None, mentions: Vec::new(), preview: None,
        };

        // Not linked to a phone: there is nobody to send it as.
        assert!(worker.command(text("Too early")).is_err());
        assert!(worker.store.outbox()?.is_empty());

        worker.me_pn = Some("15550000009@s.whatsapp.net".into());
        worker.command(text("First"))?;
        worker.command(text("Second"))?;
        let first = worker.store.outbox()?.remove(0);
        worker.command(Command::Forward { chat: ada.into(), id: first.id.clone(), to: vec![grace.into()] })?;

        let queued = worker.store.outbox()?;
        assert_eq!(
            queued.iter().map(|row| (row.chat.as_str(), row.text.as_deref())).collect::<Vec<_>>(),
            [(ada, Some("First")), (ada, Some("Second")), (grace, Some("First"))]);
        // The form that the client gives them, each one different.
        for row in &queued {
            assert!(row.id.len() == 22 && row.id.starts_with("3EB0"), "{}", row.id);
        }
        assert_eq!(queued.iter().map(|row| &row.id).collect::<HashSet<_>>().len(), 3);
        Ok(())
    }

    /// An edit is sent with its mentions (they used to become plain numbers),
    /// and names that start alike do not get mixed up.
    #[test]
    fn edits_keep_their_mentions() -> Result<()> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([7; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };
        #[derive(Default)]
        struct Posts(Mutex<Vec<String>>);
        impl EventSink for Posts {
            fn emit(&self, _: u32, event: Event) {
                if let Event::SyncStatus { kind, ok: false, text, .. } = event && kind == "channel_post" {
                    self.0.lock().unwrap().push(text);
                }
            }
        }
        let sink = Arc::new(Posts::default());
        let mut worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), mpsc::channel().0, media);
        worker.me_pn = Some("15550000009@s.whatsapp.net".into());
        worker.lids.insert("99887766554433".into(), "15550000001".into());
        worker.lids.insert("66554433221100".into(), "15550000003".into());
        let group = "120363000000000001@g.us";
        let who = |name: &str, jid: &str| (name.to_owned(), jid.to_owned());

        let mentions = vec![
            who("@Ada", "15550000002@s.whatsapp.net"),
            who("@Ada Lovelace", "15550000001@s.whatsapp.net"),
            who("@~Zoe", "88776655443322@lid"),
        ];
        let text = "@Ada Lovelace, @Ada and @~Zoe";
        let (wire, local, mentioned) = worker.format_mentions(group, text, &mentions);
        assert_eq!(wire, "@99887766554433, @15550000002 and @88776655443322");
        assert_eq!(local, "@15550000001, @15550000002 and @88776655443322");
        assert_eq!(mentioned, ["99887766554433@lid", "88776655443322@lid", "15550000002@s.whatsapp.net"]);

        // Sent with someone we have no name for, then edited.
        worker.command(Command::SendText {
            chat: group.into(), text: "@Ada Lovelace and @Someone".into(), reply_to: None, preview: None,
            mentions: vec![mentions[1].clone(), who("@Someone", "15550000003@s.whatsapp.net")],
        })?;
        let sent = worker.store.outbox()?.remove(0);
        assert_eq!(sent.text.as_deref(), Some("@15550000001 and @15550000003"));
        let edit = |text: &str| Command::Edit {
            chat: group.into(), id: sent.id.clone(), text: text.into(), mentions: vec![mentions[1].clone()],
        };
        worker.command(edit("@Ada Lovelace and @15550000003"))?;
        assert!(worker.store.next_action()?.is_none(), "nothing changed");
        worker.command(edit("@Ada Lovelace and @15550000003, hello"))?;
        let row = worker.store.next_action()?.expect("an edit is queued");
        let Some(Action::Edit { text, raw_edit: Some(raw), .. }) = Action::decode(&row.payload) else { panic!("an edit") };
        assert_eq!(text, "@15550000001 and @15550000003, hello");
        let message = wa::Message::decode_from_slice(&raw)?;
        assert_eq!(
            message.extended_text_message.as_option().and_then(|m| m.text.as_deref()),
            Some("@99887766554433 and @66554433221100, hello"));
        assert_eq!(content::mentioned(&message), ["99887766554433@lid", "66554433221100@lid"]);

        // A photo's caption: sent as plain text before.
        worker.command(Command::SendMedia(Box::new(OutgoingMedia {
            chat: group.into(), kind: content::kind::IMAGE, bytes: vec![1, 2, 3], file_name: "a.jpg".into(),
            mime: "image/jpeg".into(), width: 1, height: 1, thumbnail: Vec::new(), duration_secs: 0,
            waveform: Vec::new(), album: None, caption: " for @Ada Lovelace ".into(), mentions: vec![mentions[1].clone()],
            reply_to: None, view_once: false,
        })))?;
        let photo = worker.store.newest_message(group)?.expect("the photo").0;
        let info = worker.store.message_info(group, &photo)?.expect("the photo");
        assert_eq!(info.text.as_deref(), Some("for @15550000001"));
        let message = wa::Message::decode_from_slice(info.raw.as_deref().expect("its content"))?;
        assert_eq!(
            message.image_message.as_option().and_then(|m| m.caption.as_deref()),
            Some("for @99887766554433"));
        assert_eq!(content::mentioned(&message), ["99887766554433@lid"]);

        // A channel post is never kept as a message: not ours, then offline.
        let queued = worker.store.outbox()?.len();
        let channel = "120363000000000088@newsletter";
        let post = || Command::PostToChannel { chat: channel.into(), text: "News".into() };
        worker.command(post())?;
        worker.store.batch(|b| b.set_meta(&channel_meta_key(channel), "2\t10\tAbout"))?;
        worker.command(post())?;
        assert_eq!(*sink.0.lock().unwrap(), [
            "Only admins can post in this channel.", "Not connected. Post it again once you are online."]);
        assert_eq!(worker.store.outbox()?.len(), queued);
        Ok(())
    }

    /// Events added in whatsapp-rust 8d17998 are ignored: no UI event, no
    /// archive write, no error.
    #[test]
    fn new_sdk_events_are_ignored() -> Result<()> {
        use whatsapp_rust::types::events::{self as wa_events, Event as E};
        let runtime = tokio::runtime::Builder::new_current_thread().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([7; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };

        #[derive(Default)]
        struct Count(Mutex<usize>);
        impl EventSink for Count {
            fn emit(&self, _: u32, _: Event) {
                *self.0.lock().unwrap() += 1;
            }
        }
        let sink = Arc::new(Count::default());
        let mut worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), mpsc::channel().0, media);
        let before = worker.store.counters().commits;

        worker.protocol_event(&E::ScheduledMessagePosted(
            wa_events::ScheduledMessagePosted::builder().reveal_key_id("K".into()).status("SUCCESS".into()).build(),
        ))?;
        worker.protocol_event(&E::FullHistorySyncOnDemandResponse(
            wa_events::FullHistorySyncOnDemandResponse::builder().request_id("R".to_owned()).build(),
        ))?;

        assert_eq!(*sink.0.lock().unwrap(), 0);
        assert_eq!(worker.store.counters().commits, before);
        Ok(())
    }

    #[test]
    fn server_ack_emits_outgoing_ack_once_per_message() -> Result<()> {
        let runtime = tokio::runtime::Builder::new_current_thread().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([7; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };

        #[derive(Default)]
        struct AckLog(Mutex<Vec<(String, String, bool)>>);
        impl EventSink for AckLog {
            fn emit(&self, _: u32, event: Event) {
                if let Event::OutgoingAck { chat, id, is_voice } = event {
                    self.0.lock().unwrap().push((chat, id, is_voice));
                }
            }
        }
        let sink = Arc::new(AckLog::default());
        let mut worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), mpsc::channel().0, media);
        let chat = "15550001111@s.whatsapp.net";
        worker.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                chat,
                id: "MSG_TEXT",
                sender: "me@s.whatsapp.net",
                from_me: true,
                ts: 100,
                kind: content::kind::TEXT,
                text: Some("hello"),
                status: status::PENDING,
                ..Default::default()
            })?;
            b.upsert_message(&NewMessage {
                chat,
                id: "MSG_VOICE",
                sender: "me@s.whatsapp.net",
                from_me: true,
                ts: 101,
                kind: content::kind::VOICE,
                text: None,
                status: status::PENDING,
                ..Default::default()
            })?;
            Ok(())
        })?;
        worker.awaiting_ack.insert("MSG_TEXT".into(), chat.into());
        worker.awaiting_ack.insert("MSG_VOICE".into(), chat.into());

        worker.handle_server_ack(&whatsapp_rust::types::events::ServerAck::builder()
            .id("MSG_TEXT".to_owned()).from("255500@s.whatsapp.net".parse().unwrap()).build())?;
        assert!(worker.awaiting_ack.contains_key("MSG_TEXT"));
        worker.send_done(chat.into(), "MSG_TEXT".into(), 99, Err(SendFailure::Rejected(Some(479))));
        assert!(worker.awaiting_ack.contains_key("MSG_TEXT"));
        worker.handle_server_ack(&whatsapp_rust::types::events::ServerAck::builder()
            .id("MSG_TEXT".to_owned()).error("429".into()).build())?;
        assert!(worker.send_backoff.contains_key("MSG_TEXT"));
        let mut ack = |id: &str| worker.handle_server_ack(&whatsapp_rust::types::events::ServerAck::builder()
            .id(id.to_owned()).build());
        ack("MSG_TEXT")?;
        ack("MSG_TEXT")?; // duplicate ack must not emit again
        ack("MSG_VOICE")?;

        let log = sink.0.lock().unwrap().clone();
        assert_eq!(
            log,
            vec![
                (chat.to_owned(), "MSG_TEXT".to_owned(), false),
                (chat.to_owned(), "MSG_VOICE".to_owned(), true),
            ],
        );
        Ok(())
    }

    #[test]
    fn sdk_recovery_replaces_metadata_only_placeholders() -> Result<()> {
        use whatsapp_rust::types::events::{BatchOrigin, InboundMessage, MessageBatch, UndecryptableMessage, UnavailableType};
        use whatsapp_rust::wacore::types::{message::{MessageInfo, MessageSource}, wire_enums::DecryptFailMode};

        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let chat = "15550000002@s.whatsapp.net";
        let make_info = |id: &str| Arc::new(MessageInfo {
            source: MessageSource { chat: chat.parse().unwrap(), sender: chat.parse().unwrap(), ..Default::default() },
            id: id.into(), timestamp: whatsapp_rust::wacore::time::from_secs(now_secs()).unwrap(), ..Default::default()
        });
        for (id, unavailable, mode) in [("recover", UnavailableType::Unknown, DecryptFailMode::Show),
            ("protected", UnavailableType::ViewOnce, DecryptFailMode::Show), ("hidden", UnavailableType::Unknown, DecryptFailMode::Hide)] {
            worker.undecryptable(&UndecryptableMessage::builder().info(make_info(id)).is_unavailable(true)
                .unavailable_type(unavailable).decrypt_fail_mode(mode).build())?;
        }
        let pending = worker.store.message_info(chat, "recover")?.unwrap();
        assert_eq!(pending.kind, content::kind::RECOVERING);
        assert!(pending.raw.is_none());
        assert_eq!(worker.store.message_info(chat, "protected")?.unwrap().kind, content::kind::VIEW_ONCE);
        assert!(worker.store.message_info(chat, "hidden")?.is_none());
        let mut message = wa::Message::default();
        message.conversation = Some("recovered".into());
        let item = InboundMessage::builder().message(Arc::new(message)).info(make_info("recover")).build();
        worker.messages(&MessageBatch::builder().origin(BatchOrigin::Live).messages(Arc::from([item])).build())?;
        let recovered = worker.store.message_info(chat, "recover")?.unwrap();
        assert_eq!((recovered.kind, recovered.text.as_deref()), (content::kind::TEXT, Some("recovered")));
        Ok(())
    }

    #[test]
    fn media_download_failures_emit_structured_events_without_error_toasts() -> Result<()> {
        use whatsapp_rust::waproto::protobuf::Message as _;

        let (runtime, _dir, mut worker, sink) = feedback_worker()?;
        let chat = "chat1@s.whatsapp.net";
        let mut image = wa::message::ImageMessage::default();
        image.file_sha256 = Some(vec![3; 32]);
        let mut message = wa::Message::default();
        message.image_message = image.into();
        let raw = message.encode_to_vec();
        assert!(media::meta(&raw, chat, "OFFLINE").is_some());
        worker.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                chat,
                id: "OFFLINE",
                sender: chat,
                ts: 100,
                kind: content::kind::IMAGE,
                raw: Some(&raw),
                ..Default::default()
            })?;
            Ok(())
        })?;
        worker.command(Command::Download { chat: chat.into(), id: "MISSING".into() })?;
        worker.command(Command::Download { chat: chat.into(), id: "OFFLINE".into() })?;
        worker.quiet_downloads.insert("QUIET".into());
        worker.command(Command::Download { chat: chat.into(), id: "QUIET".into() })?;
        assert!(worker.quiet_downloads.is_empty());
        assert!(worker.active_downloads.is_empty());

        let seed = |w: &mut Worker, name: &str, id: &str| {
            let t = runtime.spawn(std::future::pending::<()>());
            w.active_downloads.insert(name.into(), ActiveDownload {
                consumers: vec![(chat.into(), id.into())],
                abort: t.abort_handle(),
                last_done: 0,
                last_total: 0,
                priority: false,
            });
        };
        seed(&mut worker, "obj1", "M1");
        worker.handle_downloaded("obj1".into(), Some(DownloadError::other("network timeout")));
        seed(&mut worker, "obj2", "M2");
        worker.handle_downloaded("obj2".into(), Some(DownloadError { kind: FailKind::Gone, text: "phone no longer has media".into() }));
        worker.quiet_downloads.insert("PREFETCH".into());
        seed(&mut worker, "obj3", "PREFETCH");
        worker.handle_downloaded("obj3".into(), Some(DownloadError::other("network timeout")));

        let events = sink.0.lock().unwrap();
        assert_eq!(events.len(), 10);
        // A quiet request that fails before starting still ends its progress
        // (no toast), so the bubble may ask again.
        assert!(matches!(&events[4], Event::MediaProgress { id, done: -1, .. } if id == "QUIET"));
        let loud: Vec<_> = events[..4].iter().chain(&events[5..9]).collect();
        for (pair, (expected, expired)) in loud.chunks_exact(2).zip([
            ("MISSING", false), ("OFFLINE", false), ("M1", false), ("M2", true),
        ]) {
            assert!(matches!(pair[0], Event::MediaProgress { chat: c, id, done: -1, .. } if c == chat && id == expected));
            assert!(matches!(pair[1], Event::MediaFailed { chat: c, id, permanent } if c == chat && id == expected && *permanent == expired));
        }
        assert!(matches!(&events[9], Event::MediaProgress { id, done: -1, .. } if id == "PREFETCH"));

        Ok(())
    }

    #[test]
    fn phone_sync_is_single_flight_and_ignores_stale_results() -> Result<()> {
        let (runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.command(Command::SyncWithPhone)?;
        assert!(matches!(
            sink.0.lock().unwrap().as_slice(),
            [Event::SyncStatus { kind, active: false, ok: false, .. }] if kind == "phone_sync"
        ));
        sink.0.lock().unwrap().clear();

        worker.phone_sync_generation = 2;
        let task = runtime.spawn(std::future::pending::<()>());
        worker.phone_sync_task = Some(task.abort_handle());
        worker.command(Command::SyncWithPhone)?;
        worker.finish_phone_sync(1, true);
        assert!(worker.phone_sync_task.is_some());
        assert!(sink.0.lock().unwrap().is_empty());

        worker.cancel_phone_sync();
        worker.finish_phone_sync(2, true);
        assert!(sink.0.lock().unwrap().is_empty());

        worker.phone_sync_generation = 3;
        let task = runtime.spawn(async {});
        worker.phone_sync_task = Some(task.abort_handle());
        worker.finish_phone_sync(3, true);
        worker.finish_phone_sync(3, true);
        assert!(worker.phone_sync_task.is_none());
        assert!(matches!(
            sink.0.lock().unwrap().as_slice(),
            [Event::SyncStatus { kind, active: false, ok: true, .. }, Event::ChatsChanged] if kind == "phone_sync"
        ));
        Ok(())
    }

    fn full_history_events(sink: &FeedbackLog) -> Vec<(bool, bool, String)> {
        sink.0.lock().unwrap().drain(..).filter_map(|e| match e {
            Event::SyncStatus { kind, active, ok, text } if kind == "full_history" => Some((active, ok, text)),
            _ => None,
        }).collect()
    }

    #[test]
    fn full_history_request_is_refused_offline_and_while_cooling_down() -> Result<()> {
        use crate::full_history as fh;
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.command(Command::RequestFullHistory)?;
        assert_eq!(full_history_events(&sink), [(false, false, "Not requested · offline".to_owned())]);
        assert_eq!(worker.store.meta(fh::REQUEST_ID)?, None);
        assert_eq!(worker.store.meta(fh::REQUESTED_AT)?, None);

        // Online, but asked an hour ago: refused, nothing changes.
        worker.connected = true;
        let earlier = (now_secs() - 3600).to_string();
        worker.store.batch(|b| {
            b.set_meta(fh::REQUESTED_AT, &earlier)?;
            b.set_meta(fh::STATE, fh::State::Accepted.as_str())
        })?;
        worker.command(Command::RequestFullHistory)?;
        assert_eq!(full_history_events(&sink), [(false, false, "Phone is sending history".to_owned())]);
        assert_eq!(worker.store.meta(fh::REQUEST_ID)?, None);
        assert_eq!(worker.store.meta(fh::REQUESTED_AT)?, Some(earlier));
        Ok(())
    }

    #[test]
    fn full_history_answer_correlates_by_id_and_times_out() -> Result<()> {
        use crate::full_history as fh;
        use whatsapp_rust::types::events::{Event as E, FullHistorySyncOnDemandResponse};
        use wa::message::peer_data_operation_request_response_message::peer_data_operation_result::FullHistorySyncOnDemandResponseCode as Code;
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        let now = now_secs();
        worker.store.batch(|b| {
            b.set_meta(fh::REQUEST_ID, "REQ1")?;
            b.set_meta(fh::REQUESTED_AT, &now.to_string())?;
            b.set_meta(fh::STATE, fh::State::Requested.as_str())
        })?;
        // A stale answer is ignored.
        let stale = FullHistorySyncOnDemandResponse::builder()
            .request_id("OLD".into()).response_code(Code::DeclinedSharingHistory).build();
        worker.protocol_event(&E::FullHistorySyncOnDemandResponse(stale))?;
        assert!(full_history_events(&sink).is_empty());
        assert_eq!(worker.store.meta(fh::REQUEST_ID)?.as_deref(), Some("REQ1"));
        // Not yet timed out.
        worker.expire_full_history(now + fh::TIMEOUT_SECS - 1)?;
        assert!(full_history_events(&sink).is_empty());

        let answer = FullHistorySyncOnDemandResponse::builder()
            .request_id("REQ1".into()).response_code(Code::RequestSuccess).build();
        worker.protocol_event(&E::FullHistorySyncOnDemandResponse(answer))?;
        assert_eq!(full_history_events(&sink), [(false, false, "Phone is sending history".to_owned())]);
        assert_eq!(worker.store.meta(fh::REQUEST_ID)?.as_deref(), Some(""));
        assert_eq!(worker.store.meta(fh::STATE)?.as_deref(), Some("accepted"));

        // A second request whose answer never comes is given up after 5 min,
        // and leaves no cooldown.
        worker.store.batch(|b| {
            b.set_meta(fh::REQUEST_ID, "REQ2")?;
            b.set_meta(fh::REQUESTED_AT, &(now - fh::TIMEOUT_SECS).to_string())?;
            b.set_meta(fh::STATE, fh::State::Requested.as_str())
        })?;
        worker.expire_full_history(now)?;
        assert_eq!(full_history_events(&sink), [(false, true, "Phone did not answer".to_owned())]);
        assert_eq!(worker.store.meta(fh::REQUEST_ID)?.as_deref(), Some(""));
        // The phone woke up later and answered it after all: accepted, once.
        worker.finish_full_history("REQ1", fh::State::Declined)?;
        assert!(full_history_events(&sink).is_empty(), "an older request's answer is stale");
        worker.finish_full_history("REQ2", fh::State::Accepted)?;
        assert_eq!(full_history_events(&sink), [(false, false, "Phone is sending history".to_owned())]);
        assert_eq!(worker.store.meta(fh::STATE)?.as_deref(), Some("accepted"));
        worker.finish_full_history("REQ2", fh::State::Declined)?;
        assert!(full_history_events(&sink).is_empty());
        Ok(())
    }

    #[test]
    fn group_notes_come_from_history_and_live_events_without_counting_as_messages() -> Result<()> {
        use whatsapp_rust::types::events::{Event as E, GroupUpdate};
        use whatsapp_rust::wacore::stanza::groups::GroupNotificationAction as G;
        use whatsapp_rust::waproto::protobuf::Message as _;
        let (_runtime, dir, mut worker, sink) = feedback_worker()?;
        let group = "120363000000000009@g.us";
        let (ana, bruno) = ("15550000001@s.whatsapp.net", "15550000002@s.whatsapp.net");
        let row = |id: &str, ts: u64, text: Option<&str>, stub: Option<(wa::web_message_info::StubType, Vec<String>)>| {
            let mut key = wa::MessageKey::default();
            key.id = Some(id.into());
            key.participant = Some(ana.into());
            let mut info = wa::WebMessageInfo::default();
            info.key = Some(key).into();
            info.message_timestamp = Some(ts);
            info.message = text.map(|text| {
                let mut message = wa::Message::default();
                message.conversation = Some(text.into());
                message
            }).into();
            if let Some((kind, params)) = stub {
                info.message_stub_type = Some(kind);
                info.message_stub_parameters = params;
            }
            let mut history = wa::HistorySyncMsg::default();
            history.message = Some(info).into();
            history
        };
        let mut conversation = wa::Conversation::default();
        conversation.id = group.into();
        conversation.messages = vec![
            row("HELLO", 2000, Some("hi"), None),
            row("ADDED", 1000, None, Some((wa::web_message_info::StubType::GROUP_PARTICIPANT_ADD, vec![bruno.into()]))),
            row("SECRET", 1500, None, Some((wa::web_message_info::StubType::CIPHERTEXT, Vec::new()))),
        ];
        let mut history = wa::HistorySync::default();
        history.sync_type = wa::history_sync::HistorySyncType::ON_DEMAND;
        history.conversations = vec![conversation];
        let mut encoder = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
        std::io::Write::write_all(&mut encoder, &history.encode_to_vec())?;
        let chunk = encoder.finish()?;
        worker.project_history(&chunk, None, None)?;
        worker.project_history(&chunk, None, None)?; // a repeat adds nothing

        let live = |id: &str, action: G| E::GroupUpdate(GroupUpdate::builder()
            .group_jid(group.parse().unwrap()).notification_id(id.into()).participant(ana.parse().unwrap())
            .timestamp(whatsapp_rust::wacore::time::Timestamp::from_secs(3000).unwrap()).is_lid_addressing_mode(false)
            .action(Box::new(action)).build());
        sink.0.lock().unwrap().clear();
        worker.protocol_event(&live("N1", G::Announce))?;
        worker.protocol_event(&live("N1", G::Announce))?; // redelivered
        let told = sink.0.lock().unwrap().iter().filter(|e| matches!(e, Event::MessagesChanged { .. })).count();
        assert_eq!(told, 1);

        let reader = Reader::open(&dir.path().join("archive.db"), &StoreKey::from_bytes([8; 32]))?;
        let ids = ["ADDED", "HELLO", "NOTICE-N1-0", "SECRET"].map(str::to_owned);
        let mut rows = reader.messages_by_id(group, &ids)?;
        rows.sort_by_key(|r| r.ts);
        let seen: Vec<_> = rows.iter().map(|r| (r.id.as_str(), r.kind, r.text.as_deref().unwrap_or_default())).collect();
        assert_eq!(seen, [
            ("ADDED", content::kind::NOTICE, "@15550000001 added @15550000002"),
            ("HELLO", content::kind::TEXT, "hi"),
            ("NOTICE-N1-0", content::kind::NOTICE, "@15550000001 allowed only admins to send messages"),
        ]);
        // The list still shows the message, unread by nobody's note.
        let chat = reader.chat_list(false, 0, 10)?.into_iter().find(|c| c.chat.id == group).unwrap();
        assert_eq!((chat.last_text.as_deref(), chat.chat.unread), (Some("hi"), 0));
        // Older messages are asked for from the phone's own note, never ours.
        assert_eq!(worker.store.oldest_message(group)?.unwrap().0, "ADDED");
        // Reports and receipts leave the notes out.
        assert_eq!(worker.store.report_targets(group, "", 10)?.len(), 1);
        Ok(())
    }

    #[test]
    fn older_messages_are_never_silently_dropped() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let finished = |sink: &FeedbackLog| -> Vec<(String, i64, bool)> {
            sink.0.lock().unwrap().drain(..).filter_map(|e| match e {
                Event::OlderHistoryFinished { chat, remote_state, timed_out, .. } => Some((chat, remote_state, timed_out)),
                _ => None,
            }).collect()
        };
        // Offline, or a chat with nothing to ask from: the screen stops waiting.
        let chat = "15550001111@s.whatsapp.net";
        worker.command(Command::LoadOlder { chat: chat.into() })?;
        assert_eq!(finished(&sink), [(chat.to_owned(), 0, true)]);
        seed_direct_chat(&mut worker, chat)?;
        worker.command(Command::LoadOlder { chat: chat.into() })?;
        assert_eq!(finished(&sink), [(chat.to_owned(), 0, true)]);

        // The phone's "nothing older" answers the request and is remembered.
        worker.connected = true;
        worker.history.register_request("REQ1".into(), chat.into(), "m1".into(), 1, false, 50, true, false, Instant::now());
        worker.empty_history(crate::inbox::EmptyHistory { session_id: Some("REQ1".into()), sync_type: Some(SYNC_NO_HISTORY) });
        assert_eq!(finished(&sink), [(chat.to_owned(), store::RemoteHistoryState::NoMore as i64, false)]);
        assert_eq!(worker.store.chat_history_state(chat)?, store::RemoteHistoryState::NoMore);
        Ok(())
    }

    #[test]
    fn the_older_messages_download_survives_a_restart_and_reports_its_state() -> Result<()> {
        use crate::deep_history as dh;
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let states = |sink: &FeedbackLog| -> Vec<(bool, String)> {
            sink.0.lock().unwrap().drain(..).filter_map(|e| match e {
                Event::SyncStatus { kind, active, text, .. } if kind == "deep_history" => Some((active, text)),
                _ => None,
            }).collect()
        };
        worker.command(Command::DeepHistoryStatus)?;
        assert_eq!(states(&sink), [(false, "Not started".to_owned())]);
        worker.command(Command::SetDeepHistory(true))?;
        assert_eq!(states(&sink), [(true, "Paused while offline".to_owned())]);
        assert_eq!(worker.store.meta(dh::STATE)?.as_deref(), Some(dh::RUNNING), "a restart goes on with it");
        // Nothing to ask for: complete on the first online tick.
        worker.connected = true;
        worker.offline_drained = true;
        worker.pump_deep_history();
        assert_eq!(states(&sink), [(false, "Up to date".to_owned())]);
        assert_eq!(worker.store.meta(dh::STATE)?.as_deref(), Some(dh::DONE));
        worker.command(Command::SetDeepHistory(false))?;
        assert_eq!(states(&sink), [(false, "Not started".to_owned())]);
        Ok(())
    }

    /// The phone's answer arrives as an ordinary history chunk: it is filed
    /// through the durable inbox once, a repeat of it is not projected again,
    /// and a played receipt that came first marks its voice note played.
    #[test]
    fn requested_history_is_projected_once_and_applies_early_played() -> Result<()> {
        use flate2::{Compression, write::ZlibEncoder};
        use std::io::Write as _;
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::types::events::{Event as E, LazyHistorySync};
        let (_runtime, dir, mut worker, _sink) = feedback_worker()?;
        let chat = "15550001111@s.whatsapp.net";
        let now = now_secs();
        let mut history = wa::HistorySync::default();
        history.sync_type = wa::history_sync::HistorySyncType::ON_DEMAND;
        let mut conversation = wa::Conversation::default();
        conversation.id = chat.into();
        for id in ["VOICE1", "VOICE2"] {
            let mut audio = wa::message::AudioMessage::default();
            audio.ptt = Some(true);
            audio.seconds = Some(3);
            audio.mimetype = Some("audio/ogg; codecs=opus".into());
            audio.media_key = Some(vec![1; 32]);
            audio.file_sha256 = Some(vec![2; 32]);
            audio.file_enc_sha256 = Some(vec![3; 32]);
            audio.direct_path = Some("/v/t62.7117-24/x".into());
            audio.file_length = Some(100);
            let mut message = wa::Message::default();
            message.audio_message = Some(audio).into();
            let mut key = wa::MessageKey::default();
            key.id = Some(id.into());
            key.remote_jid = Some(chat.into());
            key.from_me = Some(false);
            let mut info = wa::WebMessageInfo::default();
            info.key = Some(key).into();
            info.message_timestamp = Some(now as u64 - 3600);
            info.message = Some(message).into();
            let mut record = wa::HistorySyncMsg::default();
            record.message = Some(info).into();
            conversation.messages.push(record);
        }
        history.conversations.push(conversation);
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(&history.encode_to_vec())?;
        let bytes = encoder.finish()?;

        // Our phone played VOICE1 before the chunk arrived.
        worker.store.batch(|b| b.own_played_receipt(chat, "VOICE1", now).map(|_| ()))?;
        let inbox = Inbox::open(&dir.path().join("archive.db"), &StoreKey::from_bytes([8; 32]), || {})?;
        let key = whatsapp_rust::HistorySyncKey::new("1@s.whatsapp.net", "1@s.whatsapp.net", "full");
        inbox.save_history(&key, &bytes, Some("REQ1"), now)?;
        while worker.drain_inbox_batch() {}
        let reader = Reader::open(&dir.path().join("archive.db"), &StoreKey::from_bytes([8; 32]))?;
        let rows = reader.messages_by_id(chat, &["VOICE1".into(), "VOICE2".into()])?;
        assert_eq!(rows.len(), 2);
        let played = |id: &str| rows.iter().find(|r| r.id == id).unwrap().played;
        assert!(played("VOICE1"));
        assert!(!played("VOICE2"));

        // The same chunk again (the phone resending it) changes nothing.
        worker.store.batch(|b| b.set_played(chat, "VOICE1", true).map(|_| ()))?;
        let lazy = LazyHistorySync::new(bytes.clone().into(), 0, history.sync_type as i32, None, None);
        worker.protocol_event(&E::HistorySync(Box::new(lazy)))?;
        inbox.save_history(&key, &bytes, Some("REQ1"), now)?;
        assert!(!worker.store.inbox_pending()?);
        assert_eq!(reader.message_count(chat)?, 2);
        Ok(())
    }

    #[derive(Default)]
    struct FeedbackLog(Mutex<Vec<Event>>);

    impl EventSink for FeedbackLog {
        fn emit(&self, _: u32, event: Event) {
            self.0.lock().unwrap().push(event);
        }
    }

    #[test]
    fn chat_privacy_keeps_reads_off_the_wire_and_typing_quiet() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let chat = "15550001111@s.whatsapp.net";
        let group = "120363000000000099@g.us";
        worker.store.batch(|b| {
            b.set_meta("read_receipts", "all")?;
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                chat,
                id: "VOICE1",
                sender: chat,
                from_me: false,
                ts: 100,
                kind: content::kind::VOICE,
                ..Default::default()
            })?;
            Ok(())
        })?;
        assert!(matches!(worker.read_policy(chat)?, ReadPolicy::Receipts));
        assert!(matches!(worker.read_policy(group)?, ReadPolicy::Receipts));

        let no_receipts = store::chat_privacy::NO_RECEIPTS;
        worker.command(Command::SetChatPrivacy { chat: chat.into(), flags: no_receipts })?;
        worker.command(Command::SetChatPrivacy { chat: group.into(), flags: no_receipts })?;
        // Reads still reach our own phone (app state), never the sender.
        assert!(matches!(worker.read_policy(chat)?, ReadPolicy::AppState));
        assert!(matches!(worker.read_policy(group)?, ReadPolicy::AppState));
        worker.command(Command::MarkPlayed { chat: chat.into(), id: "VOICE1".into() })?;
        assert!(worker.store.next_action()?.is_none(), "no played receipt is queued");

        assert!(!worker.chat_hides_typing(chat)?);
        worker.command(Command::SetChatPrivacy { chat: chat.into(), flags: store::chat_privacy::NO_TYPING })?;
        assert!(worker.chat_hides_typing(chat)?);
        assert!(matches!(worker.read_policy(chat)?, ReadPolicy::Receipts), "receipts are back on");
        worker.command(Command::SetChatPrivacy { chat: chat.into(), flags: 0 })?;
        assert_eq!(worker.store.chat_privacy(chat)?, 0);
        Ok(())
    }

    fn feedback_worker() -> Result<(tokio::runtime::Runtime, tempfile::TempDir, Worker, Arc<FeedbackLog>)> {
        let runtime = tokio::runtime::Builder::new_current_thread().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([8; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };

        let sink = Arc::new(FeedbackLog::default());
        let worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), mpsc::channel().0, media);
        Ok((runtime, dir, worker, sink))
    }

    #[test]
    fn a_worker_panic_takes_the_link_down_and_says_so() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        let run = std::panic::AssertUnwindSafe(|| -> () { panic!("synthetic") });
        assert!(std::panic::catch_unwind(run).is_err());
        worker.halt_after_panic();
        assert!(!worker.connected);
        assert!(worker.stop.load(Ordering::Acquire));
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(e, Event::Link(LinkState::Failed(_)))));
        Ok(())
    }

    #[test]
    fn a_scheduled_message_that_cannot_be_sent_stays_listed() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.connected = true; // no client yet: the send itself fails
        let chat = "15550000002@s.whatsapp.net";
        let entry = store::Scheduled { chat: chat.into(), at: now_secs() - 5, text: "later".into(), ..Default::default() };
        worker.store.batch(|b| b.add_scheduled(&entry))?;
        worker.send_due_scheduled();
        let due = worker.store.batch(|b| b.due_scheduled(now_secs()))?;
        assert_eq!(due.len(), 1, "the unsent message is still stored");
        assert!(worker.scheduled_held.contains(&due[0]), "and is not retried every tick");
        worker.send_due_scheduled();
        assert_eq!(worker.store.batch(|b| b.due_scheduled(now_secs()))?, due);
        Ok(())
    }

    #[test]
    fn an_overdue_scheduled_message_is_held_not_sent() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.connected = true;
        let entry = store::Scheduled {
            chat: "15550000002@s.whatsapp.net".into(),
            at: now_secs() - SCHEDULED_MAX_LATE_SECS - 60,
            text: "morning".into(),
            ..Default::default()
        };
        let sid = worker.store.batch(|b| b.add_scheduled(&entry))?;
        worker.send_due_scheduled();
        assert!(worker.scheduled_held.contains(&sid));
        assert_eq!(worker.store.batch(|b| b.due_scheduled(now_secs()))?, vec![sid], "kept under its own id");
        Ok(())
    }

    #[test]
    fn stream_replacement_fences_network_results_and_preserves_local_data() -> Result<()> {
        use whatsapp_rust::types::events::{Event as E, StreamReplaced};

        let (_runtime, dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        worker.awaiting_ack.insert("pending".into(), "15550000002@s.whatsapp.net".into());
        worker.command(Command::CancelPairCode)?;
        let cancelled = worker.pair_generation.load(Ordering::Acquire) - 1;
        worker.finish_pair_code(cancelled, Ok("old-code".into()));
        worker.protocol_event(&E::StreamReplaced(StreamReplaced::builder().build()))?;
        let epoch = worker.connection_epoch;
        worker.hold_link(LinkState::LoggedOut);
        assert_eq!(worker.connection_epoch, epoch);
        assert!(!worker.connected);
        assert!(worker.awaiting_ack.is_empty());
        assert!(matches!(worker.terminal_link, Some(LinkState::Failed(_))));
        assert!(!dir.path().join(WIPE_MARKER).exists());
        let events = sink.0.lock().unwrap();
        assert_eq!(events.iter().filter(|event| matches!(event, Event::Link(_))).count(), 1);
        Ok(())
    }

    #[test]
    fn sync_progress_reaches_100_when_caught_up() -> Result<()> {
        use flate2::{Compression, write::ZlibEncoder};
        use std::io::Write as _;
        use whatsapp_rust::waproto::protobuf::Message as _;

        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let mut history = wa::HistorySync::default();
        history.sync_type = wa::history_sync::HistorySyncType::RECENT;
        history.progress = Some(100);
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(&history.encode_to_vec())?;
        let bytes = encoder.finish()?;

        // While offline_drained is false, progress is capped at 99.
        worker.connected = true;
        worker.offline_drained = false;
        worker.project_history(&bytes, None, None)?;
        // Once connected, offline_drained, and no pending inbox, progress reaches 100.
        worker.offline_drained = true;
        worker.project_history(&bytes, None, None)?;

        let progresses: Vec<u32> = sink.0.lock().unwrap().iter().filter_map(|e| match e {
            Event::SyncProgress(p) => Some(*p),
            _ => None,
        }).collect();
        assert_eq!(progresses, vec![99, 100]);
        Ok(())
    }

    #[test]
    fn presence_cached_before_connect_and_migrated_across_lid_pair() -> Result<()> {
        use whatsapp_rust::types::events::{Connected, Event as E, PresenceUpdate};
        use whatsapp_rust::types::presence::PresenceStatus;

        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let lid: Jid = "12345@lid".parse().unwrap();
        let pn: Jid = "15550009999@s.whatsapp.net".parse().unwrap();

        // Presence arriving before Connected (e.g. during resubscribe) is cached and emitted on connect.
        let ts = whatsapp_rust::wacore::time::from_secs(1_700_000_123).unwrap();
        worker.protocol_event(&E::Presence(
            PresenceUpdate::builder()
                .from(lid.clone())
                .status(PresenceStatus::Unavailable)
                .last_seen(ts)
                .build(),
        ))?;
        assert!(sink.0.lock().unwrap().is_empty());

        worker.watched = Some(lid.to_non_ad_string());
        worker.protocol_event(&E::Connected(Connected::builder().build()))?;
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(
            e,
            Event::Presence { chat, online: false, last_seen: 1_700_000_123 } if chat == "12345@lid"
        )));

        // Learning the LID<->PN pair migrates cached presence and re-emits under the PN.
        sink.0.lock().unwrap().clear();
        assert!(worker.learn_pair(&lid, &pn)?);
        assert_eq!(worker.watched.as_deref(), Some("15550009999@s.whatsapp.net"));
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(
            e,
            Event::Presence { chat, online: false, last_seen: 1_700_000_123 } if chat == "15550009999@s.whatsapp.net"
        )));
        Ok(())
    }

    struct FakeLids {
        map: HashMap<String, String>,
        calls: Arc<std::sync::atomic::AtomicUsize>,
    }

    impl LidSource for FakeLids {
        fn lookup(&self, lid: Jid) -> std::pin::Pin<Box<dyn std::future::Future<Output = std::result::Result<Option<String>, String>> + Send>> {
            self.calls.fetch_add(1, Ordering::SeqCst);
            let answer = self.map.get(lid.user_base()).cloned();
            Box::pin(async move { Ok(answer) })
        }
    }

    /// The worker fixture plus its input channel and a seeded library LID store.
    fn lid_worker(map: &[(&str, &str)]) -> Result<(tokio::runtime::Runtime, tempfile::TempDir, Worker, Arc<FeedbackLog>,
        mpsc::Receiver<Input>, Arc<std::sync::atomic::AtomicUsize>)> {
        let runtime = tokio::runtime::Builder::new_current_thread().build()?;
        let dir = tempfile::tempdir()?;
        let dirs = AccountDirs { root: dir.path().into() };
        let key = StoreKey::from_bytes([8; 32]);
        let store = Store::open(&dirs.archive_db(), &key)?;
        let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
        let config = AccountConfig { id: 1, dirs, device_name: "test".into(), offline: true };
        let sink = Arc::new(FeedbackLog::default());
        let (tx, rx) = mpsc::channel();
        let mut worker = Worker::new(config, store, runtime.handle().clone(), sink.clone(), tx, media);
        let calls = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        worker.lid_source = Some(Arc::new(FakeLids {
            map: map.iter().map(|(l, p)| (l.to_string(), p.to_string())).collect(),
            calls: calls.clone(),
        }));
        worker.connected = true;
        Ok((runtime, dir, worker, sink, rx, calls))
    }

    /// Runs the spawned lookups and feeds their answers to the worker.
    fn settle_lids(runtime: &tokio::runtime::Runtime, worker: &mut Worker, rx: &mpsc::Receiver<Input>) -> usize {
        for _ in 0..8 {
            runtime.block_on(tokio::task::yield_now());
        }
        let mut handled = 0;
        while let Ok(input) = rx.try_recv() {
            if let Input::LidResolved { epoch, lid, result } = input {
                worker.lid_resolved(epoch, lid, result);
                handled += 1;
            }
        }
        handled
    }

    fn lid_text_message(lid: &str, id: &str, push: &str) -> whatsapp_rust::types::events::MessageBatch {
        use whatsapp_rust::types::events::{BatchOrigin, InboundMessage, MessageBatch};
        use whatsapp_rust::wacore::types::message::{MessageInfo, MessageSource};
        let jid: Jid = lid.parse().unwrap();
        let info = Arc::new(MessageInfo {
            source: MessageSource { chat: jid.clone(), sender: jid, ..Default::default() },
            id: id.into(), push_name: push.into(),
            timestamp: whatsapp_rust::wacore::time::from_secs(now_secs()).unwrap(), ..Default::default()
        });
        let mut message = wa::Message::default();
        message.conversation = Some("hello".into());
        let item = InboundMessage::builder().message(Arc::new(message)).info(info).build();
        MessageBatch::builder().origin(BatchOrigin::Live).messages(Arc::from([item])).build()
    }

    #[test]
    fn lid_chat_known_only_to_the_library_resolves_on_first_message() -> Result<()> {
        let (runtime, _dir, mut worker, sink, rx, calls) = lid_worker(&[("123456789012345", "15550001111")])?;
        let pn = "15550001111@s.whatsapp.net";
        worker.store.batch(|b| b.contact_names(pn, Some("Saved Name"), None, 1).map(|_| ()))?;
        worker.messages(&lid_text_message("123456789012345@lid", "M1", "Push"))?;
        // Persisted first, under the LID.
        assert!(worker.store.message_info("123456789012345@lid", "M1")?.is_some());
        assert_eq!(settle_lids(&runtime, &mut worker, &rx), 1);
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        let rows = crate::store::Reader::open(&AccountDirs { root: _dir.path().into() }.archive_db(), &StoreKey::from_bytes([8; 32]))?.chat_list(false, 0, 50)?;
        assert_eq!(rows.len(), 1, "no duplicate chat");
        assert_eq!(rows[0].chat.id, pn);
        assert_eq!(rows[0].title.as_deref(), Some("Saved Name"));
        assert!(worker.store.message_info(pn, "M1")?.is_some());
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(e,
            Event::IdentityChanged { jid, alias: Some(alias) } if jid == pn && alias == "123456789012345@lid")));
        Ok(())
    }

    #[test]
    fn a_mapping_learned_after_persistence_merges_and_announces() -> Result<()> {
        let (runtime, _dir, mut worker, sink, rx, calls) = lid_worker(&[])?;
        worker.messages(&lid_text_message("223456789012345@lid", "M1", "Push"))?;
        worker.messages(&lid_text_message("223456789012345@lid", "M2", "Push"))?;
        // Two messages from the same unresolved LID: one lookup.
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        settle_lids(&runtime, &mut worker, &rx);
        assert!(worker.lid_unresolved.contains_key("223456789012345"));
        let rows = crate::store::Reader::open(&AccountDirs { root: _dir.path().into() }.archive_db(), &StoreKey::from_bytes([8; 32]))?.chat_list(false, 0, 50)?;
        assert_eq!(rows[0].title.as_deref(), Some("~Push"), "an unresolved LID shows its push name marked");
        // The library learns the number later; the retry finds it.
        worker.lid_source = Some(Arc::new(FakeLids {
            map: [("223456789012345".to_string(), "15550002222".to_string())].into(),
            calls: calls.clone(),
        }));
        worker.retry_unresolved_lids(true);
        settle_lids(&runtime, &mut worker, &rx);
        assert!(worker.lid_unresolved.is_empty());
        let rows = crate::store::Reader::open(&AccountDirs { root: _dir.path().into() }.archive_db(), &StoreKey::from_bytes([8; 32]))?.chat_list(false, 0, 50)?;
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].chat.id, "15550002222@s.whatsapp.net");
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(e, Event::IdentityChanged { alias: Some(_), .. })));
        Ok(())
    }

    #[test]
    fn unresolved_lid_retries_with_backoff_and_stops_at_the_cap() -> Result<()> {
        use crate::sync_policy::LID_RETRY_BACKOFF;
        let (runtime, _dir, mut worker, _sink, rx, calls) = lid_worker(&[])?;
        let epoch = worker.connection_epoch;
        let lid = "323456789012345".to_string();
        for attempt in 1..=LID_RETRY_BACKOFF.len() {
            let before = Instant::now();
            worker.lid_resolved(epoch, lid.clone(), Ok(None));
            let retry = worker.lid_unresolved[&lid];
            assert_eq!(retry.attempts, attempt);
            let at = retry.next_at.expect("still retrying");
            assert!(at >= before + LID_RETRY_BACKOFF[attempt - 1]);
        }
        // Not due yet: a tick starts nothing.
        worker.retry_unresolved_lids(false);
        assert_eq!(calls.load(Ordering::SeqCst), 0);
        // An error counts like "no mapping"; past the last wait it stops.
        worker.lid_resolved(epoch, lid.clone(), Err("backend".into()));
        assert_eq!(worker.lid_unresolved[&lid].next_at, None);
        worker.retry_unresolved_lids(false);
        assert_eq!(calls.load(Ordering::SeqCst), 0, "capped: no more lookups this connection");
        // A due entry is asked on the tick.
        worker.lid_unresolved.insert(lid.clone(), LidRetry { attempts: 1, next_at: Some(Instant::now()) });
        worker.retry_unresolved_lids(false);
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        settle_lids(&runtime, &mut worker, &rx);
        // A new connection starts a fresh round.
        worker.lid_unresolved.insert(lid.clone(), LidRetry { attempts: 5, next_at: None });
        worker.retry_unresolved_lids(true);
        assert_eq!(calls.load(Ordering::SeqCst), 2);
        Ok(())
    }

    #[test]
    fn contact_recovery_marker_is_set_only_on_a_synced_report() -> Result<()> {
        use whatsapp_rust::{AppStateResyncReport, WAPatchName as N};
        let with = |synced: &[N], fatal: &[N], retryable: &[N]| {
            let mut r = AppStateResyncReport::default();
            r.synced = synced.to_vec();
            r.fatal = fatal.to_vec();
            r.retryable = retryable.to_vec();
            Ok::<_, String>(r)
        };
        let n = N::CriticalUnblockLow;
        assert_eq!(replay_verdict_for(n, &with(&[], &[], &[n]), true), ReplayVerdict::Retry);
        assert_eq!(replay_verdict_for(n, &with(&[], &[n], &[]), true), ReplayVerdict::Retry);
        assert_eq!(replay_verdict_for(n, &Err("NotConnected".into()), true), ReplayVerdict::Retry);
        assert_eq!(replay_verdict_for(n, &Err("MAC mismatch".into()), true), ReplayVerdict::Retry);
        assert_eq!(replay_verdict_for(n, &with(&[n], &[], &[]), true), ReplayVerdict::Done);

        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.replay_finished(CONTACTS_REPLAYED, ReplayVerdict::Retry);
        assert!(worker.store.meta(CONTACTS_REPLAYED)?.is_none());
        worker.replay_finished(CONTACTS_REPLAYED, ReplayVerdict::Done);
        assert_eq!(worker.store.meta(CONTACTS_REPLAYED)?.as_deref(), Some("1"));
        // Set once: a later connection asks nothing.
        worker.recover_contacts();
        assert!(worker.replays_attempted.is_empty());
        Ok(())
    }

    #[test]
    fn a_fresh_link_skips_contact_recovery() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.paired_this_run = true;
        worker.recover_contacts();
        assert!(worker.store.meta(CONTACTS_REPLAYED)?.is_some());
        assert!(worker.replays_attempted.is_empty());
        Ok(())
    }

    #[test]
    fn repeated_contact_sync_requests_make_one_request() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        // Offline: remembered, nothing asked.
        worker.contact_sync_requested();
        assert_eq!(worker.sync_counters.contact_syncs, 0);
        worker.connected = true;
        for _ in 0..5 {
            worker.contact_sync_requested();
        }
        worker.scheduled_tick();
        assert_eq!(worker.sync_counters.contact_syncs, 1);
        // The next window takes the requests that came in meanwhile.
        worker.contacts_refresh = Refresh::new(crate::sync_policy::CONTACT_SYNC_WINDOW);
        worker.pump_contact_sync();
        assert_eq!(worker.sync_counters.contact_syncs, 2);
        Ok(())
    }

    struct MockBusiness {
        passes: Mutex<std::collections::VecDeque<BusinessPass>>,
        calls: Arc<std::sync::atomic::AtomicUsize>,
    }

    impl BusinessSource for MockBusiness {
        fn lookup(&self, _jids: Vec<Jid>) -> std::pin::Pin<Box<dyn std::future::Future<Output = BusinessPass> + Send>> {
            self.calls.fetch_add(1, Ordering::SeqCst);
            let pass = self.passes.lock().unwrap().pop_front().unwrap_or_default();
            Box::pin(async move { pass })
        }
    }

    fn failed_pass() -> BusinessPass { BusinessPass::default() }

    fn badge_pass(jid: &str, verified: bool) -> BusinessPass {
        BusinessPass {
            names: vec![(jid.into(), Some("Shop".into()), Some(verified))],
            checked: vec![jid.into()],
            answered: true,
            ..Default::default()
        }
    }

    fn business_worker(passes: Vec<BusinessPass>) -> Result<(tokio::runtime::Runtime, tempfile::TempDir, Worker,
        mpsc::Receiver<Input>, Arc<std::sync::atomic::AtomicUsize>)> {
        let (runtime, dir, mut worker, _sink, rx, _) = lid_worker(&[])?;
        let calls = Arc::new(std::sync::atomic::AtomicUsize::new(0));
        worker.business_source = Some(Arc::new(MockBusiness { passes: Mutex::new(passes.into()), calls: calls.clone() }));
        Ok((runtime, dir, worker, rx, calls))
    }

    /// Runs the spawned pass and hands its answer to the worker.
    fn settle_business(runtime: &tokio::runtime::Runtime, worker: &mut Worker, rx: &mpsc::Receiver<Input>) {
        for _ in 0..8 {
            runtime.block_on(tokio::task::yield_now());
        }
        while let Ok(input) = rx.try_recv() {
            if let Input::BusinessRefreshDone { epoch, asked, more, pass } = input {
                worker.business_refresh_done(epoch, asked, more, pass);
            }
        }
    }

    fn badge(dir: &tempfile::TempDir, chat: &str) -> Result<bool> {
        let reader = crate::store::Reader::open(&AccountDirs { root: dir.path().into() }.archive_db(), &StoreKey::from_bytes([8; 32]))?;
        Ok(reader.chat_list(false, 0, 50)?.into_iter().any(|row| row.chat.id == chat && row.verified))
    }

    fn seed_direct_chat(worker: &mut Worker, chat: &str) -> Result<()> {
        worker.store.batch(|b| {
            b.ensure_chat(chat, store::chat_kind::USER)?;
            b.upsert_message(&store::NewMessage { chat, id: "m1", sender: chat, ts: now_secs(), text: Some("hi"), ..Default::default() })?;
            Ok(())
        })
    }

    #[test]
    fn business_badges_appear_after_two_failed_passes_without_restart() -> Result<()> {
        let chat = "15550003333@s.whatsapp.net";
        let (runtime, dir, mut worker, rx, calls) =
            business_worker(vec![failed_pass(), failed_pass(), badge_pass(chat, true)])?;
        seed_direct_chat(&mut worker, chat)?;
        worker.initial_business_sync();
        for _ in 0..3 {
            settle_business(&runtime, &mut worker, &rx);
            assert!(!worker.business_refresh.running());
            // Ticks before the backoff ran out ask nothing.
            worker.scheduled_tick();
            worker.scheduled_tick();
            // The backoff ran out.
            worker.business_refresh.request();
            worker.scheduled_tick();
        }
        settle_business(&runtime, &mut worker, &rx);
        assert!(badge(&dir, chat)?);
        assert_eq!(calls.load(Ordering::SeqCst), 3, "one request per pass, no more");
        let key = format!("business_initial_sync:{}", worker.me());
        assert_eq!(worker.store.meta(&key)?.as_deref(), Some("done"));
        // Fresh and throttled: more ticks ask nothing.
        for _ in 0..5 { worker.scheduled_tick(); }
        assert_eq!(calls.load(Ordering::SeqCst), 3);
        Ok(())
    }

    #[test]
    fn a_business_pass_cut_by_a_disconnect_runs_again_after_reconnect() -> Result<()> {
        let chat = "15550004444@s.whatsapp.net";
        let (runtime, dir, mut worker, rx, calls) = business_worker(vec![badge_pass(chat, true), badge_pass(chat, true)])?;
        seed_direct_chat(&mut worker, chat)?;
        worker.fetch_business_names();
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        worker.link_lost();
        settle_business(&runtime, &mut worker, &rx); // the dead link's answer is dropped
        assert!(!badge(&dir, chat)?);
        worker.connected = true;
        worker.fetch_business_names();
        assert_eq!(calls.load(Ordering::SeqCst), 2);
        settle_business(&runtime, &mut worker, &rx);
        assert!(badge(&dir, chat)?);
        Ok(())
    }

    #[test]
    fn a_new_business_chat_gets_its_badge_without_restart() -> Result<()> {
        let old = "15550005555@s.whatsapp.net";
        let new = "15550006666@s.whatsapp.net";
        let (runtime, dir, mut worker, rx, calls) = business_worker(vec![badge_pass(old, false), badge_pass(new, true)])?;
        seed_direct_chat(&mut worker, old)?;
        worker.fetch_business_names();
        settle_business(&runtime, &mut worker, &rx);
        // Throttled now; a message from a chat never checked bypasses it.
        worker.scheduled_tick();
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        worker.messages(&lid_text_message(new, "N1", "Shop"))?;
        worker.scheduled_tick();
        assert_eq!(calls.load(Ordering::SeqCst), 2);
        settle_business(&runtime, &mut worker, &rx);
        assert!(badge(&dir, new)?);
        Ok(())
    }

    #[test]
    fn a_rate_limited_business_pass_pauses_lookups_across_reconnects() -> Result<()> {
        let chat = "15550009999@s.whatsapp.net";
        let limited = || BusinessPass { rate_limited: Some(Duration::ZERO), ..Default::default() };
        let (runtime, _dir, mut worker, rx, calls) = business_worker(vec![limited(), limited(), badge_pass(chat, true)])?;
        seed_direct_chat(&mut worker, chat)?;
        worker.fetch_business_names();
        settle_business(&runtime, &mut worker, &rx);
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        assert!(worker.business_paused(now_secs()) && !worker.business_paused(now_secs() + 31 * 60));
        assert!(worker.store.business_check_due(chat)?, "the refusal says nothing about the chat");
        let stored: i64 = worker.store.meta(BUSINESS_PAUSED_UNTIL)?.unwrap().parse()?;
        assert_eq!(stored, worker.business_paused_until, "a restart keeps the pause");
        // Neither a new chat, an opened group nor a reconnect gets past it.
        worker.link_lost();
        worker.connected = true;
        worker.business_chat_seen(chat);
        worker.business_group_opened("120363000000000001@g.us");
        for _ in 0..3 { worker.scheduled_tick(); }
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        // Refused again after the pause: a longer one.
        worker.business_paused_until = 0;
        worker.scheduled_tick();
        settle_business(&runtime, &mut worker, &rx);
        assert_eq!(calls.load(Ordering::SeqCst), 2);
        assert!(worker.business_paused(now_secs() + 119 * 60));
        // The clock went back: a pause too far away doesn't count.
        assert!(!worker.business_paused(now_secs() - 7 * 86_400));
        Ok(())
    }

    #[test]
    fn a_business_lookup_without_an_answer_for_a_chat_is_not_repeated() -> Result<()> {
        let chat = "15550001212@s.whatsapp.net";
        let missed = BusinessPass { missed: vec![chat.into()], answered: true, ..Default::default() };
        let (runtime, _dir, mut worker, rx, calls) = business_worker(vec![missed])?;
        seed_direct_chat(&mut worker, chat)?;
        worker.initial_business_sync();
        settle_business(&runtime, &mut worker, &rx);
        assert_eq!((worker.sync_counters.business_missed, worker.sync_counters.business_unanswered), (1, 0));
        for _ in 0..5 {
            worker.business_refresh.request();
            worker.scheduled_tick();
        }
        assert_eq!(calls.load(Ordering::SeqCst), 1, "asked once, not on every pass");
        let key = format!("business_initial_sync:{}", worker.me());
        assert_eq!(worker.store.meta(&key)?.as_deref(), Some("done"), "it doesn't hold up the first sync");
        Ok(())
    }

    #[test]
    fn explicit_low_removes_a_badge_and_a_failure_keeps_it() -> Result<()> {
        let chat = "15550007777@s.whatsapp.net";
        let (runtime, dir, mut worker, rx, _calls) =
            business_worker(vec![badge_pass(chat, true), failed_pass(), badge_pass(chat, false)])?;
        seed_direct_chat(&mut worker, chat)?;
        let run = |worker: &mut Worker| {
            worker.business_refresh.request();
            // Stand in for the week-long check expiring.
            worker.store.batch(|b| b.tx_exec_test("DELETE FROM business_checks")).unwrap();
            worker.fetch_business_names();
            settle_business(&runtime, worker, &rx);
        };
        run(&mut worker);
        assert!(badge(&dir, chat)?);
        run(&mut worker); // transient failure
        assert!(badge(&dir, chat)?, "a failed lookup keeps the badge");
        run(&mut worker); // explicit low
        assert!(!badge(&dir, chat)?, "low after high removes the badge");
        Ok(())
    }

    #[test]
    fn a_failed_picture_lookup_keeps_the_picture_unstamped_and_retries() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        let epoch = worker.connection_epoch;
        let jid = "15550008888@s.whatsapp.net".to_string();
        worker.store.batch(|b| b.set_picture(&jid, "p1", "cache1", 100))?;
        worker.picture_pending.insert(jid.clone());
        worker.pictures_in_flight = 1;
        worker.picture_fetched(epoch, jid.clone(), String::new(), String::new(), worker.profile_photo_revision,
            PictureOutcome::Failed, Some(900));
        assert_eq!(worker.store.picture(&jid)?, Some(("p1".into(), "cache1".into(), 100)), "kept and not stamped");
        let (attempts, at) = worker.picture_retry[&jid];
        assert_eq!(attempts, 1);
        assert!(at >= Instant::now() + Duration::from_secs(800), "the server's 429 backoff is honoured");
        assert!(!sink.0.lock().unwrap().iter().any(|e| matches!(e, Event::PictureChanged { .. })));
        // Once due, the tick asks again.
        worker.picture_retry.insert(jid.clone(), (1, Instant::now()));
        worker.retry_pictures();
        assert!(worker.picture_queue.contains(&jid));
        Ok(())
    }

    #[test]
    fn a_hidden_or_missing_picture_is_cleared_and_stamped() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        let epoch = worker.connection_epoch;
        for (jid, outcome) in [("15550008881@s.whatsapp.net", PictureOutcome::NotAuthorized),
                               ("15550008882@s.whatsapp.net", PictureOutcome::NotFound)] {
            worker.store.batch(|b| b.set_picture(jid, "p1", "cache1", 100))?;
            worker.picture_fetched(epoch, jid.into(), String::new(), String::new(), worker.profile_photo_revision, outcome, None);
            let (id, name, checked) = worker.store.picture(jid)?.unwrap();
            assert_eq!((id.as_str(), name.as_str()), ("", ""));
            assert!(checked > 100);
        }
        assert_eq!(sink.0.lock().unwrap().iter().filter(|e| matches!(e, Event::PictureChanged { .. })).count(), 2);
        Ok(())
    }

    fn community(jid: &str, name: &str, groups: Option<&[&str]>) -> CommunityListing {
        CommunityListing {
            jid: jid.into(), name: name.into(), description: None, members: None,
            groups: groups.map(|g| g.iter().map(|c| (c.to_string(), "G".to_string(), 0, Some(2))).collect()),
        }
    }

    fn communities_status(worker: &Worker) -> Option<String> {
        worker.store.meta(COMMUNITIES_STATUS).unwrap()
    }

    #[test]
    fn communities_fill_after_a_failed_first_list_without_restart() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let epoch = worker.connection_epoch;
        let now = Instant::now();
        assert_eq!(communities_status(&worker), None, "never listed: Loading");
        let run = worker.begin_communities(now).unwrap();
        worker.communities_listed(epoch, run, None);
        assert_eq!(communities_status(&worker).as_deref(), Some(COMMUNITIES_FAILED));
        assert!(sink.0.lock().unwrap().iter().any(|e| matches!(e, Event::ChatsChanged)), "the UI shows Failed");
        assert!(worker.begin_communities(now).is_none(), "backoff");
        let run = worker.begin_communities(now + Duration::from_secs(11)).expect("retried after the backoff");
        worker.communities_listed(epoch, run, Some(vec![community("c@g.us", "Club", Some(&["a@g.us"]))]));
        let rows = worker.store.communities()?;
        assert_eq!(rows.len(), 1);
        assert_eq!(communities_status(&worker).as_deref(), Some(COMMUNITIES_LISTED));
        assert_eq!(worker.communities_failures, 0);
        // A good list stays fresh: opening the UI does not ask again.
        assert!(worker.begin_communities(now + Duration::from_secs(60)).is_none());
        Ok(())
    }

    #[test]
    fn a_parent_whose_subgroups_failed_is_kept() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let epoch = worker.connection_epoch;
        worker.store.batch(|b| b.set_community("old@g.us", "Old", &[("o1@g.us".into(), "O".into(), 0, None)]))?;
        let run = worker.begin_communities(Instant::now()).unwrap();
        worker.communities_listed(epoch, run, Some(vec![
            community("new@g.us", "New", None),
            community("old@g.us", "Old", None),
        ]));
        let rows = worker.store.communities()?;
        let view: Vec<_> = rows.iter().map(|r| (r.community.as_str(), r.group.as_str(), r.subgroups_known)).collect();
        assert_eq!(view, [("new@g.us", "", false), ("old@g.us", "o1@g.us", true)]);
        // The missing subgroups are asked again soon, not in ten minutes.
        assert!(worker.begin_communities(Instant::now() + Duration::from_secs(31)).is_some());
        Ok(())
    }

    #[test]
    fn only_the_latest_communities_pass_lands() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let first_epoch = worker.connection_epoch;
        let first = worker.begin_communities(Instant::now()).unwrap();
        // The link drops mid-flight and a new connection lists again.
        worker.communities_refresh.disconnect();
        worker.connection_epoch += 1;
        let epoch = worker.connection_epoch;
        let second = worker.begin_communities(Instant::now()).unwrap();
        worker.communities_listed(epoch, second, Some(vec![community("new@g.us", "New", Some(&["n@g.us"]))]));
        worker.communities_listed(first_epoch, first, Some(vec![community("stale@g.us", "Stale", Some(&["s@g.us"]))]));
        // Same connection, an older pass answering late.
        worker.communities_listed(epoch, first, Some(Vec::new()));
        let rows = worker.store.communities()?;
        assert_eq!(rows.iter().map(|r| r.community.as_str()).collect::<Vec<_>>(), ["new@g.us"]);
        Ok(())
    }

    #[test]
    fn cached_communities_survive_a_failed_list() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let epoch = worker.connection_epoch;
        worker.store.batch(|b| b.set_community("c@g.us", "Club", &[("a@g.us".into(), "A".into(), 0, None)]))?;
        let run = worker.begin_communities(Instant::now()).unwrap();
        worker.communities_listed(epoch, run, None);
        assert_eq!(worker.store.communities()?.len(), 1);
        assert_eq!(worker.communities_failures, 1);
        // The next failures wait longer, capped.
        for _ in 0..5 {
            worker.communities_refresh.request();
            let run = worker.begin_communities(Instant::now()).unwrap();
            worker.communities_listed(epoch, run, None);
        }
        assert!(worker.begin_communities(Instant::now() + Duration::from_secs(299)).is_none());
        assert!(worker.begin_communities(Instant::now() + Duration::from_secs(301)).is_some());
        assert_eq!(worker.store.communities()?.len(), 1);
        Ok(())
    }

    #[test]
    fn a_failed_channels_list_is_retried_with_backoff() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let now = Instant::now();
        assert!(worker.channels_refresh.begin(now));
        worker.channels_listed(false);
        assert_eq!(worker.channels_failures, 1);
        assert!(!worker.channels_refresh.begin(now), "backoff");
        assert!(worker.channels_refresh.begin(now + Duration::from_secs(11)), "retried without reconnecting");
        worker.channels_listed(true);
        assert_eq!(worker.channels_failures, 0);
        assert!(!worker.channels_refresh.begin(Instant::now() + Duration::from_secs(600)), "fresh after a good list");
        // A follow made here lists again at once.
        worker.channels_refresh.invalidate();
        assert!(worker.channels_refresh.begin(Instant::now()));
        Ok(())
    }

    fn link_notice(tag: &'static str, link_type: &str, group: &str) -> whatsapp_rust::wacore_binary::node::Node {
        use whatsapp_rust::NodeBuilder;
        NodeBuilder::new(tag).attr(if tag == "link" { "link_type" } else { "unlink_type" }, link_type)
            .children([NodeBuilder::new("group").attr("jid", group).attr("subject", "Garden").build()])
            .build()
    }

    fn events_since(sink: &FeedbackLog, from: usize) -> Vec<Event> {
        sink.0.lock().unwrap()[from..].to_vec()
    }

    #[test]
    fn live_link_unlink_and_delete_update_communities() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.store.batch(|b| {
            b.ensure_chat("g@g.us", chat_kind::GROUP)?;
            b.set_community("p@g.us", "P", &[])
        })?;
        // From the community, naming the subgroup.
        let mark = sink.0.lock().unwrap().len();
        worker.community_link_notice("p@g.us", "sub_group", &link_notice("link", "sub_group", "g@g.us"), true)?;
        assert_eq!(worker.store.community_of("g@g.us")?.map(|c| c.0), Some("p@g.us".into()));
        let events = events_since(&sink, mark);
        assert!(events.iter().any(|e| matches!(e, Event::ChatsChanged)));
        assert!(events.iter().any(|e| matches!(e, Event::GroupChanged { chat } if chat == "g@g.us")));
        assert!(worker.store.communities()?.iter().any(|r| r.group == "g@g.us" && r.subject == "Garden"));
        // From the group, naming its parent.
        let mark = sink.0.lock().unwrap().len();
        worker.community_link_notice("g@g.us", "parent_group", &link_notice("unlink", "parent_group", "p@g.us"), false)?;
        assert_eq!(worker.store.community_of("g@g.us")?, None);
        assert!(events_since(&sink, mark).iter().any(|e| matches!(e, Event::ChatsChanged)));
        // A deleted community goes.
        let mark = sink.0.lock().unwrap().len();
        worker.community_deleted("p@g.us")?;
        assert!(worker.store.communities()?.is_empty());
        assert!(events_since(&sink, mark).iter().any(|e| matches!(e, Event::ChatsChanged)));
        assert_eq!(worker.link_generation, 3);
        Ok(())
    }

    #[test]
    fn an_older_fetch_does_not_undo_a_live_unlink() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let epoch = worker.connection_epoch;
        worker.store.batch(|b| {
            b.ensure_chat("g@g.us", chat_kind::GROUP)?;
            b.set_community("p@g.us", "P", &[("g@g.us".into(), "G".into(), 0, None)])
        })?;
        // A metadata fetch and a communities pass start, then the unlink lands.
        let link_gen = worker.link_generation;
        let run = worker.begin_communities(Instant::now()).unwrap();
        worker.community_link_notice("p@g.us", "sub_group", &link_notice("unlink", "sub_group", "g@g.us"), false)?;
        let stale = store::GroupLink { group: "g@g.us".into(), parent: Some("p@g.us".into()), is_parent: false, announcements: false, subject: None };
        worker.apply_group_links(epoch, link_gen, vec![stale.clone()]);
        assert_eq!(worker.store.community_of("g@g.us")?, None, "the stale metadata is dropped");
        worker.communities_listed(epoch, run, Some(vec![community("p@g.us", "P", Some(&["g@g.us"]))]));
        assert_eq!(worker.store.community_of("g@g.us")?, None, "the stale pass is dropped");
        // A fetch started after the unlink applies.
        worker.apply_group_links(epoch, worker.link_generation, vec![stale]);
        assert_eq!(worker.store.community_of("g@g.us")?.map(|c| c.0), Some("p@g.us".into()));
        Ok(())
    }

    #[test]
    fn community_parents_take_the_community_route() {
        assert_eq!(picture_route(true, true), PictureRoute::Community);
        assert_eq!(picture_route(true, false), PictureRoute::Group);
        assert_eq!(picture_route(false, false), PictureRoute::Contact);
    }

    #[test]
    fn the_official_account_is_never_queued_for_a_picture() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        assert!(!worker.queue_picture(store::OFFICIAL_WHATSAPP_JID.into()));
        assert!(worker.picture_queue.is_empty() && worker.picture_pending.is_empty());
        assert!(worker.queue_picture("15550008883@s.whatsapp.net".into()));
        assert!(!worker.queue_picture("15550008883@s.whatsapp.net".into()), "queued once");
        Ok(())
    }

    #[test]
    fn stale_epoch_results_are_ignored() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        worker.connected = true;
        let old = worker.connection_epoch;
        let jid = "15550000003@s.whatsapp.net".to_string();
        worker.picture_pending.insert(jid.clone());
        worker.pictures_in_flight = 1;
        assert!(worker.business_refresh.begin(Instant::now()));
        worker.link_lost();
        assert_eq!(worker.pictures_in_flight, 0);
        assert!(!worker.business_refresh.running());
        let live = worker.connection_epoch;
        assert_ne!(old, live);

        // A new pass started on the new link; the old one's answer must not end it.
        assert!(worker.business_refresh.begin(Instant::now()));
        worker.business_refresh_done(old, 1, false, badge_pass(&jid, true));
        assert!(worker.business_refresh.running());
        assert_eq!(worker.sync_counters.business_asked, 0);

        worker.picture_fetched(old, jid.clone(), "p1".into(), "cache1".into(), worker.profile_photo_revision,
            PictureOutcome::Found, None);
        assert!(worker.store.picture(&jid)?.is_none());
        assert!(worker.picture_pending.contains(&jid), "the lookup is asked again");
        assert_eq!(worker.picture_queue.iter().filter(|j| **j == jid).count(), 1);
        assert_eq!(worker.sync_counters.pictures_stale, 1);

        let run = worker.communities_run;
        worker.communities_listed(old, run, Some(vec![community("120363000000000001@g.us", "C", Some(&[]))]));
        assert!(worker.store.communities()?.is_empty());
        assert_eq!(worker.sync_counters.communities_ok, 0);
        assert!(!sink.0.lock().unwrap().iter().any(|e| matches!(e, Event::PictureChanged { .. })));

        // The same answers on the live epoch are applied and counted.
        worker.business_refresh_done(live, 1, false,
            BusinessPass { checked: vec![jid.clone()], answered: true, ..Default::default() });
        assert!(!worker.business_refresh.running());
        assert_eq!(worker.sync_counters.business_checked, 1);
        worker.pictures_in_flight = 1;
        worker.picture_fetched(live, jid.clone(), "p1".into(), "cache1".into(), worker.profile_photo_revision,
            PictureOutcome::Found, None);
        assert!(worker.store.picture(&jid)?.is_some());
        assert_eq!(worker.sync_counters.pictures.get(&PictureOutcome::Found), Some(&1));
        worker.communities_listed(live, run, None);
        assert_eq!(worker.sync_counters.communities_failed, 1);
        Ok(())
    }

    #[test]
    fn business_pass_runs_again_after_a_disconnect_mid_flight() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.connected = true;
        assert!(worker.business_refresh.begin(Instant::now()));
        let old = worker.connection_epoch;
        worker.link_lost();
        // Reconnected: the flag no longer blocks a pass, and the dead pass's
        // answer can't clear a new one.
        assert!(!worker.business_refresh.running());
        worker.connected = true;
        // No client in the fixture, so the pass can't start; what matters is
        // that only the epoch-current answer ends one.
        assert!(worker.business_refresh.begin(Instant::now()));
        let empty = BusinessPass { answered: true, ..Default::default() };
        worker.business_refresh_done(old, 0, true, empty.clone());
        assert!(worker.business_refresh.running());
        let live = worker.connection_epoch;
        worker.business_refresh_done(live, 0, false, empty);
        assert!(!worker.business_refresh.running());
        Ok(())
    }

    #[test]
    fn a_favorites_write_keeps_every_other_entry_as_the_phone_sent_it() {
        let list = |ids: &[&str]| ids.iter().map(|id| id.to_string()).collect::<Vec<_>>();
        // The phone lists Ada by her hidden id; here she goes by number.
        let canonical = |id: &str| if id == "9@lid" { "1@s.whatsapp.net".to_owned() } else { id.to_owned() };
        let raw = list(&["9@lid", "5@g.us"]);
        let after = |chat: &str, on| favorites_after(&raw, canonical, chat, chat, on);
        assert_eq!(after("2@s.whatsapp.net", true), Some(list(&["9@lid", "5@g.us", "2@s.whatsapp.net"])));
        assert_eq!(after("1@s.whatsapp.net", false), Some(list(&["5@g.us"])), "found by either id");
        assert_eq!(after("1@s.whatsapp.net", true), None, "already there");
        assert_eq!(after("2@s.whatsapp.net", false), None, "never was");
    }

    #[test]
    fn favorites_are_written_only_after_the_whole_list_was_read() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let (ada, group) = ("1@s.whatsapp.net", "5@g.us");
        assert!(worker.change_favorites(ada, true).is_err(), "the phone's list isn't known yet");
        assert!(worker.store.favorites()?.is_empty());
        worker.keep_favorites(&[group.to_owned()])?;
        worker.replay_finished(FAVORITES_REPLAYED, ReplayVerdict::Done);
        assert_eq!(worker.change_favorites(ada, true)?, Some(vec![group.to_owned(), ada.to_owned()]));
        // A second change builds on the first, before any answer.
        assert_eq!(worker.change_favorites(group, false)?, Some(vec![ada.to_owned()]));
        assert_eq!(worker.store.favorites()?, [ada]);
        assert_eq!(worker.change_favorites(ada, true)?, None);
        assert_eq!(worker.change_favorites(ada, false)?, Some(vec![]), "the last one leaves an empty list");
        Ok(())
    }

    #[test]
    fn replay_marker_is_set_only_when_the_report_says_synced() -> Result<()> {
        use whatsapp_rust::{AppStateResyncReport, WAPatchName as N};
        let report = |synced: &[N], fatal: &[N], retryable: &[N]| {
            let mut r = AppStateResyncReport::default();
            r.synced = synced.to_vec();
            r.fatal = fatal.to_vec();
            r.retryable = retryable.to_vec();
            Ok::<_, String>(r)
        };
        assert_eq!(replay_verdict(N::RegularLow, &report(&[N::RegularLow], &[], &[])), ReplayVerdict::Done);
        assert_eq!(replay_verdict(N::RegularLow, &report(&[N::Regular], &[], &[N::RegularLow])), ReplayVerdict::Retry);
        assert_eq!(replay_verdict(N::RegularLow, &report(&[], &[N::RegularLow], &[])), ReplayVerdict::Fatal);
        assert_eq!(replay_verdict(N::RegularLow, &report(&[], &[], &[])), ReplayVerdict::Retry);
        assert_eq!(replay_verdict(N::Regular, &Err("NotConnected".into())), ReplayVerdict::Retry);
        assert_eq!(replay_verdict(N::Regular, &Err("SnapshotMACMismatch: MAC mismatch".into())), ReplayVerdict::Done);

        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        worker.replays_attempted.insert(FAVORITE_STICKERS_REPLAYED);
        worker.replay_finished(FAVORITE_STICKERS_REPLAYED, ReplayVerdict::Retry);
        assert!(worker.store.meta(FAVORITE_STICKERS_REPLAYED)?.is_none());
        worker.link_lost();
        assert!(worker.replays_attempted.is_empty(), "the next connection tries again");
        worker.replay_finished(FAVORITE_STICKERS_REPLAYED, ReplayVerdict::Fatal);
        assert!(worker.store.meta(FAVORITE_STICKERS_REPLAYED)?.is_some());
        worker.replay_finished("regular_replayed_v37", ReplayVerdict::Done);
        assert!(worker.store.meta("regular_replayed_v37")?.is_some());
        Ok(())
    }

    #[test]
    fn sync_counter_line_has_counts_only() {
        let mut counters = SyncCounters::default();
        counters.business_asked = 3;
        counters.business_checked = 1;
        counters.business_retry = 1;
        counters.business_unanswered = 1;
        counters.pictures.insert(PictureOutcome::Found, 2);
        counters.communities_failed = 1;
        let line = counters.line(4);
        assert_eq!(line, "unresolved lid chats=4, business asked=3 checked=1 retry=1 missed=0 unanswered=1, \
            pictures found=2 unchanged=0 none=0 hidden=0 failed=0 stale=0, communities ok=0 failed=1, lid conflicts=0, contact syncs=0");
        assert!(!line.contains('@'));
    }

    #[test]
    fn cleanup_requires_confirmed_explicit_logout() -> Result<()> {
        let (_runtime, dir, mut worker, _sink) = feedback_worker()?;
        worker.finish_logout(true);
        assert!(!dir.path().join(WIPE_MARKER).exists());
        worker.logout_requested = true;
        worker.finish_logout(false);
        assert!(!dir.path().join(WIPE_MARKER).exists());
        worker.logout_requested = true;
        worker.finish_logout(true);
        assert!(dir.path().join(WIPE_MARKER).is_file());
        Ok(())
    }

    #[test]
    fn media_download_coalescing_cancellation_and_cleanup_protection() -> Result<()> {
        let (runtime, _dir, mut worker, sink) = feedback_worker()?;
        let task = runtime.spawn(std::future::pending::<()>());
        let name = "deadbeef".to_owned();
        worker.active_download_names.lock().unwrap().insert(name.clone());
        worker.active_downloads.insert(
            name.clone(),
            ActiveDownload {
                consumers: vec![
                    ("c1@s.whatsapp.net".to_owned(), "M1".to_owned()),
                    ("c2@s.whatsapp.net".to_owned(), "M2".to_owned()),
                ],
                abort: task.abort_handle(),
                last_done: 50,
                last_total: 100,
                priority: false,
            },
        );
        // Write a .dlpart file and ensure CleanOldMedia / sweep protects active downloads.
        let dlpart = worker.media.download_temp_path(&name)?;
        std::fs::write(&dlpart, b"partial")?;
        let mut keep = worker.store.media_to_keep()?;
        keep.extend(worker.active_download_names.lock().unwrap().iter().cloned());
        let (removed, _) = worker.media.sweep(None, &keep);
        assert_eq!(removed, 0);
        assert!(dlpart.exists());

        // Cancelling one consumer keeps the download active for the other consumer.
        worker.command(Command::CancelTransfer {
            chat: "c1@s.whatsapp.net".to_owned(),
            id: "M1".to_owned(),
        })?;
        assert!(worker.active_downloads.contains_key(&name));
        assert!(worker.active_download_names.lock().unwrap().contains(&name));

        // Cancelling the last consumer aborts and removes the active download.
        worker.command(Command::CancelTransfer {
            chat: "c2@s.whatsapp.net".to_owned(),
            id: "M2".to_owned(),
        })?;
        assert!(!worker.active_downloads.contains_key(&name));
        assert!(!worker.active_download_names.lock().unwrap().contains(&name));
        assert!(!sink.0.lock().unwrap().is_empty());
        Ok(())
    }

    fn stored_image(worker: &mut Worker, chat: &str, id: &str, sha: u8, size: u64, direct_path: Option<&str>) -> Result<String> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut image = wa::message::ImageMessage::default();
        image.file_sha256 = Some(vec![sha; 32]);
        image.file_length = Some(size);
        image.media_key = Some(vec![7; 32]);
        image.direct_path = direct_path.map(str::to_owned);
        let mut message = wa::Message::default();
        message.image_message = image.into();
        let raw = message.encode_to_vec();
        worker.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                chat,
                id,
                sender: chat,
                ts: 100,
                kind: content::kind::IMAGE,
                raw: Some(&raw),
                ..Default::default()
            })?;
            Ok(())
        })?;
        Ok(media::meta(&raw, chat, id).unwrap().cache_name)
    }

    /// Sends a view-once photo the way the app does, up to the server's ack.
    fn sent_view_once(worker: &mut Worker, chat: &str, id: &str, bytes: &[u8]) -> Result<()> {
        let item = worker.prepare_media(OutgoingMedia {
            chat: chat.into(), kind: content::kind::IMAGE, bytes: bytes.to_vec(), file_name: "p.jpg".into(),
            mime: "image/jpeg".into(), width: 4, height: 3, thumbnail: Vec::new(), duration_secs: 0, waveform: Vec::new(),
            album: None, caption: "look".into(), mentions: Vec::new(), reply_to: None, view_once: true,
        }, id.into())?;
        assert!(item.view_once);
        worker.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                chat, id, sender: "me@s.whatsapp.net", from_me: true, ts: 100, kind: item.kind,
                text: item.text.as_deref(), status: status::PENDING, raw: Some(&item.raw), ..Default::default()
            })?;
            b.set_meta(&view_once_key(id), "1")
        })?;
        worker.awaiting_ack.insert(id.into(), chat.into());
        worker.handle_server_ack(&whatsapp_rust::types::events::ServerAck::builder().id(id.to_owned()).build())
    }

    #[test]
    fn our_view_once_media_opens_in_the_viewer_only_until_deleted() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let chat = "15550000003@s.whatsapp.net";
        let reader = store::Reader::open(&worker.config.dirs.archive_db(), &StoreKey::from_bytes([8; 32]))?;
        let row = |id: &str| reader.messages_by_id(chat, &[id.to_owned()]).unwrap().pop();
        sent_view_once(&mut worker, chat, "A", b"photo one")?;

        // The chat's row is a placeholder nothing can read, export or forward.
        let placeholder = row("A").unwrap();
        assert_eq!(placeholder.kind, content::kind::VIEW_ONCE);
        assert_eq!(placeholder.media, None);
        assert_eq!(placeholder.text.as_deref(), Some("Photo"));
        assert_eq!(reader.message_raw(chat, "A")?, None);
        assert!(!reader.can_export(chat, "A")?);
        let name = placeholder.own_view_once.expect("ours is kept");
        assert_eq!(reader.shared_category_counts(chat)?, [0; store::shared_category::COUNT], "not in the gallery");

        // The viewer gets the photo and its caption.
        let own = reader.own_view_once(chat, "A")?.expect("viewable");
        assert_eq!(own.media.as_ref().map(|m| (m.kind, m.cache_name.as_str())), Some((content::kind::IMAGE, name.as_str())));
        assert_eq!(own.text.as_deref(), Some("look"));
        assert_eq!(worker.media.get(&name)?.as_deref(), Some(&b"photo one"[..]));
        assert!(reader.media_to_keep()?.contains(&name), "clearing the cache leaves the only copy");

        // The phone's copy of the message (history sync) changes nothing.
        worker.store.batch(|b| b.upsert_message(&NewMessage {
            chat, id: "A", sender: "me@s.whatsapp.net", from_me: true, ts: 100, kind: content::kind::VIEW_ONCE, ..Default::default()
        }).map(|_| ()))?;
        assert!(reader.own_view_once(chat, "A")?.is_some());

        // The same photo sent twice: the file goes with the last of them.
        sent_view_once(&mut worker, chat, "B", b"photo one")?;
        worker.command(Command::DeleteForMe { chat: chat.into(), id: "A".into() })?;
        assert!(row("A").is_none() && reader.own_view_once(chat, "A")?.is_none());
        assert!(worker.media.contains(&name), "still used by B");
        worker.command(Command::DeleteForMe { chat: chat.into(), id: "B".into() })?;
        assert!(!worker.media.contains(&name));
        assert!(worker.store.protected_cache_cleanup()?.is_empty());

        // Deleted for everyone, and disappeared: the file goes too.
        sent_view_once(&mut worker, chat, "C", b"photo two")?;
        let name = row("C").unwrap().own_view_once.unwrap();
        worker.store.batch(|b| b.revoke_message(chat, "C", "me@s.whatsapp.net", false).map(|_| ()))?;
        worker.discard_deleted_files();
        assert!(!worker.media.contains(&name) && reader.own_view_once(chat, "C")?.is_none());
        sent_view_once(&mut worker, chat, "D", b"photo three")?;
        let name = row("D").unwrap().own_view_once.unwrap();
        worker.store.batch(|b| b.set_expiry(chat, "D", now_secs() - 1))?;
        assert!(reader.own_view_once(chat, "D")?.is_none(), "not shown past its time");
        worker.purge_expired()?;
        assert!(!worker.media.contains(&name));
        Ok(())
    }

    #[test]
    fn received_view_once_media_is_never_kept() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let chat = "15550000004@s.whatsapp.net";
        worker.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::USER)?;
            b.upsert_message(&NewMessage { chat, id: "R", sender: chat, ts: 100, kind: content::kind::VIEW_ONCE, ..Default::default() })?;
            b.keep_own_view_once(chat, "R", b"raw", "file")
        })?;
        let reader = store::Reader::open(&worker.config.dirs.archive_db(), &StoreKey::from_bytes([8; 32]))?;
        let row = reader.messages_by_id(chat, &["R".to_owned()])?.pop().unwrap();
        assert_eq!((row.own_view_once, row.media), (None, None));
        assert!(reader.own_view_once(chat, "R")?.is_none());
        Ok(())
    }

    fn fake_queued(name: &str, priority: bool) -> QueuedDownload {
        QueuedDownload {
            limit: download_cap(priority),
            expires_at: None,
            cache_name: name.into(),
            chat: "q@s.whatsapp.net".into(),
            id: name.into(),
            raw: Vec::new(),
            audio: false,
            from_me: false,
            sender: String::new(),
            total: 1,
            consumers: vec![("q@s.whatsapp.net".into(), name.into())],
            priority,
        }
    }

    fn failures(sink: &FeedbackLog) -> Vec<String> {
        sink.0.lock().unwrap().iter().filter_map(|e| match e {
            Event::MediaFailed { id, .. } => Some(id.clone()),
            _ => None,
        }).collect()
    }

    #[test]
    fn download_caps_follow_who_asked() -> Result<()> {
        assert_eq!(MAX_SEND_BYTES, 200 * 1024 * 1024);
        assert_eq!(download_cap(true), 2 * 1024 * 1024 * 1024);
        assert_eq!(download_cap(false), 200 * 1024 * 1024);
        assert_eq!(arrival_download_cap(content::kind::VIDEO), AUTO_DOWNLOAD_SIZE_LIMIT);
        assert_eq!(arrival_download_cap(content::kind::DOCUMENT), AUTO_DOWNLOAD_SIZE_LIMIT);
        assert_eq!(arrival_download_cap(content::kind::IMAGE), MAX_AUTO_DOWNLOAD_BYTES);

        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        let chat = "caps@s.whatsapp.net";
        stored_image(&mut worker, chat, "BIG", 1, 300 * 1024 * 1024, Some("/p"))?;
        stored_image(&mut worker, chat, "HUGE", 2, 3 * 1024 * 1024 * 1024, Some("/p"))?;
        // 300 MB on its own: skipped silently.
        worker.quiet_downloads.insert("BIG".into());
        worker.enqueue_download(chat.into(), "BIG".into(), false)?;
        assert!(worker.quiet_downloads.is_empty());
        assert!(sink.0.lock().unwrap().is_empty());
        // By click, 300 MB is within the cap and 3 GB over it; both end as a
        // failure here (this worker is offline), never silently.
        assert!(!over_download_cap(300 * 1024 * 1024, true));
        assert!(over_download_cap(300 * 1024 * 1024, false));
        assert!(over_download_cap(3 * 1024 * 1024 * 1024, true));
        worker.enqueue_download(chat.into(), "BIG".into(), true)?;
        worker.enqueue_download(chat.into(), "HUGE".into(), true)?;
        assert_eq!(failures(&sink), vec!["BIG".to_owned(), "HUGE".to_owned()]);
        Ok(())
    }

    #[test]
    fn stalled_downloads_stop_and_slow_ones_finish() {
        let s = Duration::from_secs;
        let total = 20 * 1024 * 1024; // ceiling: 120 + 160 s
        assert_eq!(download_ceiling(total), s(280));
        // Slow but moving: bytes every few seconds, well past the old 90 s.
        assert_eq!(download_verdict(s(250), s(5), false, total), None);
        // No bytes for a minute: stalled.
        assert!(download_verdict(s(100), s(60), false, total).unwrap().contains("stalled"));
        // Waiting on the phone's re-upload is not a stall.
        assert_eq!(download_verdict(s(100), s(90), true, total), None);
        // Past the ceiling even while moving.
        assert!(download_verdict(s(281), s(1), false, total).unwrap().contains("timed out"));

        // The writer stamps the clock on every write.
        use std::io::Write as _;
        let dir = tempfile::tempdir().unwrap();
        let (tx, _rx) = mpsc::channel();
        let clock = TransferClock::new();
        std::thread::sleep(Duration::from_millis(20));
        let before = clock.last_ms.load(std::sync::atomic::Ordering::Relaxed);
        let mut writer = StreamingProgressWriter::new(
            StagingFile::create(&dir.path().join("x.dlpart")).unwrap(), tx, "x".into(), 10, clock.clone());
        writer.write_all(b"0123456789").unwrap();
        assert!(clock.last_ms.load(std::sync::atomic::Ordering::Relaxed) > before);
        assert_eq!(clock.verdict(10), None);
    }

    #[test]
    fn same_file_from_two_chats_is_one_transfer_with_two_consumers() -> Result<()> {
        let (runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let name = stored_image(&mut worker, "a@s.whatsapp.net", "A1", 9, 1000, Some("/p"))?;
        let same = stored_image(&mut worker, "b@g.us", "B1", 9, 1000, Some("/p"))?;
        assert_eq!(name, same, "named by the file hash");
        let task = runtime.spawn(std::future::pending::<()>());
        worker.active_downloads.insert(name.clone(), ActiveDownload {
            consumers: vec![("a@s.whatsapp.net".into(), "A1".into())],
            abort: task.abort_handle(),
            last_done: 0,
            last_total: 1000,
            priority: true,
        });
        worker.enqueue_download("b@g.us".into(), "B1".into(), true)?;
        assert_eq!(worker.active_downloads.len(), 1);
        assert!(worker.download_queue.is_empty());
        assert_eq!(worker.active_downloads[&name].consumers.len(), 2);
        Ok(())
    }

    #[test]
    fn arrival_downloads_wait_for_the_backlog_and_the_queue_is_bounded() -> Result<()> {
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        // During catch-up: remembered, at most 500, oldest dropped.
        worker.offline_drained = false;
        for i in 0..(MAX_DEFERRED_DOWNLOADS + 1) {
            worker.run_held(Held::Download { chat: "d@s.whatsapp.net".into(), id: format!("M{i}") });
        }
        assert_eq!(worker.deferred_downloads.len(), MAX_DEFERRED_DOWNLOADS);
        assert_eq!(worker.deferred_downloads.front().unwrap().1, "M1");
        assert!(worker.download_queue.is_empty() && worker.active_downloads.is_empty());
        assert!(worker.active_download_names.lock().unwrap().is_empty());
        // Drained (and connected): released into the queue.
        worker.offline_drained = true;
        worker.connected = true;
        worker.release_deferred_downloads();
        assert!(worker.deferred_downloads.is_empty());
        drop(sink);

        // The quiet part of the queue holds at most 200.
        let (_runtime, _dir, mut worker, sink) = feedback_worker()?;
        for i in 0..MAX_BACKGROUND_QUEUED {
            worker.download_queue.push_back(fake_queued(&format!("{i:04x}"), false));
        }
        stored_image(&mut worker, "e@s.whatsapp.net", "E1", 4, 1000, Some("/p"))?;
        worker.quiet_downloads.insert("E1".into());
        worker.enqueue_download("e@s.whatsapp.net".into(), "E1".into(), false)?;
        assert_eq!(worker.download_queue.len(), MAX_BACKGROUND_QUEUED);
        assert!(!worker.quiet_downloads.contains("E1"));
        assert!(failures(&sink).is_empty(), "dropped quietly");
        // A click is never bounded (here it reaches the offline check).
        worker.enqueue_download("e@s.whatsapp.net".into(), "E1".into(), true)?;
        assert_eq!(failures(&sink), vec!["E1".to_owned()]);
        Ok(())
    }

    #[test]
    fn media_unavailable_recheck_runs_once_and_downloads_nothing() -> Result<()> {
        let (_runtime, _dir, mut worker, _sink) = feedback_worker()?;
        let chat = "r@s.whatsapp.net";
        stored_image(&mut worker, chat, "KEYED", 1, 1000, Some("/v/t62/abc"))?;
        stored_image(&mut worker, chat, "NOPATH", 2, 1000, None)?;
        worker.store.batch(|b| {
            b.set_media_unavailable(chat, "KEYED", true)?;
            b.set_media_unavailable(chat, "NOPATH", true)
        })?;
        let marked = |w: &Worker, id: &str| w.store.media_unavailable_marked_before(i64::MAX).unwrap()
            .iter().any(|(_, i, _)| i == id);
        // Marks younger than a week stay.
        assert_eq!(worker.recheck_media_unavailable_at(now_secs())?, 0);
        assert!(marked(&worker, "KEYED"));
        // The marker is set by that run: re-arm it as a relink does.
        worker.store.batch(|b| b.set_meta(MEDIA_RECHECK_MARKER, "0"))?;
        let later = now_secs() + 8 * 24 * 3600;
        assert_eq!(worker.recheck_media_unavailable_at(later)?, 1);
        assert!(!marked(&worker, "KEYED"));
        assert!(marked(&worker, "NOPATH"), "no direct path: still unavailable");
        assert!(worker.download_queue.is_empty() && worker.active_downloads.is_empty());
        // Once only.
        worker.store.batch(|b| b.set_media_unavailable(chat, "KEYED", true))?;
        assert_eq!(worker.recheck_media_unavailable_at(later)?, 0);
        assert!(marked(&worker, "KEYED"));
        Ok(())
    }

    #[test]
    fn download_backoff_schedule_is_exponential() {
        assert_eq!(MAX_CONCURRENT_DOWNLOADS, 4);
        assert_eq!(DOWNLOAD_RETRY_BACKOFF_MS, [500, 1500, 3500]);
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
        let business_paused_until = store.meta(BUSINESS_PAUSED_UNTIL).ok().flatten()
            .and_then(|v| v.parse().ok()).unwrap_or(0);
        let mut deep = crate::deep_history::DeepSync::default();
        if store.meta(crate::deep_history::STATE).ok().flatten().as_deref() == Some(crate::deep_history::RUNNING) {
            deep.start();
        }
        Self {
            config,
            store,
            runtime,
            sink,
            tx,
            client: None,
            bot: None,
            inbox_wake: Arc::new(AtomicBool::new(false)),
            replaying_history: false,
            offline_drained: false,
            held: std::cell::RefCell::new(None),
            app_state_failures: Default::default(),
            sync_report: None,
            expiry_alarm: None,
            lids,
            me_pn,
            me_lid,
            awaiting_ack: HashMap::new(),
            ack_deadlines: HashMap::new(),
            send_backoff: HashMap::new(),
            connection_epoch: 0,
            terminal_link: None,
            link_restricted_until: None,
            logout_requested: false,
            pair_generation: Arc::new(AtomicU64::new(0)),
            pair_gate: Arc::new(tokio::sync::Mutex::new(())),
            pair_in_flight: false,
            pair_code_visible: false,
            pair_blocked_until: None,
            reachout_restricted: false,
            in_flight: HashSet::new(),
            attempts: HashMap::new(),
            action_in_flight: None,
            action_ack: None,
            active_downloads: HashMap::new(),
            download_queue: std::collections::VecDeque::new(),
            deferred_downloads: std::collections::VecDeque::new(),
            active_download_names: Arc::new(Mutex::new(HashSet::new())),
            upload_tasks: HashMap::new(),
            action_backoff_until: None,
            arrival_downloads: 0,
            group_refresh: Refresh::new(Duration::from_secs(6 * 3600)),
            group_remaining: None,
            privacy_refresh: Refresh::new(Duration::from_secs(300)),
            blocklist_refresh: Refresh::new(Duration::from_secs(300)),
            refresh_requests: 0,
            refresh_writes: 0,
            refresh_updates: 0,
            refresh_peak_group_bytes: 0,
            sync_counters: SyncCounters::default(),
            replays_attempted: HashSet::new(),
            lid_source: None,
            lid_in_flight: HashSet::new(),
            lid_unresolved: HashMap::new(),
            lid_unresolved_order: std::collections::VecDeque::new(),
            contacts_refresh: Refresh::new(crate::sync_policy::CONTACT_SYNC_WINDOW),
            communities_refresh: Refresh::new(crate::sync_policy::COMMUNITIES_FRESHNESS),
            communities_run: 0,
            communities_failures: 0,
            scheduled_held: HashSet::new(),
            link_generation: 0,
            communities_pass_generation: 0,
            channels_refresh: Refresh::new(crate::sync_policy::CHANNELS_FRESHNESS),
            channels_failures: 0,
            contact_sync_wanted: false,
            paired_this_run: false,
            business_refresh: Refresh::new(crate::sync_policy::BUSINESS_PASS_THROTTLE),
            business_new: HashSet::new(),
            business_failures: 0,
            deep,
            deep_reported: String::new(),
            business_groups: Vec::new(),
            business_paused_until,
            business_rate_limits: 0,
            business_initial_open: false,
            business_source: None,
            phone_sync_generation: 0,
            phone_sync_task: None,
            call: None,
            presence: HashMap::new(),
            quiet_downloads: HashSet::new(),
            thumb_queue: VecDeque::new(),
            thumbs_active: HashSet::new(),
            thumbs_failed: HashSet::new(),
            reupload_retries: HashMap::new(),
            channel_refreshed: HashMap::new(),
            thumb_counts: (0, 0),
            connected: false,
            active: false,
            watched: None,
            watched_presences: HashSet::new(),
            stop: Arc::new(AtomicBool::new(false)),
            media,
            video: Arc::new(crate::video::VideoShared::default()),
            uploading: HashSet::new(),
            history: crate::history::HistoryCoordinator::default(),
            picture_queue: std::collections::VecDeque::new(),
            picture_pending: HashSet::new(),
            pictures_in_flight: 0,
            picture_retry: HashMap::new(),
            profile_photo_revision: 0,
            newsletter_picture_urls: HashMap::new(),
        }
    }

    fn emit(&self, event: Event) {
        if let Some(held) = self.held.borrow_mut().as_mut() {
            held.push(Held::Event(event));
            return;
        }
        self.sink.emit(self.config.id, event);
    }

    /// Runs `action` now, or once the open outer batch commits.
    fn after_commit(&mut self, action: Held) {
        if let Some(held) = self.held.borrow_mut().as_mut() {
            held.push(action);
            return;
        }
        self.run_held(action);
    }

    fn run_held(&mut self, action: Held) {
        match action {
            Held::Event(event) => self.sink.emit(self.config.id, event),
            Held::Download { chat, id } => {
                // ZF6: during catch-up the backlog's media waits, so the
                // drain is not competing with dozens of downloads.
                if !self.offline_drained {
                    if self.deferred_downloads.len() >= MAX_DEFERRED_DOWNLOADS {
                        self.deferred_downloads.pop_front();
                    }
                    self.deferred_downloads.push_back((chat, id));
                    return;
                }
                self.start_arrival_download(chat, id);
            }
            Held::PollVote { chat, poll_id, voter, enc_payload, enc_iv, ts_ms, inbox_seq } => {
                self.open_poll_vote(chat, poll_id, voter, enc_payload, enc_iv, ts_ms, inbox_seq);
            }
        }
    }

    /// Opens one archive transaction for a burst of inbox records or live
    /// events; `emit` and `after_commit` hold their effects until
    /// `end_batch`. False (and nothing held) if it could not open: callers
    /// then write as before, one transaction per `store.batch`.
    fn begin_batch(&mut self) -> bool {
        match self.store.begin_outer() {
            Ok(()) => {
                *self.held.borrow_mut() = Some(Vec::new());
                true
            }
            Err(e) => {
                log::warn!("archive batch could not start: {e:#}");
                false
            }
        }
    }

    /// Commits the batch, then releases what it held. If the commit fails
    /// nothing it held happens: no event or notification for rows that are
    /// not there. Inbox records stay queued and project again.
    fn end_batch(&mut self) {
        let held = self.held.borrow_mut().take().unwrap_or_default();
        match self.store.end_outer(true) {
            Ok(()) => {
                for action in merge_held(held) {
                    self.run_held(action);
                }
            }
            Err(e) => log::warn!("an archive batch did not commit; {} held effects dropped: {e:#}", held.len()),
        }
    }

    fn held_len(&self) -> usize {
        self.held.borrow().as_ref().map_or(0, Vec::len)
    }

    /// Forgets what was held since `mark` (a record rolled back).
    fn drop_held_since(&self, mark: usize) {
        if let Some(held) = self.held.borrow_mut().as_mut() {
            held.truncate(mark);
        }
    }

    fn run(&mut self, rx: mpsc::Receiver<Input>, session_lock: Arc<std::fs::File>, key: StoreKey) {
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
        // Broadcast-list messages older builds filed under the list's id.
        match self.store.batch(|b| b.rehome_received_broadcasts()) {
            Ok(0) => {}
            Ok(n) => {
                log::info!("{n} broadcast-list chats moved to their senders' chats");
                self.emit(Event::ChatsChanged);
            }
            Err(e) => log::warn!("moving broadcast-list messages failed: {e:#}"),
        }
        // The official WhatsApp account (0@s.whatsapp.net) has no contact card,
        // push name or user info, so without this it is titled "+0".
        if let Err(e) = self.store.batch(|b| {
            b.set_business_name(crate::store::OFFICIAL_WHATSAPP_JID, Some("WhatsApp"), Some(true))
                .map(|_| ())
        }) {
            log::warn!("naming the official WhatsApp account failed: {e:#}");
        }
        // Older builds stamped business_checks before alternate/level lookups resolved.
        if self.store.meta("business_check_v2").ok().flatten().is_none() {
            if let Err(e) = self.store.batch(|b| {
                b.reset_unverified_business_checks()?;
                b.set_meta("business_check_v2", "1")
            }) {
                log::warn!("resetting unverified business checks failed: {e:#}");
            }
        }
        if let Err(e) = self.purge_expired() {
            log::warn!("purging expired messages at startup failed: {e:#}");
        }
        self.drain_inbox();
        self.start_watchdog();
        if !self.config.offline {
            self.start_bot(session_lock.clone(), key);
        }
        // An input that ended a live batch, handled next.
        let mut carried: Option<Input> = None;
        loop {
            let input = match carried.take() {
                Some(input) => input,
                None => match rx.recv() {
                    Ok(input) => input,
                    Err(_) => break,
                },
            };
            match input {
                Input::Cmd(Command::Shutdown) => break,
                Input::Cmd(cmd) => {
                    if let Command::Download { id, .. } = &cmd {
                        // A visible request can join a download started by background prefetch.
                        self.quiet_downloads.remove(id.strip_suffix("#audio").unwrap_or(id));
                    }
                    if let Err(e) = self.command(cmd) {
                        log::warn!("command failed: {e:#}");
                        self.emit(Event::Error(format!("{e:#}")));
                    }
                }
                Input::Wa(event) => carried = self.live_batch(event, &rx),
                Input::DrainDurable => {
                    self.inbox_wake.store(false, Ordering::Release);
                    self.drain_inbox();
                }
                Input::ReplayFinished { key, verdict } => self.replay_finished(key, verdict),
                Input::ContactSyncDone { epoch, ok } => self.contact_sync_done(epoch, ok),
                Input::LidResolved { epoch, lid, result } => self.lid_resolved(epoch, lid, result),
                Input::HistoryReplayFinished => {
                    self.replaying_history = false;
                    self.report_sync();
                }
                Input::OlderSent { request_id, result } => {
                    match result {
                        Ok(()) => self.history.older_sent(&request_id),
                        Err(e) => {
                            log::warn!("fetch_message_history_with_id failed ({request_id}): {e}");
                            if let Some(done) = self.history.older_failed(&request_id, Instant::now())
                            {
                                self.older_finished(done);
                            }
                        }
                    }
                }
                Input::EmptyHistory(answer) => self.empty_history(answer),
                Input::StatusPublished { id, message } => {
                    if let Err(e) = self.store_published_status(&id, &message) {
                        self.emit(Event::Error(format!("Could not store the published status: {e:#}")));
                    }
                }
                Input::StatusRevoked { id } => {
                    let _ = self.apply(Applied::Revoke { chat: store::STATUS_CHAT.to_owned(), id, author: self.me(), any_author: false });
                }
                Input::StatusMuteApplied { sender, muted } => {
                    if self.store.batch(|b| b.set_status_mute(&sender, muted)).is_ok() {
                        self.emit(Event::ChatsChanged);
                    }
                }
                Input::SendDone { chat, id, epoch, result } => self.send_done(chat, id, epoch, result),
                Input::PairCodeDone { generation, result } => self.finish_pair_code(generation, result),
                Input::LogoutFinished { confirmed } => self.finish_logout(confirmed),
                Input::BotReady(Ok((client, bot))) => {
                    if self.terminal_link.is_some() {
                        client.set_auto_reconnect(false);
                    }
                    self.client = Some(client);
                    self.bot = Some(bot);
                }
                Input::BotReady(Err(e)) => self.emit(Event::Link(LinkState::Failed(e))),
                Input::Uploaded { chat, id, message } => {
                    self.uploading.remove(&id);
                    self.upload_tasks.remove(&id);
                    log::debug!("media upload done");
                    if !self.store.is_unsent_media(&chat, &id).unwrap_or(false) {
                        continue;
                    }
                    use whatsapp_rust::waproto::protobuf::Message as _;
                    if let Err(e) = self.store.batch(|b| b.set_raw(&chat, &id, &message.encode_to_vec())) {
                        log::warn!("saving uploaded media failed: {e:#}");
                    }
                    self.dispatch(chat, id, *message);
                }
                Input::UploadFailed { chat, id, error } => {
                    self.uploading.remove(&id);
                    self.upload_tasks.remove(&id);
                    log::warn!("media upload failed: {error}");
                    if self.store.batch(|b| b.advance_status(&chat, &id, status::FAILED)).unwrap_or(false) {
                        self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::Error("Could not send the file.".into()));
                }
                Input::BusinessNames(names) => {
                    self.save_business_names(names, Vec::new());
                }
                Input::BusinessRefreshDone { epoch, asked, more, pass } => {
                    for (a, b) in &pass.pairs {
                        if let Err(e) = self.learn_pair(a, b) {
                            log::warn!("saving a business lookup's identity failed: {e:#}");
                        }
                    }
                    self.business_refresh_done(epoch, asked, more, pass);
                }
                Input::GroupInventory { epoch, ids } if epoch == self.connection_epoch => {
                    self.group_refresh.finish(Instant::now(), ids.is_some());
                    if let Some(ids) = ids.filter(|ids| !ids.is_empty()) {
                        self.group_remaining = Some(ids);
                        self.group_refresh.invalidate();
                        self.sync_groups();
                    }
                }
                Input::GroupsSynced { epoch, completed, groups } if epoch == self.connection_epoch => {
                    self.apply_group_refresh(completed, groups);
                }
                Input::GroupLinksFetched { epoch, link_gen, links } => self.apply_group_links(epoch, link_gen, links),
                Input::Blocklist { epoch, jids } if epoch == self.connection_epoch => {
                    let mut committed = false;
                    if let Some(jids) = jids.filter(|_| !self.blocklist_refresh.obsolete()) {
                        let mut jids: Vec<String> = jids.iter().map(|j| self.canonical(j)).collect();
                        jids.sort_unstable();
                        jids.dedup();
                        if let Ok(changed) = self.store.batch(|b| b.update_blocklist(&jids)) {
                            committed = true;
                            if changed {
                                self.refresh_writes += 1;
                                self.refresh_updates += 1;
                                self.emit(Event::BlockedChanged);
                            }
                        }
                    }
                    self.blocklist_refresh.finish(Instant::now(), committed);
                }
                Input::PrivacyFetched { epoch, values } if epoch == self.connection_epoch => {
                    let mut committed = false;
                    if let Some(mut values) = values.filter(|_| !self.privacy_refresh.obsolete()) {
                        values.sort_unstable();
                        if let Ok(encoded) = serde_json::to_string(&values) {
                            let changed = self.store.meta("privacy_settings").ok().flatten().as_ref() != Some(&encoded);
                            committed = !changed || self.store.batch(|b| {
                                if let Some((_, value)) = values.iter().find(|(name, _)| name == "readreceipts") {
                                    b.set_meta("read_receipts", value)?;
                                }
                                b.set_meta("privacy_settings", &encoded)
                            }).is_ok();
                            if committed && changed {
                                self.refresh_writes += 1;
                                self.refresh_updates += 1;
                                self.emit(Event::Privacy(values));
                            }
                        }
                    }
                    self.privacy_refresh.finish(Instant::now(), committed);
                }
                Input::PrivacyInvalidated { epoch, receipts } if epoch == self.connection_epoch => {
                    if let Some(receipts) = receipts {
                        let _ = self.store.batch(|b| b.set_meta("read_receipts", &receipts));
                    }
                    self.privacy_refresh.invalidate();
                    self.refresh_account_state();
                }
                Input::GroupInventory { .. } | Input::GroupsSynced { .. } | Input::Blocklist { .. }
                | Input::PrivacyFetched { .. } | Input::PrivacyInvalidated { .. } => {}
                Input::BlockDone { jid, blocked, error } => match error {
                    Some(e) => {
                        let what = if blocked { "block" } else { "unblock" };
                        self.emit(Event::Error(format!("Could not {what} the contact: {e}")));
                    }
                    None => {
                        if let Err(e) = self.store.batch(|b| b.set_blocked(&jid, blocked)) {
                            log::warn!("saving the blocklist failed: {e:#}");
                        }
                        self.blocklist_refresh.invalidate();
                        self.emit(Event::BlockedChanged);
                    }
                },
                Input::ReportDone { sent, error } => match error {
                    Some(e) if sent == 0 => self.emit(Event::Error(format!("Could not send the report: {e}"))),
                    _ => self.emit(Event::SyncStatus {
                        kind: "notice".into(),
                        active: false,
                        ok: true,
                        text: "Reported to WhatsApp".into(),
                    }),
                },
                Input::CallStarted(handle) => self.call_started(handle),
                Input::CallFailed(reason) => {
                    log::warn!("call failed: {reason}");
                    self.end_call_state("failed", &reason);
                }
                Input::CallPhase { id, phase } => self.call_phase(&id, &phase),
                Input::CallRoster { id, participants } => {
                    let me = self.me();
                    let mut people: Vec<String> = Vec::new();
                    for jid in participants {
                        let jid = jid.parse::<Jid>().map(|j| self.canonical(&j)).unwrap_or(jid);
                        if jid != me && !people.contains(&jid) {
                            people.push(jid);
                        }
                    }
                    if let Some(call) = self.call.as_mut().filter(|c| c.id == id && c.participants != people) {
                        call.participants = people;
                        self.emit_call();
                    }
                }
                Input::ScheduledTick => self.scheduled_tick(),
                Input::ConnectStage { epoch, stage } => self.connect_stage(epoch, stage),
                Input::BanLifted => self.ban_lifted(),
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
                Input::FavoritesRefused => {
                    if let Err(e) = self.store.batch(|b| b.delete_meta(FAVORITES_REPLAYED)) {
                        log::warn!("favorites: {e:#}");
                    }
                    self.replays_attempted.remove(FAVORITES_REPLAYED);
                    self.replay_favorites();
                    self.emit(Event::Error("Could not change your favorites. Try again.".into()));
                }
                Input::FavoriteDownloaded { name, gone } => {
                    self.active_downloads.remove(&name);
                    self.active_download_names.lock().unwrap().remove(&name);
                    if gone {
                        if let Err(e) = self.store.batch(|b| b.set_sticker_unavailable(&name)) {
                            log::warn!("saving sticker state failed: {e:#}");
                        }
                    }
                    self.emit(Event::StickersChanged);
                    self.pump_downloads();
                }
                Input::ProfilePhotoSaved { jid, pic_id, jpeg } => {
                    self.profile_photo_revision += 1;
                    let cache_result = (|| -> Result<()> {
                        let name = if jpeg.is_empty() {
                            String::new()
                        } else {
                            let (_, name) = media::content_name(&jpeg);
                            self.media.put(&name, &jpeg)?;
                            name
                        };
                        self.store.batch(|b| {
                            b.set_picture(&jid, &pic_id, &name, now_secs())?;
                            b.set_full_picture(&jid, &pic_id, &name, now_secs())
                        })
                    })();
                    if let Err(e) = cache_result {
                        log::warn!("caching own profile photo failed: {e:#}");
                        let _ = self.store.batch(|b| b.expire_picture(&jid));
                    }
                    self.emit(Event::PictureChanged { jid });
                    self.emit(Event::ProfileUpdated {
                        field: ProfileField::Photo,
                        value: String::new(),
                        error: None,
                    });
                }
                Input::GroupDone { chat, outcome } => {
                    if let Err(e) = self.group_done(chat, outcome) {
                        log::warn!("group result: {e:#}");
                    }
                }
                Input::LidPairs(pairs) => {
                    for (a, b) in pairs {
                        if let Err(e) = self.learn_pair(&a, &b) {
                            log::warn!("group metadata lid pair failed: {e:#}");
                        }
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
                Input::Emit(event) => {
                    if let Event::Privacy(values) = &event
                        && let Some((_, value)) = values.iter().find(|(category, _)| category == "readreceipts")
                        && let Err(e) = self.store.batch(|b| b.set_meta("read_receipts", value)) {
                        log::warn!("saving read-receipt preference: {e:#}");
                    }
                    self.emit(event);
                }
                Input::FullHistorySendFailed { id } => {
                    if let Err(e) = self.finish_full_history(&id, crate::full_history::State::Failed) {
                        log::warn!("full history: {e:#}");
                    }
                }
                Input::PhoneSyncFinished { generation, ok, synced } => {
                    for name in &synced {
                        self.app_state_failures.remove(name);
                    }
                    self.finish_phone_sync(generation, ok);
                    self.report_sync();
                }
                Input::PictureFetched { epoch, jid, pic_id, cache_name, profile_revision, outcome, backoff } => {
                    self.picture_fetched(epoch, jid, pic_id, cache_name, profile_revision, outcome, backoff);
                }
                Input::FullPictureFetched { jid, pic_id, cache_name, unchanged, profile_revision } => {
                    if jid == self.me() && profile_revision != self.profile_photo_revision {
                        continue;
                    }
                    if let Err(e) = self.store.batch(|b| b.set_full_picture(&jid, &pic_id, &cache_name, now_secs())) {
                        log::warn!("saving full picture failed: {e:#}");
                    }
                    if !unchanged {
                        self.emit(Event::FullPicture { jid, name: cache_name });
                    }
                }
                Input::MediaRefreshed { chat, id, raw } => {
                    if let Err(e) = self.store.batch(|b| b.set_raw(&chat, &id, &raw)) {
                        log::warn!("saving refreshed media path failed: {e:#}");
                    }
                }
                Input::DownloadProgress { name, done, total } => {
                    if let Some(active) = self.active_downloads.get_mut(&name) {
                        active.last_done = done;
                        active.last_total = total;
                        let consumers = active.consumers.clone();
                        for (chat, id) in consumers {
                            self.emit(Event::MediaProgress { chat, id, done, total });
                        }
                    }
                }
                Input::CommunitiesListed { epoch, run, list } => self.communities_listed(epoch, run, list),
                Input::CommunitiesRefresh => self.invalidate_communities(),
                Input::CommunityChanged { text } => {
                    self.invalidate_communities();
                    self.emit(Event::SyncStatus { kind: "notice".into(), active: false, ok: true, text });
                }
                Input::EventAnswered { key, going } => {
                    let _ = self.store.batch(|b| b.set_meta(&key, if going { "going" } else { "not_going" }));
                    let text = if going { "You're going. The organizer sees your answer." } else { "You answered that you can't go." };
                    self.emit(Event::SyncStatus { kind: "notice".into(), active: false, ok: true, text: text.into() });
                }
                Input::ChatLabelFailed { chat, label, on } => {
                    if self.store.batch(|b| b.set_chat_label(&label, &chat, !on)).is_ok() {
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::Error("Could not change the chat's label. Try again.".into()));
                }
                Input::ContactSaved { jid, full_name, first_name } => {
                    let at = now_secs() * 1000;
                    if self.store.batch(|b| b.contact_names(&jid, Some(&full_name), Some(&first_name), at)).unwrap_or(false) {
                        self.emit(Event::IdentityChanged { jid, alias: None });
                        self.emit(Event::ChatsChanged);
                    }
                    let text = if full_name.is_empty() { "Contact removed." } else { "Contact saved." };
                    self.emit(Event::SyncStatus { kind: "notice".into(), active: false, ok: true, text: text.into() });
                }
                Input::MessageKept { chat, id, keep } => {
                    if self.store.batch(|b| b.set_kept(&chat, &id, keep)).is_ok_and(|changed| !changed.is_empty()) {
                        self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                    }
                }
                Input::ChannelsListed(channels) => {
                    let ok = match self.project_channels(channels) {
                        Ok(()) => true,
                        Err(e) => {
                            log::warn!("channels: {e:#}");
                            false
                        }
                    };
                    self.channels_listed(ok);
                }
                Input::ChannelsListFailed { epoch } => {
                    if epoch == self.connection_epoch {
                        self.channels_listed(false);
                    }
                }
                Input::ChannelMessages { chat, messages } => {
                    if let Err(e) = self.project_channel_messages(&chat, messages) {
                        log::warn!("channel posts: {e:#}");
                    }
                }
                Input::RetryDownload { chat, id } => {
                    if !self.has_download_consumer(&chat, &id) {
                        log::debug!("retrying an unanswered phone re-upload");
                        if let Err(e) = self.enqueue_download(chat, id, false) {
                            log::warn!("media retry: {e:#}");
                        }
                    }
                }
                Input::Downloaded { name, error } => {
                    self.handle_downloaded(name, error);
                }
                Input::ThumbDownloaded { chat, id, name, error } => {
                    self.thumbs_active.remove(&name);
                    match error {
                        None => {
                            self.thumb_counts.0 += 1;
                            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                        }
                        Some(e) => {
                            self.thumb_counts.1 += 1;
                            self.thumbs_failed.insert(name);
                            if self.thumb_counts.1 <= 3 {
                                log::info!("server thumbnail failed: {}", short_error(&e));
                            }
                        }
                    }
                    let (ok, failed) = self.thumb_counts;
                    if ok + failed == 1 || (ok + failed) % 50 == 0 {
                        log::info!("server thumbnails: {ok} ok, {failed} failed");
                    }
                    self.pump_thumbs();
                }
                Input::PumpActions => self.pump_actions(),
                Input::PollVoteDecrypted { chat, poll_id, voter, options, ts_ms, inbox_seq } => {
                    match self.store.batch(|b| {
                        let changed = b.set_poll_vote(&chat, &poll_id, &voter, &options, ts_ms)?;
                        if let Some(seq) = inbox_seq { b.finish_inbound(seq)?; }
                        Ok(changed)
                    }) {
                        Ok(true) => self.emit(Event::MessagesChanged { chat, ids: vec![poll_id] }),
                        Ok(false) => {}
                        Err(e) => log::warn!("storing a poll vote failed: {e:#}"),
                    }
                }
                Input::PollCreated { chat, id, raw, name } => {
                    let me = self.me();
                    // Polls and events: stored as the phone would show them.
                    let (kind, text) = wa::Message::decode_from_slice(&raw).ok()
                        .and_then(|m| match content::classify(&m) {
                            Classified::Show { kind, text } => Some((kind, text)),
                            _ => None,
                        })
                        .unwrap_or((content::kind::POLL, Some(name.clone())));
                    let text = text.unwrap_or(name);
                    let stored = self.store.batch(|b| {
                        b.upsert_message(&NewMessage {
                            chat: &chat,
                            id: &id,
                            sender: &me,
                            from_me: true,
                            ts: now_secs(),
                            kind,
                            text: Some(&text),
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
                Input::ActionDone { seq, chat, target, action, epoch, error } => {
                    if epoch == self.connection_epoch { self.action_done(seq, chat, target, action, error); }
                }
                Input::ReadPageDone { seq, sender, through, sent, app_state_only, epoch } => {
                    if epoch == self.connection_epoch && self.action_in_flight == Some(seq) {
                        self.action_in_flight = None;
                        let result = self.store.batch(|b| if sent {
                            if app_state_only { b.finish_action(seq) }
                            else { b.finish_read_page(seq, sender.as_deref(), through) }
                        } else {
                            b.defer_read_action(seq, now_secs())
                        });
                        if result.is_ok() { self.pump_actions(); }
                        else { log::warn!("could not save read receipt progress"); }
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
        self.halt();
    }

    /// Stops the timers and the protocol client.
    fn halt(&mut self) {
        self.stop.store(true, Ordering::Release);
        if let Some((_, alarm)) = self.expiry_alarm.take() { alarm.abort(); }
        if let Some(bot) = self.bot.take() {
            let _ = self.runtime.block_on(async {
                tokio::time::timeout(Duration::from_secs(3), bot.shutdown()).await
            });
        }
    }

    /// The worker panicked: nothing more is processed, so the link goes
    /// down and the UI is told to restart. The open archive transaction,
    /// if any, rolls back when the worker is dropped.
    fn halt_after_panic(&mut self) {
        log::error!("account worker stopped after an internal error");
        self.connected = false;
        self.held.replace(None);
        self.halt();
        self.sink.emit(self.config.id, Event::Link(LinkState::Failed(
            "Whatagram hit an internal error and stopped this account. Restart Whatagram to reconnect.".into(),
        )));
    }

    fn start_bot(&self, session_lock: Arc<std::fs::File>, key: StoreKey) {
        let tx = self.tx.clone();
        let session = self.config.dirs.session_db();
        let account = self.config.id;
        let archive = self.config.dirs.archive_db();
        let inbox_wake = self.inbox_wake.clone();
        let device = self.config.device_name.clone();
        self.runtime.spawn(async move {
            let result = async {
                let store = crate::session::open(account, session, session_lock).await?;
                let notify = tx.clone();
                let inbox = tokio::task::spawn_blocking(move || Inbox::open(&archive, &key, move || {
                    if !inbox_wake.swap(true, Ordering::AcqRel) { let _ = notify.send(Input::DrainDurable); }
                })).await??;
                let empty = tx.clone();
                let inbox = inbox.on_empty_history(move |answer| { let _ = empty.send(Input::EmptyHistory(answer)); });
                let events = tx.clone();
                let bot = Bot::builder()
                    .with_backend(store)
                    // Resolves on every dial and races the address families,
                    // so a broken IPv6 path or a network change can't pin the
                    // reconnect to a dead address. Only the protocol socket:
                    // the VoIP relay dials its own.
                    .with_transport_factory(crate::transport::HappyEyeballsTransportFactory::new())
                    .with_inbound_durability_hook(inbox.clone())
                    .with_history_sync_durability_hook(inbox)
                    .with_device_props(
                        // WhatsApp for Windows' own row (UWP + full sync + on-demand
                        // history), so the phone backfills a year and answers
                        // "load older" requests. Sent only when linking a device.
                        DevicePropsOverride::new()
                            .with_os(device)
                            .with_platform_type(wa::device_props::PlatformType::UWP)
                            .with_require_full_sync(true)
                            .with_history_sync_config({
                                let mut config = whatsapp_rust::wacore::store::device::default_history_sync_config();
                                config.full_sync_days_limit = Some(365);
                                config.on_demand_ready = Some(true);
                                config.complete_on_demand_ready = Some(true);
                                config
                            }),
                    )
                    // We announce availability from window focus ourselves.
                    .with_presence_policy(PresencePolicy::Manual)
                    .on_event(move |event, _client| {
                        use whatsapp_rust::types::events::Event;
                        if !matches!(event.as_ref(), Event::Messages(batch) if batch.hook_committed) {
                            let _ = events.send(Input::Wa(event));
                        }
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

    fn drain_inbox(&mut self) {
        self.report_sync();
        if self.drain_inbox_batch() && !self.inbox_wake.swap(true, Ordering::AcqRel) {
            let _ = self.tx.send(Input::DrainDurable);
        }
        self.report_sync();
    }

    /// Projects queued inbox messages, up to `INBOX_BATCH` or `BATCH_WINDOW`,
    /// in one archive transaction, each record in its own savepoint. A
    /// history chunk is projected alone, outside any outer transaction: it
    /// already commits per conversation group and can outlast the window.
    /// True if records may remain.
    fn drain_inbox_batch(&mut self) -> bool {
        let first = match self.store.inbox_next(false) {
            Ok(Some(record)) => record,
            Ok(None) => return false,
            Err(_) => {
                log::warn!("durable archive recovery could not advance; it will retry");
                return false;
            }
        };
        if first.kind != inbox::MESSAGE {
            if self.project_history(&first.payload, Some((first.seq, first.applied)), first.session_id.as_deref()).is_err() {
                log::warn!("durable archive recovery could not advance; it will retry");
                return false;
            }
            return true;
        }
        let batched = self.begin_batch();
        let started = Instant::now();
        let (mut filed, mut failed) = (0usize, 0usize);
        let mut record = Some(first);
        while let Some(current) = record.take() {
            if self.project_inbox_message(&current, batched) {
                filed += 1;
            } else {
                failed += 1;
                if batched && !self.store.outer_alive() { break; }
            }
            if filed + failed >= INBOX_BATCH || started.elapsed() >= BATCH_WINDOW { break; }
            if let Ok(Some(next)) = self.store.inbox_next(false) && next.kind == inbox::MESSAGE {
                record = Some(next);
            }
        }
        if batched { self.end_batch(); }
        if failed > 0 {
            log::warn!("{failed} of {} durable records did not project; they stay queued and retry", filed + failed);
        }
        true
    }

    /// One inbox message: projected and removed from the inbox together, or
    /// neither. Inside a batch it runs in a savepoint, so a failure undoes
    /// only this record (and what it held) and the rest still commit. A
    /// failed record is deferred with the inbox backoff so it doesn't hold
    /// up the records behind it.
    fn project_inbox_message(&mut self, record: &inbox::Record, batched: bool) -> bool {
        let mark = self.held_len();
        if batched && self.store.savepoint().is_err() { return false; }
        let result = inbox::decode_message(record).and_then(|message| self.project_messages(&[message], Some(record.seq)));
        let ok = if batched {
            let released = self.store.release_savepoint(result.is_ok());
            result.is_ok() && released.is_ok()
        } else {
            result.is_ok()
        };
        if ok { return true; }
        self.drop_held_since(mark);
        if !batched || self.store.outer_alive() {
            let _ = self.store.batch(|b| b.defer_inbox(record.seq));
        }
        false
    }

    /// Handles a live protocol event, then any more already queued (up to
    /// `LIVE_BATCH` or `BATCH_WINDOW`) in the same archive transaction. The
    /// first input that is not a batchable event ends the batch and is
    /// returned, to be handled after the commit: commands keep their latency.
    fn live_batch(&mut self, first: Arc<whatsapp_rust::types::events::Event>, rx: &mpsc::Receiver<Input>) -> Option<Input> {
        if !batchable(&first) {
            self.live_event(&first);
            return None;
        }
        let batched = self.begin_batch();
        self.live_event(&first);
        if !batched { return None; }
        let started = Instant::now();
        let mut carried = None;
        let mut handled = 1;
        while handled < 1 + LIVE_BATCH && started.elapsed() < BATCH_WINDOW && self.store.outer_alive() {
            match rx.try_recv() {
                Ok(Input::Wa(event)) if batchable(&event) => {
                    self.live_event(&event);
                    handled += 1;
                }
                Ok(other) => {
                    carried = Some(other);
                    break;
                }
                Err(_) => break,
            }
        }
        self.end_batch();
        carried
    }

    fn live_event(&mut self, event: &whatsapp_rust::types::events::Event) {
        if let Err(e) = self.protocol_event(event) {
            log::warn!("event handling failed: {e:#}");
        }
    }

    fn replay_history(&mut self) {
        if !self.connected || self.replaying_history { return; }
        let Some(client) = self.client.clone() else { return };
        let Ok(Some(record)) = self.store.inbox_next(true) else { return };
        // Kept by an older build: no download can ever satisfy it.
        if matches!(crate::inbox::empty_history(&record.payload), Ok(Some(_))) {
            log::info!("dropping a history notification that carries nothing");
            if let Err(e) = self.store.batch(|batch| batch.drop_notification(record.seq)) {
                log::warn!("dropping an empty history notification failed: {e:#}");
            }
            return self.report_sync();
        }
        if self.store.batch(|batch| batch.defer_inbox(record.seq)).is_err() { return; }
        self.replaying_history = true;
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            if client.replay_history_sync_notification(&record.key, &record.payload).await.is_err() {
                log::warn!("a history notification is still pending; it will retry");
            }
            let _ = tx.send(Input::HistoryReplayFinished);
        });
    }

    fn report_sync(&mut self) {
        let pending = self.store.inbox_pending().unwrap_or(true);
        let active_inbox = self.store.inbox_active().unwrap_or(true);
        let active = (self.connected && !self.offline_drained) || active_inbox;
        let ok = self.connected && self.offline_drained && !pending && self.app_state_failures.is_empty();
        if self.sync_report.replace((active, ok)) != Some((active, ok)) {
            let text = if ok { "Message recovery complete" } else if active { "Synchronizing messages" }
                else { "Message recovery incomplete" };
            self.emit(Event::SyncStatus { kind: "message_recovery".into(), active, ok, text: text.into() });
        }
    }

    /// Detects process suspension: a wall-clock gap between ticks far longer
    /// than the tick. Ends when the worker stops.
    fn start_watchdog(&self) {
        let tx = self.tx.clone();
        let stop = self.stop.clone();
        self.runtime.spawn(async move {
            let mut last = SystemTime::now();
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
    /// that came due while Whatagram was closed goes once it is back).
    fn send_due_scheduled(&mut self) {
        if !self.connected {
            return;
        }
        let now = now_secs();
        let read = self.store.batch(|b| Ok((b.due_scheduled(now)?, b.due_scheduled(now - SCHEDULED_MAX_LATE_SECS)?)));
        let (due, late) = match read {
            Ok(read) => read,
            Err(e) => {
                log::warn!("reading scheduled messages failed: {e:#}");
                return;
            }
        };
        let mut held = 0;
        for sid in due {
            if self.scheduled_held.contains(&sid) {
                continue;
            }
            if late.contains(&sid) {
                self.scheduled_held.insert(sid);
                held += 1;
                continue;
            }
            self.send_scheduled_entry(sid);
        }
        if held > 0 {
            log::info!("scheduled messages held as overdue: {held}");
            self.emit(Event::Error(if held == 1 {
                "A scheduled message is more than an hour late and was not sent. Send or delete it from the chat's scheduled messages.".into()
            } else {
                format!("{held} scheduled messages are more than an hour late and were not sent. Send or delete them from their chats' scheduled messages.")
            }));
        }
    }

    /// Takes a scheduled message out and sends it. If nothing of it could be
    /// sent it goes back in the list, held, so it is never lost unseen.
    fn send_scheduled_entry(&mut self, sid: i64) {
        let entry = match self.store.batch(|b| b.take_scheduled(sid)) {
            Ok(Some(entry)) => entry,
            Ok(None) => return,
            Err(e) => {
                log::warn!("taking a scheduled message failed: {e:#}");
                return;
            }
        };
        self.scheduled_held.remove(&sid);
        let chat = entry.chat.clone();
        let backup = entry.clone();
        let (sent_any, error) = self.send_scheduled(entry);
        if let Some(e) = error {
            log::warn!("sending a scheduled message failed (partly sent: {sent_any})");
            log::debug!("scheduled send error: {e:#}");
            if sent_any {
                self.emit(Event::Error("Part of a scheduled message could not be sent.".into()));
            } else {
                match self.store.batch(|b| b.add_scheduled(&backup)) {
                    Ok(kept) => {
                        self.scheduled_held.insert(kept);
                        self.emit(Event::Error("A scheduled message could not be sent. It is still in the chat's scheduled messages.".into()));
                    }
                    Err(e) => {
                        log::warn!("keeping a failed scheduled message: {e:#}");
                        self.emit(Event::Error("A scheduled message could not be sent.".into()));
                    }
                }
            }
        }
        self.emit(Event::ScheduledChanged { chat });
    }

    /// Sends a scheduled message as the composer would have. Returns
    /// whether any part was accepted, and the first failure.
    fn send_scheduled(&mut self, entry: crate::store::Scheduled) -> (bool, Option<anyhow::Error>) {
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
            let mut visuals: Vec<OutgoingMedia> = Vec::new();
            let mut others: Vec<OutgoingMedia> = Vec::new();
            for (meta, bytes, thumbnail) in entry.files {
                let item = OutgoingMedia {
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
                    mentions: entry.mentions.clone(),
                    reply_to: None,
                    view_once: false,
                };
                if item.kind == content::kind::IMAGE || item.kind == content::kind::VIDEO {
                    visuals.push(item);
                } else {
                    others.push(item);
                }
            }
            if visuals.len() > 1 && others.is_empty() {
                Command::SendAlbum { chat: chat.clone(), items: visuals, reply_to: entry.reply_to }
            } else {
                let mut reply = entry.reply_to;
                let mut sent_any = false;
                let mut error = None;
                let mut note = |result: Result<()>| match result {
                    Ok(()) => sent_any = true,
                    Err(e) => { error.get_or_insert(e); }
                };
                if visuals.len() > 1 {
                    note(self.command(Command::SendAlbum {
                        chat: chat.clone(),
                        items: std::mem::take(&mut visuals),
                        reply_to: reply.take(),
                    }));
                } else {
                    others.splice(0..0, visuals);
                }
                for mut one in others {
                    one.reply_to = reply.take();
                    note(self.command(Command::SendMedia(Box::new(one))));
                }
                return (sent_any, error);
            }
        };
        match self.command(command) {
            Ok(()) => (true, None),
            Err(e) => (false, Some(e)),
        }
    }

    /// Deletes disappearing messages whose time is up and tells the UI.
    fn purge_expired(&mut self) -> Result<()> {
        let now = now_secs();
        if self.expiry_alarm.as_ref().is_some_and(|(at, _)| *at <= now) {
            self.expiry_alarm.take();
        }
        let expired = self.store.batch(|b| b.purge_expired(now))?;
        if let Some(at) = self.store.next_expiry()? { self.arm_expiry(at); }
        self.discard_protected_files()?;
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

    /// Deletes the files of disappeared and deleted view-once messages,
    /// unless another message uses the same one.
    fn discard_protected_files(&mut self) -> Result<()> {
        let files = self.store.protected_cache_cleanup()?;
        if files.is_empty() {
            return Ok(());
        }
        let mut keep = self.store.media_to_keep()?;
        keep.extend(self.store.cache_names_in_use(&files.iter().cloned().collect())?);
        for name in files {
            if keep.contains(&name) || self.media.discard(&name).is_ok() {
                self.store.batch(|b| b.finish_cache_cleanup(&name))?;
            }
        }
        Ok(())
    }

    /// The same right after a delete; what fails waits for the next purge.
    fn discard_deleted_files(&mut self) {
        if let Err(e) = self.discard_protected_files() {
            log::warn!("deleting protected files failed: {e:#}");
        }
    }

    fn arm_expiry(&mut self, at: i64) {
        if self.expiry_alarm.as_ref().is_some_and(|(scheduled, alarm)| *scheduled <= at && !alarm.is_finished()) {
            return;
        }
        if let Some((_, alarm)) = self.expiry_alarm.take() { alarm.abort(); }
        let tx = self.tx.clone();
        let delay = Duration::from_millis(at.saturating_mul(1000).saturating_sub(now_ms()).max(0) as u64);
        let alarm = self.runtime.spawn(async move {
            tokio::time::sleep(delay).await;
            let _ = tx.send(Input::PurgeExpired);
        });
        self.expiry_alarm = Some((at, alarm.abort_handle()));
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
        let learned = self.store.batch(|b| match b.link_lid(&l, &p)? {
            store::LidLink::New => b.merge_lid(&l, &p).map(Ok),
            other => Ok(Err(other)),
        })?;
        let merged = match learned {
            Ok(merged) => merged,
            Err(store::LidLink::Conflict) => {
                self.sync_counters.lid_conflicts += 1;
                log::info!("lid mapping conflict: kept the first mapping");
                return Ok(false);
            }
            Err(_) => return Ok(false),
        };
        let alias = lid.to_non_ad_string();
        let jid = pn.to_non_ad_string();
        self.lids.insert(l, p);
        let was_watched = self.watched.as_deref() == Some(alias.as_str());
        if was_watched { self.watched = Some(jid.clone()); }
        if let Some(call) = self.call.as_mut().filter(|call| call.peer == alias) { call.peer = jid.clone(); }
        if let Some(state) = self.presence.remove(&alias) {
            self.presence.entry(jid.clone()).or_insert(state);
        }
        self.watched_presences.remove(&alias);
        self.emit(Event::IdentityChanged { jid: jid.clone(), alias: Some(alias) });
        if merged {
            self.emit(Event::ChatsChanged);
        }
        if was_watched {
            self.watch_presence(jid);
        }
        Ok(true)
    }

    /// SY S2: asks the library for a LID's phone number, off the worker
    /// thread and once per LID at a time. The answer goes through
    /// `learn_pair`, so the merge and `IdentityChanged` follow as for a pair
    /// seen on the wire. Callers persist first, then resolve.
    fn resolve_lid(&mut self, jid: &Jid) {
        if !jid.is_lid() {
            return;
        }
        let lid = jid.user_base().to_owned();
        if self.lids.contains_key(&lid) || self.lid_in_flight.contains(&lid) {
            return;
        }
        // Already failed: its retry waits for the tick or the next connection.
        if self.lid_unresolved.contains_key(&lid) {
            return;
        }
        self.start_lid_lookup(lid);
    }

    fn lid_lookup_source(&self) -> Option<Arc<dyn LidSource>> {
        self.lid_source.clone().or_else(|| {
            self.client.clone().map(|client| Arc::new(ClientLids(client)) as Arc<dyn LidSource>)
        })
    }

    fn start_lid_lookup(&mut self, lid: String) {
        let Some(source) = self.lid_lookup_source() else { return };
        let Ok(jid) = format!("{lid}@lid").parse::<Jid>() else { return };
        self.lid_in_flight.insert(lid.clone());
        let epoch = self.connection_epoch;
        let tx = self.tx.clone();
        let lookup = source.lookup(jid);
        self.runtime.spawn(async move {
            let result = lookup.await;
            let _ = tx.send(Input::LidResolved { epoch, lid, result });
        });
    }

    fn lid_resolved(&mut self, epoch: u64, lid: String, result: std::result::Result<Option<String>, String>) {
        use crate::sync_policy::{LID_RETRY_BACKOFF, LID_UNRESOLVED_CAP};
        self.lid_in_flight.remove(&lid);
        // A mapping is protocol data whatever connection asked for it.
        if let Ok(Some(pn)) = &result {
            if let (Ok(l), Ok(p)) = (format!("{lid}@lid").parse::<Jid>(), format!("{pn}@s.whatsapp.net").parse::<Jid>()) {
                if let Err(e) = self.learn_pair(&l, &p) {
                    log::warn!("saving a resolved identity failed: {e:#}");
                    return;
                }
                self.lid_unresolved.remove(&lid);
                return;
            }
        }
        if let Err(e) = &result {
            log::debug!("lid lookup failed: {}", e.len());
        }
        if self.lids.contains_key(&lid) {
            self.lid_unresolved.remove(&lid);
            return;
        }
        let stale = epoch != self.connection_epoch;
        if !self.lid_unresolved.contains_key(&lid) {
            while self.lid_unresolved.len() >= LID_UNRESOLVED_CAP {
                let Some(old) = self.lid_unresolved_order.pop_front() else { break };
                self.lid_unresolved.remove(&old);
            }
            self.lid_unresolved_order.push_back(lid.clone());
        }
        let entry = self.lid_unresolved.entry(lid).or_insert(LidRetry { attempts: 0, next_at: None });
        if !stale {
            entry.attempts += 1;
        }
        entry.next_at = LID_RETRY_BACKOFF.get(entry.attempts.saturating_sub(1))
            .map(|wait| Instant::now() + if stale { Duration::ZERO } else { *wait });
        if entry.attempts > LID_RETRY_BACKOFF.len() {
            entry.next_at = None;
        }
    }

    /// Retries unresolved LIDs whose wait ran out. `reconnected` starts a
    /// fresh backoff round for all of them.
    fn retry_unresolved_lids(&mut self, reconnected: bool) {
        use crate::sync_policy::LID_LOOKUPS_PER_TICK;
        let now = Instant::now();
        if reconnected {
            for retry in self.lid_unresolved.values_mut() {
                *retry = LidRetry { attempts: 0, next_at: Some(now) };
            }
        }
        let due: Vec<String> = self.lid_unresolved_order.iter()
            .filter(|lid| !self.lid_in_flight.contains(*lid))
            .filter(|lid| self.lid_unresolved.get(*lid).and_then(|r| r.next_at).is_some_and(|at| at <= now))
            .take(LID_LOOKUPS_PER_TICK)
            .cloned()
            .collect();
        for lid in due {
            if self.lids.contains_key(&lid) {
                self.lid_unresolved.remove(&lid);
                continue;
            }
            self.start_lid_lookup(lid);
        }
        let unresolved = &self.lid_unresolved;
        self.lid_unresolved_order.retain(|lid| unresolved.contains_key(lid));
    }

    /// SY S3: a LID announced as moved to a new number. Its history stays
    /// where it is; later messages from the LID land on the new number.
    fn relink_lid(&mut self, lid: &Jid, pn: &Jid) -> Result<()> {
        let (l, p) = (lid.user_base().to_owned(), pn.user_base().to_owned());
        if self.store.batch(|b| b.relink_lid(&l, &p))? {
            self.lids.insert(l, p);
            self.emit(Event::IdentityChanged { jid: pn.to_non_ad_string(), alias: Some(lid.to_non_ad_string()) });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    fn invalidate_contact(&mut self, address: &Jid) -> Result<()> {
        let jid = self.canonical(address);
        if self.presence.remove(&jid).is_some() {
            self.emit(Event::Presence { chat: jid.clone(), online: false, last_seen: 0 });
        }
        let watched = self.watched.as_deref() == Some(jid.as_str());
        let cached = self.store.picture(&jid)?.is_some();
        self.store.batch(|b| b.expire_picture(&jid))?;
        if (watched || cached) && self.queue_picture(jid.clone()) {
            self.pump_pictures();
        }
        self.emit(Event::IdentityChanged { jid, alias: None });
        Ok(())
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

    /// Favorite stickers came in the first sync, before Whatagram kept them:
    /// replay that sync collection once so they arrive again.
    /// Labels set before this version were applied and dropped: read the
    /// collection that holds them once more, one time.
    fn replay_labels(&mut self) {
        // labels (v36) and chat locks (v37)
        self.replay_collection("regular_replayed_v37", whatsapp_rust::WAPatchName::Regular, "labels");
    }

    /// Favorites and the unarchive setting live in regular_high, synced
    /// before we read them: fetch that collection again once.
    fn replay_favorites(&mut self) {
        // Strict: a list we may write back must have been read in full.
        self.replay_collection_strict(FAVORITES_REPLAYED, whatsapp_rust::WAPatchName::RegularHigh, "favorites", true);
    }

    /// Shows this Favorites list and keeps it as it was sent.
    fn keep_favorites(&mut self, raw: &[String]) -> Result<()> {
        let chats: Vec<String> = raw.iter()
            .filter_map(|id| id.parse::<Jid>().ok())
            .map(|jid| self.canonical(&jid))
            .collect();
        self.store.batch(|b| {
            b.set_favorites(&chats)?;
            b.set_meta(FAVORITES_RAW, &raw.join("\n"))
        })
    }

    /// The list to send after this change, already shown here; None when
    /// the chat already is (or isn't) a favorite.
    fn change_favorites(&mut self, chat: &str, favorite: bool) -> Result<Option<Vec<String>>> {
        if self.store.meta(FAVORITES_REPLAYED)?.is_none() {
            bail!("Your favorites are still syncing with your phone. Try again in a moment.");
        }
        let raw: Vec<String> = match self.store.meta(FAVORITES_RAW)? {
            Some(raw) => raw.lines().filter(|id| !id.is_empty()).map(str::to_owned).collect(),
            None => self.store.favorites()?,
        };
        let chat = self.canonical_str(chat);
        let Some(list) = favorites_after(&raw, |id| self.canonical_str(id), &chat, &chat, favorite) else {
            return Ok(None);
        };
        self.keep_favorites(&list)?;
        Ok(Some(list))
    }

    fn replay_sticker_sync(&mut self) {
        self.replay_collection(FAVORITE_STICKERS_REPLAYED, whatsapp_rust::WAPatchName::RegularLow, "sticker sync");
    }

    /// SY S4, after ZapFast `recover_first_names`: contacts synced before
    /// first names were kept get them from one contact-collection snapshot.
    /// The marker is written only when the report lists the collection as
    /// synced. A new link skips it: its first sync carries first names.
    fn recover_contacts(&mut self) {
        if self.paired_this_run {
            if self.store.meta(CONTACTS_REPLAYED).ok().flatten().is_none() {
                let _ = self.store.batch(|b| b.set_meta(CONTACTS_REPLAYED, "1"));
            }
            return;
        }
        self.replay_collection_strict(CONTACTS_REPLAYED, whatsapp_rust::WAPatchName::CriticalUnblockLow, "contacts", true);
    }

    /// The phone asked us to resync contacts (`ContactSyncRequested`).
    fn contact_sync_requested(&mut self) {
        self.contact_sync_wanted = true;
        self.pump_contact_sync();
    }

    /// Runs at most one incremental contact resync per window, however
    /// many requests came in.
    fn pump_contact_sync(&mut self) {
        if !self.connected || !self.contact_sync_wanted {
            return;
        }
        let now = Instant::now();
        if !self.contacts_refresh.begin(now) {
            return;
        }
        self.contact_sync_wanted = false;
        self.sync_counters.contact_syncs += 1;
        let Some(client) = self.client.clone() else {
            self.contacts_refresh.finish(now, false);
            return;
        };
        let epoch = self.connection_epoch;
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            use whatsapp_rust::{AppStateResyncMode, WAPatchName};
            let ok = client
                .resync_app_state([WAPatchName::CriticalUnblockLow], AppStateResyncMode::Incremental)
                .await
                .is_ok_and(|report| report.synced.contains(&WAPatchName::CriticalUnblockLow));
            let _ = tx.send(Input::ContactSyncDone { epoch, ok });
        });
    }

    fn contact_sync_done(&mut self, epoch: u64, ok: bool) {
        if epoch != self.connection_epoch {
            return;
        }
        self.contacts_refresh.finish(Instant::now(), ok);
    }

    /// Replays one app-state collection from a snapshot, once. The marker
    /// is set only when the SDK's report says the collection synced (or the
    /// server refused it for good); anything else tries on the next
    /// connection (SY S1).
    fn replay_collection(&mut self, key: &'static str, name: whatsapp_rust::WAPatchName, what: &'static str) {
        self.replay_collection_strict(key, name, what, false);
    }

    /// `strict`: only a `synced` report sets the marker (a refusal or a
    /// snapshot MAC mismatch tries again next connection).
    fn replay_collection_strict(&mut self, key: &'static str, name: whatsapp_rust::WAPatchName, what: &'static str, strict: bool) {
        if self.store.meta(key).ok().flatten().is_some() || self.replays_attempted.contains(key) {
            return;
        }
        let Some(client) = self.client.clone() else { return };
        self.replays_attempted.insert(key);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            use whatsapp_rust::features::AppStateResyncMode;
            let result = client
                .resync_app_state([name], AppStateResyncMode::Snapshot)
                .await
                .map_err(|e| format!("{e:?}"));
            let verdict = replay_verdict_for(name, &result, strict);
            match (&result, verdict) {
                (Err(e), ReplayVerdict::Done) if e.contains("MAC mismatch") => {
                    log::info!("{what} replay: the server's copy was bad; the phone is asked for it");
                }
                (_, ReplayVerdict::Done) => log::info!("{what} replayed"),
                (_, ReplayVerdict::Retry) => log::warn!("{what} replay did not finish; trying on the next connection"),
                (_, ReplayVerdict::Fatal) => log::warn!("{what} replay refused by the server; giving up"),
            }
            let _ = tx.send(Input::ReplayFinished { key, verdict });
        });
    }

    fn replay_finished(&mut self, key: &'static str, verdict: ReplayVerdict) {
        if verdict == ReplayVerdict::Retry {
            return;
        }
        if let Err(e) = self.store.batch(|b| b.set_meta(key, "1")) {
            log::warn!("saving a replay marker failed: {e:#}");
        }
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

    /// WhatsApp's report: the reported message, or the chat's last five
    /// incoming messages, each as a spam_list IQ (what WA Web sends).
    fn report(&mut self, chat: String, message: String) -> Result<()> {
        use whatsapp_rust::spam_report::{SpamFlow, SpamReportRequest};
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            self.emit(Event::Error("You are offline. Try again when connected.".into()));
            return Ok(());
        };
        let targets = self.store.report_targets(&chat, &message, if message.is_empty() { 5 } else { 1 })?;
        if targets.is_empty() {
            self.emit(Event::Error("There are no messages from them to report.".into()));
            return Ok(());
        }
        let chat_jid: Jid = chat.parse().map_err(|e| anyhow!("bad id {chat}: {e:?}"))?;
        let group = chat_jid.server == Server::Group;
        let subject = if group { self.store.group_subject(&chat)? } else { None };
        let flow = match (message.is_empty(), group) {
            (false, _) => SpamFlow::MessageMenu,
            (true, true) => SpamFlow::GroupInfoReport,
            (true, false) => SpamFlow::ContactInfo,
        };
        let requests: Vec<SpamReportRequest> = targets
            .into_iter()
            .map(|(id, sender, ts)| SpamReportRequest {
                message_id: id,
                message_timestamp: u64::try_from(ts).unwrap_or(0),
                from_jid: Some(chat_jid.clone()),
                participant_jid: if group { sender.parse().ok() } else { None },
                group_jid: group.then(|| chat_jid.clone()),
                group_subject: subject.clone(),
                spam_flow: flow.clone(),
                ..Default::default()
            })
            .collect();
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let mut sent = 0;
            let mut error = None;
            for request in requests {
                match client.send_spam_report(request).await {
                    Ok(_) => sent += 1,
                    Err(e) => error = Some(e.to_string()),
                }
            }
            if let Some(e) = &error {
                log::warn!("report: {sent} sent, last error: {}", short_error(e));
            }
            let _ = tx.send(Input::ReportDone { sent, error });
        });
        Ok(())
    }

    fn has_download_consumer(&self, chat: &str, id: &str) -> bool {
        self.active_downloads
            .values()
            .any(|a| a.consumers.iter().any(|(c, i)| c == chat && i == id))
            || self
                .download_queue
                .iter()
                .any(|q| q.consumers.iter().any(|(c, i)| c == chat && i == id))
    }

    fn is_download_name_active(&self, name: &str) -> bool {
        self.active_downloads.contains_key(name)
            || self.download_queue.iter().any(|q| q.cache_name == name)
    }

    fn download_favorite(&mut self, hash: String) -> Result<()> {
        let Some(raw) = self.store.favorite_sticker(&hash)? else { return Ok(()) };
        if !self.media.contains(&hash) && !self.is_download_name_active(&hash) {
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
        if self.is_download_name_active(&meta.cache_name) {
            return Ok(());
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            return Ok(());
        };
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut message = wa::Message::decode_from_slice(&raw).map_err(|e| anyhow!("decode: {e:?}"))?;
        // Favorites stored before keys were normalized.
        if let Some(st) = message.sticker_message.as_option_mut() {
            st.file_enc_sha256 = sticker_key32(st.file_enc_sha256.take());
            st.media_key = sticker_key32(st.media_key.take());
            st.direct_path = sticker_direct_path(st.direct_path.take(), st.url.as_deref());
        }
        let cache = self.media.clone();
        let tx = self.tx.clone();
        let name = meta.cache_name;
        self.active_download_names.lock().unwrap().insert(name.clone());
        let task_name = name.clone();
        let task = self.runtime.spawn(async move {
            let clock = TransferClock::new();
            let result = with_download_watchdog(clock.clone(), 0, async {
                let source = media::downloadable(&message).ok_or_else(|| anyhow!("no media"))?;
                let limits = whatsapp_rust::download::DownloadLimits::new(MAX_AUTO_DOWNLOAD_BYTES, MAX_AUTO_DOWNLOAD_BYTES);
                let dlpart = cache.download_temp_path(&name)?;
                let _guard = TempDownloadGuard { path: dlpart.clone(), keep: false };
                let writer = StreamingProgressWriter::new(StagingFile::create(&dlpart)?, tx.clone(), name.clone(), 0, clock.clone());
                let writer = client.download_to_writer(source, writer, limits).await.map_err(|e| anyhow!("{e:?}"))?;
                writer.finish()?;
                cache.put_from_file(&name, &dlpart)?;
                Ok::<_, anyhow::Error>(())
            })
            .await;
            let gone = match &result {
                Err(e) => {
                    let text = format!("{e:#}");
                    log::warn!("favorite sticker download failed: {}", short_error(&text));
                    // A rejected reference, or a synced entry without usable
                    // keys, will fail the same way on every connect.
                    text.contains("ReferenceRejected")
                        || text.contains("Preparation")
                        || text.contains("no media")
                }
                Ok(()) => false,
            };
            let _ = tx.send(Input::FavoriteDownloaded { name, gone });
        });
        self.active_downloads.insert(
            task_name,
            ActiveDownload {
                consumers: Vec::new(),
                abort: task.abort_handle(),
                last_done: 0,
                last_total: 0,
                priority: false,
            },
        );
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
                caller: call.caller.clone(),
                participants: call.participants.clone(),
            });
        }
    }

    fn end_call_state(&mut self, state: &str, reason: &str) {
        self.video.reset();
        if let Some(call) = self.call.take() {
            let secs = if call.since > 0 { (now_secs() - call.since).max(1) } else { 0 };
            let id = if call.id.is_empty() { format!("{}", call.created) } else { call.id.clone() };
            let missed = !call.outgoing && secs == 0;
            let sender = if call.group { call.caller.clone() } else { call.peer.clone() };
            self.record_call(&call.peer, &sender, &id, call.outgoing, call.video, call.created, secs, missed && !call.declined, call.declined);
            self.emit(Event::Call {
                id: call.id,
                peer: call.peer,
                state: state.into(),
                video: call.video,
                muted: call.muted,
                since: call.since,
                reason: reason.into(),
                media: CallVideo::default(),
                caller: call.caller,
                participants: Vec::new(),
            });
        }
    }

    fn incoming_call(&mut self, call: &whatsapp_rust::types::call::IncomingCall) {
        use whatsapp_rust::types::call::CallAction as C;
        if let Some(name) = call.notify.as_deref().map(str::trim).filter(|n| !n.is_empty()) {
            let actor = match &call.action {
                C::Offer { caller_pn, call_creator, .. } => caller_pn.as_ref().unwrap_or(call_creator),
                _ => &call.from,
            };
            let sender = self.canonical(actor);
            if sender != self.me() && (sender.ends_with("@s.whatsapp.net") || sender.ends_with("@lid")) {
                if let Err(e) = self.store.batch(|b| b.set_push_name(&sender, name)) {
                    log::warn!("saving call push name failed: {e:#}");
                }
            }
        }
        match &call.action {
            C::Offer { call_id, call_creator, caller_pn, is_video, group_jid, .. } => {
                if self.call.is_some() {
                    // Busy: let our other devices take it.
                    log::info!("call offer while in a call: not ringing here");
                    return;
                }
                let caller = self.canonical(caller_pn.as_ref().unwrap_or(call_creator));
                let group = group_jid.is_some() || call.group.is_some();
                let peer = group_jid.as_ref().map(|g| g.to_non_ad().to_string()).unwrap_or_else(|| caller.clone());
                self.call = Some(ActiveCall {
                    id: call_id.clone(),
                    peer,
                    group,
                    caller,
                    participants: Vec::new(),
                    // A group video call: everyone's pictures in a grid.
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
                // In a group call one person declining ends nothing.
                if rejected && current.group {
                    return;
                }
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
        let group = jid.server == Server::Group;
        self.call = Some(ActiveCall {
            id: String::new(),
            caller: self.me(),
            peer,
            group,
            participants: Vec::new(),
            video,
            state: "calling",
            muted: false,
            since: 0,
            incoming: None,
            handle: None,
            outgoing: true,
            end_reason: None,
            // In a group video call the others' pictures come as they join.
            media: CallVideo { camera: video, peer: video && group, requested: false },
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
                let (mic, speaker) = crate::calls::spawn_audio(&runtime)?;
                let voip = client.voip();
                if group {
                    // Rings everyone in the group (but us).
                    let mut builder = voip.group_call_by_id(&jid).audio(mic, speaker);
                    if let Some((source, sink)) = endpoints {
                        builder = builder.video(source, sink);
                    }
                    return builder.start().await.map_err(|e| {
                        let text = e.to_string();
                        if text.contains("remote users") {
                            anyhow!("Group calls can have up to 32 people, including you.")
                        } else {
                            anyhow!("{text}")
                        }
                    });
                }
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
                let (mic, speaker) = crate::calls::spawn_audio(&runtime)?;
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
            let mut roster: Vec<String> = Vec::new();
            loop {
                let phase = handle.phase().map(|p| format!("{p:?}")).unwrap_or_default();
                if phase != last && !phase.is_empty() {
                    let _ = tx.send(Input::CallPhase { id: id.clone(), phase: phase.clone() });
                    last = phase;
                }
                if let Some(state) = handle.group_state() {
                    let now: Vec<String> = state
                        .snapshot()
                        .map(|s| {
                            s.participants
                                .iter()
                                .filter(|p| p.state.as_deref() == Some("connected"))
                                .map(|p| p.jid.to_non_ad().to_string())
                                .collect()
                        })
                        .unwrap_or_default();
                    if now != roster {
                        roster = now.clone();
                        let _ = tx.send(Input::CallRoster { id: id.clone(), participants: now });
                    }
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
    /// CALL-01: a call from the synced call log (phone and other devices).
    fn project_call_log(&mut self, record: wa::CallLogRecord, creator: Option<Jid>, from_me: Option<bool>) {
        let Some(outgoing) = from_me else { return };
        let Some(record) = call_history::for_history(record) else { return };
        let Some(outcome) = call_history::Outcome::from_record(&record) else { return };
        let me = self.me();
        let is_me = |jid: &Jid| self.canonical(jid) == me;
        let Some(peer) = call_history::direct_peer(&record, creator.as_ref(), outgoing, is_me) else { return };
        let (Some(call_id), Some(ts)) = (record.call_id.clone(), record.start_time) else { return };
        let peer = self.canonical(&peer);
        let video = record.is_video.unwrap_or(false);
        let secs = record.duration.unwrap_or(0).max(0);
        let missed = matches!(outcome, call_history::Outcome::Missed);
        // The start time is in seconds (milliseconds on some writers).
        let ts = if ts > 100_000_000_000 { ts / 1000 } else { ts };
        self.record_call_titled(&peer, &call_id, outgoing, ts, secs, &outcome.label(outgoing, video), missed, true);
    }

    #[allow(clippy::too_many_arguments)]
    fn record_call(&mut self, peer: &str, caller: &str, call_id: &str, outgoing: bool, video: bool, ts: i64, secs: i64, missed: bool, declined: bool) {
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
        if peer.ends_with("@g.us") {
            self.record_group_call(peer, caller, call_id, outgoing, ts, secs, &title, missed);
        } else {
            self.record_call_titled(peer, call_id, outgoing, ts, secs, &title, missed, false);
        }
    }

    /// A group call in its group, from whoever started it.
    #[allow(clippy::too_many_arguments)]
    fn record_group_call(&mut self, group: &str, caller: &str, call_id: &str, outgoing: bool, ts: i64, secs: i64, title: &str, missed: bool) {
        if call_id.is_empty() {
            return;
        }
        let title = title.replacen(" voice call", " group voice call", 1).replacen(" video call", " group video call", 1);
        let text = format!("{title}\t{secs}");
        let id = format!("CALL-{call_id}");
        let sender = if outgoing { self.me() } else { caller.to_owned() };
        let result = self.store.batch(|b| {
            b.ensure_chat(group, chat_kind::GROUP)?;
            let (_, inserted) = b.upsert_message(&NewMessage {
                chat: group,
                id: &id,
                sender: &sender,
                from_me: outgoing,
                ts,
                kind: crate::content::kind::CALL,
                text: Some(&text),
                status: if outgoing { status::READ } else { status::NONE },
                raw: None,
                ..Default::default()
            })?;
            if inserted && missed {
                b.add_unread(group, 1)?;
            }
            Ok(())
        });
        match result {
            Ok(()) => {
                self.emit(Event::MessagesChanged { chat: group.to_owned(), ids: vec![id] });
                self.emit(Event::ChatsChanged);
            }
            Err(e) => log::warn!("recording the group call failed: {e:#}"),
        }
    }

    /// One call row per call id. `reconcile`: an outcome learned later
    /// (answered or declined on another device, the synced call log)
    /// replaces the row's title instead of being dropped as a duplicate.
    #[allow(clippy::too_many_arguments)]
    fn record_call_titled(&mut self, peer: &str, call_id: &str, outgoing: bool, ts: i64, secs: i64, title: &str, missed: bool, reconcile: bool) {
        if peer.is_empty() || peer.ends_with("@g.us") || call_id.is_empty() {
            return;
        }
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
                // Delivery status describes our own messages only.
                status: if outgoing { status::READ } else { status::NONE },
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
            if !inserted && reconcile {
                b.set_call_text(&chat, &id, &text)?;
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
            crate::video::sink(&self.video, self.lids.clone(), move || sink.emit(account, Event::CallVideoFrame)),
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
                    // New in whatsapp-rust 8d17998 (29cfed71): the peer's <mute_v2>.
                    // The call panel has no peer-muted indicator yet.
                    CallEvent::PeerMuteChanged { .. } => {}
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

    fn account_command(&mut self, cmd: Command) {
        if matches!(cmd, Command::FetchPrivacy) {
            if let Some(cached) = self.store.meta("privacy_settings").ok().flatten()
                && let Ok(values) = serde_json::from_str(&cached) {
                self.emit(Event::Privacy(values));
            }
            self.privacy_refresh.request();
            self.refresh_account_state();
            return;
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            let offline = "You are offline. Try again when connected.";
            let update_failed = |field| Event::ProfileUpdated {
                field,
                value: String::new(),
                error: Some(offline.into()),
            };
            match cmd {
                Command::FetchProfile { revision } => {
                    let jid = self.me();
                    let name = self.store.contact_name(&jid).ok().flatten().unwrap_or_default();
                    let about = self.store.contact_about_text(&jid).ok().flatten();
                    self.emit(Event::Profile { name, about, jid, revision });
                }
                Command::SetProfileName(_) => self.emit(update_failed(ProfileField::Name)),
                Command::SetAbout(_) => self.emit(update_failed(ProfileField::About)),
                Command::SetProfilePhoto(_) => self.emit(update_failed(ProfileField::Photo)),
                Command::FetchPrivacy => {}
                _ => self.emit(Event::Error(offline.into())),
            }
            return;
        };
        let tx = self.tx.clone();
        let me = self.me();
        let epoch = self.connection_epoch;
        if matches!(cmd, Command::Logout) {
            if self.logout_requested { return; }
            self.logout_requested = true;
        }
        self.runtime.spawn(async move {
            let emit = |e: Event| {
                let _ = tx.send(Input::Emit(e));
            };
            let fail = |what: &str, e: String| {
                let _ = tx.send(Input::Emit(Event::Error(format!("Could not {what}: {e}"))));
            };
            let updated = |field, value, error: Option<String>| {
                let error = error.map(|e| {
                    log::warn!("profile {field:?} update failed: {e}");
                    "Try again in a moment.".to_owned()
                });
                emit(Event::ProfileUpdated { field, value, error });
            };
            match cmd {
                Command::FetchProfile { revision } => {
                    let about = match me.parse::<Jid>() {
                        Ok(jid) => client
                            .contacts()
                            .get_user_info(std::slice::from_ref(&jid))
                            .await
                            .ok()
                            .and_then(|m| m.into_values().next())
                            .map(|i| i.status.unwrap_or_default()),
                        Err(_) => None,
                    };
                    emit(Event::Profile { name: client.push_name(), about, jid: me, revision });
                }
                Command::SetProfileName(name) => {
                    use whatsapp_rust::PushNameOutcome;
                    let name = name.trim();
                    let error = match client.profile().set_push_name(name).await {
                        Ok(PushNameOutcome::SyncPending { source }) => {
                            log::warn!("profile name sync pending: {source}");
                            match client.profile().sync_push_name(name).await {
                                Ok(()) => None,
                                Err(e) => Some(e.to_string()),
                            }
                        }
                        Ok(_) => None,
                        Err(e) => Some(e.to_string()),
                    };
                    updated(ProfileField::Name, name.to_owned(), error);
                }
                Command::SetAbout(text) => {
                    let profile_api = client.profile();
                    let result = if text.trim().is_empty() {
                        profile_api.clear_text_status().await
                    } else {
                        profile_api
                            .set_text_status(text.trim(), None, whatsapp_rust::features::TextStatusExpiry::Never)
                            .await
                    };
                    updated(ProfileField::About, text.trim().to_owned(), result.err().map(|e| e.to_string()));
                }
                Command::SetProfilePhoto(jpeg) => {
                    let result = if jpeg.is_empty() {
                        client.profile().remove_profile_picture().await
                    } else {
                        client.profile().set_profile_picture(jpeg.clone()).await
                    };
                    match result {
                        Ok(response) => {
                            let _ = tx.send(Input::ProfilePhotoSaved {
                                jid: me.clone(),
                                pic_id: response.id,
                                jpeg,
                            });
                        }
                        Err(e) => updated(ProfileField::Photo, String::new(), Some(e.to_string())),
                    }
                }
                Command::SetPrivacy { category, value } => {
                    use whatsapp_rust::wacore::iq::privacy::{PrivacyCategory, PrivacyValue};
                    let category = PrivacyCategory::from(category.as_str());
                    let value = PrivacyValue::from(value.as_str());
                    let receipts = (category.as_str() == "readreceipts").then(|| value.as_str().to_owned());
                    match client.set_privacy_setting(category, value).await {
                        Ok(_) => {
                            let _ = tx.send(Input::PrivacyInvalidated { epoch, receipts });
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
                    let report = client.logout().await;
                    let confirmed = matches!(report.deregistration, whatsapp_rust::DeregistrationOutcome::Confirmed);
                    let _ = tx.send(Input::LogoutFinished { confirmed });
                }
                _ => {}
            }
        });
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

    /// Fetches user info for `jids`, splitting into smaller batches when the
    /// server rejects one (an address in it may be the cause). A rate limit or
    /// a dead connection ends it with what came back so far.
    async fn fetch_user_info_resilient(client: &Client, jids: &[Jid]) -> (HashMap<Jid, UserInfo>, Option<LookupStop>) {
        let mut combined = HashMap::new();
        let mut queue = VecDeque::from([jids]);
        while let Some(batch) = queue.pop_front() {
            if batch.is_empty() {
                continue;
            }
            let error = match client.contacts().get_user_info(batch).await {
                Ok(map) => {
                    combined.extend(map);
                    continue;
                }
                Err(e) => e,
            };
            if let whatsapp_rust::ContactError::Iq(e) = &error
                && let Some(stop) = lookup_stop(e)
            {
                return (combined, Some(stop));
            }
            if batch.len() > 1 {
                queue.extend(batch.chunks(if batch.len() > 10 { 10 } else { 1 }));
            }
        }
        (combined, None)
    }

    /// Looks up business identities for recent one-to-one chats: at most
    /// one pass in flight, 50-JID chunks, throttled except for chats first
    /// seen this run (SY S5).
    fn fetch_business_names(&mut self) {
        if !self.connected {
            return;
        }
        let now = Instant::now();
        if self.business_paused(now_secs()) {
            return;
        }
        if !self.business_new.is_empty() || !self.business_groups.is_empty() {
            self.business_refresh.request();
        }
        // Before the query: this runs on every tick.
        if !self.business_refresh.ready(now) {
            return;
        }
        let Some(source) = self.business_lookup_source() else { return };
        let mut chats = Vec::new();
        for group in std::mem::take(&mut self.business_groups) {
            chats.extend(self.store.business_lookup_members(&group, BUSINESS_PASS_LIMIT).unwrap_or_default());
        }
        let Ok(due) = self.store.business_lookup_chats(BUSINESS_PASS_LIMIT) else { return };
        let more = due.len() as i64 >= BUSINESS_PASS_LIMIT || chats.len() as i64 > BUSINESS_PASS_LIMIT;
        chats.extend(due);
        let mut seen = HashSet::new();
        chats.retain(|chat| seen.insert(chat.clone()));
        chats.truncate(BUSINESS_PASS_LIMIT as usize);
        self.business_new.clear();
        if chats.is_empty() {
            self.business_refresh.finish(now, true);
            self.finish_initial_business_sync(0);
            return;
        }
        if !self.business_refresh.begin(now) {
            return;
        }
        let asked = chats.len();
        let epoch = self.connection_epoch;
        let tx = self.tx.clone();
        let jids: Vec<Jid> = chats.iter().filter_map(|c| c.parse().ok()).collect();
        let lookup = source.lookup(jids);
        self.runtime.spawn(async move {
            let pass = lookup.await;
            let _ = tx.send(Input::BusinessRefreshDone { epoch, asked, more, pass });
        });
    }

    /// WhatsApp rate limited a lookup and the pause isn't over. A pause
    /// further away than any we set (the clock went back) doesn't count.
    fn business_paused(&self, now: i64) -> bool {
        let longest = crate::sync_policy::BUSINESS_RATE_LIMIT_PAUSE_SECS.iter().copied().max().unwrap_or(0);
        (1..=longest).contains(&(self.business_paused_until - now))
    }

    /// Stops every business pass for a while: 30 min, then 2 h, then 6 h
    /// while the refusals go on. Kept in the archive, so neither a reconnect
    /// nor a restart asks early.
    fn pause_business_lookups(&mut self, server_wait: Duration) {
        let waits = crate::sync_policy::BUSINESS_RATE_LIMIT_PAUSE_SECS;
        let wait = waits[(self.business_rate_limits as usize).min(waits.len() - 1)]
            .max(i64::try_from(server_wait.as_secs()).unwrap_or(0))
            .min(waits[waits.len() - 1]);
        self.business_rate_limits = self.business_rate_limits.saturating_add(1);
        self.business_paused_until = now_secs() + wait;
        log::warn!("business lookups rate limited; paused for {} min", wait / 60);
        let until = self.business_paused_until.to_string();
        if let Err(e) = self.store.batch(|b| b.set_meta(BUSINESS_PAUSED_UNTIL, &until)) {
            log::warn!("saving the business lookup pause failed: {e:#}");
        }
    }

    /// A group's info opened: its nameless members are looked up next.
    fn business_group_opened(&mut self, group: &str) {
        if group.ends_with("@g.us") && !self.business_groups.iter().any(|g| g == group) {
            self.business_groups.push(group.to_owned());
        }
    }

    fn business_lookup_source(&self) -> Option<Arc<dyn BusinessSource>> {
        self.business_source.clone().or_else(|| {
            self.client.clone().map(|client| Arc::new(ClientBusiness(client)) as Arc<dyn BusinessSource>)
        })
    }

    /// A 1:1 chat seen in a live message: looked up on the next tick if
    /// it has no recent check (SY S5).
    fn business_chat_seen(&mut self, chat: &str) {
        if self.business_new.contains(chat) || !(chat.ends_with("@s.whatsapp.net") || chat.ends_with("@lid")) {
            return;
        }
        if self.store.business_check_due(chat).unwrap_or(false) {
            self.business_new.insert(chat.to_owned());
            self.business_refresh.invalidate();
        }
    }

    /// A business pass ended. One from a dead connection is dropped: its
    /// flag was cleared when the link went, and a newer pass may be running.
    fn business_refresh_done(
        &mut self,
        epoch: u64,
        asked: usize,
        more: bool,
        pass: BusinessPass,
    ) {
        use crate::sync_policy::{BUSINESS_NEXT_PASS, BUSINESS_RETRY_BASE, BUSINESS_RETRY_MAX};
        if epoch != self.connection_epoch {
            return;
        }
        let BusinessPass { names, usernames, checked, retry, missed, pairs: _, answered, rate_limited } = pass;
        let unanswered = asked.saturating_sub(checked.len() + retry.len() + missed.len());
        let counters = &mut self.sync_counters;
        counters.business_asked += asked;
        counters.business_checked += checked.len();
        counters.business_retry += retry.len();
        counters.business_missed += missed.len();
        counters.business_unanswered += unanswered;
        self.save_business_names(names, checked);
        if !usernames.is_empty() {
            let usernames: Vec<(String, String)> = usernames
                .into_iter()
                .map(|(jid, uname)| (self.canonical_str(&jid), uname))
                .collect();
            match self.store.batch(|b| {
                let mut updated = Vec::new();
                for (jid, uname) in &usernames {
                    if b.set_push_name_if_empty(jid, uname)? {
                        updated.push(jid.clone());
                    }
                }
                Ok(updated)
            }) {
                Ok(updated) if !updated.is_empty() => {
                    for jid in updated {
                        self.emit(Event::IdentityChanged { jid, alias: None });
                    }
                    self.emit(Event::ChatsChanged);
                }
                Ok(_) => {}
                Err(e) => log::warn!("saving usync usernames failed: {e:#}"),
            }
        }
        self.retry_business_checks(retry, missed);
        let now = Instant::now();
        if let Some(wait) = rate_limited {
            self.pause_business_lookups(wait);
            self.business_refresh.finish(now, false);
            return;
        }
        if answered {
            self.business_rate_limits = 0;
        }
        if !answered || unanswered > 0 {
            // Nothing (or not everything) came back: ask again soon, backing
            // off, without waiting for a reconnect.
            self.business_failures = self.business_failures.saturating_add(1);
            let wait = BUSINESS_RETRY_BASE.saturating_mul(1 << self.business_failures.saturating_sub(1).min(5))
                .min(BUSINESS_RETRY_MAX);
            self.business_refresh.retry_after(now, wait);
        } else {
            self.business_failures = 0;
            if more {
                self.business_refresh.retry_after(now, BUSINESS_NEXT_PASS);
            } else {
                self.business_refresh.finish(now, true);
                self.finish_initial_business_sync(unanswered);
            }
        }
    }

    /// When to ask again about the chats a pass couldn't settle.
    fn retry_business_checks(&mut self, retry: Vec<String>, missed: Vec<String>) {
        if retry.is_empty() && missed.is_empty() {
            return;
        }
        // Stamped under the address it was asked by as well: the list is
        // made of those, and a member's privacy id may have a known number.
        let addresses = |jids: Vec<String>, worker: &Self| -> std::collections::BTreeSet<String> {
            jids.into_iter().flat_map(|jid| [worker.canonical_str(&jid), jid]).collect()
        };
        let (retry, missed) = (addresses(retry, self), addresses(missed, self));
        if let Err(e) = self.store.batch(|b| {
            for jid in &retry {
                b.set_business_retry(jid, BUSINESS_RETRY_SECS)?;
            }
            for jid in &missed {
                b.set_business_missed(jid)?;
            }
            Ok(())
        }) {
            log::warn!("scheduling business re-checks failed: {e:#}");
        }
    }

    /// Once per login, after the first offline sync: every chat that is not
    /// yet a verified business is looked up again, so a fresh install gets its
    /// badges without opening each profile (history carries no levels).
    fn recheck_media_unavailable(&mut self) -> Result<usize> {
        self.recheck_media_unavailable_at(now_secs())
    }

    /// ZF6: once (and again after a relink), clears "unavailable" marks
    /// older than a week whose message still has a media key and a direct
    /// path. Nothing downloads: they retry when viewed, and the phone's
    /// answer marks them again if they really are gone. Never bulk-asks
    /// the phone for re-uploads.
    fn recheck_media_unavailable_at(&mut self, now: i64) -> Result<usize> {
        if self.store.meta(MEDIA_RECHECK_MARKER)?.as_deref() == Some("1") {
            return Ok(0);
        }
        use whatsapp_rust::waproto::protobuf::Message as _;
        let rows = self.store.media_unavailable_marked_before(now - MEDIA_RECHECK_MIN_AGE_SECS)?;
        let total = rows.len();
        let clear: Vec<(String, String)> = rows
            .into_iter()
            .filter_map(|(chat, id, raw)| {
                let message = wa::Message::decode_from_slice(&raw?).ok()?;
                let source = media::downloadable(&message)?;
                let usable = source.media_key().is_some_and(|k| !k.is_empty())
                    && source.direct_path().is_some_and(|p| !p.is_empty());
                usable.then_some((chat, id))
            })
            .collect();
        self.store.batch(|b| {
            for (chat, id) in &clear {
                b.set_media_unavailable(chat, id, false)?;
            }
            b.set_meta(MEDIA_RECHECK_MARKER, "1")
        })?;
        log::info!("media availability recheck: cleared {} of {total} old marks", clear.len());
        Ok(clear.len())
    }

    fn initial_business_sync(&mut self) {
        let key = format!("business_initial_sync:{}", self.me());
        match self.store.meta(&key).ok().flatten().as_deref() {
            // "1" is what builds before SY S5 wrote at the start: a pass that
            // may never have finished. Only "done" is complete.
            Some("done") => return,
            Some("started") => {}
            _ => {
                if let Err(e) = self.store.batch(|b| {
                    b.reset_unverified_business_checks()?;
                    b.set_meta(&key, "started")
                }) {
                    log::warn!("starting the first business sync failed: {e:#}");
                    return;
                }
                log::info!("looking up business badges after the first sync");
            }
        }
        self.business_initial_open = true;
        self.business_refresh.invalidate();
        self.fetch_business_names();
    }

    /// The first business sync is complete once a pass finished with no
    /// chat left unanswered.
    fn finish_initial_business_sync(&mut self, unanswered: usize) {
        if !self.business_initial_open || unanswered > 0 {
            return;
        }
        self.business_initial_open = false;
        let key = format!("business_initial_sync:{}", self.me());
        if let Err(e) = self.store.batch(|b| b.set_meta(&key, "done")) {
            log::warn!("recording the first business sync failed: {e:#}");
        }
    }

    fn save_business_names(&mut self, names: Vec<(String, Option<String>, Option<bool>)>, checked: Vec<String>) {
        let names: Vec<_> = names.into_iter()
            .map(|(jid, name, verified)| (self.canonical_str(&jid), name, verified))
            .collect();
        let checked: Vec<_> = checked.iter().map(|jid| self.canonical_str(jid)).collect();
        let changed = self.store.batch(|b| {
            let mut changed = false;
            for (jid, name, verified) in &names {
                changed |= b.set_business_name(jid, name.as_deref(), *verified)?;
            }
            for jid in &checked {
                b.set_business_checked(jid)?;
            }
            Ok(changed)
        });
        match changed {
            Ok(true) => self.emit(Event::ChatsChanged),
            Ok(false) => {}
            Err(e) => log::warn!("saving business names failed: {e:#}"),
        }
    }

    fn sync_groups(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            log::debug!("upload queued until connected");
            return;
        };
        if !self.group_refresh.begin(Instant::now()) { return; }
        self.refresh_requests += 1;
        let tx = self.tx.clone();
        let epoch = self.connection_epoch;
        let link_gen = self.link_generation;
        let remaining = self.group_remaining.as_ref().map(|ids| ids.iter().take(128).cloned().collect::<Vec<_>>());
        self.runtime.spawn(async move {
            use whatsapp_rust::features::GroupLookupResult as Lookup;
            let api = client.groups();
            let Some(remaining) = remaining else {
                let ids = api.list_participating().await.ok().map(|groups| groups.into_iter().map(|group| group.id).collect());
                let _ = tx.send(Input::GroupInventory { epoch, ids });
                return;
            };
            let mut completed = Vec::new();
            let mut groups = Vec::new();
            let mut links = Vec::new();
            let mut lid_pairs = Vec::new();
            if let Ok(results) = api.fetch_metadata_batch(&remaining).await {
                for result in results {
                    match result {
                        Lookup::Found(meta) => {
                            completed.push(meta.id.clone());
                            links.push(group_link_of(&meta));
                            lid_pairs.extend(meta_lid_pairs(&meta));
                            groups.push((meta.id.to_non_ad_string(), meta.subject.clone(), meta.description.clone().unwrap_or_default(),
                                meta_members(&meta), group_settings(&meta)));
                        }
                        Lookup::Truncated { id, .. } | Lookup::Forbidden(id) | Lookup::NotFound(id) => completed.push(id),
                        _ => {}
                    }
                }
            }
            if !lid_pairs.is_empty() {
                let _ = tx.send(Input::LidPairs(lid_pairs));
            }
            let _ = tx.send(Input::GroupsSynced { epoch, completed, groups });
            if !links.is_empty() {
                let _ = tx.send(Input::GroupLinksFetched { epoch, link_gen, links });
            }
        });
    }

    fn apply_group_refresh(&mut self, completed: Vec<Jid>, groups: Vec<GroupSnapshot>) {
        if completed.is_empty() {
            self.group_refresh.finish(Instant::now(), false);
            return;
        }
        let payload_bytes = groups.iter().map(|(chat, subject, about, members, _)| {
            chat.len() + subject.as_ref().map_or(0, String::len) + about.len()
                + members.iter().map(|(jid, _)| jid.user.len() + std::mem::size_of::<(Jid, i64)>()).sum::<usize>()
        }).sum();
        self.refresh_peak_group_bytes = self.refresh_peak_group_bytes.max(payload_bytes);
        let me = self.me();
        let mut updates = Vec::new();
        for (chat, subject, description, members, settings) in groups {
            let mut members: Vec<(String, i64)> = members.iter().map(|(jid, role)| (self.canonical(jid), *role)).collect();
            members.sort_unstable();
            members.dedup();
            let my_role = members.iter().find(|(jid, _)| *jid == me).map_or(-1, |(_, role)| *role);
            let info = store::GroupInfo { members, description, settings, my_role };
            let Ok(old) = self.store.group_info(&chat) else {
                self.group_refresh.finish(Instant::now(), false);
                return;
            };
            let changed = old.is_none_or(|mut old| {
                old.members.sort_unstable();
                old != info
            });
            if changed || subject.is_some() { updates.push((chat, subject, info, changed)); }
        }
        let result = self.store.batch(|b| {
            let mut names = 0;
            for (chat, subject, info, changed) in &updates {
                if let Some(subject) = subject.as_deref().filter(|s| !s.is_empty()) {
                    names += u32::from(b.update_chat_name(chat, subject)?);
                }
                if *changed { b.set_group_info(chat, info)?; }
            }
            Ok(names)
        });
        let now = Instant::now();
        if let Ok(names) = result {
            let mut changed = 0;
            for (chat, _, _, applied) in updates {
                if applied {
                    changed += 1;
                    self.emit(Event::GroupChanged { chat });
                }
            }
            if names > 0 { self.emit(Event::ChatsChanged); }
            self.refresh_writes += names + changed;
            self.refresh_updates += u32::from(names > 0) + changed;
            self.group_refresh.finish(now, true);
            if let Some(remaining) = self.group_remaining.as_mut() {
                let completed: HashSet<_> = completed.iter().map(Jid::to_non_ad_string).collect();
                remaining.retain(|jid| !completed.contains(&jid.to_non_ad_string()));
                if remaining.is_empty() { self.group_remaining = None; }
                else { self.group_refresh.invalidate(); }
            }
        } else {
            self.group_refresh.finish(now, false);
        }
    }

    fn refresh_account_state(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let now = Instant::now();
        let epoch = self.connection_epoch;
        if self.privacy_refresh.begin(now) {
            self.refresh_requests += 1;
            let client = client.clone();
            let tx = self.tx.clone();
            self.runtime.spawn(async move {
                let values = client.fetch_privacy_settings().await.ok().map(|settings| settings.settings.iter()
                    .map(|setting| (setting.category.as_str().to_owned(), setting.value.as_str().to_owned())).collect());
                let _ = tx.send(Input::PrivacyFetched { epoch, values });
            });
        }
        if self.blocklist_refresh.begin(now) {
            self.refresh_requests += 1;
            let tx = self.tx.clone();
            self.runtime.spawn(async move {
                let jids = client.blocking().get_blocklist().await.ok().map(|list| list.into_iter().map(|entry| entry.jid).collect());
                let _ = tx.send(Input::Blocklist { epoch, jids });
            });
        }
    }

    fn group_done(&mut self, chat: String, outcome: GroupOutcome) -> Result<()> {
        match outcome {
            GroupOutcome::Failed(error) => self.emit(Event::Error(error)),
            GroupOutcome::Changed => self.emit(Event::GroupChanged { chat }),
            GroupOutcome::Created { name } if !chat.ends_with("@newsletter") => {
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind::GROUP)?;
                    b.set_chat_name(&chat, &name)
                })?;
                self.emit(Event::ChatsChanged);
                self.emit(Event::OpenChat { chat });
            }
            GroupOutcome::Created { name } => {
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind::NEWSLETTER)?;
                    b.set_chat_name(&chat, &name)
                })?;
                self.invalidate_channels();
                self.emit(Event::ChatsChanged);
                self.emit(Event::OpenChat { chat });
            }
            GroupOutcome::Removed => {
                self.store.batch(|b| {
                    b.delete_meta(&channel_meta_key(&chat))?;
                    b.delete_chat(&chat).map(|_| ())
                })?;
                self.discard_deleted_files();
                self.emit(Event::ChatsChanged);
            }
            GroupOutcome::Channel(facts) => {
                self.store.batch(|b| {
                    if !facts.name.is_empty() {
                        b.set_chat_name(&chat, &facts.name)?;
                    }
                    b.set_meta(&channel_meta_key(&chat), &format!("{}\t{}\t{}", facts.role, facts.followers, facts.description))
                })?;
                self.emit(Event::ChatsChanged);
                self.emit(Event::ChatInfo {
                    chat,
                    about: facts.description,
                    members: Vec::new(),
                    my_role: facts.role,
                    settings: facts.followers as i64,
                    me: self.me(),
                });
            }
            GroupOutcome::Joined if chat.ends_with("@newsletter") => {
                self.store.batch(|b| b.ensure_chat(&chat, chat_kind::NEWSLETTER))?;
                self.invalidate_channels(); // name, then its newest posts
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
                if self.queue_picture(chat.clone()) {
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

    fn handle_server_ack(&mut self, ack: &whatsapp_rust::types::events::ServerAck) -> Result<()> {
        if !ack.class.as_deref().is_none_or(|c| c == "message") || ack.stanza_id().is_err() {
            return Ok(());
        }
        let id = &ack.id;
        let pending = self.awaiting_ack.get(id).or_else(|| {
            // A positive ACK can be in flight when we schedule a transport retry.
            ack.error.is_none().then(|| self.send_backoff.get(id).map(|(chat, _)| chat)).flatten()
        });
        let Some(chat) = pending.map(|chat| self.canonical_str(chat)) else { return Ok(()) };
        if ack.from.as_ref().is_some_and(|from| !from.user.is_empty() && self.canonical(from) != chat) {
            return Ok(());
        }
        if let Some(code) = &ack.error {
            self.fail_send(&chat, id, SendFailure::nack(code));
        } else {
            let changed = self.store.batch(|b| b.advance_status(&chat, id, status::SENT))?;
            self.finish_view_once_send(&chat, id);
            self.awaiting_ack.remove(id);
            self.ack_deadlines.remove(id);
            self.send_backoff.remove(id);
            self.attempts.remove(id);
            if changed {
                let is_voice = self.store.message_info(&chat, id)?.is_some_and(|info| info.kind == content::kind::VOICE);
                self.emit(Event::OutgoingAck { chat: chat.clone(), id: id.clone(), is_voice });
                self.emit(Event::MessagesChanged { chat, ids: vec![id.clone()] });
                self.emit(Event::ChatsChanged);
            }
        }
        Ok(())
    }

    /// A view-once photo or video the server now has: the row keeps no
    /// content, so nothing can forward, export, quote or find it (MSG-01).
    /// Our own file stays in the encrypted cache for the media viewer, until
    /// the message is deleted or disappears.
    fn finish_view_once_send(&mut self, chat: &str, id: &str) {
        let key = view_once_key(id);
        if self.store.meta(&key).ok().flatten().is_none() {
            return;
        }
        let own = self
            .store
            .message_info(chat, id)
            .ok()
            .flatten()
            .and_then(|info| info.raw)
            .and_then(|raw| media::meta(&raw, chat, id).map(|meta| (raw, meta)));
        let text = match own.as_ref().map(|(_, meta)| meta.kind) {
            Some(content::kind::VIDEO) => "Video",
            _ => "Photo",
        };
        let result = self.store.batch(|b| {
            b.make_view_once(chat, id, text)?;
            if let Some((raw, meta)) = &own {
                b.keep_own_view_once(chat, id, raw, &meta.cache_name)?;
            }
            b.delete_meta(&key)
        });
        if let Err(e) = result {
            log::warn!("view once send cleanup failed: {e:#}");
        }
    }

    fn undecryptable(&mut self, event: &whatsapp_rust::types::events::UndecryptableMessage) -> Result<()> {
        use whatsapp_rust::types::events::UnavailableType;
        use whatsapp_rust::wacore::types::wire_enums::DecryptFailMode;
        let info = &event.info;
        let source = &info.source;
        if event.decrypt_fail_mode == DecryptFailMode::Hide || info.is_status_stanza
            || source.chat.is_status_broadcast() || source.chat.is_newsletter()
            || (event.unavailable_type.is_unrecoverable_fanout() && !matches!(event.unavailable_type, UnavailableType::ViewOnce)) {
            return Ok(());
        }
        let chat = self.canonical(&source.chat);
        let sender = self.canonical(&source.sender);
        let id = info.id.as_str();
        let ts = info.timestamp.as_secs();
        let kind = if matches!(event.unavailable_type, UnavailableType::ViewOnce) { content::kind::VIEW_ONCE }
            else { content::kind::RECOVERING };
        let inserted = self.store.batch(|b| {
            if b.message_exists(&chat, id)? { return Ok(false); }
            b.ensure_chat(&chat, chat_kind_of(&source.chat))?;
            let (seq, inserted) = b.upsert_message(&NewMessage { chat: &chat, id, sender: &sender,
                from_me: source.is_from_me, ts, kind, ..Default::default() })?;
            if inserted && !source.is_from_me { b.register_unread(&chat, id, ts, seq)?; }
            Ok(inserted)
        })?;
        if inserted {
            self.emit(Event::MessagesChanged { chat, ids: vec![id.to_owned()] });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    fn enqueue_download(&mut self, chat: String, id: String, priority: bool) -> Result<()> {
        let (base_id, audio) = match id.strip_suffix("#audio") {
            Some(base) => (base.to_owned(), true),
            None => (id.clone(), false),
        };
        let prepared = (|| {
            let info = self.store.message_info(&chat, &base_id)?
                .ok_or_else(|| anyhow!("message unavailable in the archive"))?;
            let raw = info.raw.ok_or_else(|| anyhow!("message media unavailable in the archive"))?;
            let raw = if audio {
                content::sticker_audio_raw(&raw).ok_or_else(|| anyhow!("sticker audio unavailable"))?
            } else {
                raw
            };
            let meta = media::meta(&raw, &chat, &id).ok_or_else(|| anyhow!("media metadata unavailable"))?;
            Ok::<_, anyhow::Error>((raw, meta, info.from_me, info.sender, info.expires_at))
        })();
        let (raw, meta, from_me, sender, expires_at) = match prepared {
            Ok(value) => value,
            Err(e) => {
                self.report_download_failure(chat, id, &DownloadError::other(e.to_string()));
                return Ok(());
            }
        };
        if self.media.contains(&meta.cache_name) {
            if self.quiet_downloads.remove(&base_id) {
                self.emit(Event::StickersChanged);
            }
            self.emit(Event::MessagesChanged { chat, ids: vec![base_id] });
            return Ok(());
        }
        let consumer = (chat.clone(), id.clone());
        if let Some(active) = self.active_downloads.get_mut(&meta.cache_name) {
            if !active.consumers.contains(&consumer) {
                active.consumers.push(consumer.clone());
            }
            let (done, total) = (active.last_done, active.last_total);
            if total > 0 {
                self.emit(Event::MediaProgress {
                    chat,
                    id,
                    done,
                    total,
                });
            }
            return Ok(());
        }
        if let Some(pos) = self.download_queue.iter().position(|q| q.cache_name == meta.cache_name) {
            let mut promoted = false;
            if let Some(q) = self.download_queue.get_mut(pos) {
                if !q.consumers.contains(&consumer) {
                    q.consumers.push(consumer);
                }
                if priority && !q.priority {
                    q.priority = true;
                    q.limit = download_cap(true);
                    promoted = true;
                }
            }
            if promoted && pos > 0 {
                if let Some(q) = self.download_queue.remove(pos) {
                    self.download_queue.push_front(q);
                }
            }
            return Ok(());
        }
        // ZF6: the cap follows who asked (a click, or the app on its own).
        let limit = download_cap(priority);
        if over_download_cap(meta.size, priority) {
            if priority {
                self.report_download_failure(chat, id, &DownloadError::other(format!(
                    "Files up to {} MB download here.", limit / (1024 * 1024)
                )));
            } else {
                self.quiet_downloads.remove(&base_id);
                log::debug!("automatic media download skipped: over the {} MB cap", limit / (1024 * 1024));
            }
            return Ok(());
        }
        // ZF6: the quiet part of the queue is bounded; what is dropped
        // downloads when it is viewed.
        if !priority && self.background_queued() >= MAX_BACKGROUND_QUEUED {
            self.quiet_downloads.remove(&base_id);
            log::debug!("media queue full: background download dropped");
            return Ok(());
        }
        if self.client.is_none() || !self.connected {
            self.report_download_failure(chat, id, &DownloadError::other("offline"));
            return Ok(());
        }
        self.active_download_names.lock().unwrap().insert(meta.cache_name.clone());
        let queued = QueuedDownload {
            limit,
            expires_at,
            cache_name: meta.cache_name,
            chat,
            id,
            raw,
            audio,
            from_me,
            sender,
            total: meta.size as i64,
            consumers: vec![consumer],
            priority,
        };
        if priority {
            self.download_queue.push_front(queued);
        } else {
            self.download_queue.push_back(queued);
        }
        self.pump_downloads();
        Ok(())
    }

    fn start_arrival_download(&mut self, chat: String, id: String) {
        self.quiet_downloads.insert(id.clone());
        if let Err(e) = self.enqueue_download(chat, id, false) {
            log::debug!("automatic media download: {e:#}");
        }
    }

    fn background_queued(&self) -> usize {
        self.download_queue.iter().filter(|q| !q.priority).count()
    }

    /// ZF6: moves deferred arrival downloads into the queue once the
    /// backlog drained, a batch at a time (refilled as downloads finish).
    fn release_deferred_downloads(&mut self) {
        if !self.offline_drained || !self.connected {
            return;
        }
        while self.background_queued() < ARRIVAL_QUEUE_FILL {
            let Some((chat, id)) = self.deferred_downloads.pop_front() else { break };
            self.start_arrival_download(chat, id);
        }
    }

    fn pump_downloads(&mut self) {
        // Background work (prefetch, stickers) may hold at most this many of
        // the slots, so what is on screen never waits behind it.
        const MAX_BACKGROUND_DOWNLOADS: usize = 2;
        while self.active_downloads.len() < MAX_CONCURRENT_DOWNLOADS {
            let background = self.active_downloads.values().filter(|a| !a.priority).count();
            let next = if background < MAX_BACKGROUND_DOWNLOADS {
                self.download_queue.pop_front()
            } else {
                self.download_queue
                    .iter()
                    .position(|q| q.priority)
                    .and_then(|pos| self.download_queue.remove(pos))
            };
            let Some(item) = next else {
                break;
            };
            let priority = item.priority;
            log::debug!(
                "media download start: priority={priority} size={} active={} queued={}",
                item.total, self.active_downloads.len(), self.download_queue.len()
            );
            let Some(client) = self.client.clone().filter(|_| self.connected) else {
                for (c, i) in item.consumers {
                    self.report_download_failure(c, i, &DownloadError::other("offline"));
                }
                self.active_download_names.lock().unwrap().remove(&item.cache_name);
                continue;
            };
            use whatsapp_rust::waproto::protobuf::Message as _;
            let base_id = item.id.strip_suffix("#audio").unwrap_or(&item.id);
            let (Ok(mut message), Ok(jid), Ok(message_id)) = (
                wa::Message::decode_from_slice(&item.raw),
                item.chat.parse::<Jid>(),
                base_id.parse::<MessageId>(),
            ) else {
                self.active_download_names.lock().unwrap().remove(&item.cache_name);
                for (c, i) in item.consumers {
                    self.report_download_failure(c, i, &DownloadError::other("invalid archived media reference"));
                }
                continue;
            };
            let sender: Option<Jid> = (!item.from_me).then(|| item.sender.parse().ok()).flatten();
            let cache = self.media.clone();
            let tx = self.tx.clone();
            let name = item.cache_name.clone();
            let (refresh_chat, refresh_id, audio) = (item.chat, item.id, item.audio);
            let total = item.total;
            let consumers = item.consumers;
            let task_name = name.clone();
            let limit = item.limit;
            // ZF6: a stalled transfer (no bytes for a minute) gives its slot
            // back; a slow but moving one finishes, up to a ceiling.
            let clock = TransferClock::new();
            let task = self.runtime.spawn(async move {
                let result = with_download_watchdog(clock.clone(), total, async {
                    let available = || item.expires_at.is_none_or(|at| at > now_secs());
                    anyhow::ensure!(available(), "message media expired");
                    let limits = whatsapp_rust::download::DownloadLimits::new(limit, limit);
                    let dlpart = cache.download_temp_path(&name)?;
                    let _guard = TempDownloadGuard { path: dlpart.clone(), keep: false };
                    let mut attempt = 0usize;
                    let mut reuploaded = false;
                    // Straight into the encrypted cache when the size is
                    // known; a wrong declared size falls back to staging.
                    let mut staged = total <= 0;
                    loop {
                        anyhow::ensure!(available(), "message media expired");
                        clock.touch();
                        let source = media::downloadable(&message).ok_or_else(|| anyhow!("no media"))?;
                        let outcome = if staged {
                            let writer = StreamingProgressWriter::new(StagingFile::create(&dlpart)?, tx.clone(), name.clone(), total, clock.clone());
                            match client.download_to_writer(source, writer, limits).await {
                                Ok(w) => {
                                    w.finish()?;
                                    cache.put_from_file(&name, &dlpart)?;
                                    Ok(())
                                }
                                Err(e) => Err(e),
                            }
                        } else {
                            let sink = cache.writer(&name, total as u64)?;
                            let writer = StreamingProgressWriter::new(sink, tx.clone(), name.clone(), total, clock.clone());
                            match client.download_to_writer(source, writer, limits).await {
                                Ok(w) => match w.finish()?.commit() {
                                    Ok(()) => Ok(()),
                                    Err(e) if e.downcast_ref::<media::SizeMismatch>().is_some() => {
                                        log::debug!("media download: declared size was wrong, staging instead");
                                        staged = true;
                                        continue;
                                    }
                                    Err(e) => return Err(e),
                                },
                                Err(e) => Err(e),
                            }
                        };
                        match outcome {
                            Ok(()) => break,
                            // The reference expired; or the user clicked and the
                            // servers kept refusing: the phone sends it again.
                            Err(e) if !reuploaded
                                && (matches!(e, whatsapp_rust::download::ClientDownloadError::ReferenceRejected(_))
                                    || (priority && attempt >= MAX_DOWNLOAD_RETRIES && servers_refused(&e))) => {
                                anyhow::ensure!(available(), "message media expired");
                                let media_key: [u8; 32] = media::downloadable(&message)
                                    .and_then(|d| d.media_key())
                                    .and_then(|k| k.try_into().ok())
                                    .ok_or_else(|| anyhow!("no media key"))?;
                                let target = MessageRef::new(&jid, message_id.clone(), sender.as_ref(), item.from_me)
                                    .map_err(|e| anyhow!("{e:?}"))?;
                                let request = whatsapp_rust::features::MediaReuploadRequest {
                                    target,
                                    media_key: &media_key,
                                };
                                // Waiting on the phone is not a stall.
                                clock.pause(true);
                                let retry = client
                                    .media_reupload()
                                    .request(&request)
                                    .await;
                                clock.pause(false);
                                let retry = retry
                                    .map_err(|e| anyhow::Error::new(MediaFailure(
                                        FailKind::PhoneSilent,
                                        "phone re-upload failed (keep your phone online and try again)",
                                    )).context(format!("{e:?}")))?;
                                let direct_path = reupload_outcome(retry)?;
                                media::set_direct_path(&mut message, direct_path)?;
                                if !audio {
                                    let _ = tx.send(Input::MediaRefreshed {
                                        chat: refresh_chat.clone(),
                                        id: refresh_id.clone(),
                                        raw: message.encode_to_vec(),
                                    });
                                }
                                reuploaded = true;
                                attempt = 0;
                                continue;
                            }
                            Err(e) if is_transient_download_error(&e) && attempt < MAX_DOWNLOAD_RETRIES => {
                                let delay = Duration::from_millis(DOWNLOAD_RETRY_BACKOFF_MS[attempt]);
                                attempt += 1;
                                clock.pause(true);
                                tokio::time::sleep(delay).await;
                                clock.pause(false);
                            }
                            Err(e) => return Err(anyhow!("{e:?}")),
                        }
                    }
                    if !available() {
                        cache.discard(&name)?;
                        anyhow::bail!("message media expired");
                    }
                    Ok::<_, anyhow::Error>(())
                })
                .await;
                let _ = tx.send(Input::Downloaded { name, error: result.err().map(|e| DownloadError::from_error(&e)) });
            });
            self.active_downloads.insert(
                task_name,
                ActiveDownload {
                    consumers,
                    abort: task.abort_handle(),
                    last_done: 0,
                    last_total: total,
                    priority,
                },
            );
        }
    }

    fn handle_downloaded(&mut self, name: String, error: Option<DownloadError>) {
        log::debug!(
            "media download done: ok={} {} (active={}, queued={})",
            error.is_none(),
            error.as_ref().map(|e| short_error(&e.text)).unwrap_or_default(),
            self.active_downloads.len().saturating_sub(1),
            self.download_queue.len()
        );
        self.active_download_names.lock().unwrap().remove(&name);
        let consumers = self
            .active_downloads
            .remove(&name)
            .map(|a| a.consumers)
            .unwrap_or_default();
        for (chat, id) in consumers {
            // A sticker's sound changes its sticker message.
            let msg_id = id.strip_suffix("#audio").map(str::to_owned).unwrap_or(id);
            if self.quiet_downloads.remove(&msg_id) {
                match &error {
                    None => {
                        self.emit(Event::StickersChanged);
                        self.emit(Event::MessagesChanged { chat, ids: vec![msg_id] });
                    }
                    Some(e) => {
                        log::debug!("background media download failed: {}", short_error(&e.text));
                        if e.kind == FailKind::Gone {
                            let _ = self.store.batch(|b| b.set_media_unavailable(&chat, &msg_id, true));
                        }
                        self.emit(Event::MediaProgress { chat, id: msg_id, done: -1, total: 0 });
                    }
                }
                continue;
            }
            match &error {
                None => {
                    self.reupload_retries.remove(&(chat.clone(), msg_id.clone()));
                    let _ = self.store.batch(|b| b.set_media_unavailable(&chat, &msg_id, false));
                    self.emit(Event::MessagesChanged { chat, ids: vec![msg_id] })
                }
                Some(e) => self.report_download_failure(chat, msg_id, e),
            }
        }
        self.release_deferred_downloads();
        self.pump_downloads();
    }

    fn enqueue_thumb(&mut self, chat: String, id: String) -> Result<()> {
        let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
        // Disappearing media keeps no extra copies.
        if info.revoked || info.expires_at.is_some() {
            return Ok(());
        }
        let Some(meta) = info.raw.as_deref().and_then(|raw| media::meta(raw, &chat, &id)) else { return Ok(()) };
        let name = meta.server_thumb;
        if name.is_empty() || self.thumbs_failed.contains(&name) || self.thumbs_active.contains(&name) {
            return Ok(());
        }
        if self.media.contains(&name) {
            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
            return Ok(());
        }
        if !self.thumb_queue.iter().any(|(c, i)| *c == chat && *i == id) {
            // Newest request first: it is what the user is looking at.
            self.thumb_queue.push_front((chat, id));
            self.thumb_queue.truncate(64);
        }
        self.pump_thumbs();
        Ok(())
    }

    fn pump_thumbs(&mut self) {
        const MAX_THUMBS_IN_FLIGHT: usize = 3;
        const MAX_THUMB_BYTES: u64 = 2 * 1024 * 1024;
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        while self.thumbs_active.len() < MAX_THUMBS_IN_FLIGHT {
            let Some((chat, id)) = self.thumb_queue.pop_front() else { return };
            let Ok(Some(info)) = self.store.message_info(&chat, &id) else { continue };
            use whatsapp_rust::waproto::protobuf::Message as _;
            let Some(message) = info.raw.as_deref().and_then(|raw| wa::Message::decode_from_slice(raw).ok()) else { continue };
            let Some((params, name)) = media::thumbnail_params(&message) else { continue };
            if self.media.contains(&name) {
                self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                continue;
            }
            if !self.thumbs_active.insert(name.clone()) {
                continue;
            }
            let cache = self.media.clone();
            let tx = self.tx.clone();
            let client = client.clone();
            self.runtime.spawn(async move {
                let limits = whatsapp_rust::download::DownloadLimits::new(MAX_THUMB_BYTES, MAX_THUMB_BYTES);
                let result = async {
                    let bytes = client.download(&params, limits).await.map_err(|e| anyhow!("{e:?}"))?;
                    cache.put(&name, &bytes)
                }
                .await;
                let _ = tx.send(Input::ThumbDownloaded { chat, id, name, error: result.err().map(|e| format!("{e:#}")) });
            });
        }
    }

    /// A participating-communities answer (SY S7). Answers from an older
    /// connection or an older pass are dropped. A failed list keeps what is
    /// stored and retries with backoff; `retain_communities` runs only on a
    /// good list. A parent whose subgroups failed is still stored.
    fn communities_listed(&mut self, epoch: u64, run: u64, list: Option<Vec<CommunityListing>>) {
        if epoch != self.connection_epoch || run != self.communities_run {
            return;
        }
        self.emit(Event::SyncStatus { kind: "communities".into(), active: false, ok: list.is_some(), text: String::new() });
        let now = Instant::now();
        // A change during the pass (join, link) asks again right after it.
        let again = self.communities_refresh.obsolete();
        let Some(list) = list else {
            self.sync_counters.communities_failed += 1;
            self.communities_failures += 1;
            let backoff = &crate::sync_policy::COMMUNITIES_RETRY_BACKOFF;
            let wait = backoff[(self.communities_failures as usize - 1).min(backoff.len() - 1)];
            self.communities_refresh.retry_after(now, wait);
            self.set_communities_status(COMMUNITIES_FAILED);
            if again {
                self.refresh_communities();
            }
            return;
        };
        if self.communities_pass_generation != self.link_generation {
            // ZF10: a live link change landed meanwhile; this list may
            // predate it. List again instead of undoing it.
            self.communities_refresh.finish(now, false);
            self.communities_refresh.request();
            self.refresh_communities();
            return;
        }
        self.sync_counters.communities_ok += 1;
        let keep: Vec<String> = list.iter().map(|c| c.jid.clone()).collect();
        let result = self.store.batch(|b| {
            b.retain_communities(&keep)?;
            for c in &list {
                match &c.groups {
                    Some(groups) => b.set_community(&c.jid, &c.name, groups)?,
                    None => b.set_community_parent(&c.jid, &c.name)?,
                }
                b.set_community_details(&c.jid, c.description.as_deref(), c.members)?;
            }
            b.set_meta(COMMUNITIES_STATUS, COMMUNITIES_LISTED)
        });
        match result {
            Ok(()) => {
                self.communities_failures = 0;
                // A parent whose groups failed asks again soon.
                if list.iter().any(|c| c.groups.is_none()) {
                    self.communities_refresh.retry_after(now, crate::sync_policy::COMMUNITIES_RETRY_BACKOFF[1]);
                } else {
                    self.communities_refresh.finish(now, true);
                }
                self.emit(Event::ChatsChanged);
            }
            Err(e) => {
                log::warn!("saving communities failed: {e:#}");
                self.communities_refresh.finish(now, false);
            }
        }
        if again {
            self.refresh_communities();
        }
    }

    /// Stores the list's state for the UI (Loading / Empty / Failed) and
    /// tells it when it changed.
    fn set_communities_status(&mut self, status: &str) {
        if self.store.meta(COMMUNITIES_STATUS).ok().flatten().as_deref() == Some(status) {
            return;
        }
        if self.store.batch(|b| b.set_meta(COMMUNITIES_STATUS, status)).is_ok() {
            self.emit(Event::ChatsChanged);
        }
    }

    /// ZF10: link facts from group metadata. Dropped when a live link
    /// change landed after the fetch started (the notice is newer).
    fn apply_group_links(&mut self, epoch: u64, link_gen: u64, links: Vec<store::GroupLink>) {
        if epoch != self.connection_epoch || link_gen != self.link_generation || links.is_empty() {
            return;
        }
        let result = self.store.batch(|b| {
            let (mut changed, mut unknown) = (Vec::new(), false);
            for link in &links {
                let (c, u) = b.set_group_link(link)?;
                if c { changed.push(link.group.clone()); }
                unknown |= u;
            }
            Ok((changed, unknown))
        });
        match result {
            Ok((changed, unknown)) => {
                if !changed.is_empty() {
                    self.emit(Event::ChatsChanged);
                    for chat in changed {
                        self.emit(Event::GroupChanged { chat });
                    }
                }
                if unknown {
                    // A community we had not listed: fetch its name and groups.
                    self.invalidate_communities();
                }
            }
            Err(e) => log::warn!("saving group links failed: {e:#}"),
        }
    }

    /// ZF10: a group linked to a community, or unlinked, live. `notice` is
    /// the group the notification came from; the other one is in `raw`.
    fn community_link_notice(&mut self, notice: &str, link_type: &str, raw: &whatsapp_rust::wacore_binary::node::Node, link: bool) -> Result<()> {
        let Some((other, subject)) = notice_group(raw) else { return Ok(()) };
        let (parent, child) = match link_type {
            // From the community: the subgroup is named.
            "sub_group" => (notice.to_owned(), other),
            // From the group: its new parent is named.
            "parent_group" => (other, notice.to_owned()),
            _ => {
                self.invalidate_communities();
                return Ok(());
            }
        };
        self.link_generation += 1;
        let changed = self.store.batch(|b| if link {
            let announcements = b.group_link_announcements(&child)?;
            b.set_group_link(&store::GroupLink {
                group: child.clone(), parent: Some(parent.clone()), is_parent: false, announcements,
                subject: if link_type == "sub_group" { subject } else { None },
            }).map(|(changed, _)| changed)
        } else {
            b.unlink_group(&parent, &child)
        })?;
        if changed {
            self.emit(Event::ChatsChanged);
        }
        self.emit(Event::GroupChanged { chat: child });
        self.emit(Event::GroupChanged { chat: parent });
        // Single-flight: refreshes the counts and names.
        self.invalidate_communities();
        Ok(())
    }

    /// ZF10: a deleted group; if it was a community, it goes with its links.
    fn community_deleted(&mut self, chat: &str) -> Result<()> {
        self.link_generation += 1;
        if self.store.batch(|b| b.remove_community(chat))? {
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    /// A community changed here or on the server: list again now.
    fn invalidate_communities(&mut self) {
        self.communities_refresh.invalidate();
        self.refresh_communities();
    }

    /// Starts a pass when one is due: returns its run tag.
    fn begin_communities(&mut self, now: Instant) -> Option<u64> {
        if !self.communities_refresh.begin(now) {
            return None;
        }
        self.communities_run += 1;
        self.communities_pass_generation = self.link_generation;
        Some(self.communities_run)
    }

    /// GRP-01: the communities we are in and each one's visible groups.
    /// Runs on connect, when the Communities UI opens and the list is stale,
    /// and on the tick while a failure waits to be retried.
    fn refresh_communities(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Some(run) = self.begin_communities(Instant::now()) else { return };
        // ZF11: the overview's Refresh shows progress until the pass ends.
        self.emit(Event::SyncStatus { kind: "communities".into(), active: true, ok: true, text: String::new() });
        let tx = self.tx.clone();
        let epoch = self.connection_epoch;
        self.runtime.spawn(async move {
            let community = client.community();
            // ZF10 (ZapFast order): full metadata first, for the description
            // and member count; the slim overview if that fails.
            let parents: Vec<(Jid, String, Option<String>, Option<i64>)> = match community.fetch_participating_metadata().await {
                Ok(map) => map.into_iter().map(|(id, meta)| {
                    let description = meta.description.filter(|d| !d.trim().is_empty());
                    (id, meta.subject.unwrap_or_default(), description, meta.participant_count.map(i64::from))
                }).collect(),
                Err(e) => {
                    log::warn!("community metadata failed, listing overviews: {e:?}");
                    match community.list_participating().await {
                        Ok(parents) => parents.into_iter()
                            .map(|p| (p.id, p.subject.unwrap_or_default(), None, p.participant_count.map(i64::from)))
                            .collect(),
                        Err(e) => {
                            log::warn!("listing communities failed: {e:?}");
                            let _ = tx.send(Input::CommunitiesListed { epoch, run, list: None });
                            return;
                        }
                    }
                }
            };
            let mut result = Vec::new();
            let mut failed = 0usize;
            for (id, name, description, members) in parents {
                let jid = id.to_string();
                let groups = match community.get_subgroups(&id).await {
                    Ok(groups) => Some(groups.into_iter().map(|g| {
                        let flags = i64::from(g.is_default_sub_group) | (i64::from(g.is_general_chat) << 1)
                            | (i64::from(g.is_hidden_group) << 2);
                        (g.id.to_string(), g.subject, flags, g.participant_count.map(i64::from))
                    }).collect()),
                    Err(e) => {
                        failed += 1;
                        log::warn!("community groups failed: {e:?}");
                        None
                    }
                };
                result.push(CommunityListing { jid, name, description, members, groups });
            }
            log::info!("communities: {} (subgroups failed: {failed})", result.len());
            let _ = tx.send(Input::CommunitiesListed { epoch, run, list: Some(result) });
        });
    }

    /// CH-02: a channel's facts as last fetched.
    fn channel_facts(&self, chat: &str) -> Option<ChannelFacts> {
        let value = self.store.meta(&channel_meta_key(chat)).ok().flatten()?;
        let mut parts = value.splitn(3, '\t');
        Some(ChannelFacts {
            name: String::new(),
            role: parts.next()?.parse().ok()?,
            followers: parts.next()?.parse().ok()?,
            description: parts.next().unwrap_or_default().to_owned(),
        })
    }

    /// CH-01: list followed channels, then fetch each one's newest posts.
    fn refresh_channels(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        if !self.channels_refresh.begin(Instant::now()) {
            return;
        }
        let tx = self.tx.clone();
        let epoch = self.connection_epoch;
        self.runtime.spawn(async move {
            match client.newsletter().list_subscribed().await {
                Ok(list) => {
                    log::info!("channels: {} followed", list.len());
                    let _ = tx.send(Input::ChannelsListed(list));
                }
                Err(e) => {
                    log::warn!("listing channels failed: {e:?}");
                    let _ = tx.send(Input::ChannelsListFailed { epoch });
                }
            }
        });
    }

    /// A channel was followed or created here: list again now.
    fn invalidate_channels(&mut self) {
        self.channels_refresh.invalidate();
        self.refresh_channels();
    }

    /// SY S7 audit: a failed channels list was only retried on the next
    /// connection. Now it backs off and retries on the tick.
    fn channels_listed(&mut self, ok: bool) {
        let now = Instant::now();
        // A follow during the pass asks again right after it.
        let again = self.channels_refresh.obsolete();
        if ok {
            self.channels_failures = 0;
            self.channels_refresh.finish(now, true);
        } else {
            self.channels_failures += 1;
            let backoff = &crate::sync_policy::CHANNELS_RETRY_BACKOFF;
            let wait = backoff[(self.channels_failures as usize - 1).min(backoff.len() - 1)];
            self.channels_refresh.retry_after(now, wait);
        }
        if again {
            self.refresh_channels();
        }
    }

    fn fetch_channel_page(&mut self, chat: String, before: Option<u64>) {
        const CHANNEL_PAGE: u32 = 30;
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(jid) = chat.parse::<Jid>() else { return };
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            match client.newsletter().get_messages(jid, CHANNEL_PAGE, before).await {
                Ok(messages) => {
                    let _ = tx.send(Input::ChannelMessages { chat, messages });
                }
                Err(e) => log::warn!("channel posts failed: {e:?}"),
            }
        });
    }

    /// CH-03: a text post in a channel we run. It is confirmed by reading the
    /// channel: there the post has the id and time that WhatsApp gave it, and
    /// a copy kept here before that would show twice.
    fn post_to_channel(&mut self, chat: String, text: String) -> Result<()> {
        const CHECKS: [u64; 5] = [1, 2, 3, 5, 8]; // seconds between them
        let outcome = |ok: bool, text: &str| Event::SyncStatus {
            kind: "channel_post".into(), active: false, ok, text: text.into(),
        };
        let text = text.trim().to_owned();
        if text.is_empty() || self.channel_facts(&chat).is_none_or(|facts| facts.role < 1) {
            self.emit(outcome(false, "Only admins can post in this channel."));
            return Ok(());
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            self.emit(outcome(false, "Not connected. Post it again once you are online."));
            return Ok(());
        };
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let mut message = wa::Message::default();
            message.conversation = Some(text);
            let sent = match client.send_message(jid.clone(), message).await {
                Ok(sent) => sent.message_id,
                Err(e) => {
                    log::warn!("posting in a channel failed: {e:?}");
                    let _ = tx.send(Input::Emit(outcome(false, "Could not post. Try again.")));
                    return;
                }
            };
            for wait in CHECKS {
                tokio::time::sleep(Duration::from_secs(wait)).await;
                let Ok(messages) = client.newsletter().get_messages(jid.clone(), 10, None).await else { continue };
                if messages.iter().any(|m| m.message_id.as_ref() == Some(&sent)) {
                    let _ = tx.send(Input::ChannelMessages { chat, messages });
                    let _ = tx.send(Input::Emit(outcome(true, "")));
                    return;
                }
            }
            log::warn!("a channel post was not confirmed");
            let _ = tx.send(Input::Emit(outcome(
                false, "WhatsApp hasn't confirmed your post. Check the channel before you post it again.")));
        });
        Ok(())
    }

    fn project_channels(&mut self, channels: Vec<whatsapp_rust::features::NewsletterMetadata>) -> Result<()> {
        use whatsapp_rust::features::NewsletterState;
        let mut fetch = Vec::new();
        let mut fetch_pictures = Vec::new();
        self.store.batch(|b| {
            for c in &channels {
                let chat = c.jid.to_string();
                b.ensure_chat(&chat, chat_kind::NEWSLETTER)?;
                if !c.name.trim().is_empty() {
                    b.set_chat_name(&chat, c.name.trim())?;
                }
                // CH-02: our role, followers and description, for the menu and info.
                let facts = ChannelFacts::from_metadata(c);
                b.set_meta(&channel_meta_key(&chat), &format!("{}\t{}\t{}", facts.role, facts.followers, facts.description))?;
                if let Some(url) = c.preview_url.as_ref().or(c.picture_url.as_ref()).filter(|u| !u.is_empty()) {
                    fetch_pictures.push((chat.clone(), url.clone()));
                }
                if matches!(c.state, NewsletterState::Active) {
                    fetch.push(chat);
                }
            }
            Ok(())
        })?;
        self.emit(Event::ChatsChanged);
        for (chat, url) in fetch_pictures {
            let needs_fetch = self.store.picture(&chat).ok().flatten()
                .map(|(id, name, _)| name.is_empty() || id != url)
                .unwrap_or(true);
            self.newsletter_picture_urls.insert(chat.clone(), url);
            if needs_fetch {
                self.queue_picture(chat);
            }
        }
        self.pump_pictures();
        for chat in fetch {
            self.channel_refreshed.insert(chat.clone(), Instant::now());
            self.fetch_channel_page(chat, None);
        }
        Ok(())
    }

    fn project_channel_messages(
        &mut self,
        chat: &str,
        messages: Vec<whatsapp_rust::features::NewsletterMessage>,
    ) -> Result<()> {
        use whatsapp_rust::wacore::types::message::EditAttribute;
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut changed = Vec::new();
        let mut newest_new: Option<(String, i64)> = None;
        let latest_known = self.store.newest_message(chat)?.map(|(_, _, _, ts)| ts).unwrap_or(0);
        self.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::NEWSLETTER)?;
            for m in &messages {
                // Channel posts are keyed by the server id: stable, and
                // the cursor for older pages.
                let id = m.server_id.to_string();
                let ts = m.original_timestamp.unwrap_or(m.timestamp) as i64;
                if matches!(m.edit, EditAttribute::AdminRevoke) {
                    if b.revoke_message(chat, &id, chat, true)? {
                        changed.push(id);
                    }
                    continue;
                }
                let Some(message) = &m.message else { continue };
                let (kind, text) = match content::classify(message) {
                    Classified::Show { kind, text } => (kind, text),
                    _ => continue,
                };
                let raw = message.encode_to_vec();
                let (seq, inserted) = b.upsert_message(&NewMessage {
                    chat,
                    id: &id,
                    sender: chat,
                    from_me: m.is_sender,
                    ts,
                    kind,
                    text: text.as_deref(),
                    status: if m.is_sender { status::SENT } else { status::NONE },
                    raw: Some(&raw),
                    ..Default::default()
                })?;
                if !inserted && matches!(m.edit, EditAttribute::AdminEdit) && let Some(text) = &text {
                    b.edit_message(chat, &id, chat, text, m.timestamp as i64)?;
                }
                if inserted && !m.is_sender && ts > latest_known && latest_known > 0 {
                    b.register_unread(chat, &id, ts, seq)?;
                    if newest_new.as_ref().is_none_or(|(_, t)| ts > *t) {
                        newest_new = Some((id.clone(), ts));
                    }
                }
                changed.push(id);
            }
            Ok(())
        })?;
        if !changed.is_empty() {
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: changed });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    fn report_download_failure(&mut self, chat: String, id: String, error: &DownloadError) {
        let id = id.strip_suffix("#audio").map(str::to_owned).unwrap_or(id);
        if self.quiet_downloads.remove(&id) {
            log::debug!("background media download failed: {}", short_error(&error.text));
            if error.kind == FailKind::Gone {
                let _ = self.store.batch(|b| b.set_media_unavailable(&chat, &id, true));
            }
            // No toast, but the UI must know the request ended, or that
            // bubble never asks again.
            self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
            return;
        }
        log::warn!("media download failed: {}", short_error(&error.text));
        let permanent = error.kind == FailKind::Gone;
        if error.kind == FailKind::PhoneSilent {
            // The phone often ignores the request while WhatsApp sleeps
            // there: ask again later, a few times, without a click.
            const BACKOFF_SECS: [u64; 3] = [30, 120, 600];
            let tries = self.reupload_retries.entry((chat.clone(), id.clone())).or_default();
            if let Some(&delay) = BACKOFF_SECS.get(*tries) {
                *tries += 1;
                let tx = self.tx.clone();
                let (c, i) = (chat.clone(), id.clone());
                self.runtime.spawn(async move {
                    tokio::time::sleep(Duration::from_secs(delay)).await;
                    let _ = tx.send(Input::RetryDownload { chat: c, id: i });
                });
            }
        }
        if permanent {
            // Not asked for again by itself (each try holds a download slot
            // while the phone answers); a click still retries.
            if let Err(e) = self.store.batch(|b| b.set_media_unavailable(&chat, &id, true)) {
                log::warn!("saving media state failed: {e:#}");
            }
        }
        self.emit(Event::MediaProgress { chat: chat.clone(), id: id.clone(), done: -1, total: 0 });
        self.emit(Event::MediaFailed { chat, id, permanent });
    }

    fn cancel_phone_sync(&mut self) {
        if let Some(task) = self.phone_sync_task.take() {
            task.abort();
        }
    }

    fn finish_phone_sync(&mut self, generation: u64, ok: bool) {
        if generation != self.phone_sync_generation || self.phone_sync_task.take().is_none() {
            return;
        }
        let text = if ok {
            "Synced with your phone."
        } else {
            "Some settings could not be synced. Keep WhatsApp open on your phone and try again."
        };
        self.emit(Event::SyncStatus { kind: "phone_sync".into(), active: false, ok, text: text.into() });
        self.emit(Event::ChatsChanged);
    }

    // ---- protocol events

    fn link_lost(&mut self) {
        self.connected = false;
        self.connection_epoch = self.connection_epoch.wrapping_add(1);
        self.in_flight.clear();
        // An upload's socket dies with the link (sleep, network change) and
        // can hang forever; the outbox starts it again on reconnect.
        for (_, task) in self.upload_tasks.drain() {
            task.abort();
        }
        self.uploading.clear();
        self.offline_drained = false;
        self.app_state_failures.clear();
        self.report_sync();
        self.cancel_phone_sync();
        self.watched_presences.clear();
        self.awaiting_ack.clear();
        self.ack_deadlines.clear();
        self.action_in_flight = None;
        self.action_ack = None;
        self.group_refresh.disconnect();
        self.privacy_refresh.disconnect();
        self.blocklist_refresh.disconnect();
        // Lookups started on the dead link answer with its epoch and are
        // dropped, so nothing would ever clear these (SY S1).
        self.business_refresh.disconnect();
        self.pictures_in_flight = 0;
        self.replays_attempted.clear();
        self.contacts_refresh.disconnect();
        self.communities_refresh.disconnect();
        self.channels_refresh.disconnect();
        let unresolved = self.store.unresolved_lid_chats().unwrap_or(-1);
        log::info!("scoped sync cycle: requests={}, state writes={}, UI updates={}, peak group payload bytes~{}, {}",
            self.refresh_requests, self.refresh_writes, self.refresh_updates, self.refresh_peak_group_bytes,
            std::mem::take(&mut self.sync_counters).line(unresolved));
        self.refresh_requests = 0;
        self.refresh_writes = 0;
        self.refresh_updates = 0;
        self.refresh_peak_group_bytes = 0;
        for (chat, _) in std::mem::take(&mut self.presence) {
            self.emit(Event::Presence { chat, online: false, last_seen: 0 });
        }
    }

    fn hold_link(&mut self, state: LinkState) {
        if self.terminal_link.is_some() { return; }
        if let Some(client) = &self.client {
            client.set_auto_reconnect(false);
        }
        self.reset_pair_flow();
        self.link_lost();
        self.terminal_link = Some(state.clone());
        self.emit(Event::Link(state));
    }

    fn finish_logout(&mut self, confirmed: bool) {
        if !std::mem::take(&mut self.logout_requested) { return; }
        let result = stage_logout_cleanup(&self.config.dirs, confirmed);
        let (ok, text) = match result {
            Ok(true) => (true, String::new()),
            Ok(false) => (false, "WhatsApp did not confirm logout. Your local data is still available. Restart to reconnect.".into()),
            Err(_) => (false, "WhatsApp confirmed logout, but Whatagram could not schedule local cleanup.".into()),
        };
        self.emit(Event::SyncStatus { kind: "logout".into(), active: false, ok, text });
    }

    fn reset_pair_flow(&mut self) -> u64 {
        self.pair_in_flight = false;
        self.pair_code_visible = false;
        self.pair_generation.fetch_add(1, Ordering::AcqRel).wrapping_add(1)
    }

    fn finish_pair_code(&mut self, generation: u64, result: Result<String, whatsapp_rust::pair_code::PairError>) {
        if generation != self.pair_generation.load(Ordering::Acquire) || !self.pair_in_flight { return; }
        self.pair_in_flight = false;
        match result {
            Ok(code) => {
                self.pair_code_visible = true;
                self.emit(Event::Link(LinkState::PairCode(code)));
            }
            Err(error) => {
                self.pair_blocked_until = error.backoff().and_then(|wait| Instant::now().checked_add(wait));
                self.emit(Event::Link(LinkState::PairError("Could not get a pairing code. Check your number and try again.".into())));
            }
        }
    }

    fn protocol_event(&mut self, event: &whatsapp_rust::types::events::Event) -> Result<()> {
        use whatsapp_rust::types::events::{ConnectFailureReason as R, Event as E};
        match event {
            E::PairingQrCode(qr) if self.terminal_link.is_none() && !self.pair_in_flight && !self.pair_code_visible => {
                self.emit(Event::Link(LinkState::Qr(qr.code.clone())));
            }
            E::PairingQrCodesExhausted(_) => {
                if self.terminal_link.is_none() && !self.pair_in_flight && !self.pair_code_visible
                    && let Some(client) = self.client.clone()
                {
                    self.runtime.spawn(async move { client.reconnect_immediately().await });
                }
            }
            E::PairingCodeRefresh(refresh) if self.pair_code_visible => {
                self.reset_pair_flow();
                let text = if refresh.force_manual { "Request a new pairing code on this computer." }
                    else { "The pairing code expired. Request a new one." };
                self.emit(Event::Link(LinkState::PairError(text.into())));
            }
            E::PairingCodeError(error) if self.pair_code_visible => {
                self.reset_pair_flow();
                self.pair_blocked_until = error.backoff.and_then(|wait| Instant::now().checked_add(wait));
                self.emit(Event::Link(LinkState::PairError("Pairing could not finish. Request a new code.".into())));
            }
            E::PairSuccess(pair) if self.terminal_link.is_none() => {
                self.reset_pair_flow();
                self.store.batch(|b| {
                    b.set_meta("me_pn", &pair.id.to_non_ad_string())?;
                    b.set_meta("me_lid", &pair.lid.to_non_ad_string())?;
                    // ZF6: a relinked phone may have what the old link lost.
                    b.set_meta(MEDIA_RECHECK_MARKER, "0")
                })?;
                self.me_pn = Some(pair.id.to_non_ad_string());
                self.me_lid = Some(pair.lid.to_non_ad_string());
                let (lid, pn) = (pair.lid.clone(), pair.id.clone());
                self.learn_pair(&lid, &pn)?;
                self.paired_this_run = true;
                self.emit(Event::Link(LinkState::Connecting));
            }
            E::PairError(_) if self.terminal_link.is_none() => {
                self.reset_pair_flow();
                self.emit(Event::Link(LinkState::PairError("Pairing failed. Try linking again.".into())));
            }
            E::Connected(_) if self.terminal_link.is_none() => {
                self.link_restricted_until = None;
                self.connected = true;
                self.remember_identity()?;
                if let Some(audience) = self.client.as_ref().and_then(|c| c.status().audience()) {
                    self.remember_status_privacy(&audience)?;
                }
                self.emit(Event::Link(LinkState::Connected));
                self.report_sync();
                self.pump_thumbs();
                // Manual presence policy: the server forgets our state per
                // connection, so restate it.
                self.announce_presence();
                for (chat, &(online, last_seen)) in &self.presence {
                    self.emit(Event::Presence { chat: chat.clone(), online, last_seen });
                }
                if let Some(chat) = self.watched.clone() {
                    self.watch_presence(chat);
                }
                // What sending and reading need goes out now; the rest
                // follows in stages, so a connection does not open with
                // dozens of requests in its first second.
                self.flush_outbox()?;
                self.action_backoff_until = None;
                self.pump_actions();
                self.sync_groups();
                self.refresh_account_state();
                let (epoch, tx) = (self.connection_epoch, self.tx.clone());
                self.runtime.spawn(async move {
                    for stage in 1..=CONNECT_STAGES {
                        tokio::time::sleep(CONNECT_STAGE_GAP).await;
                        if tx.send(Input::ConnectStage { epoch, stage }).is_err() {
                            break;
                        }
                    }
                });
            }
            E::Disconnected(_) if self.terminal_link.is_none() => {
                let was_pairing = self.pair_in_flight || self.pair_code_visible;
                self.reset_pair_flow();
                self.link_lost();
                if !self.link_restricted_until.is_some_and(|until| until > Instant::now()) {
                    self.emit(Event::Link(LinkState::Disconnected));
                }
                if was_pairing {
                    self.emit(Event::Link(LinkState::PairError("Connection lost. Request a new pairing code.".into())));
                }
            }
            E::LoggedOut(logout) => {
                let state = if logout.reason == R::AccountLocked {
                    LinkState::Failed("WhatsApp locked this account. Check the account on your phone.".into())
                } else { LinkState::LoggedOut };
                self.hold_link(state);
            }
            E::StreamReplaced(_) => self.hold_link(LinkState::Failed(
                "This linked session is in use elsewhere. Close the other session before restarting.".into(),
            )),
            E::TemporaryBan(ban) if self.terminal_link.is_none() => {
                self.link_restricted_until = Instant::now().checked_add(ban.expire);
                self.link_lost();
                // Knocking on the door while restricted can only make it
                // worse: no reconnect attempts until the time is up.
                if let Some(client) = &self.client {
                    client.set_auto_reconnect(false);
                }
                let (wait, tx) = (ban.expire, self.tx.clone());
                self.runtime.spawn(async move {
                    tokio::time::sleep(wait + BAN_LIFT_MARGIN).await;
                    let _ = tx.send(Input::BanLifted);
                });
                self.emit(Event::Link(LinkState::Failed(format!(
                    "WhatsApp temporarily restricted this account for about {} more minutes. Whatagram will try again then; restart it if it does not reconnect.",
                    ban.expire.as_secs().div_ceil(60).max(1)
                ))));
            }
            E::ClientOutdated(_) => self.hold_link(LinkState::Failed("Update Whatagram to reconnect.".into())),
            E::ConnectFailure(failure) if self.terminal_link.is_none() => {
                match failure.reason {
                    R::AccountLocked => self.hold_link(LinkState::Failed("WhatsApp locked this account. Check the account on your phone.".into())),
                    ref reason if reason.is_logged_out() => self.hold_link(LinkState::LoggedOut),
                    R::ClientOutdated | R::BadUserAgent => self.hold_link(LinkState::Failed("Update Whatagram to reconnect.".into())),
                    ref reason if reason.should_reconnect() => {
                        self.link_lost();
                        self.emit(Event::Link(LinkState::Disconnected));
                    }
                    _ => {
                        self.link_lost();
                        self.emit(Event::Link(LinkState::Failed("WhatsApp could not establish this connection.".into())));
                    }
                }
            }
            E::DeviceListUpdate(update) => {
                if let Some(lid) = &update.lid_user {
                    self.learn_pair(lid, &update.user)?;
                }
                if self.canonical(&update.user) == self.me() {
                    self.privacy_refresh.request();
                    self.blocklist_refresh.request();
                    self.refresh_account_state();
                }
            }
            E::FullHistorySyncOnDemandResponse(response) => {
                let id = response.request_id.as_deref().or(response.stanza_id.as_deref());
                let code = response.response_code.map(|c| c as i32);
                if let Some(id) = id {
                    self.finish_full_history(id, crate::full_history::outcome(code))?;
                }
            }
            E::HistorySync(lazy) => {
                if !self.store.history_captured(lazy.compressed_bytes())? {
                    self.project_history(
                        lazy.compressed_bytes(),
                        None,
                        lazy.peer_data_request_session_id().as_deref(),
                    )?;
                }
            }
            E::Messages(batch) => self.messages(batch)?,
            E::UndecryptableMessage(event) => self.undecryptable(event)?,
            E::ReachoutTimelockUpdate(update) => {
                if let Some(restricted) = update.state.is_active
                    && std::mem::replace(&mut self.reachout_restricted, restricted) != restricted && restricted {
                    self.emit(Event::Error("WhatsApp has temporarily restricted starting new chats.".into()));
                }
            }
            E::OfflineSyncPreview(_) => {
                self.offline_drained = false;
                self.report_sync();
            }
            E::OfflineSyncCompleted(_) => {
                self.offline_drained = true;
                self.report_sync();
                if !self.deferred_downloads.is_empty() {
                    log::info!("catch-up done: {} deferred media downloads", self.deferred_downloads.len());
                }
                self.release_deferred_downloads();
                if let Err(e) = self.recheck_media_unavailable() {
                    log::warn!("media availability recheck failed: {e:#}");
                }
                self.initial_business_sync();
            }
            E::OfflineSyncInterrupted(_) => {
                self.offline_drained = false;
                self.report_sync();
            }
            E::AppStateSyncFailed(failed) => {
                // Skipped collections were busy, not broken.
                self.app_state_failures.extend(failed.fatal.iter().chain(&failed.retryable).cloned());
                log::warn!("app state sync failed: fatal={:?} retryable={:?}", failed.fatal, failed.retryable);
                self.report_sync();
            }
            E::DisappearingModeChanged(update) => {
                let chat = self.canonical(&update.from);
                let at = update.setting_timestamp.as_secs();
                if update.from.is_group() {
                    let changed = self.store.batch(|b| {
                        b.ensure_chat(&chat, chat_kind::GROUP)?;
                        b.set_ephemeral_at(&chat, i64::from(update.duration), at)
                    })?;
                    if changed { self.emit(Event::ChatsChanged); }
                } else {
                    self.store.batch(|b| b.set_contact_ephemeral(&chat, i64::from(update.duration), at))?;
                }
            }
            E::Receipt(r) => self.receipt(r)?,
            E::StatusPrivacyUpdate(update) => self.remember_status_privacy(&update.action)?,
            E::UserStatusMuteUpdate(update) => {
                let jid = self.canonical(&update.jid);
                self.store.batch(|b| b.set_status_mute(&jid, update.muted))?;
                self.emit(Event::ChatsChanged);
            }
            E::ServerAck(ack) => {
                if self.action_ack.as_ref().is_some_and(|pending| pending.id == ack.id
                    && ack.from.as_ref().is_none_or(|from| from.user.is_empty() || self.canonical(from) == self.canonical_str(&pending.chat)))
                    && ack.class.as_deref().is_none_or(|c| c == "message")
                    && let Some(pending) = self.action_ack.take()
                {
                    let result = ack.error.as_deref().map_or(Ok(()), |code| Err(SendFailure::nack(code)));
                    let _ = pending.result.send(result);
                }
                self.handle_server_ack(ack)?;
            }
            E::Presence(p) => {
                let chat = self.canonical(&p.from);
                let online = matches!(p.status, PresenceStatus::Available);
                let last_seen = p.last_seen.map(|t| t.as_secs()).unwrap_or(0);
                let state = (online, last_seen);
                if self.presence.insert(chat.clone(), state) != Some(state) && self.connected {
                    self.emit(Event::Presence { chat, online, last_seen });
                }
            }
            E::ChatPresence(p) => {
                let chat = self.canonical(&p.source.chat);
                let sender = self.canonical(&p.source.sender);
                let active = matches!(p.state, ChatActivity::Typing | ChatActivity::RecordingAudio);
                self.emit(Event::Typing { chat, sender, active });
            }
            E::ContactUpdate(c) => {
                if let Some(lid) = c.action.lid_jid.as_deref().and_then(|jid| jid.parse::<Jid>().ok()) {
                    let pn = c.action.pn_jid.as_deref().and_then(|jid| jid.parse::<Jid>().ok());
                    self.learn_pair(&lid, pn.as_ref().unwrap_or(&c.jid))?;
                }
                let jid = self.canonical(&c.jid);
                let unresolved_lid = c.jid.is_lid().then(|| c.jid.clone());
                if self.store.batch(|b| b.contact_names(&jid, c.action.full_name.as_deref(), c.action.first_name.as_deref(),
                    c.action_timestamp.map_or(0, |at| at.as_millis())))? {
                    self.emit(Event::IdentityChanged { jid, alias: None });
                    self.emit(Event::ChatsChanged);
                }
                if let Some(lid) = unresolved_lid { self.resolve_lid(&lid); }
            }
            E::ContactSyncRequested(_) => self.contact_sync_requested(),
            E::ContactRemoved(c) => {
                let jid = self.canonical(&c.jid);
                if self.store.batch(|b| b.contact_names(&jid, Some(""), Some(""), c.action_timestamp.map_or(0, |at| at.as_millis())))? {
                    self.emit(Event::IdentityChanged { jid, alias: None });
                    self.emit(Event::ChatsChanged);
                }
            }
            E::ContactNumberChanged(c) => {
                if let Some(lid) = &c.old_lid { self.learn_pair(lid, &c.old_jid)?; }
                match &c.new_lid {
                    // The same LID moved to a new number: the one legitimate
                    // remap, applied explicitly (first-wins would refuse it).
                    Some(lid) if c.old_lid.as_ref() == Some(lid) && c.old_jid.user != c.new_jid.user => {
                        self.relink_lid(lid, &c.new_jid)?;
                    }
                    Some(lid) => { self.learn_pair(lid, &c.new_jid)?; }
                    None => {}
                }
                self.invalidate_contact(&c.old_jid)?;
                self.invalidate_contact(&c.new_jid)?;
            }
            E::ContactUpdated(c) => self.invalidate_contact(&c.jid)?,
            E::UserAboutUpdate(c) => {
                let jid = self.canonical(&c.jid);
                if self.store.batch(|b| b.contact_about(&jid, &c.status, c.timestamp.as_millis()))? {
                    self.emit(Event::IdentityChanged { jid, alias: None });
                }
            }
            E::PictureUpdate(u) => {
                let jid = self.canonical(&u.jid);
                if u.jid.server == Server::Group && self.store.chat_exists(&jid)? {
                    let actor = u.author.as_ref().map(|author| self.canonical(author));
                    let text = crate::notices::group_photo(u.removed, actor.as_deref(), &self.me());
                    let ts = u.timestamp.as_secs();
                    let id = format!("{}PHOTO-{ts}", crate::notices::LOCAL_ID);
                    let sender = actor.unwrap_or_else(|| jid.clone());
                    if self.store.batch(|b| b.insert_notice(&jid, &id, &sender, ts, &text))? {
                        self.emit(Event::MessagesChanged { chat: jid.clone(), ids: vec![id] });
                    }
                }
                self.store.batch(|b| b.expire_picture(&jid))?;
                if self.queue_picture(jid) {
                    self.pump_pictures();
                }
            }
            E::PinUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let kind = chat_kind_of(&u.jid);
                let Some(pinned) = u.action.pinned else { return Ok(()) };
                let at = u.action_timestamp.unwrap_or(u.timestamp).as_secs();
                let pinned_at = if pinned { at.max(1) } else { 0 };
                let changed = self.store.batch(|b| {
                    if !b.accept_app_state(&chat, "pin", "", u.action_timestamp.map_or(0, |t| t.as_millis()))? { return Ok(false) }
                    b.ensure_chat(&chat, kind)?;
                    b.mark_app_state(&chat, store::app_state_flag::PIN)?;
                    b.set_pinned(&chat, pinned_at)
                })?;
                if changed {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::MuteUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let kind = chat_kind_of(&u.jid);
                let Some(muted) = u.action.muted else { return Ok(()) };
                let until = if muted {
                    mute_until_secs(u.action.mute_end_timestamp.unwrap_or(-1))
                } else {
                    0
                };
                if self.store.batch(|b| {
                    if !b.accept_app_state(&chat, "mute", "", u.action_timestamp.map_or(0, |t| t.as_millis()))? { return Ok(false) }
                    b.ensure_chat(&chat, kind)?;
                    b.mark_app_state(&chat, store::app_state_flag::MUTE)?;
                    b.set_muted(&chat, until)
                })? {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::StarUpdate(u) => {
                let chat = self.canonical(&u.chat_jid);
                let id = u.message_id.clone();
                let Some(starred) = u.action.starred else { return Ok(()) };
                let ids = self.store.batch(|b| b.apply_remote_star(&chat, &id, starred, u.action_timestamp.map_or(0, |t| t.as_millis())))?;
                if !ids.is_empty() {
                    self.emit(Event::MessagesChanged { chat, ids });
                }
            }
            E::ArchiveUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let kind = chat_kind_of(&u.jid);
                let Some(archived) = u.action.archived else { return Ok(()) };
                let changed = self.store.batch(|b| {
                    if !b.accept_app_state(&chat, "archive", "", u.action_timestamp.map_or(0, |t| t.as_millis()))? { return Ok(false) }
                    b.ensure_chat(&chat, kind)?;
                    b.mark_app_state(&chat, store::app_state_flag::ARCHIVE)?;
                    b.set_archived(&chat, archived)
                })?;
                if changed {
                    self.emit(Event::ChatsChanged);
                }
            }
            E::DeleteChatUpdate(u) => {
                let chat = self.canonical(&u.jid);
                if self.store.batch(|b| b.delete_chat(&chat))? {
                    self.discard_deleted_files();
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
                }
            }
            E::DeleteMessageForMeUpdate(u) => {
                let chat = self.canonical(&u.chat_jid);
                let id = u.message_id.clone();
                self.note_album_delete(&chat, &id, "for this account");
                if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                    self.discard_deleted_files();
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                }
            }
            E::MarkChatAsReadUpdate(u) => {
                let chat = self.canonical(&u.jid);
                let kind = chat_kind_of(&u.jid);
                let Some(read) = u.action.read else { return Ok(()) };
                let changed = self.store.batch(|b| {
                    if !b.accept_app_state(&chat, "read", "", u.action_timestamp.map_or(0, |t| t.as_millis()))? { return Ok(false) }
                    b.ensure_chat(&chat, kind)?;
                    let mut changed = b.set_marked_unread(&chat, !read)?;
                    if read && let Some(range) = u.action.message_range.as_option() {
                        if let Some(at) = range.last_message_timestamp.filter(|at| *at > 0) {
                            // Cover earlier timestamps, keeping tied messages that lack an explicit key.
                            changed |= b.advance_read(&chat, at, 0)?;
                        }
                        for row in &range.messages {
                            if let Some(id) = row.key.as_option().and_then(|key| key.id.as_deref()) {
                                changed |= b.own_read_receipt(&chat, id, now_secs())?;
                            }
                        }
                    }
                    Ok(changed)
                })?;
                if changed { self.emit(Event::ChatsChanged); }
            }
            E::IncomingCall(call) => self.incoming_call(call),
            E::FavoriteStickerUpdate(u) => {
                let Some(hash) = sticker_hash_hex(&u.filehash) else { return Ok(()) };
                let a = &u.action;
                if a.is_favorite == Some(false) {
                    self.store.batch(|b| b.remove_favorite_sticker(&hash))?;
                } else {
                    use whatsapp_rust::waproto::protobuf::Message as _;
                    let mut sticker = wa::message::StickerMessage::default();
                    sticker.url = a.url.clone();
                    sticker.file_sha256 = hex_bytes(&hash);
                    sticker.file_enc_sha256 = sticker_key32(a.file_enc_sha256.clone());
                    sticker.media_key = sticker_key32(a.media_key.clone());
                    sticker.mimetype = a.mimetype.clone();
                    sticker.height = a.height;
                    sticker.width = a.width;
                    sticker.direct_path = sticker_direct_path(a.direct_path.clone(), a.url.as_deref());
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
            E::CallEndedElsewhere(ended) => {
                // CALL-01: the phone (or another device) took or refused it.
                use whatsapp_rust::types::call::ElsewhereOutcome;
                let peer = self.canonical(&ended.from);
                let outcome = match ended.outcome {
                    ElsewhereOutcome::Accepted => call_history::Outcome::AnsweredElsewhere,
                    ElsewhereOutcome::Rejected => call_history::Outcome::DeclinedElsewhere,
                    _ => return Ok(()),
                };
                let video = false; // the notice does not say; WhatsApp's log will correct it
                let ts = ended.timestamp.as_secs() as i64;
                self.record_call_titled(&peer, &ended.call_id, false, ts, 0, &outcome.label(false, video), false, true);
            }
            E::CallLogSync(sync) => {
                let creator = Some(sync.call_creator_jid.clone());
                self.project_call_log((*sync.record).clone(), creator, Some(sync.from_me));
            }
            E::CallLogHistory(history) => {
                self.project_call_log((*history.record).clone(), history.call_creator_jid.clone(), history.from_me);
            }
            E::LockChatUpdate(update) => {
                // PRIV-02: a chat locked on the phone is not shown here at
                // all (list, search, notifications), fail closed.
                let chat = self.canonical(&update.jid);
                let locked = update.action.locked.unwrap_or(false);
                self.store.batch(|b| {
                    b.ensure_chat(&chat, chat_kind_of(&update.jid))?;
                    b.set_chat_locked(&chat, locked)
                })?;
                self.emit(Event::ChatsChanged);
            }
            E::DisableLinkPreviewsUpdate(update) => {
                let value = if update.previews_disabled { "1" } else { "0" };
                self.store.batch(|b| b.set_meta("link_previews_disabled", value))?;
                self.emit(Event::ChatsChanged);
            }
            E::LabelEditUpdate(update) => {
                // FOLD-01: labels are read from the phone, never written.
                let a = &update.action;
                // The list type tells the phone's own lists (Unread, Groups,
                // Communities...) from custom ones; those carry no members.
                let kind = a.r#type.map_or(0, |t| t as i64);
                let label = (!a.deleted.unwrap_or(false))
                    .then(|| (a.name.clone().unwrap_or_default(), i64::from(a.color.unwrap_or(0)), i64::from(a.order_index.unwrap_or(0))));
                self.store.batch(|b| b.set_label(&update.label_id, label.as_ref().map(|(n, c, o)| (n.as_str(), *c, *o, kind))))?;
                self.emit(Event::ChatsChanged);
            }
            E::BusinessStatusUpdate(update) => {
                // BIZ-01: keep the shown business name current.
                use whatsapp_rust::types::events::BusinessUpdateType as T;
                let change = match update.update_type {
                    T::RemovedAsBusiness => Some((Some(""), Some(false))),
                    T::VerifiedNameChanged => update.verified_name.as_deref().map(|n| (Some(n), None)),
                    _ => None,
                };
                if let Some((name, verified)) = change {
                    let mut ids = vec![update.jid.to_string(), self.canonical(&update.jid)];
                    ids.dedup();
                    self.store.batch(|b| {
                        for id in &ids {
                            b.set_business_name(id, name, verified)?;
                        }
                        Ok(())
                    })?;
                    self.emit(Event::ChatsChanged);
                }
            }
            E::FavoritesUpdate(update) => {
                // WhatsApp's Favorites filter, read from the phone.
                let raw: Vec<String> = update.action.favorites.iter().filter_map(|f| f.id.clone()).collect();
                log::info!("favorites: {}", raw.len());
                self.keep_favorites(&raw)?;
                self.emit(Event::ChatsChanged);
            }
            E::UnarchiveChatsSettingUpdate(update) => {
                // "Keep chats archived" off = a new message unarchives its chat.
                let value = if update.unarchive_chats { "1" } else { "0" };
                self.store.batch(|b| b.set_meta(UNARCHIVE_CHATS, value))?;
            }
            E::SelfPushNameUpdated(update) if update.from_server => {
                // Our name changed on the phone.
                self.emit(Event::ProfileUpdated { field: ProfileField::Name, value: update.new_name.clone(), error: None });
            }
            E::LabelAssociationUpdate(update) => {
                let chat = self.canonical(&update.chat_jid);
                let on = update.action.labeled.unwrap_or(false);
                self.store.batch(|b| b.set_chat_label(&update.label_id, &chat, on))?;
                self.emit(Event::ChatsChanged);
            }
            E::IdentityChange(change) if !change.implicit => {
                // ID-01: WhatsApp's "security code changed" note, only in a
                // chat we already have (never creates one).
                let chat = self.canonical(&change.user);
                if self.store.chat_exists(&chat)? {
                    let ts = now_secs();
                    let id = format!("SECURITY-{ts}");
                    let text = "Your security code with this contact changed.";
                    self.store.batch(|b| b.insert_notice(&chat, &id, &chat, ts, text))?;
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                }
            }
            E::QrScannedWithoutMultidevice(_) => {
                // AUTH-01: the phone scanned the code but cannot link devices.
                self.emit(Event::Error(
                    "Your phone's WhatsApp can't link this computer. Update WhatsApp on the phone and try again.".into(),
                ));
            }
            E::StreamError(error) => {
                // AUTH-01: logged for diagnosis; the client reconnects by
                // itself, and terminal cases arrive as their own events.
                log::warn!("stream error from the server: code={}", error.code);
            }
            E::MissedCall(missed) => {
                let peer = self.canonical(&missed.from);
                log::info!("missed call (delivered while offline)");
                let ts = missed.timestamp.as_secs() as i64;
                self.record_call(&peer, &peer, &missed.call_id, false, false, ts, 0, true, false);
                self.emit(Event::Call {
                    id: missed.call_id.clone(),
                    caller: peer.clone(),
                    peer,
                    state: "missed".into(),
                    video: false,
                    muted: false,
                    since: 0,
                    reason: String::new(),
                    media: CallVideo::default(),
                    participants: Vec::new(),
                });
            }
            E::GroupUpdate(u) => {
                use whatsapp_rust::wacore::stanza::groups::GroupNotificationAction as G;
                if let (Some(lid), Some(pn)) = (&u.participant, &u.participant_pn) {
                    self.learn_pair(lid, pn)?;
                }
                if let Some(name) = u.notify.as_deref().map(str::trim).filter(|n| !n.is_empty())
                    && let Some(actor) = u.participant_pn.as_ref().or(u.participant.as_ref())
                {
                    let sender = self.canonical(actor);
                    if sender != self.me() {
                        self.store.batch(|b| b.set_push_name(&sender, name))?;
                    }
                }
                let chat = u.group_jid.to_non_ad_string();
                self.group_notice(&chat, u)?;
                if let G::Subject { subject, .. } = u.action.as_ref() {
                    self.store.batch(|b| {
                        b.ensure_chat(&chat, chat_kind::GROUP)?;
                        b.set_chat_name(&chat, subject)
                    })?;
                    self.emit(Event::ChatsChanged);
                }
                // ZF10: community structure changes, live.
                match u.action.as_ref() {
                    G::Link { link_type, raw, .. } => self.community_link_notice(&chat, link_type, raw, true)?,
                    G::Unlink { unlink_type, raw, .. } => self.community_link_notice(&chat, unlink_type, raw, false)?,
                    G::LinkedGroupPromote { .. } | G::LinkedGroupDemote { .. } => {
                        // Roles in the community changed: its groups' facts follow.
                        self.invalidate_communities();
                        self.emit(Event::GroupChanged { chat: chat.clone() });
                    }
                    G::Create { raw, .. } => {
                        if let Some(group) = raw.get_optional_child("group") {
                            let is_parent = group.get_optional_child("parent").is_some();
                            let parent = group.get_optional_child("linked_parent")
                                .and_then(|n| n.attrs().optional_jid("jid")).map(|j| j.to_non_ad_string());
                            if is_parent || parent.is_some() {
                                self.link_generation += 1;
                                let subject = group.attrs().optional_string("subject").map(|s| s.to_string());
                                let link = store::GroupLink {
                                    group: chat.clone(), parent, is_parent,
                                    announcements: group.get_optional_child("default_sub_group").is_some(), subject,
                                };
                                self.store.batch(|b| {
                                    b.ensure_chat(&chat, chat_kind::GROUP)?;
                                    b.set_group_link(&link)
                                })?;
                                self.emit(Event::ChatsChanged);
                                self.invalidate_communities();
                            }
                        }
                    }
                    G::Delete { .. } => self.community_deleted(&chat)?,
                    _ => {}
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
                    self.discard_deleted_files();
                    self.emit(Event::ChatsChanged);
                    self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
                }
            }
            // Added in whatsapp-rust 8d17998 and deliberately ignored for now:
            // - ScheduledMessageRevealed/Posted: SDK-native scheduled messages;
            //   Whatagram keeps its own `scheduled` table and never creates them.
            // - ChatThemeUpdate, NoteEditUpdate: no UI for per-chat themes or
            //   chat notes yet.
            // - CompanionCodeRequest: a primary-device pairing flow; Whatagram
            //   only ever links as a companion.
            E::ScheduledMessageRevealed(_)
            | E::ScheduledMessagePosted(_)
            | E::ChatThemeUpdate(_)
            | E::NoteEditUpdate(_)
            | E::CompanionCodeRequest(_) => {}
            _ => {}
        }
        Ok(())
    }

    /// Asks the phone for the page before the chat's oldest message. False if
    /// there was nothing to ask from, or no way to ask; a waiting screen hears
    /// about that at once.
    fn fetch_older(&mut self, chat: &str, foreground: bool) -> Result<bool> {
        let asked = match self.store.oldest_message(chat)? {
            Some(anchor) => self.request_history(chat, anchor, foreground, false)?,
            None => false,
        };
        if !asked && foreground {
            let remote_state = self.store.chat_history_state(chat)? as i64;
            self.emit(Event::OlderHistoryFinished { chat: chat.to_owned(), added: 0, remote_state, timed_out: true });
        }
        Ok(asked)
    }

    fn reload_history(&mut self, chat: &str, id: String, from_me: bool, ts: i64) -> Result<()> {
        self.request_history(chat, (id, from_me, ts), true, true).map(|_| ())
    }

    fn request_history(
        &mut self,
        chat: &str,
        anchor: (String, bool, i64),
        foreground: bool,
        gap_repair: bool,
    ) -> Result<bool> {
        let Some(client) = self.client.clone().filter(|_| self.connected) else {
            log::debug!("load older skipped: offline");
            return Ok(false);
        };
        if foreground && self.history.take_over(chat) || self.history.has_pending_for_chat(chat) {
            return Ok(true);
        }
        let (id, from_me, ts) = anchor;
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let msg_id = client.generate_message_id();
        let request_id = msg_id.to_string();
        self.history.register_request(
            request_id.clone(),
            chat.to_owned(),
            id.clone(),
            ts,
            from_me,
            OLDER_BATCH,
            foreground,
            gap_repair,
            Instant::now(),
        );
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            // WhatsApp's `oldest_msg_timestamp_ms` field expects Unix seconds despite its name.
            let res = client
                .fetch_message_history_with_id(&jid, &id, from_me, ts, OLDER_BATCH, &msg_id)
                .await
                .map_err(|e| e.to_string());
            let _ = tx.send(Input::OlderSent { request_id, result: res });
        });
        Ok(true)
    }

    fn expire_older_requests(&mut self) {
        let expired = self.history.expire_older_requests(Instant::now());
        for done in expired {
            self.older_finished(done);
        }
    }

    /// A request for older messages ended: answered, failed or timed out.
    fn older_finished(&mut self, done: crate::history::CompletedOlder) {
        let ours = if done.timed_out {
            self.deep.unanswered(&done.chat, self.connected, Instant::now())
        } else {
            self.deep.answered(&done.chat, done.added, done.remote_state)
        };
        if done.foreground {
            self.emit(Event::OlderHistoryFinished {
                chat: done.chat,
                added: done.added,
                remote_state: done.remote_state as i64,
                timed_out: done.timed_out,
            });
        }
        if ours {
            self.report_deep_history(false);
        }
    }

    /// The phone's answer had no messages in it: for a chat's older messages
    /// that means there are none (or none it may share).
    fn empty_history(&mut self, answer: crate::inbox::EmptyHistory) {
        log::info!("the phone answered a history request with nothing (type {:?})", answer.sync_type);
        let Some(id) = answer.session_id else { return };
        let state = if answer.sync_type == Some(SYNC_NO_HISTORY) {
            store::RemoteHistoryState::NoMore
        } else {
            store::RemoteHistoryState::Unknown
        };
        let Some(done) = self.history.answer_empty(&id, state, Instant::now()) else { return };
        if let Err(e) = self.store.batch(|b| b.set_chat_history_state(&done.chat, state, now_secs())) {
            log::warn!("saving a chat's history state failed: {e:#}");
        }
        self.older_finished(done);
    }

    /// A group event as a note in the chat (only in one we already have).
    fn group_notice(&mut self, chat: &str, u: &whatsapp_rust::types::events::GroupUpdate) -> Result<()> {
        use whatsapp_rust::wacore::stanza::groups::GroupNotificationAction as G;
        let participants = match u.action.as_ref() {
            G::Add { participants, .. } | G::Remove { participants, .. } | G::Promote { participants, .. }
            | G::Demote { participants, .. } => participants.as_slice(),
            _ => &[],
        };
        let targets: Vec<String> = participants.iter()
            .map(|p| self.canonical(p.phone_number.as_ref().unwrap_or(&p.jid)))
            .collect();
        let actor = u.participant_pn.as_ref().or(u.participant.as_ref()).map(|jid| self.canonical(jid));
        let Some(text) = crate::notices::from_group_action(u.action.as_ref(), actor.as_deref(), &targets, &self.me()) else {
            return Ok(());
        };
        if !self.store.chat_exists(chat)? {
            return Ok(());
        }
        let ts = u.timestamp.as_secs();
        let source = u.notification_id.clone().unwrap_or_else(|| ts.to_string());
        let id = format!("{}{source}-{}", crate::notices::LOCAL_ID, u.action_index);
        let sender = actor.unwrap_or_else(|| chat.to_owned());
        if self.store.batch(|b| b.insert_notice(chat, &id, &sender, ts, &text))? {
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![id] });
        }
        Ok(())
    }

    /// Starts or stops the download of every chat's older messages.
    fn set_deep_history(&mut self, on: bool) -> Result<()> {
        use crate::deep_history as dh;
        self.store.batch(|b| b.set_meta(dh::STATE, if on { dh::RUNNING } else { "" }))?;
        if on {
            log::info!("older messages download started");
            self.deep.start();
            // The phone may send a year at once instead; most never answer.
            if self.connected && self.full_history_status(now_secs())?.can_request {
                self.request_full_history()?;
            }
            self.pump_deep_history();
        } else {
            log::info!("older messages download stopped");
            self.deep.stop();
        }
        self.report_deep_history(true);
        Ok(())
    }

    /// Asks for the next page, one request per tick at most: about what
    /// scrolling up by hand asks for.
    fn pump_deep_history(&mut self) {
        if !self.deep.running() || !self.connected || !self.offline_drained {
            return;
        }
        if self.deep.needs_chats() {
            match self.store.deep_history_chats() {
                Ok((pending, finished)) => self.deep.load(pending, finished),
                Err(e) => return log::warn!("listing chats for older messages failed: {e:#}"),
            }
        }
        if !self.history.has_any_foreground_pending() && !self.history.has_any_background_pending() {
            while let Some(chat) = self.deep.next(Instant::now()) {
                let state = self.store.chat_history_state(&chat).unwrap_or_default();
                if matches!(state, store::RemoteHistoryState::NoMore | store::RemoteHistoryState::NoAccess) {
                    self.deep.answered(&chat, 0, state);
                    continue;
                }
                match self.fetch_older(&chat, false) {
                    Ok(true) => break,
                    Ok(false) => self.deep.skip(&chat),
                    Err(e) => {
                        log::warn!("asking for older messages failed: {e:#}");
                        self.deep.skip(&chat);
                    }
                }
            }
        }
        if self.deep.complete() {
            log::info!("older messages download finished: {}", self.deep.text("", true));
            self.deep.stop();
            if let Err(e) = self.store.batch(|b| b.set_meta(crate::deep_history::STATE, crate::deep_history::DONE)) {
                log::warn!("saving the older messages state failed: {e:#}");
            }
        }
        self.report_deep_history(false);
    }

    /// `SyncStatus "deep_history"`: `active` while running, `ok` when it may
    /// start. Only changes are reported unless `always`.
    fn report_deep_history(&mut self, always: bool) {
        let last = if self.deep.running() {
            String::new()
        } else {
            self.store.meta(crate::deep_history::STATE).ok().flatten().unwrap_or_default()
        };
        let text = self.deep.text(&last, self.connected);
        if always || self.deep_reported != text {
            self.deep_reported.clone_from(&text);
            self.emit(Event::SyncStatus {
                kind: "deep_history".into(),
                active: self.deep.running(),
                ok: self.connected,
                text,
            });
        }
    }

    fn pump_prefetch(&mut self) {
        if !self.connected || !self.offline_drained || self.deep.running() {
            return;
        }
        let now = Instant::now();
        if !self.history.can_prefetch_now(now) {
            return;
        }
        let Ok(chats) = self.store.recent_prefetch_chats(self.history.prefetch.recent_chat_limit as i64) else {
            return;
        };
        for (id, remote_state) in chats {
            if !self.history.can_prefetch_chat(&id, remote_state, now) {
                continue;
            }
            if self.fetch_older(&id, false).unwrap_or(false) {
                break;
            }
        }
    }

    fn project_history(&mut self, compressed: &[u8], checkpoint: Option<(i64, i64)>, session_id: Option<&str>) -> Result<()> {
        let started = std::time::Instant::now();
        let mut stream = HistorySyncStream::new(compressed, MAX_HISTORY_DECOMPRESSED);
        while stream.next_conversation_bytes().map_err(|_| anyhow!("invalid history conversation"))?.is_some() {}
        let mut rest = stream.remainder().map_err(|e| anyhow!("history parse: {e}"))?;
        // Mappings first, so conversations in this chunk land under canonical ids.
        let mappings: Vec<(Jid, Jid)> = rest
            .phone_number_to_lid_mappings
            .iter()
            .filter_map(|m| {
                let lid = m.lid_jid.as_ref()?.parse::<Jid>().ok()?;
                let pn = m.pn_jid.as_ref()?.parse::<Jid>().ok()?;
                Some((lid, pn))
            })
            .collect();
        for (lid, pn) in mappings {
            self.learn_pair(&lid, &pn)?;
        }
        let names: Vec<(String, String)> = rest.pushnames.iter()
            .filter_map(|p| {
                let id = p.id.as_ref()?;
                let name = p.pushname.as_deref()?.trim();
                (!name.is_empty()).then(|| (self.canonical_str(id), name.to_owned()))
            })
            .collect();
        if !names.is_empty() {
            self.store.batch(|b| {
                for (jid, name) in &names { b.set_push_name(jid, name)?; }
                Ok(())
            })?;
        }
        let on_demand = matches!(rest.sync_type as i32, SYNC_PUSH_NAME | SYNC_NON_BLOCKING_DATA | SYNC_ON_DEMAND | SYNC_RECENT_ON_DEMAND);
        let mut touched = BTreeSet::new();
        let mut added_messages = 0usize;
        let mut remote_states = HashMap::new();
        let mut step = 0;
        if !rest.status_v3_messages.is_empty() {
            let mut status = wa::Conversation::default();
            status.id = store::STATUS_CHAT.to_owned();
            status.messages = std::mem::take(&mut rest.status_v3_messages)
                .into_iter()
                .map(|info| {
                    let mut history = wa::HistorySyncMsg::default();
                    history.message = info.into();
                    history
                })
                .collect();
            self.project_history_conversation(status, true, checkpoint, &mut step, &mut touched, &mut added_messages, &mut remote_states)?;
        }
        let mut stream = HistorySyncStream::new(compressed, MAX_HISTORY_DECOMPRESSED);
        while let Some(conversation) = stream.next_conversation().map_err(|_| anyhow!("invalid history conversation"))? {
            self.project_history_conversation(conversation, on_demand, checkpoint, &mut step, &mut touched, &mut added_messages, &mut remote_states)?;
        }
        if let Some((seq, _)) = checkpoint {
            self.store.batch(|b| b.finish_history(seq))?;
        }
        log::info!("history chunk projected for {} chats in {:?} (+{added_messages} msgs)", touched.len(), started.elapsed());
        let touched_vec: Vec<String> = touched.iter().cloned().collect();
        if let Some(done) = self.history.answer_older(
            session_id,
            &touched_vec,
            added_messages,
            &remote_states,
            on_demand,
            Instant::now(),
        ) {
            self.older_finished(done);
        }
        if !on_demand && let Some(progress) = rest.progress {
            let active_inbox = self.store.inbox_active().unwrap_or(true);
            let done = self.connected && self.offline_drained && !active_inbox;
            let capped = if done && progress >= 100 { 100 } else { progress.min(99) };
            self.emit(Event::SyncProgress(capped));
        }
        self.emit(Event::ChatsChanged);
        if !names.is_empty() && touched.is_empty() {
            self.emit(Event::IdentityChanged { jid: String::new(), alias: None });
        }
        for chat in &touched {
            self.emit(Event::MessagesChanged { chat: chat.clone(), ids: Vec::new() });
        }
        // New chats: looked up now, or when the running pass ends.
        for chat in &touched {
            self.business_chat_seen(chat);
        }
        if !self.business_new.is_empty() {
            self.fetch_business_names();
        }
        Ok(())
    }

    #[allow(clippy::too_many_arguments)]
    fn project_history_conversation(
        &mut self, mut conversation: wa::Conversation, on_demand: bool, checkpoint: Option<(i64, i64)>,
        step: &mut i64, touched: &mut BTreeSet<String>,
        added_messages: &mut usize, remote_states: &mut HashMap<String, store::RemoteHistoryState>,
    ) -> Result<()> {
        let mut messages = std::mem::take(&mut conversation.messages).into_iter();
        conversation.messages.extend(messages.by_ref().take(256));
        let mut on_demand = on_demand;
        // 1:1 chats only: group participants resolve lazily as they speak.
        let lid_chat = conversation.id.parse::<Jid>().ok().filter(|jid| jid.is_lid());
        loop {
            *step += 1;
            if checkpoint.is_none_or(|(_, applied)| *step > applied) {
                self.project_history_rows(
                    &conversation,
                    on_demand,
                    checkpoint.map(|(seq, _)| (seq, *step)),
                    touched,
                    added_messages,
                    remote_states,
                )?;
            }
            on_demand = true;
            conversation.messages.clear();
            conversation.messages.extend(messages.by_ref().take(256));
            if conversation.messages.is_empty() {
                if let Some(jid) = &lid_chat { self.resolve_lid(jid); }
                return Ok(());
            }
        }
    }

    fn project_history_rows(&mut self, conversation: &wa::Conversation, on_demand: bool,
        checkpoint: Option<(i64, i64)>, touched: &mut BTreeSet<String>,
        added_messages: &mut usize, remote_states: &mut HashMap<String, store::RemoteHistoryState>) -> Result<()> {
        let me = self.me();
        // Resolve ids before entering the transaction (canonical() borrows self).
        struct Row {
            chat: String,
            id: String,
            sender: String,
            from_me: bool,
            ts: i64,
            classified: Classified,
            /// Disappearing-messages timer stamped on the message (s).
            expires: Option<i64>,
            expired: bool,
            album: Option<String>,
            album_header: bool,
            starred: bool,
            /// Polls: votes carried by the record (voter, option hashes, ms).
            poll_votes: Vec<(String, Vec<Vec<u8>>, i64)>,
            status: i64,
            push_name: Option<String>,
            raw: Option<Vec<u8>>,
            is_group: bool,
            unplayed: bool,
            context: OwnedContext,
            /// Reactions carried on the history record: (reactor, emoji, ts ms).
            reactions: Vec<(String, String, i64)>,
        }
        struct HistoryChat {
            row: store::ChatRow,
            pinned: Option<i64>,
            synced_until: Option<i64>,
            archived: Option<bool>,
            unread: Option<i64>,
            remote_state: store::RemoteHistoryState,
        }
        let mut chats = Vec::new();
        let mut rows = Vec::new();
        // System notes: (chat, id, sender, time, text).
        let mut notices: Vec<(String, String, String, i64, String)> = Vec::new();
        let mut timers = Vec::new();
        // Business names carried by history records (no verification level:
        // the badge still comes from the business lookup).
        let mut business_names: Vec<(String, String)> = Vec::new();
        for c in std::iter::once(conversation) {
            let Ok(jid) = c.id.parse::<Jid>() else { continue };
            let chat = self.canonical(&jid);
            let is_status = jid.is_status_broadcast();
            if let Some(secs) = c.ephemeral_expiration.filter(|_| !is_status) {
                timers.push((chat.clone(), i64::from(secs), c.ephemeral_setting_timestamp.unwrap_or_default()));
            }
            let synced_until = c.mute_end_time.map(|until| mute_until_secs(until as i64));
            let pinned = c.pinned.map(i64::from);
            let archived = c.archived;
            let unread = c.unread_count.map(i64::from);
            let remote_state = match c.end_of_history_transfer_type {
                Some(wa::conversation::EndOfHistoryTransferType::COMPLETE_AND_NO_MORE_MESSAGE_REMAIN_ON_PRIMARY) => {
                    store::RemoteHistoryState::NoMore
                }
                Some(
                    wa::conversation::EndOfHistoryTransferType::COMPLETE_BUT_MORE_MESSAGES_REMAIN_ON_PRIMARY
                    | wa::conversation::EndOfHistoryTransferType::COMPLETE_ON_DEMAND_SYNC_BUT_MORE_MSG_REMAIN_ON_PRIMARY,
                ) => store::RemoteHistoryState::MoreAvailable,
                Some(wa::conversation::EndOfHistoryTransferType::COMPLETE_ON_DEMAND_SYNC_WITH_MORE_MSG_ON_PRIMARY_BUT_NO_ACCESS) => {
                    store::RemoteHistoryState::NoAccess
                }
                None | Some(_) => store::RemoteHistoryState::Unknown,
            };
            if remote_state != store::RemoteHistoryState::Unknown {
                remote_states.insert(chat.clone(), remote_state);
            }
            chats.push(HistoryChat {
                row: store::ChatRow {
                    id: chat.clone(),
                    name: c.name.clone().filter(|n| !n.is_empty()),
                    kind: chat_kind_of(&jid),
                    last_ts: c.conversation_timestamp.or(c.last_msg_timestamp).unwrap_or(0) as i64,
                    unread: unread.unwrap_or(0),
                    pinned: pinned.unwrap_or(0),
                    muted_until: synced_until.unwrap_or_default(),
                    archived: archived.unwrap_or(false),
                },
                pinned,
                synced_until,
                archived,
                unread,
                remote_state,
            });
            for hm in &c.messages {
                let Some(info) = hm.message.as_option() else { continue };
                let Some(key) = info.key.as_option() else { continue };
                let Some(id) = key.id.clone() else { continue };
                let from_me = key.from_me.unwrap_or(false);
                let Some(message) = info.message.as_option() else {
                    // No content: a system note ("Ana added Bruno").
                    let actor = if from_me {
                        Some(me.clone())
                    } else {
                        info.participant.as_deref().or(key.participant.as_deref()).map(|raw| self.canonical_str(raw))
                    };
                    let ts = info.message_timestamp.unwrap_or_default() as i64;
                    let text = info.message_stub_type.and_then(|kind| crate::notices::from_stub(
                        kind, &info.message_stub_parameters, actor.as_deref(), &me, |jid| self.canonical_str(jid)));
                    if let Some(text) = text.filter(|_| ts > 0 && !is_status) {
                        notices.push((chat.clone(), id, actor.unwrap_or_else(|| chat.clone()), ts, text));
                    }
                    continue;
                };
                let sender = if from_me {
                    me.clone()
                } else {
                    let raw = info.participant.as_ref().or(key.participant.as_ref()).unwrap_or(&c.id);
                    self.canonical_str(raw)
                };
                use whatsapp_rust::waproto::protobuf::Message as _;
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
                let ts = info.message_timestamp.unwrap_or_default() as i64;
                let expires = privacy::history_deadline(info, message, is_status);
                let retention = privacy::retention(message, expires, now_secs());
                let safe = (retention == Retention::Message).then(|| privacy::scrub_quote(message));
                let classified = match retention {
                    Retention::Expired => Classified::Ignore,
                    Retention::PhoneOnly => Classified::Show { kind: content::kind::VIEW_ONCE, text: None },
                    Retention::Message => content::classify(safe.as_deref().unwrap_or(message)),
                };
                if !from_me && jid.server == Server::Pn
                    && let Some(name) = info.verified_biz_name.as_deref().filter(|n| !n.is_empty())
                    && !business_names.iter().any(|(c, _)| *c == chat)
                {
                    business_names.push((chat.clone(), name.to_owned()));
                }
                let unplayed = !from_me
                    && matches!(classified, Classified::Show { kind: content::kind::VOICE, .. })
                    && info.status != Some(wa::web_message_info::Status::PLAYED);
                rows.push(Row {
                    context: safe.as_deref().map(|m| self.owned_context(m)).unwrap_or_default(),
                    reactions,
                    chat: chat.clone(),
                    id,
                    sender,
                    from_me,
                    ts,
                    classified,
                    expires,
                    expired: retention == Retention::Expired,
                    album: safe.as_deref().and_then(content::album_parent),
                    album_header: safe.as_deref().is_some_and(content::is_album_header),
                    starred: retention == Retention::Message && info.starred.unwrap_or(false),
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
                    raw: safe.as_deref().map(|message| message.encode_to_vec()),
                    is_group: jid.server == Server::Group,
                    unplayed,
                });
            }
            touched.insert(chat);
        }
        let mut newly_inserted = 0usize;
        let now = now_secs();
        self.store.batch(|b| {
            for hc in &chats {
                if on_demand || hc.row.id == store::STATUS_CHAT {
                    // Only older messages are new here; the chat's state is not.
                    b.ensure_chat(&hc.row.id, hc.row.kind)?;
                } else {
                    b.upsert_chat_from_history(&hc.row, hc.pinned, hc.synced_until, hc.archived, hc.unread)?;
                }
                if hc.remote_state != store::RemoteHistoryState::Unknown {
                    b.set_chat_history_state(&hc.row.id, hc.remote_state, now)?;
                }
            }
            if !on_demand {
                for (chat, secs, at) in &timers {
                    b.set_ephemeral_at(chat, *secs, *at)?;
                }
            }
            for (chat, id, sender, ts, text) in &notices {
                newly_inserted += usize::from(b.insert_notice(chat, id, sender, *ts, text)?);
            }
            for r in &rows {
                if r.expired {
                    b.expire_message(&r.chat, &r.id)?;
                    continue;
                }
                if let Some(name) = &r.push_name {
                    b.set_push_name(&r.sender, name)?;
                }
                match &r.classified {
                    Classified::Show { kind, text } => {
                        let existed = b.message_exists(&r.chat, &r.id)?;
                        if !existed {
                            newly_inserted += 1;
                        }
                        let mark_unplayed = r.unplayed && !existed;
                        b.upsert_message(&r.context.apply(NewMessage {
                            chat: &r.chat,
                            id: &r.id,
                            sender: &r.sender,
                            from_me: r.from_me,
                            ts: r.ts,
                            kind: *kind,
                            text: text.as_deref(),
                            status: r.status,
                            raw: r.raw.as_deref(),
                            ..Default::default()
                        }))?;
                        for (reactor, emoji, ts_ms) in &r.reactions {
                            b.set_reaction(&r.chat, &r.id, reactor, emoji, *ts_ms)?;
                        }
                        if let Some(expires) = r.expires {
                            b.set_expiry(&r.chat, &r.id, expires)?;
                        }
                        if let Some(album) = &r.album {
                            b.set_album(&r.chat, &r.id, album)?;
                        }
                        if r.starred {
                            b.star_from_history(&r.chat, &r.id)?;
                        }
                        if mark_unplayed {
                            b.set_played(&r.chat, &r.id, false)?;
                        }
                        for (voter, options, ts_ms) in &r.poll_votes {
                            b.set_poll_vote(&r.chat, &r.id, voter, options, *ts_ms)?;
                        }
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
                        b.edit_or_stub(&r.chat, target_id, &r.sender, r.from_me, text, r.ts, r.status)?;
                    }
                    Classified::Revoke { target_id } => {
                        b.revoke_message(&r.chat, target_id, &r.sender, r.is_group)?;
                    }
                    Classified::Keep { target_id, keep } => {
                        b.set_kept(&r.chat, target_id, *keep)?;
                    }
                    Classified::Ignore if r.album_header => {
                        // Not shown itself; its first photo shows these.
                        if r.starred {
                            b.star_album_from_history(&r.chat, &r.id)?;
                        }
                        for (reactor, emoji, ts_ms) in &r.reactions {
                            b.set_reaction(&r.chat, &r.id, reactor, emoji, *ts_ms)?;
                        }
                    }
                    Classified::Ignore => {}
                }
            }
            for (chat, name) in &business_names {
                b.set_business_name(chat, Some(name), None)?;
            }
            if let Some((seq, step)) = checkpoint { b.advance_history(seq, step)?; }
            Ok(())
        })?;
        *added_messages += newly_inserted;
        if let Some(at) = rows.iter().filter(|r| !r.expired).filter_map(|r| r.expires).min() {
            self.arm_expiry(at);
        }
        Ok(())
    }

    fn messages(&mut self, batch: &whatsapp_rust::types::events::MessageBatch) -> Result<()> {
        self.project_messages(&batch.messages, None)
    }

    fn project_messages(&mut self, batch: &[whatsapp_rust::types::events::InboundMessage], inbox_seq: Option<i64>) -> Result<()> {
        let mut changed: HashMap<String, Vec<String>> = HashMap::new();
        // Poll votes to open once stored polls are known: (chat, poll,
        // voter as sent, payload, iv, ms).
        let mut poll_votes: Vec<(String, String, Jid, Vec<u8>, Vec<u8>, i64)> = Vec::new();
        let mut revoked = false;
        // Resolved after the batch is stored, never before (SY S2).
        let mut lids: Vec<Jid> = Vec::new();
        // 1:1 chats with incoming messages, for business lookups (SY S5).
        let mut seen_direct: Vec<String> = Vec::new();
        for m in batch {
            let src = &m.info.source;
            for jid in [&src.chat, &src.sender] {
                if jid.is_lid() && !lids.contains(jid) {
                    lids.push(jid.clone());
                }
            }
            if let Some(alt) = &src.sender_alt {
                self.learn_pair(&src.sender, alt)?;
            }
            if let Some(alt) = &src.recipient_alt {
                self.learn_pair(&src.chat, alt)?;
            }
            // Statuses (stories): kept a day in a chat of their own, which
            // the chat list leaves out; no unread count, no notification.
            let is_status = m.info.is_status_stanza || src.chat.server == Server::Broadcast && src.chat.user == "status";
            let from_me = src.is_from_me;
            // Sent to us through someone's broadcast list: WhatsApp shows it
            // in the chat with that person, not under the list's id.
            let via_list = !is_status && !from_me && src.chat.server == Server::Broadcast
                && matches!(src.sender.server, Server::Pn | Server::Lid);
            let chat = if is_status { store::STATUS_CHAT.to_owned() }
                else if via_list { self.canonical(&src.sender) }
                else { self.canonical(&src.chat) };
            let sender = if from_me && (self.me_pn.is_some() || self.me_lid.is_some()) { self.me() } else { self.canonical(&src.sender) };
            let id = m.info.id.to_string();
            if !from_me && !is_status && src.chat.server != Server::Group && !seen_direct.contains(&chat) {
                seen_direct.push(chat.clone());
            }
            let ts = m.info.timestamp.as_secs();
            let kind = if is_status { chat_kind::STATUS } else if via_list { chat_kind::USER } else { chat_kind_of(&src.chat) };
            let push_name = (!from_me && !m.info.push_name.is_empty()).then(|| m.info.push_name.to_string());
            let (business_name, business_verified) = if !from_me && !is_status {
                business_identity(m.info.verified_name.as_deref(), m.info.verified_level.as_deref())
            } else {
                (None, None)
            };
            let expiration = m.ephemeral_expiration.map(i64::from).unwrap_or_else(|| content::expiration(&m.message));
            let expires = privacy::deadline(ts, if is_status { 86_400 } else { expiration }, None);
            let retention = privacy::retention(&m.message, expires, now_secs());
            if retention == Retention::Expired {
                if self.store.batch(|b| {
                    let deleted = b.expire_message(&chat, &id)?;
                    if let Some(seq) = inbox_seq { b.finish_inbound(seq)?; }
                    Ok(deleted)
                })? {
                    changed.entry(chat).or_default().push(id);
                }
                continue;
            }
            let safe = (retention == Retention::Message).then(|| privacy::scrub_quote(&m.message));
            let classified = safe.as_deref().map(content::classify)
                .unwrap_or(Classified::Show { kind: content::kind::VIEW_ONCE, text: None });
            let album = safe.as_deref().and_then(content::album_parent);
            let context = safe.as_deref().map(|m| self.owned_context(m)).unwrap_or_default();
            use whatsapp_rust::waproto::protobuf::Message as _;
            let raw = safe.as_deref().map(|message| message.encode_to_vec());
            let mut notify = false;
            let mut fresh_unread = false;
            let mut download = false;
            revoked |= matches!(classified, Classified::Revoke { .. });
            let mut reacted: Option<(String, String)> = None;
            let mut kept = Vec::new();
            if let Classified::Revoke { target_id } = &classified {
                self.note_album_delete(&chat, target_id, "for everyone");
            }
            let changed_id = self.store.batch(|b| {
                b.ensure_chat(&chat, kind)?;
                if let Some(name) = &push_name {
                    b.set_push_name(&sender, name)?;
                }
                if business_name.is_some() || business_verified.is_some() {
                    b.set_business_name(&sender, business_name.as_deref(), business_verified)?;
                }
                let changed = match classified {
                    Classified::Show { kind, text } => {
                        let (seq, inserted) = b.upsert_message(&context.apply(NewMessage {
                            chat: &chat,
                            id: &id,
                            sender: &sender,
                            from_me,
                            ts,
                            kind,
                            text: text.as_deref(),
                            status: if from_me { status::SENT } else { status::NONE },
                            raw: raw.as_deref(),
                            ..Default::default()
                        }))?;
                        if let Some(expires) = expires {
                            b.set_expiry(&chat, &id, expires)?;
                        }
                        if !is_status && inserted && !from_me {
                            let unread = b.register_unread(&chat, &id, ts, seq)?;
                            // A disappearing message notifies like any other; the
                            // notification shows no content (see background_preview).
                            notify = unread && retention == Retention::Message;
                            fresh_unread = unread;
                            download = retention == Retention::Message
                                && arrival_download_allowed(self.arrival_downloads, kind, src.chat.server == Server::Group);

                            if kind == content::kind::VOICE {
                                b.set_played(&chat, &id, false)?;
                            }
                        }
                        if let Some(album) = &album {
                            b.set_album(&chat, &id, album)?;
                        }
                        if expiration > 0 && !is_status && retention == Retention::Message {
                            b.set_ephemeral_at(&chat, expiration, privacy::timer_timestamp(&m.message).unwrap_or_default())?;
                        }
                        Some(id.clone())
                    }
                    Classified::Ephemeral { secs } => {
                        b.set_ephemeral_at(&chat, secs, privacy::timer_timestamp(&m.message).unwrap_or(ts))?;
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
                        // Others' messages go only for a group admin: a
                        // member's client could otherwise delete anyone's.
                        let any_author = kind == chat_kind::GROUP && b.may_revoke_others(&chat, &sender)?;
                        b.revoke_message(&chat, &target_id, &sender, any_author)?.then_some(target_id)
                    }
                    Classified::React { target_id, emoji, ts_ms } => {
                        if b.set_reaction(&chat, &target_id, &sender, &emoji, reaction_ts(ts_ms, ts))? {
                            let shown = b.bubble_of(&chat, &target_id)?;
                            if !from_me && !is_status && !emoji.is_empty() && b.is_ours(&chat, &shown)? {
                                reacted = Some((shown.clone(), emoji));
                            }
                            Some(shown)
                        } else {
                            None
                        }
                    }
                    Classified::Keep { target_id, keep } => {
                        kept = b.set_kept(&chat, &target_id, keep)?;
                        None
                    }
                    Classified::Ignore => None,
                };
                if let Some(seq) = inbox_seq {
                    if poll_votes.is_empty() { b.finish_inbound(seq)?; }
                    else { b.defer_inbox(seq)?; }
                }
                Ok(changed)
            })?;
            if download && !self.has_download_consumer(&chat, &id) && let Some(meta) = raw.as_deref().and_then(|raw| media::meta(raw, &chat, &id))
                && meta.size <= arrival_download_cap(meta.kind) && !self.media.contains(&meta.cache_name) {
                self.after_commit(Held::Download { chat: chat.clone(), id: id.clone() });
            }
            if fresh_unread && now_secs() - ts < NOTIFY_MAX_AGE_SECS
                && self.store.meta(UNARCHIVE_CHATS).ok().flatten().as_deref() == Some("1")
                && self.store.batch(|b| b.set_archived(&chat, false)).unwrap_or(false)
            {
                self.emit(Event::ChatsChanged);
            }
            // Not for a backlog delivered after a long time offline.
            if notify && now_secs() - ts < NOTIFY_MAX_AGE_SECS && !self.chat_muted(&chat) && !self.store.chat_locked(&chat) {
                self.emit(Event::Incoming { chat: chat.clone(), id: id.clone() });
            }
            if let Some((id, emoji)) = reacted
                && now_secs() - ts < NOTIFY_MAX_AGE_SECS && !self.chat_muted(&chat) && !self.store.chat_locked(&chat)
            {
                self.emit(Event::Reaction { chat: chat.clone(), id, sender: sender.clone(), emoji });
            }
            if !kept.is_empty() {
                changed.entry(chat.clone()).or_default().extend(kept);
            }
            if let Some(id) = changed_id {
                if let Some(at) = expires { self.arm_expiry(at); }
                changed.entry(chat).or_default().push(id);
            }
        }
        for (chat, poll_id, voter, enc_payload, enc_iv, ts_ms) in poll_votes {
            self.after_commit(Held::PollVote { chat, poll_id, voter, enc_payload, enc_iv, ts_ms, inbox_seq });
        }
        if revoked {
            self.discard_deleted_files();
        }
        if !changed.is_empty() {
            self.emit(Event::ChatsChanged);
            for (chat, ids) in changed {
                self.emit(Event::MessagesChanged { chat, ids });
            }
        }
        for jid in lids {
            self.resolve_lid(&jid);
        }
        for chat in seen_direct {
            self.business_chat_seen(&chat);
        }
        Ok(())
    }

    fn receipt(&mut self, r: &whatsapp_rust::types::events::Receipt) -> Result<()> {
        let chat = self.canonical(&r.source.chat);
        let ids: Vec<String> = r.message_ids.iter().map(|id| id.to_string()).collect();
        if r.source.is_from_me {
            // Our own other device read this chat, or played a voice note.
            if matches!(r.r#type, ReceiptType::Read | ReceiptType::ReadSelf) {
                let changed = self.store.batch(|b| {
                    let mut changed = false;
                    for id in &ids { changed |= b.own_read_receipt(&chat, id, now_secs())?; }
                    Ok(changed)
                })?;
                if changed { self.emit(Event::ChatsChanged); }
            }
            if matches!(r.r#type, ReceiptType::PlayedSelf | ReceiptType::Played) {
                let changed: Vec<String> = self.store.batch(|b| {
                    let mut out = Vec::new();
                    for id in &ids {
                        if b.own_played_receipt(&chat, id, now_secs())? {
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
        let is_group = chat.ends_with("@g.us");
        let (affected, changed) = self.store.batch(|b| {
            let mut affected = Vec::new();
            let mut changed = Vec::new();
            for id in ids {
                // A receipt for one of our edits counts for the original message.
                let id = b.edit_target(&chat, &id)?.unwrap_or(id);
                b.set_receipt(&chat, &id, &participant, kind, at)?;
                let status_changed = if is_group {
                    b.recompute_group_status(&chat, &id)?
                } else {
                    b.advance_status(&chat, &id, st)?
                };
                if status_changed {
                    changed.push(id.clone());
                }
                affected.push(id);
            }
            Ok((affected, changed))
        })?;
        let status_views = chat == store::STATUS_CHAT && st == status::READ;
        let refresh_chats = !changed.is_empty() && !status_views;
        let ids = if is_group || status_views {
            // Partial group receipts still affect open receipt menus and Message Info.
            affected
        } else {
            changed
        };
        if !ids.is_empty() {
            self.emit(Event::MessagesChanged { chat, ids });
        }
        if refresh_chats {
            self.emit(Event::ChatsChanged);
        }
        self.resolve_lid(&r.source.sender);
        Ok(())
    }

    // ---- commands

    fn command(&mut self, cmd: Command) -> Result<()> {
        match cmd {
            Command::PublishStatus { text, color, font, media } => self.publish_status(text, color, font, media)?,
            Command::RevokeStatus { id } => self.revoke_status(id)?,
            Command::MuteStatus { sender, muted } => {
                let client = self.client.clone().filter(|_| self.connected).ok_or_else(|| anyhow!("Go online to change status mutes."))?;
                let jid = status_user_jid(&sender)?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let input = match client.chat_actions().set_user_status_mute(&jid, muted).await {
                        Ok(()) => Input::StatusMuteApplied { sender, muted },
                        Err(e) => Input::Emit(Event::Error(format!("Could not change status mute: {e}"))),
                    };
                    let _ = tx.send(input);
                });
            }
            Command::ReadStatus { id } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let info = self.status_info(&id, false)?;
                let sender = status_user_jid(&info.sender)?;
                self.runtime.spawn(async move {
                    if let Err(e) = client.mark_as_read(&Jid::status_broadcast(), Some(&sender), &[&id]).await {
                        log::warn!("sending status view receipt: {e}");
                    }
                });
            }
            Command::ReactStatus { id, emoji } => {
                let client = self.client.clone().filter(|_| self.connected).ok_or_else(|| anyhow!("Go online to react to a status."))?;
                let info = self.status_info(&id, false)?;
                let sender = status_user_jid(&info.sender)?;
                let chat = Jid::status_broadcast();
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let result = async {
                        let reference = MessageRef::new(&chat, id.parse::<MessageId>()?, Some(&sender), false)?;
                        client.send_reaction(&reference, &emoji).await?;
                        Ok::<_, anyhow::Error>(())
                    }.await;
                    if let Err(e) = result {
                        let _ = tx.send(Input::Emit(Event::Error(format!("Could not react to status: {e}"))));
                    }
                });
            }
            Command::ReplyStatus { id, text } => {
                let info = self.status_info(&id, false)?;
                self.command(Command::SendText {
                    chat: info.sender, text, reply_to: Some(format!("{}|{id}", store::STATUS_CHAT)),
                    mentions: Vec::new(), preview: None,
                })?;
            }
            Command::SendText { chat, text, reply_to, mentions, preview } => {
                let text = text.trim().to_owned();
                if text.is_empty() {
                    return Ok(());
                }
                let (wire_text, text, mentioned) = self.format_mentions(&chat, &text, &mentions);
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let id = self.new_message_id()?;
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
                let message = build_text_message(
                    &wire_text,
                    quoted.as_ref().map(|(target, info)| (target.as_str(), info)),
                    reply_chat.as_deref(),
                    mentioned,
                    preview.as_ref(),
                );
                use whatsapp_rust::waproto::protobuf::Message as _;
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
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let info = self.store.message_info(&chat, &target)?.ok_or_else(|| anyhow!("message not found"))?;
                let raw = info.raw.clone().ok_or_else(|| anyhow!("message has no content"))?;
                if let Some(button) = content::buttons(&raw).get(index as usize).filter(|b| b.kind == content::button_kind::RSVP) {
                    // EVT-01: answer the event, encrypted with its secret like a poll vote.
                    let going = button.target == "going";
                    let secret = content::poll_secret(&raw)
                        .ok_or_else(|| anyhow!("This event can only be answered on the phone."))?;
                    let creator: Jid = if info.from_me { self.me_pn.clone().unwrap_or_else(|| self.me()) } else { info.sender.clone() }
                        .parse().map_err(|e| anyhow!("bad creator id: {e:?}"))?;
                    let client = self.client.clone().filter(|_| self.connected)
                        .ok_or_else(|| anyhow!("Not connected. Events are answered online."))?;
                    let tx = self.tx.clone();
                    let key = format!("rsvp:{chat}:{target}");
                    self.runtime.spawn(async move {
                        use whatsapp_rust::waproto::whatsapp::message::event_response_message::EventResponseType as R;
                        let response = if going { R::Going } else { R::NotGoing };
                        match client.events().respond_raw(jid, &target, &creator, &secret, response, None).await {
                            Ok(_) => {
                                let _ = tx.send(Input::EventAnswered { key, going });
                            }
                            Err(e) => {
                                log::warn!("event response failed: {e:?}");
                                let _ = tx.send(Input::Emit(Event::Error("Could not answer the event. Try again.".into())));
                            }
                        }
                    });
                    return Ok(());
                }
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
                let id = self.new_message_id()?;
                let me = self.me();
                use whatsapp_rust::waproto::protobuf::Message as _;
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
                if self.connected || self.terminal_link.is_some() || self.pair_in_flight {
                    return Ok(());
                }
                let digits: String = phone.chars().filter(char::is_ascii_digit).collect();
                if !(7..=15).contains(&digits.len()) || digits.starts_with('0') {
                    self.emit(Event::Link(LinkState::PairError("Enter your number with its country code.".into())));
                    return Ok(());
                }
                if self.pair_blocked_until.is_some_and(|until| until > Instant::now()) {
                    self.emit(Event::Link(LinkState::PairError("Wait before requesting another pairing code.".into())));
                    return Ok(());
                }
                let Some(client) = self.client.clone() else {
                    self.emit(Event::Link(LinkState::PairError("Still connecting. Try again in a moment.".into())));
                    return Ok(());
                };
                let generation = self.reset_pair_flow();
                self.pair_in_flight = true;
                let tx = self.tx.clone();
                let current = self.pair_generation.clone();
                let gate = self.pair_gate.clone();
                self.runtime.spawn(async move {
                    {
                        let _cancel = gate.lock().await;
                        if current.load(Ordering::Acquire) != generation { return; }
                        client.cancel_pair_code().await;
                    }
                    if current.load(Ordering::Acquire) != generation { return; }
                    let options = whatsapp_rust::pair_code::PairCodeOptions {
                        phone_number: digits,
                        ..Default::default()
                    };
                    let result = client.pair_with_code(options).await;
                    let _ = tx.send(Input::PairCodeDone { generation, result });
                });
            }
            Command::CancelPairCode => {
                let restart_qr = self.pair_in_flight || self.pair_code_visible;
                let generation = self.reset_pair_flow();
                if self.terminal_link.is_none() && !self.connected && let Some(client) = self.client.clone() {
                    let current = self.pair_generation.clone();
                    let gate = self.pair_gate.clone();
                    self.runtime.spawn(async move {
                        let _cancel = gate.lock().await;
                        if current.load(Ordering::Acquire) != generation { return; }
                        client.cancel_pair_code().await;
                        if restart_qr && current.load(Ordering::Acquire) == generation {
                            client.reconnect_immediately().await;
                        }
                    });
                }
            }
            Command::FavoriteSticker { chat, id, favorite } => {
                use whatsapp_rust::waproto::protobuf::Message as _;
                let raw = if chat == FAVORITE_STICKERS {
                    self.store.favorite_sticker(&id)?
                } else {
                    self.store.message_info(&chat, &id)?.filter(|i| i.expires_at.is_none()).and_then(|i| i.raw)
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
            Command::FavoriteChat { chat, favorite } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Favorites change when you're online."))?;
                let Some(list) = self.change_favorites(&chat, favorite)? else { return Ok(()) };
                self.emit(Event::ChatsChanged);
                // One entry for the whole account: every write carries the
                // complete list (WAWebFavoritesSync).
                let mut action = wa::sync_action_value::FavoritesAction::default();
                action.favorites = list
                    .into_iter()
                    .map(|id| {
                        let mut entry = wa::sync_action_value::favorites_action::Favorite::default();
                        entry.id = Some(id);
                        entry
                    })
                    .collect();
                let mut value = wa::SyncActionValue::default();
                value.favorites_action = action.into();
                value.timestamp = Some(now_secs() * 1000);
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    if let Err(e) = client.send_app_state_action(&whatsapp_rust::schemas::FAVORITES, &[], &value).await {
                        log::warn!("favorites sync failed: {}", short_error(&format!("{e:?}")));
                        let _ = tx.send(Input::FavoritesRefused);
                    }
                });
            }
            Command::LocalPin { chat, pinned } => {
                self.store.batch(|b| b.set_local_pin(&chat, pinned))?;
                self.emit(Event::ChatsChanged);
            }
            Command::SetChatPrivacy { chat, flags } => {
                let chat = self.canonical_str(&chat);
                self.store.batch(|b| b.set_chat_privacy(&chat, flags & store::chat_privacy::ALL))?;
                self.emit(Event::ChatsChanged);
            }
            Command::RequestFullHistory => self.request_full_history()?,
            Command::FullHistoryStatus => self.report_full_history()?,
            Command::SetDeepHistory(on) => self.set_deep_history(on)?,
            Command::DeepHistoryStatus => self.report_deep_history(true),
            Command::SyncWithPhone => {
                if self.phone_sync_task.is_some() {
                    return Ok(());
                }
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.emit(Event::SyncStatus {
                        kind: "phone_sync".into(),
                        active: false,
                        ok: false,
                        text: "You are offline. Try again when connected.".into(),
                    });
                    return Ok(());
                };
                self.emit(Event::SyncStatus {
                    kind: "phone_sync".into(),
                    active: true,
                    ok: true,
                    text: "Syncing phone settings…".into(),
                });
                self.phone_sync_generation += 1;
                let generation = self.phone_sync_generation;
                let tx = self.tx.clone();
                let task = self.runtime.spawn(async move {
                    use whatsapp_rust::WAPatchName as P;
                    let mut failed = 0;
                    let mut synced = Vec::new();
                    for name in [P::RegularHigh, P::Regular, P::RegularLow, P::CriticalBlock, P::CriticalUnblockLow] {
                        let result = client.resync_app_state_collection(name).await;
                        if let Some(e) = result.as_ref().err().filter(|e| !e.to_string().contains("MAC mismatch")) {
                            log::warn!("resync failed: {e}");
                            failed += 1;
                        } else {
                            // A bad server copy is rebuilt from the phone
                            // (peer snapshot recovery), so it counts as synced.
                            synced.push(name.as_str().to_owned());
                        }
                    }
                    let _ = tx.send(Input::PhoneSyncFinished { generation, ok: failed == 0, synced });
                });
                self.phone_sync_task = Some(task.abort_handle());
            }
            Command::FetchFullPicture { jid: jid_text } => {
                let stored = self.store.full_picture(&jid_text)?;
                let mut cached_usable = None;
                if let Some((pic_id, name, checked)) = stored
                    && !name.is_empty()
                    && self.media.open(&name).ok().flatten().is_some()
                {
                    self.emit(Event::FullPicture { jid: jid_text.clone(), name: name.clone() });
                    cached_usable = Some((pic_id, name, checked));
                }
                if let Some((_, _, checked)) = &cached_usable
                    && now_secs() - checked < PICTURE_TTL_SECS
                {
                    return Ok(());
                }
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    if cached_usable.is_none() {
                        self.emit(Event::FullPicture { jid: jid_text, name: String::new() });
                    }
                    return Ok(());
                };
                let jid: Jid = jid_text.parse().map_err(|e| anyhow!("bad id {jid_text}: {e:?}"))?;
                let known_id = cached_usable.as_ref().map(|(id, _, _)| id.clone()).filter(|s| !s.is_empty());
                let known_name = cached_usable.as_ref().map(|(_, n, _)| n.clone()).unwrap_or_default();
                let had_cached = cached_usable.is_some();
                let profile_revision = self.profile_photo_revision;
                let cache = self.media.clone();
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    use whatsapp_rust::{ProfilePictureLookup as L, ProfilePictureRequest, ProfilePictureTarget, ProfilePictureType};
                    let target = if jid.server == Server::Group {
                        ProfilePictureTarget::Group(&jid)
                    } else {
                        ProfilePictureTarget::Contact(&jid)
                    };
                    let request = ProfilePictureRequest::new(target, ProfilePictureType::Full)
                        .existing_id(known_id.as_deref());
                    match client.pictures().lookup(request).await {
                        Ok(L::Unchanged) if had_cached => {
                            let _ = tx.send(Input::FullPictureFetched {
                                jid: jid_text,
                                pic_id: known_id.unwrap_or_default(),
                                cache_name: known_name,
                                unchanged: true,
                                profile_revision,
                            });
                        }
                        Ok(L::Found(picture)) => {
                            let bytes = client
                                .http_client()
                                .execute(whatsapp_rust::wacore::net::HttpRequest::get(picture.url.clone()))
                                .await
                                .ok()
                                .filter(|r| r.status_code == 200 && !r.body.is_empty())
                                .map(|r| r.body);
                            let mut name = String::new();
                            if let Some(bytes) = bytes {
                                let (_, content) = media::content_name(&bytes);
                                if cache.put(&content, &bytes).is_ok() {
                                    name = content;
                                }
                            }
                            let unchanged = had_cached && !name.is_empty() && name == known_name;
                            let _ = tx.send(Input::FullPictureFetched {
                                jid: jid_text,
                                pic_id: picture.id,
                                cache_name: name,
                                unchanged,
                                profile_revision,
                            });
                        }
                        _ => {
                            if !had_cached {
                                let _ = tx.send(Input::FullPictureFetched {
                                    jid: jid_text,
                                    pic_id: String::new(),
                                    cache_name: String::new(),
                                    unchanged: false,
                                    profile_revision,
                                });
                            }
                        }
                    }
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
            Command::PostToChannel { chat, text } => self.post_to_channel(chat, text)?,
            Command::Edit { chat, id, text, mentions } => {
                let text = text.trim().to_owned();
                if text.is_empty() {
                    return Ok(());
                }
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                if !info.from_me || info.revoked {
                    return Err(anyhow!("only your own messages can be edited"));
                }
                let (mut wire_text, text, mut mentioned) = self.format_mentions(&chat, &text, &mentions);
                if info.text.as_deref() == Some(text.as_str()) {
                    return Ok(());
                }
                self.keep_mentions(info.raw.as_deref(), &mut wire_text, &mut mentioned);
                let raw_edit = match info.kind {
                    content::kind::TEXT if mentioned.is_empty() => None,
                    content::kind::TEXT => {
                        use whatsapp_rust::waproto::protobuf::Message as _;
                        Some(build_text_message(&wire_text, None, None, mentioned, None).encode_to_vec())
                    }
                    content::kind::IMAGE | content::kind::VIDEO | content::kind::DOCUMENT => {
                        let raw = info.raw.as_deref().ok_or_else(|| anyhow!("message has no body"))?;
                        use whatsapp_rust::waproto::protobuf::Message as _;
                        let mut msg = wa::Message::decode_from_slice(raw)
                            .map_err(|_| anyhow!("this message cannot be edited"))?;
                        if let Some(mut m) = msg.image_message.as_option().cloned() {
                            m.caption = Some(wire_text);
                            msg.image_message = m.into();
                        } else if let Some(mut m) = msg.video_message.as_option().cloned() {
                            m.caption = Some(wire_text);
                            msg.video_message = m.into();
                        } else if let Some(mut m) = msg.ptv_message.as_option().cloned() {
                            m.caption = Some(wire_text);
                            msg.ptv_message = m.into();
                        } else if let Some(mut m) = msg.document_message.as_option().cloned() {
                            m.caption = Some(wire_text);
                            msg.document_message = m.into();
                        } else {
                            return Err(anyhow!("this message caption cannot be edited"));
                        }
                        // Who the new caption mentions, not who the old one did.
                        if let Some(context) = context_info_mut(&mut msg) {
                            context.mentioned_jid = mentioned;
                        }
                        Some(msg.encode_to_vec())
                    }
                    _ => return Err(anyhow!("only text and captioned media can be edited")),
                };
                self.queue_action(chat, id, Action::Edit { text, old: info.text, raw_edit })?;
            }
            Command::Revoke { chat, id } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                if info.revoked {
                    return Ok(());
                }
                let sender = (!info.from_me).then(|| info.sender.clone());
                self.queue_action(chat, id, Action::Revoke {
                    any_author: !info.from_me,
                    author: self.me(),
                    sender,
                    from_me: info.from_me,
                })?;
            }
            Command::DeleteForMe { chat, id } => {
                let info = self.store.message_info(&chat, &id)?;
                if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                    self.discard_deleted_files();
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
                let me = self.me();
                let mut old = self.store.reaction_of(&chat, &id, &me)?;
                let mut target = id;
                // A photo sent in a group of them: the reaction is to the
                // group, as on the phone (it names the album's header). One we
                // gave to this very photo before is changed where it is.
                if old.is_empty() && !chat.ends_with("@newsletter")
                    && let Some(album) = self.store.album_of(&chat, &target)?
                {
                    let given = self.store.reaction_of(&chat, &album, &me)?;
                    if !given.is_empty() || self.store.named_messages(&chat, &album)?.len() > 1 {
                        (target, old) = (album, given);
                    }
                }
                if old == emoji {
                    return Ok(());
                }
                let sender = (!info.from_me).then(|| info.sender.clone());
                self.queue_action(chat, target, Action::React { emoji, old, sender, from_me: info.from_me })?;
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
                let chat = self.canonical_str(&chat);
                if chat.ends_with("@newsletter") {
                    // Opening a channel shows what it posted since.
                    let fresh = self.channel_refreshed.get(&chat).is_some_and(|at| at.elapsed() < Duration::from_secs(60));
                    if !fresh {
                        self.channel_refreshed.insert(chat.clone(), Instant::now());
                        self.fetch_channel_page(chat.clone(), None);
                    }
                }
                let newest = self.store.newest_message(&chat)?;
                let action = match self.read_policy(&chat)? {
                    ReadPolicy::Local => None,
                    ReadPolicy::AppState => Some(Action::ReadReceipts { newest, app_state_only: true }),
                    ReadPolicy::Receipts => Some(Action::ReadReceipts { newest, app_state_only: false }),
                };
                if self.store.batch(|b| b.mark_dialog_read(&chat, action.as_ref(), now_secs()))? {
                    self.emit(Event::ChatsChanged);
                }
                self.pump_actions();
            }
            Command::SetRecording { chat, recording } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                if self.chat_hides_typing(&chat)? {
                    return Ok(());
                }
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
                if self.chat_hides_typing(&chat)? {
                    return Ok(());
                }
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    let chatstate = client.chatstate();
                    let r = if composing { chatstate.send_composing(&jid).await } else { chatstate.send_paused(&jid).await };
                    if let Err(e) = r {
                        log::debug!("chatstate failed: {e}");
                    }
                });
            }
            Command::LoadOlder { chat } if chat.ends_with("@newsletter") => {
                let before = self.store.oldest_message(&chat)?.and_then(|(id, _, _)| id.parse::<u64>().ok());
                self.fetch_channel_page(chat, before);
            }
            Command::LoadOlder { chat } => {
                self.fetch_older(&chat, true)?;
            }
            Command::ReloadHistory { chat, id, from_me, ts } => {
                self.reload_history(&chat, id, from_me, ts)?;
            }
            Command::SetBackgroundHistorySync(enabled) => {
                self.history.prefetch.enabled = enabled;
            }
            Command::SendMedia(media) => self.send_media(*media)?,
            Command::SendAlbum { chat, items, reply_to } => {
                const ALBUM_MAX: usize = 10;
                let (visuals, others): (Vec<_>, Vec<_>) = items.into_iter()
                    .partition(|m| matches!(m.kind, content::kind::IMAGE | content::kind::VIDEO));
                let mut reply = reply_to;
                let mut visuals = visuals.into_iter().peekable();
                while visuals.peek().is_some() {
                    let mut chunk = visuals.by_ref().take(ALBUM_MAX).collect::<Vec<_>>();
                    chunk[0].reply_to = reply.take();
                    self.queue_media(&chat, chunk)?;
                }
                for mut item in others {
                    item.reply_to = reply.take();
                    self.queue_media(&chat, vec![item])?;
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
                            use whatsapp_rust::waproto::protobuf::Message as _;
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
            Command::CreateEvent { chat, event } => {
                let client = self
                    .client
                    .clone()
                    .filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Events are created online."))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let params = event.params();
                let name = event.name.clone();
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    match client.events().create(jid, params).await {
                        Ok(created) => {
                            use whatsapp_rust::waproto::protobuf::Message as _;
                            let result = created.send_result();
                            let _ = tx.send(Input::PollCreated {
                                chat,
                                id: result.message_id.to_string(),
                                raw: result.message.encode_to_vec(),
                                name,
                            });
                        }
                        Err(e) => {
                            let _ = tx.send(Input::Emit(Event::Error(format!("Could not create the event: {e}"))));
                        }
                    }
                });
            }
            Command::PinMessage { chat, id, secs } => {
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                let sender = (!info.from_me && chat.ends_with("@g.us")).then(|| info.sender.clone());
                let mut was = self.store.pin(&chat, &id)?;
                let mut id = id;
                // The album this photo stands for may be what is pinned.
                if was.is_none() && let Some(album) = self.store.album_of(&chat, &id)?
                    && let Some(pin) = self.store.pin(&chat, &album)?
                {
                    (id, was) = (album, Some(pin));
                }
                self.queue_action(chat, id, Action::PinMessage { secs, sender, from_me: info.from_me, was })?;
            }
            Command::KeepMessage { chat, id, keep } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Keeping a message needs a connection."))?;
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id: {e:?}"))?;
                let sender = (!info.from_me && chat.ends_with("@g.us")).then(|| info.sender.parse::<Jid>().ok()).flatten();
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let result = async {
                        let target = MessageRef::new(&jid, id.parse::<MessageId>().map_err(|e| format!("{e:?}"))?, sender.as_ref(), info.from_me)
                            .map_err(|e| format!("{e}"))?;
                        client.keep_message(&target, keep).await.map_err(|e| format!("{e}"))
                    }
                    .await;
                    let _ = tx.send(match result {
                        Ok(_) => Input::MessageKept { chat, id, keep },
                        Err(e) => {
                            log::warn!("keeping a message failed: {}", short_error(&e));
                            Input::Emit(Event::Error("Could not keep the message. Try again.".into()))
                        }
                    });
                });
            }
            Command::SaveContact { jid, full_name, first_name, on_phone } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Contacts are saved when you're online."))?;
                let target: Jid = jid.parse().map_err(|e| anyhow!("bad contact id: {e:?}"))?;
                if target.server != Server::Pn {
                    bail!("This contact's phone number isn't known yet.");
                }
                let (full_name, first_name) = (full_name.trim().to_owned(), first_name.trim().to_owned());
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let actions = client.chat_actions();
                    let result = if full_name.is_empty() {
                        actions.remove_contact(&target).await
                    } else {
                        let first = (!first_name.is_empty()).then(|| first_name.clone());
                        actions.save_contact(&target, Some(full_name.clone()), first, on_phone).await
                    };
                    let _ = tx.send(match result {
                        Ok(()) => Input::ContactSaved { jid, full_name, first_name },
                        Err(e) => {
                            log::warn!("saving a contact failed: {}", short_error(&format!("{e:?}")));
                            Input::Emit(Event::Error("Could not save the contact. Try again.".into()))
                        }
                    });
                });
            }
            Command::Star { chat, id, starred } => {
                let Some(info) = self.store.message_info(&chat, &id)? else { return Ok(()) };
                let sender = (!info.from_me && chat.ends_with("@g.us")).then(|| info.sender.clone());
                // Starred on the phone as part of its album: that star goes too.
                if !starred && let Some(album) = self.store.album_of(&chat, &id)?
                    && self.store.synced_star(&chat, &album)?
                {
                    self.queue_action(chat.clone(), album, Action::Star { starred, sender: sender.clone(), from_me: info.from_me })?;
                }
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
                let private = self.store.chat_privacy(&self.canonical_str(&chat))? & store::chat_privacy::NO_RECEIPTS != 0;
                if !info.from_me && !private {
                    // The sender sees the blue microphone.
                    let sender = chat.ends_with("@g.us").then_some(info.sender);
                    self.queue_action(chat, id, Action::Played { sender })?;
                }
            }
            Command::CancelTransfer { chat, id } => {
                let mut cancelled = false;
                let mut empty_active = None;
                for (name, active) in &mut self.active_downloads {
                    let before = active.consumers.len();
                    active.consumers.retain(|(c, i)| !(c == &chat && i == &id));
                    if active.consumers.len() != before {
                        cancelled = true;
                        if active.consumers.is_empty() {
                            empty_active = Some(name.clone());
                        }
                        break;
                    }
                }
                if let Some(name) = empty_active {
                    if let Some(active) = self.active_downloads.remove(&name) {
                        active.abort.abort();
                    }
                    self.active_download_names.lock().unwrap().remove(&name);
                }
                if !cancelled {
                    let mut remove_idx = None;
                    for (idx, queued) in self.download_queue.iter_mut().enumerate() {
                        let before = queued.consumers.len();
                        queued.consumers.retain(|(c, i)| !(c == &chat && i == &id));
                        if queued.consumers.len() != before {
                            cancelled = true;
                            if queued.consumers.is_empty() {
                                remove_idx = Some(idx);
                            }
                            break;
                        }
                    }
                    if let Some(idx) = remove_idx {
                        if let Some(removed) = self.download_queue.remove(idx) {
                            self.active_download_names.lock().unwrap().remove(&removed.cache_name);
                        }
                    }
                }
                if cancelled {
                    self.quiet_downloads.remove(id.strip_suffix("#audio").unwrap_or(&id));
                    self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
                    self.pump_downloads();
                } else if let Some(task) = self.upload_tasks.remove(&id) {
                    task.abort();
                    self.uploading.remove(&id);
                    // Never sent: nothing to tell other devices.
                    if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
                } else if self.store.is_unsent_media(&chat, &id)? {
                    // Queued offline or failed upload: allow cancelling cleanly.
                    if self.store.batch(|b| b.delete_for_me(&chat, &id))? {
                        self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                        self.emit(Event::ChatsChanged);
                    }
                    self.emit(Event::MediaProgress { chat, id, done: -1, total: 0 });
                }
            }
            Command::Retry { chat, id } => {
                if self.store.batch(|b| {
                    if !b.requeue_failed(&chat, &id)? {
                        return Ok(false);
                    }
                    b.retry_album_header(&chat, &id, now_secs())?;
                    Ok(true)
                })? {
                    self.pump_actions();
                    self.attempts.remove(&id);
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                    self.emit(Event::ChatsChanged);
                    self.flush_outbox()?;
                }
            }
            Command::SetDraft { chat, text, reply_to, suppressed_preview } => {
                let changed = self.store.batch(|b| {
                    b.set_draft(&chat, &text, reply_to.as_deref(), suppressed_preview.as_deref(), now_secs())
                })?;
                if changed {
                    self.emit(Event::ChatsChanged);
                }
            }
            Command::CheckNumber { phone } if phone.starts_with('@') => {
                // ID-02: a username typed in New Chat.
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    self.emit(Event::NumberChecked { query: phone, jid: String::new() });
                    return Ok(());
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    use whatsapp_rust::wacore::iq::usync::UsernameLookup;
                    let found = match client.contacts().find_by_username(&phone, None).await {
                        Ok(UsernameLookup::Found(user)) => user.pn_jid.unwrap_or(user.jid).to_non_ad().to_string(),
                        Ok(_) => String::new(),
                        Err(e) => {
                            log::debug!("username lookup failed: {e:?}");
                            String::new()
                        }
                    };
                    let _ = tx.send(Input::Emit(Event::NumberChecked { query: phone, jid: found }));
                });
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
            Command::FetchBusinessProfile { jid: chat } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let Ok(jid) = chat.parse::<Jid>() else { return Ok(()) };
                let sink = self.sink.clone();
                let account = self.config.id;
                self.runtime.spawn(async move {
                    match client.get_business_profile(&jid).await {
                        Ok(Some(profile)) => {
                            let rows = business_profile_rows(&profile);
                            if !rows.is_empty() {
                                sink.emit(account, Event::BusinessProfile { jid: chat, rows });
                            }
                        }
                        Ok(None) => {}
                        Err(e) => log::info!("business profile lookup failed: {e}"),
                    }
                });
            }
            Command::FetchChatInfo { chat } if chat.ends_with("@newsletter") => {
                // CH-02: a channel's description, followers and our role.
                if let Some(facts) = self.channel_facts(&chat) {
                    self.emit(Event::ChatInfo {
                        chat: chat.clone(),
                        about: facts.description,
                        members: Vec::new(),
                        my_role: facts.role,
                        settings: facts.followers as i64,
                        me: self.me(),
                    });
                }
                if self.client.is_some() && self.connected {
                    self.group_command(chat, GroupOp::ChannelInfo)?;
                }
            }
            Command::FetchChatInfo { chat } => {
                self.business_group_opened(&chat);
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
                let epoch = self.connection_epoch;
                let link_gen = self.link_generation;
                self.runtime.spawn(async move {
                    let mut link = None;
                    let fetched = if jid.server == Server::Group {
                        match client.groups().fetch_metadata(&jid).await {
                            Ok(meta) => {
                                link = Some(group_link_of(&meta));
                                let lid_pairs = meta_lid_pairs(&meta);
                                if !lid_pairs.is_empty() {
                                    let _ = tx.send(Input::LidPairs(lid_pairs));
                                }
                                let members = meta_members(&meta);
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
                                if let Some(info) = business_info(&map, &jid) {
                                    let (mut name, mut verified) = business_identity(info.verified_name.as_ref(), None);
                                    let mut has_certificate = info.verified_name.is_some();
                                    let mut is_business = info.is_business;
                                    // The contact's alternate address may expose business
                                    // identity data missing from the primary lookup.
                                    let alternate = business_alternate(info, &jid);
                                    if verified != Some(true)
                                        && let Some(alternate) = alternate
                                        && let Ok(other) = client.contacts().get_user_info(std::slice::from_ref(alternate)).await
                                        && let Some(peer) = business_info(&other, alternate)
                                        && peer.business_error.is_none()
                                    {
                                        let (alt_name, alt_verified) = business_identity(peer.verified_name.as_ref(), None);
                                        name = name.or(alt_name);
                                        verified = merge_verification(verified, alt_verified);
                                        has_certificate |= peer.verified_name.is_some();
                                        is_business |= peer.is_business;
                                    }
                                    let mut level_found = false;
                                    if verified != Some(true) {
                                        let addresses = std::iter::once(jid.clone()).chain(alternate.cloned()).collect();
                                        if let (Some(levels), _) = lookup_business_levels(&client, addresses).await {
                                            let level = merge_verification(levels.get(&jid.to_non_ad()).copied(),
                                                alternate.and_then(|alt| levels.get(&alt.to_non_ad()).copied()));
                                            level_found = level.is_some();
                                            verified = merge_verification(verified, level);
                                        }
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
                    if let Some(link) = link {
                        let _ = tx.send(Input::GroupLinksFetched { epoch, link_gen, links: vec![link] });
                    }
                });
            }
            Command::Group { chat, op } => self.group_command(chat, op)?,
            Command::CreateCommunity { name } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Communities are created online."))?;
                let options = whatsapp_rust::features::CreateCommunityOptions::new(name.trim())
                    .map_err(|e| anyhow!("{e}"))?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let result = client.community().create(options).await;
                    let _ = tx.send(match result {
                        Ok(_) => Input::CommunityChanged { text: format!("Community created: {name}") },
                        Err(e) => {
                            log::warn!("creating a community failed: {e:?}");
                            Input::Emit(Event::Error(format!("Could not create the community: {e}")))
                        }
                    });
                });
            }
            Command::CreateCommunityGroup { community, name } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Groups are created online."))?;
                let parent: Jid = community.parse().map_err(|e| anyhow!("bad community id: {e:?}"))?;
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    match client.community().create_subgroup(name.trim(), &[], parent).await {
                        Ok(created) => {
                            let group = created.metadata.id.to_non_ad_string();
                            let _ = tx.send(Input::CommunityChanged { text: format!("Group created: {}", name.trim()) });
                            // Opened as any new group.
                            let _ = tx.send(Input::GroupDone { chat: group, outcome: GroupOutcome::Created { name: name.trim().to_owned() } });
                        }
                        Err(e) => {
                            log::warn!("creating a community group failed: {e:?}");
                            let _ = tx.send(Input::Emit(Event::Error(format!("Could not create the group: {e}. Only community admins can add groups."))));
                        }
                    }
                });
            }
            Command::LinkCommunityGroup { community, group, link } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Try again when online."))?;
                let (Ok(parent), Ok(child)) = (community.parse::<Jid>(), group.parse::<Jid>()) else {
                    bail!("bad community or group id");
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let communities = client.community();
                    let failed = if link {
                        match communities.link_subgroups(parent, std::slice::from_ref(&child)).await {
                            Ok(r) if r.linked_jids.contains(&child) => None,
                            Ok(r) => Some(format!("{:?}", r.failed_groups)),
                            Err(e) => Some(e.to_string()),
                        }
                    } else {
                        communities.unlink_subgroups(parent, std::slice::from_ref(&child), false).await.err().map(|e| e.to_string())
                    };
                    let _ = tx.send(match failed {
                        None => Input::CommunityChanged {
                            text: if link { "Group added to the community.".into() } else { "Group removed from the community.".into() },
                        },
                        Some(e) => {
                            log::warn!("community link change failed: {e}");
                            Input::Emit(Event::Error("Could not change the community. Only community admins who also admin the group can.".into()))
                        }
                    });
                });
            }
            Command::SetChatLabel { chat, label, on } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Labels change when you're online."))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                // Shown at once; undone if the phone's list refuses it.
                self.store.batch(|b| b.set_chat_label(&label, &chat, on))?;
                self.emit(Event::ChatsChanged);
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    let labels = client.labels();
                    let result = if on { labels.add_chat_label(&label, &jid).await } else { labels.remove_chat_label(&label, &jid).await };
                    if let Err(e) = result {
                        log::warn!("changing a chat label failed: {e:?}");
                        let _ = tx.send(Input::ChatLabelFailed { chat, label, on });
                    }
                });
            }
            Command::JoinCommunityGroup { community, group } => {
                let client = self.client.clone().filter(|_| self.connected)
                    .ok_or_else(|| anyhow!("Not connected. Joining a group needs a connection."))?;
                let (Ok(parent), Ok(child)) = (community.parse::<Jid>(), group.parse::<Jid>()) else {
                    bail!("bad community or group id");
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    // ZF11: the overview shows the outcome on the group's row.
                    let group = child.to_non_ad_string();
                    // The text is "group" or "group\tstate": the state is a
                    // fixed word (requested) or a short reason, never ids.
                    let (ok, text) = match client.community().join_subgroup(&parent, &child).await {
                        Ok(_) => {
                            let _ = tx.send(Input::CommunitiesRefresh);
                            (true, group)
                        }
                        // The request reached the admins: not an error.
                        Err(whatsapp_rust::features::CommunityError::MembershipApprovalRequired(_)) => (true, format!("{group}\trequested")),
                        Err(e) => {
                            let reason = join_failure_reason(&e.to_string());
                            log::warn!("joining a community group failed: {reason}");
                            (false, format!("{group}\t{reason}"))
                        }
                    };
                    let _ = tx.send(Input::Emit(Event::SyncStatus {
                        kind: "community_join".into(), active: false, ok, text,
                    }));
                });
            }
            Command::PreviewCommunityGroup { community, group } => {
                let parsed = (community.parse::<Jid>(), group.parse::<Jid>());
                let (Some(client), (Ok(parent), Ok(child))) = (self.client.clone().filter(|_| self.connected), parsed) else {
                    // Offline: the preview says so instead of loading forever.
                    self.emit(Event::SyncStatus {
                        kind: "community_preview".into(), active: false, ok: false, text: group,
                    });
                    return Ok(());
                };
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    // "group\tmembers\tapproval(0|1)\tdescription": the
                    // description is last, so its own tabs survive.
                    let group = child.to_non_ad_string();
                    let (ok, text) = match client.community().query_linked_group(&parent, &child).await {
                        Ok(meta) => (true, community_preview_text(&group, &meta)),
                        Err(e) => {
                            log::warn!("previewing a community group failed: {}", join_failure_reason(&e.to_string()));
                            (false, group)
                        }
                    };
                    let _ = tx.send(Input::Emit(Event::SyncStatus {
                        kind: "community_preview".into(), active: false, ok, text,
                    }));
                });
            }
            Command::RefreshCommunities => {
                if self.communities_failures > 0 {
                    // Retry pressed: skip the backoff.
                    self.communities_refresh.request();
                }
                self.refresh_communities();
            }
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
            Command::FetchProfile { .. }
            | Command::SetProfileName(_)
            | Command::SetAbout(_)
            | Command::SetProfilePhoto(_)
            | Command::FetchPrivacy
            | Command::SetPrivacy { .. }
            | Command::SetDefaultTimer(_)
            | Command::Logout => self.account_command(cmd),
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
            Command::Report { chat, message } => self.report(chat, message)?,
            Command::FetchPicture { jid } => {
                let is_community_group = jid.ends_with("@g.us")
                    && (self.store.is_community(&jid).unwrap_or(false)
                        || self.store.community_of(&jid).ok().flatten().is_some());
                let fresh = matches!(
                    self.store.picture(&jid)?,
                    Some((_, name, checked)) if {
                        let ttl = if name.is_empty() && is_community_group { 60 } else { PICTURE_TTL_SECS };
                        now_secs() - checked < ttl
                    }
                );
                if !fresh && self.queue_picture(jid) {
                    self.pump_pictures();
                }
            }
            Command::SendSticker { chat, from_chat, from_id, reply_to } => {
                self.send_sticker(chat, from_chat, from_id, reply_to)?
            }
            Command::DownloadThumb { chat, id } => self.enqueue_thumb(chat, id)?,
            Command::Download { chat, id } => {
                self.enqueue_download(chat, id, true)?;
            }
            Command::PrefetchMedia { chat, ids } => {
                for id in ids.into_iter().take(8) {
                    if self.has_download_consumer(&chat, &id) {
                        continue;
                    }
                    let base_id = id.strip_suffix("#audio").unwrap_or(&id).to_owned();
                    self.quiet_downloads.insert(base_id);
                    if let Err(e) = self.enqueue_download(chat.clone(), id, false) {
                        log::debug!("prefetch media: {e:#}");
                    }
                }
            }
            Command::Forward { chat, id, to } => {
                let info = self.store.message_info(&chat, &id)?.ok_or_else(|| anyhow!("message not found"))?;
                if info.revoked || info.kind == content::kind::VIEW_ONCE || info.expires_at.is_some() {
                    return Ok(());
                }
                let me = self.me();
                for target in to {
                    let Ok(jid) = target.parse::<Jid>() else { continue };
                    let message = forwarded_copy(&info);
                    let new_id = self.new_message_id()?;
                    use whatsapp_rust::waproto::protobuf::Message as _;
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
            Command::ForwardAlbum { chat, ids, to } => {
                let mut visuals = Vec::new();
                let mut others = Vec::new();
                for id in ids {
                    let Some(info) = self.store.message_info(&chat, &id)? else { continue };
                    if info.revoked || info.kind == content::kind::VIEW_ONCE || info.expires_at.is_some() {
                        continue;
                    }
                    if matches!(info.kind, content::kind::IMAGE | content::kind::VIDEO) {
                        visuals.push((id, info));
                    } else {
                        others.push(id);
                    }
                }
                for id in others {
                    let _ = self.command(Command::Forward { chat: chat.clone(), id, to: to.clone() });
                }
                if visuals.len() <= 1 {
                    for (id, _) in visuals {
                        let _ = self.command(Command::Forward { chat: chat.clone(), id, to: to.clone() });
                    }
                    return Ok(());
                }
                let me = self.me();
                const ALBUM_MAX: usize = 10;
                for target in to {
                    let Ok(jid) = target.parse::<Jid>() else { continue };
                    for chunk in visuals.chunks(ALBUM_MAX) {
                        if chunk.len() == 1 {
                            let _ = self.command(Command::Forward {
                                chat: chat.clone(),
                                id: chunk[0].0.clone(),
                                to: vec![target.clone()],
                            });
                            continue;
                        }
                        let parent = self.new_message_id()?;
                        let images = chunk.iter().filter(|(_, i)| i.kind == content::kind::IMAGE).count() as u32;
                        let videos = chunk.iter().filter(|(_, i)| i.kind == content::kind::VIDEO).count() as u32;
                        use whatsapp_rust::waproto::protobuf::Message as _;
                        let prepared: Vec<_> = chunk.iter().map(|(_, info)| {
                            let mut message = forwarded_copy(info);
                            attach_album_association(&mut message, &target, &parent);
                            Ok((self.new_message_id()?, info, message.encode_to_vec()))
                        }).collect::<Result<_>>()?;
                        let now = now_secs();
                        let payload = Action::SendAlbumHeader { images, videos }.encode();
                        self.store.batch(|b| {
                            b.ensure_chat(&target, chat_kind_of(&jid))?;
                            b.enqueue_album_header(&target, &parent, &payload, now)?;
                            for (id, info, raw) in &prepared {
                                b.upsert_message(&NewMessage {
                                    chat: &target, id, sender: &me, from_me: true, ts: now, kind: info.kind,
                                    text: info.text.as_deref(), status: status::PENDING, raw: Some(raw),
                                    forwarded: true, ..Default::default()
                                })?;
                                b.set_album(&target, id, &parent)?;
                            }
                            Ok(())
                        })?;
                        let changed_ids = prepared.into_iter().map(|(id, _, _)| id).collect();
                        self.emit(Event::MessagesChanged { chat: target.clone(), ids: changed_ids });
                        self.pump_actions();
                    }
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
            Command::Lock { chat, locked } => {
                let was = self.store.chat_locked(&chat);
                if was != locked {
                    self.queue_action(chat, String::new(), Action::Lock { locked, was })?;
                }
            }
            Command::SetSyncGroupReads(on) => {
                self.store.batch(|b| b.set_meta("sync_group_reads_without_receipts", if on { "1" } else { "0" }))?;
            }
            Command::SetArrivalDownloads(mask) => self.arrival_downloads = mask,
            Command::CleanOldMedia => {
                let now = now_secs();
                let last = self.store.meta("last_automatic_media_cleanup")?.and_then(|value| value.parse::<i64>().ok());
                if cleanup_due(last, now) {
                    let mut keep = self.store.media_to_keep()?;
                    keep.extend(self.active_download_names.lock().unwrap().iter().cloned());
                    let before = std::time::SystemTime::now() - Duration::from_secs(90 * 86_400);
                    let (files, _) = self.media.sweep(Some(before), &keep);
                    self.store.batch(|b| b.set_meta("last_automatic_media_cleanup", &now.to_string()))?;
                    log::info!("automatic media cleanup: {files} files");
                }
            }
            Command::QuerySendActivity => self.emit(Event::SendActivity(
                !self.in_flight.is_empty() || !self.awaiting_ack.is_empty()
                    || !self.uploading.is_empty() || self.action_ack.is_some(),
            )),
            Command::CancelFailed { chat, id } => {
                if self.store.batch(|b| b.cancel_failed(&chat, &id))? {
                    self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                    self.emit(Event::ChatsChanged);
                }
            }
            Command::SetPrivateGroupReads(on) => {
                self.store.batch(|b| b.set_meta("private_group_reads", if on { "1" } else { "0" }))?;
            }
            Command::SetKeepDeleted(mode) => {
                self.store.batch(|b| b.set_meta("keep_revoked", &mode.min(3).to_string()))?;
                self.emit(Event::ChatsChanged);
            }
            Command::SetKeepDeletedStatus(on) => {
                self.store.batch(|b| b.set_meta("keep_revoked_status", if on { "1" } else { "0" }))?;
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
            Command::SendScheduledNow(sid) => self.send_scheduled_entry(sid),
            Command::SetActive(active) => {
                if self.active != active {
                    self.active = active;
                    self.announce_presence();
                    if active { self.watch_recent_presences(); }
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
    fn open_poll_vote(&mut self, chat: String, poll_id: String, voter: Jid, enc_payload: Vec<u8>, enc_iv: Vec<u8>, ts_ms: i64, inbox_seq: Option<i64>) {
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
                    let _ = tx.send(Input::PollVoteDecrypted { chat, poll_id, voter: voter_key, options, ts_ms, inbox_seq });
                }
                Err(e) => log::debug!("poll vote did not open: {e}"),
            }
        });
    }

    /// A delete that names an album's header. How phones delete an album is
    /// not known, so its photos stay (each has a delete of its own when the
    /// phone sends one); the log tells if this ever arrives.
    fn note_album_delete(&self, chat: &str, target: &str, what: &str) {
        if let Ok(photos) = self.store.named_messages(chat, target)
            && photos.first().is_some_and(|id| id != target)
        {
            log::info!("a delete {what} names an album; its {} stored items stay", photos.len());
        }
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
            if self.store.batch(|b| {
                b.note_star(chat, target, value)?;
                b.set_starred(chat, target, value)
            })? {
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
            self.discard_deleted_files();
            self.emit(Event::ChatsChanged);
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: Vec::new() });
            return Ok(());
        }
        if let Action::Lock { locked, was } = action {
            let value = if undo { *was } else { *locked };
            self.store.batch(|b| b.set_chat_locked(chat, value))?;
            self.emit(Event::ChatsChanged);
            return Ok(());
        }
        if let Action::Ephemeral { secs, was } = action {
            let value = if undo { *was } else { i64::from(*secs) };
            if self.store.batch(|b| b.set_ephemeral_at(chat, value, now_secs()))? {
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
    fn format_mentions(&self, chat: &str, text: &str, mentions: &[(String, String)]) -> (String, String, Vec<String>) {
        // Mentions: WhatsApp's text says "@" and the number (the
        // privacy id in groups that use them) and lists the JIDs.
        // What we store shows the phone number (shown as a name).
        let group = chat.ends_with("@g.us");
        let mut wire_text = text.to_owned();
        let mut local_text = text.to_owned();
        let mut mentioned: Vec<String> = Vec::new();
        // Longer names first: "@Ada" is also the start of "@Ada Lovelace".
        let mut mentions: Vec<_> = mentions.iter().collect();
        mentions.sort_by_key(|(typed, _)| std::cmp::Reverse(typed.len()));
        for (typed, jid) in mentions {
            // Someone in a group whose number we don't know has a privacy id.
            let (user, unknown) = match (jid.strip_suffix("@s.whatsapp.net"), jid.strip_suffix("@lid")) {
                (Some(pn), _) => (pn, false),
                (_, Some(lid)) => (lid, true),
                _ => continue,
            };
            if !wire_text.contains(typed.as_str()) {
                continue;
            }
            let lid = (group && !unknown)
                .then(|| self.lids.iter().find(|(_, p)| p.as_str() == user).map(|(l, _)| l.clone()))
                .flatten();
            let (wire_user, wire_jid) = match &lid {
                Some(l) => (l.clone(), format!("{l}@lid")),
                None => (user.to_owned(), jid.clone()),
            };
            wire_text = wire_text.replacen(typed.as_str(), &format!("@{wire_user}"), 1);
            local_text = local_text.replacen(typed.as_str(), &format!("@{user}"), 1);
            if !mentioned.contains(&wire_jid) {
                mentioned.push(wire_jid);
            }
        }
        (wire_text, local_text, mentioned)
    }

    /// An edit keeps the message's mentions of people we have no name for:
    /// the message field had their number, as `wire_text` has now.
    fn keep_mentions(&self, raw: Option<&[u8]>, wire_text: &mut String, mentioned: &mut Vec<String>) {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let before = raw
            .and_then(|raw| wa::Message::decode_from_slice(raw).ok())
            .map(|message| content::mentioned(&message))
            .unwrap_or_default();
        for jid in before {
            let user = jid.split(['@', ':']).next().unwrap_or_default().to_owned();
            if user.is_empty() || mentioned.contains(&jid) {
                continue;
            }
            // Our text can have the phone number for a privacy id.
            if let Some(pn) = self.lids.get(&user) {
                *wire_text = wire_text.replacen(&format!("@{pn}"), &format!("@{user}"), 1);
            }
            if wire_text.contains(&format!("@{user}")) {
                mentioned.push(jid);
            }
        }
    }

    fn status_info(&self, id: &str, from_me: bool) -> Result<store::MessageInfo> {
        self.store.message_info(store::STATUS_CHAT, id)?
            .filter(|info| info.from_me == from_me && !info.revoked && info.ts + 86_400 > now_secs())
            .ok_or_else(|| anyhow!("This status is no longer available."))
    }

    fn remember_status_privacy(&mut self, audience: &wa::sync_action_value::StatusPrivacyAction) -> Result<()> {
        let label = status_audience_mode(audience).map_or("".into(), |(_, label)| label.to_owned());
        self.store.batch(|b| b.set_meta("status_privacy", &label))?;
        self.emit(Event::ChatsChanged);
        Ok(())
    }

    fn publish_status(&mut self, text: String, color: u32, font: i32, attachment: Option<Box<OutgoingMedia>>) -> Result<()> {
        let client = self.client.clone().filter(|_| self.connected).ok_or_else(|| anyhow!("Go online to publish a status."))?;
        let audience = client.status().audience().ok_or_else(|| anyhow!("Open Status privacy on your phone and wait for it to sync."))?;
        let (mode, _) = status_audience_mode(&audience).ok_or_else(|| anyhow!("This status audience could not be resolved."))?;
        use whatsapp_rust::StatusPrivacySetting as Privacy;
        let normalize = |s: &str| -> Result<String> { Ok(self.canonical(&status_user_jid(s)?)) };
        let included = match mode {
            Privacy::AllowList if audience.mode == Some(wa::sync_action_value::status_privacy_action::StatusDistributionMode::CUSTOM_LIST.into()) => audience.custom_lists.iter()
                .filter(|list| list.is_selected == Some(true)).flat_map(|list| list.user_jid.iter()).collect::<Vec<_>>(),
            _ => audience.user_jid.iter().collect::<Vec<_>>(),
        };
        let named = included.into_iter().map(|jid| normalize(jid)).collect::<Result<BTreeSet<_>>>()?;
        if mode == Privacy::DenyList && named.iter().any(|jid| !jid.ends_with("@s.whatsapp.net")) {
            anyhow::bail!("An excluded contact could not be matched. Wait for your contacts to sync.");
        }
        let mut recipients = match mode {
            Privacy::AllowList => named,
            Privacy::Contacts | Privacy::DenyList => self.store.saved_contact_jids()?.into_iter()
                .map(|jid| normalize(&jid)).collect::<Result<BTreeSet<_>>>()?
                .into_iter().filter(|jid| mode == Privacy::Contacts
                    || (jid.ends_with("@s.whatsapp.net") && !named.contains(jid))).collect(),
            _ => anyhow::bail!("This status audience could not be resolved."),
        };
        recipients.remove(&self.me());
        if let Some(lid) = &self.me_lid {
            recipients.remove(lid);
        }
        if recipients.is_empty() {
            anyhow::bail!("No recipients are available for this status audience.");
        }
        let id = client.generate_message_id().to_string();
        let message_id = id.parse::<MessageId>()?;
        let mut message = wa::Message::default();
        let bytes = if let Some(m) = attachment {
            let caption = (!text.trim().is_empty()).then_some(text);
            match m.kind {
                content::kind::IMAGE => {
                    let mut image = wa::message::ImageMessage::default();
                    image.mimetype = Some(m.mime);
                    image.width = Some(m.width);
                    image.height = Some(m.height);
                    image.caption = caption;
                    image.jpeg_thumbnail = Some(m.thumbnail);
                    message.image_message = image.into();
                }
                content::kind::VIDEO => {
                    let mut video = wa::message::VideoMessage::default();
                    video.mimetype = Some(m.mime);
                    video.width = Some(m.width);
                    video.height = Some(m.height);
                    video.seconds = Some(m.duration_secs);
                    video.caption = caption;
                    video.jpeg_thumbnail = Some(m.thumbnail);
                    message.video_message = video.into();
                }
                content::kind::AUDIO | content::kind::VOICE => {
                    let mut audio = wa::message::AudioMessage::default();
                    audio.mimetype = Some(m.mime);
                    audio.seconds = Some(m.duration_secs);
                    audio.ptt = Some(m.kind == content::kind::VOICE);
                    audio.waveform = (!m.waveform.is_empty()).then_some(m.waveform);
                    audio.background_argb = Some(color);
                    message.audio_message = audio.into();
                }
                _ => anyhow::bail!("Choose a photo, video, or audio file for your status."),
            }
            let (_, name) = media::content_name(&m.bytes);
            self.media.put(&name, &m.bytes)?;
            Some(m.bytes)
        } else {
            let text = text.trim();
            if text.is_empty() {
                anyhow::bail!("Enter some text for your status.");
            }
            use wa::message::extended_text_message::FontType;
            let mut extended = wa::message::ExtendedTextMessage::default();
            extended.text = Some(text.to_owned());
            extended.background_argb = Some(color);
            extended.text_argb = Some(0xFFFFFFFF);
            extended.font = Some(match font {
                2 => FontType::FB_SCRIPT, 6 => FontType::SYSTEM_BOLD, 10 => FontType::COURIERPRIME_BOLD,
                _ => FontType::SYSTEM,
            });
            message.extended_text_message = extended.into();
            None
        };
        let recipients = recipients.into_iter().map(|s| status_user_jid(&s)).collect::<Result<Vec<_>>>()?;
        let saved = (mode == Privacy::AllowList, mode == Privacy::DenyList, recipients.iter().map(Jid::to_string).collect::<Vec<_>>());
        self.store.batch(|b| b.set_status_audience(&id, &serde_json::to_string(&saved)?, now_secs() + 86_400))?;
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let result = async {
                if let Some(bytes) = bytes {
                    let kind = media::upload_type(&message).ok_or_else(|| anyhow!("Unsupported status attachment."))?;
                    let uploaded = client.upload(bytes, kind, Default::default()).await?;
                    media::apply_upload(&mut message, &uploaded)?;
                }
                let options = whatsapp_rust::StatusSendOptions::default().with_privacy(mode).with_message_id(message_id);
                client.status().send_raw(message.clone(), &recipients, options).await?;
                Ok::<_, anyhow::Error>(())
            }.await;
            let _ = tx.send(match result {
                Ok(()) => Input::StatusPublished { id, message: Box::new(message) },
                Err(e) => Input::Emit(Event::Error(format!("Could not publish status: {e:#}"))),
            });
        });
        Ok(())
    }

    fn store_published_status(&mut self, id: &str, message: &wa::Message) -> Result<()> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let Classified::Show { kind, text } = content::classify(message) else { return Ok(()) };
        let chat = store::STATUS_CHAT;
        let me = self.me();
        let now = now_secs();
        self.store.batch(|b| {
            b.ensure_chat(chat, chat_kind::STATUS)?;
            b.upsert_message(&NewMessage {
                chat, id, sender: &me, from_me: true, ts: now, kind, text: text.as_deref(),
                status: status::SENT, raw: Some(&message.encode_to_vec()), ..Default::default()
            })?;
            b.set_expiry(chat, id, now + 86_400)
        })?;
        self.arm_expiry(now + 86_400);
        self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![id.to_owned()] });
        Ok(())
    }

    fn revoke_status(&mut self, id: String) -> Result<()> {
        self.status_info(&id, true)?;
        let client = self.client.clone().filter(|_| self.connected).ok_or_else(|| anyhow!("Go online to delete a status."))?;
        let saved = self.store.status_audience(&id, now_secs())?
            .ok_or_else(|| anyhow!("Delete this status on your phone. Its original audience is unavailable here."))?;
        let (allow, deny, recipients): (bool, bool, Vec<String>) = serde_json::from_str(&saved)?;
        let recipients = recipients.into_iter().map(|s| status_user_jid(&s)).collect::<Result<Vec<_>>>()?;
        let target = id.parse::<MessageId>()?;
        use whatsapp_rust::StatusPrivacySetting as Privacy;
        let mode = if allow { Privacy::AllowList } else if deny { Privacy::DenyList } else { Privacy::Contacts };
        let options = whatsapp_rust::StatusSendOptions::default().with_privacy(mode);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let input = match client.status().revoke(target, &recipients, options).await {
                Ok(_) => Input::StatusRevoked { id },
                Err(e) => Input::Emit(Event::Error(format!("Could not delete status: {e}"))),
            };
            let _ = tx.send(input);
        });
        Ok(())
    }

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
        if let Action::ReadReceipts { newest, app_state_only } = action {
            if self.pump_read_receipts(client, row, newest, app_state_only).is_err() {
                log::warn!("could not prepare the next read receipt page");
            }
            return;
        }
        let mut wire_id = None;
        if matches!(action, Action::Edit { .. }) {
            let id = row.stanza_id.clone().unwrap_or_else(|| client.generate_message_id().to_string());
            if self.store.batch(|b| b.set_edit_stanza_id(row.seq, &row.chat, &row.target, &id)).is_err() {
                log::warn!("could not persist an edit operation ID");
                return;
            }
            wire_id = Some(id);
        } else if matches!(action, Action::SendAlbumHeader { .. }) {
            wire_id = Some(row.target.clone());
        }
        self.action_in_flight = Some(row.seq);
        let acknowledgement = wire_id.as_ref().map(|id| {
            let (result, receiver) = tokio::sync::oneshot::channel();
            self.action_ack = Some(ActionAck { chat: row.chat.clone(), id: id.clone(), result });
            receiver
        });
        let tx = self.tx.clone();
        let epoch = self.connection_epoch;
        self.runtime.spawn(async move {
            let mut error = match (&action, wire_id.as_deref()) {
                (Action::Edit { text, raw_edit, .. }, Some(id)) => {
                    send_edit(&client, &row.chat, &row.target, id, text, raw_edit.as_deref()).await.err().map(ActionFailure::Send)
                }
                _ => run_action(&client, &row.chat, &row.target, &action).await.err().map(ActionFailure::Other),
            };
            if let Some(ack) = acknowledgement.filter(|_| error.is_none()) {
                error = match tokio::time::timeout(Duration::from_secs(15), ack).await {
                    Ok(Ok(result)) => result.err().map(ActionFailure::Send),
                    Ok(Err(_)) => Some(ActionFailure::Send(SendFailure::Disconnected)),
                    Err(_) => Some(ActionFailure::Send(SendFailure::Retry { code: None, backoff_secs: 0 })),
                };
            }
            let _ = tx.send(Input::ActionDone { seq: row.seq, chat: row.chat, target: row.target, action, epoch, error });
        });
    }

    /// Whether `chat` asked to show no typing or recording here.
    fn chat_hides_typing(&self, chat: &str) -> Result<bool> {
        Ok(self.store.chat_privacy(&self.canonical_str(chat))? & store::chat_privacy::NO_TYPING != 0)
    }

    fn read_policy(&self, chat: &str) -> Result<ReadPolicy> {
        if chat.ends_with("@newsletter") {
            return Ok(ReadPolicy::Local); // channels: read state stays here
        }
        let receipts = self.store.meta("read_receipts")?;
        if chat.ends_with("@g.us") && local_group_reads(
            self.store.meta("private_group_reads")?.as_deref() == Some("1"),
            receipts.as_deref(),
            self.store.meta("sync_group_reads_without_receipts")?.as_deref() == Some("1"),
        ) {
            return Ok(ReadPolicy::Local);
        }
        // Per-chat "no read receipts": the read still syncs to our phone.
        if self.store.chat_privacy(chat)? & store::chat_privacy::NO_RECEIPTS != 0 {
            return Ok(ReadPolicy::AppState);
        }
        Ok(if receipts.as_deref() == Some("none") { ReadPolicy::AppState } else { ReadPolicy::Receipts })
    }

    fn pump_read_receipts(&mut self, client: Arc<Client>, row: store::ActionRow,
        newest: Option<(String, String, bool, i64)>, app_state_only: bool) -> Result<()> {
        let chat = self.canonical_str(&row.chat);
        let policy = self.read_policy(&chat)?;
        let app_state_only = app_state_only || policy == ReadPolicy::AppState;
        let group = chat.ends_with("@g.us");
        let page = if app_state_only { Vec::new() } else { self.store.read_receipt_page(row.seq, group)? };
        if policy == ReadPolicy::Local || (page.is_empty() && !app_state_only) {
            self.store.batch(|b| b.finish_action(row.seq))?;
            let _ = self.tx.send(Input::PumpActions);
            return Ok(());
        }
        let sender = page.last().filter(|_| group).map(|(_, _, author)| author.clone());
        let through = page.last().map_or(0, |(through, _, _)| *through);
        let jid: Jid = chat.parse()?;
        let participant: Option<Jid> = sender.as_deref().map(str::parse).transpose()?;
        let epoch = self.connection_epoch;
        self.action_in_flight = Some(row.seq);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let sent = if app_state_only {
                match message_range_of(&jid, &newest) {
                    Ok(range) => client.chat_actions().mark_chat_as_read(&jid, true, range).await.is_ok(),
                    Err(_) => false,
                }
            } else {
                let ids: Vec<&str> = page.iter().map(|(_, id, _)| id.as_str()).collect();
                client.mark_as_read(&jid, participant.as_ref(), &ids).await.is_ok()
            };
            let _ = tx.send(Input::ReadPageDone { seq: row.seq, sender, through, sent, app_state_only, epoch });
        });
        Ok(())
    }

    fn action_done(&mut self, seq: i64, chat: String, target: String, action: Action, error: Option<ActionFailure>) {
        if self.action_in_flight != Some(seq) { return; }
        self.action_in_flight = None;
        self.action_ack = None;
        let Some(error) = error else {
            let album = matches!(action, Action::SendAlbumHeader { .. });
            let result = self.store.batch(|b| {
                if album {
                    b.finish_album_header(&chat, &target, true)?;
                }
                b.finish_action(seq)
            });
            if let Err(e) = result.and_then(|_| if album { self.flush_outbox() } else { Ok(()) }) {
                log::warn!("finishing queued action: {e:#}");
            }
            if let Action::Revoke { author, any_author, .. } = action
                && let Err(e) = self.apply(Applied::Revoke { chat, id: target, author, any_author })
            {
                log::warn!("applying a delete failed: {e:#}");
            }
            return self.pump_actions();
        };
        let attempts = self.store.batch(|b| b.retry_action(seq)).unwrap_or(actions::MAX_ATTEMPTS);
        let (permanent, server_backoff, error) = match error {
            ActionFailure::Send(failure) => (matches!(failure, SendFailure::Rejected(_)),
                if let SendFailure::Retry { backoff_secs, .. } = failure { u64::from(backoff_secs) } else { 0 }, failure.user_message()),
            ActionFailure::Other(error) => (false, 0, error),
        };
        log::warn!("queued action failed (attempt {attempts}): {error}");
        if permanent || attempts >= actions::MAX_ATTEMPTS {
            // The server keeps refusing: give up and undo the local change.
            let failed = self.store.batch(|b| {
                let ids = if matches!(action, Action::SendAlbumHeader { .. }) {
                    b.finish_album_header(&chat, &target, false)?
                } else {
                    Vec::new()
                };
                b.finish_action(seq)?;
                Ok(ids)
            });
            if let Ok(ids) = failed {
                if !ids.is_empty() {
                    self.emit(Event::MessagesChanged { chat: chat.clone(), ids });
                    self.emit(Event::ChatsChanged);
                }
            }
            let still_current = match &action {
                Action::Edit { text, .. } => self.store.message_info(&chat, &target).ok().flatten()
                    .is_some_and(|message| message.text.as_ref() == Some(text)),
                _ => true,
            };
            if still_current && let Err(e) = self.apply_action(&chat, &target, &action, true) {
                log::warn!("undoing a refused action failed: {e:#}");
            }
            self.emit(Event::Error(format!("Could not {}: {error}", action.what())));
            return self.pump_actions();
        }
        let delay = Duration::from_secs(actions::backoff_secs(attempts).max(server_backoff));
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
                self.discard_deleted_files();
                (chat, id, changed)
            }
            Applied::React { chat, id, emoji, ts_ms } => {
                let (changed, shown) = self.store.batch(|b| {
                    Ok((b.set_reaction(&chat, &id, &me, &emoji, ts_ms)?, b.bubble_of(&chat, &id)?))
                })?;
                (chat, shown, changed)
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
    fn watch_presence(&mut self, chat: String) {
        let chat = self.canonical_str(&chat);
        // What we know at once; the subscription brings updates.
        if let Some((online, last_seen)) = self.presence.get(&chat).copied() {
            self.emit(Event::Presence { chat: chat.clone(), online: online && self.connected, last_seen });
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(jid) = chat.parse::<Jid>() else { return };
        if jid.server != Server::Pn && jid.server != Server::Lid {
            return;
        }
        if !self.watched_presences.insert(chat.clone()) && self.presence.contains_key(&chat) {
            return;
        }
        self.refresh_requests += 1;
        self.runtime.spawn(async move {
            if let Err(e) = client.presence().subscribe(jid).await {
                log::debug!("presence subscribe failed: {e:?}");
            }
        });
    }

    /// The work a new connection starts after its first second, a part at a
    /// time. A stage from an earlier connection is dropped.
    fn connect_stage(&mut self, epoch: u64, stage: u8) {
        if epoch != self.connection_epoch || !self.connected {
            return;
        }
        match stage {
            1 => {
                self.channels_refresh.request();
                self.refresh_channels();
                self.refresh_communities();
                self.pump_pictures();
            }
            2 => {
                self.replay_labels();
                self.replay_favorites();
                self.recover_contacts();
                self.pump_contact_sync();
                self.fetch_business_names();
                self.retry_unresolved_lids(true);
            }
            _ => {
                self.replay_sticker_sync();
                self.prefetch_stickers();
                if self.active { self.watch_recent_presences(); }
            }
        }
    }

    /// A temporary restriction ran out: allow reconnecting and try once.
    fn ban_lifted(&mut self) {
        if self.terminal_link.is_some() || self.link_restricted_until.is_some_and(|until| until > Instant::now()) {
            return;
        }
        self.link_restricted_until = None;
        let Some(client) = self.client.clone() else { return };
        log::info!("temporary restriction over, reconnecting");
        client.set_auto_reconnect(true);
        self.emit(Event::Link(LinkState::Connecting));
        self.runtime.spawn(async move { client.reconnect_immediately().await });
    }

    /// Subscribes to presence for the few most recent 1:1 chats so the chat
    /// list shows online dots before a conversation is opened. Kept small
    /// and slow: WhatsApp's own clients subscribe as chats are opened.
    fn watch_recent_presences(&mut self) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(chats) = self.store.recent_user_chats(PRESENCE_WATCH_CHATS) else { return };
        let mut targets = Vec::new();
        for id in chats {
            if !self.watched_presences.insert(id.clone()) {
                continue;
            }
            if let Ok(jid) = id.parse::<Jid>()
                && (jid.server == Server::Pn || jid.server == Server::Lid)
            {
                targets.push(jid);
            }
        }
        if targets.is_empty() {
            return;
        }
        self.refresh_requests += targets.len() as u32;
        let stop = self.stop.clone();
        self.runtime.spawn(async move {
            for jid in targets {
                if stop.load(Ordering::Relaxed) {
                    break;
                }
                if let Err(e) = client.presence().subscribe(jid).await {
                    log::debug!("chat-list presence subscribe failed: {e:?}");
                }
                tokio::time::sleep(PRESENCE_WATCH_GAP).await;
            }
        });
    }

    /// An id for a message of ours. The protocol client exists only some
    /// moments after the start; what is written before that gets an id of the
    /// same form and waits in the outbox, like all that is written offline.
    fn new_message_id(&self) -> Result<String> {
        if let Some(client) = &self.client {
            return Ok(client.generate_message_id().to_string());
        }
        let me = self.me_pn.as_deref().or(self.me_lid.as_deref()).ok_or_else(|| anyhow!("Link your phone first."))?;
        Ok(RequestUtils::message_id_at(me.parse::<Jid>().ok().as_ref(), now_secs().max(0) as u64))
    }

    /// Stores a message we built (pending), then sends it.
    fn send_built(&mut self, chat: String, message: wa::Message, kind: i64, text: Option<String>) -> Result<()> {
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let id = self.new_message_id()?;
        let me = self.me();
        use whatsapp_rust::waproto::protobuf::Message as _;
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

    /// Sends one outbox message under its stored id, unless offline or
    /// already in flight. Re-sending an id is safe: recipients dedupe by id.
    fn dispatch(&mut self, chat: String, id: String, mut message: wa::Message) {
        let chat = self.canonical_str(&chat);
        if self.store.meta(&view_once_key(&id)).ok().flatten().is_some() && message.view_once_message_v2.as_option().is_none() {
            message = wrap_view_once(message);
        }
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        match self.store.album_header_pending(&chat, &id) {
            Ok(false) => {}
            Ok(true) => return,
            Err(e) => {
                log::warn!("could not check album header: {e:#}");
                return;
            }
        }
        if self.in_flight.contains(&id) || self.awaiting_ack.contains_key(&id) {
            return;
        }
        if self.send_backoff.get(&id).is_some_and(|(_, until)| *until > Instant::now()) {
            return;
        }
        let ttl = match self.store.send_ttl(&chat, &id) {
            Ok(Some(ttl)) => ttl,
            Ok(None) => {
                let ttl = self.store.chat_ephemeral(&chat).unwrap_or(0);
                let now = now_secs();
                if let Err(e) = self.store.batch(|b| b.record_send_ttl(&chat, &id, ttl, now)) {
                    log::warn!("saving outgoing timer: {e:#}");
                    return;
                }
                if ttl > 0 { self.arm_expiry(now.saturating_add(ttl)); }
                ttl
            }
            Err(e) => {
                log::warn!("reading outgoing timer: {e:#}");
                return;
            }
        };
        if ttl > 0 {
            message = with_expiration(message, ttl as u32);
        }
        let Ok(jid) = chat.parse::<Jid>() else { return };
        let Ok(message_id) = id.parse::<MessageId>() else { return };
        if !self.in_flight.insert(id.clone()) {
            return;
        }
        let ceiling = if jid.is_group() { SEND_CEILING_GROUP } else { SEND_CEILING_DIRECT };
        self.awaiting_ack.insert(id.clone(), chat.clone());
        // Counted from when the send returns (see `send_done`); until then
        // only the ceiling ends it, so two sends of one id never overlap.
        self.ack_deadlines.insert(id.clone(), Instant::now() + ceiling + ACK_WAIT);
        self.send_backoff.remove(&id);
        let epoch = self.connection_epoch;
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let request = SendRequest::new(&jid, message)
                .with_options(SendOptions::default().with_message_id(message_id));
            let result = match tokio::time::timeout(ceiling, client.send(request)).await {
                Ok(result) => result.map(|_| ()).map_err(|e| SendFailure::send(&e)),
                Err(_) => Err(SendFailure::Retry { code: None, backoff_secs: 0 }),
            };
            let _ = tx.send(Input::SendDone { chat, id, epoch, result });
        });
    }

    /// Sends every pending message that is not in flight, oldest first.
    fn flush_outbox(&mut self) -> Result<()> {
        if !self.connected {
            return Ok(());
        }
        let rows = self.store.outbox()?;
        if !self.send_backoff.is_empty() {
            let pending: HashSet<_> = rows.iter().map(|row| row.id.as_str()).collect();
            self.send_backoff.retain(|id, _| pending.contains(id.as_str()));
        }
        for row in rows {
            if self.in_flight.contains(&row.id) || self.store.album_header_pending(&row.chat, &row.id)? {
                continue;
            }
            let message = match row.raw.as_deref().map(<wa::Message as whatsapp_rust::waproto::protobuf::Message>::decode_from_slice) {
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

    /// A picture lookup ended. One started on a dead connection is dropped
    /// (its slot was freed when the link went) and asked again. A failure
    /// keeps the stored picture unstamped and retries with backoff (SY S6).
    #[allow(clippy::too_many_arguments)]
    fn picture_fetched(
        &mut self,
        epoch: u64,
        jid: String,
        pic_id: String,
        cache_name: String,
        profile_revision: u64,
        outcome: PictureOutcome,
        backoff: Option<u32>,
    ) {
        if epoch != self.connection_epoch {
            self.sync_counters.pictures_stale += 1;
            if self.picture_pending.contains(&jid) && !self.picture_queue.contains(&jid) {
                self.picture_queue.push_back(jid);
            }
            self.pump_pictures();
            return;
        }
        *self.sync_counters.pictures.entry(outcome).or_default() += 1;
        self.pictures_in_flight = self.pictures_in_flight.saturating_sub(1);
        self.picture_pending.remove(&jid);
        if jid == self.me() && profile_revision != self.profile_photo_revision {
            self.pump_pictures();
            return;
        }
        if outcome == PictureOutcome::Failed {
            use crate::sync_policy::PICTURE_RETRY_BACKOFF;
            let attempts = self.picture_retry.get(&jid).map_or(0, |(n, _)| *n) + 1;
            let wait = PICTURE_RETRY_BACKOFF[(attempts - 1).min(PICTURE_RETRY_BACKOFF.len() - 1)]
                .max(Duration::from_secs(backoff.unwrap_or(0).into()));
            self.picture_retry.insert(jid, (attempts, Instant::now() + wait));
            self.pump_pictures();
            return;
        }
        self.picture_retry.remove(&jid);
        let had = self.store.picture(&jid).ok().flatten().is_some_and(|(_, name, _)| !name.is_empty());
        if let Err(e) = self.store.batch(|b| b.set_picture(&jid, &pic_id, &cache_name, now_secs())) {
            log::warn!("saving picture failed: {e:#}");
        }
        let changed = match outcome {
            PictureOutcome::Found => !cache_name.is_empty(),
            PictureOutcome::NotFound | PictureOutcome::NotAuthorized => had,
            _ => false,
        };
        if changed {
            self.emit(Event::PictureChanged { jid });
        }
        self.pump_pictures();
    }

    /// Queues a picture lookup once. The official WhatsApp account is never
    /// asked: it has no picture on the server, the app draws its own.
    fn queue_picture(&mut self, jid: String) -> bool {
        if jid == store::OFFICIAL_WHATSAPP_JID || !self.picture_pending.insert(jid.clone()) {
            return false;
        }
        self.picture_queue.push_back(jid);
        true
    }

    /// Asks again for pictures whose lookup failed, once their wait ran out.
    fn retry_pictures(&mut self) {
        let now = Instant::now();
        let due: Vec<String> = self.picture_retry.iter()
            .filter(|(_, (_, at))| *at <= now)
            .map(|(jid, _)| jid.clone())
            .collect();
        for jid in due {
            if let Some(entry) = self.picture_retry.get_mut(&jid) {
                entry.1 = now + Duration::from_secs(24 * 3600); // until it answers
            }
            self.queue_picture(jid);
        }
        self.pump_pictures();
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
            if jid.user == "0" && jid.server == Server::Pn {
                self.picture_pending.remove(&jid_text);
                continue;
            }
            let newsletter_url = (jid.server == Server::Newsletter)
                .then(|| self.newsletter_picture_urls.get(&jid_text).cloned())
                .flatten();
            if jid.server == Server::Newsletter && newsletter_url.is_none() {
                self.picture_pending.remove(&jid_text);
                continue;
            }
            let is_community = jid.server == Server::Group
                && self.store.is_community(&jid_text).unwrap_or(false);
            let community_parent = (jid.server == Server::Group && !is_community)
                .then(|| self.store.community_of(&jid_text).ok().flatten())
                .flatten()
                .and_then(|(parent, _)| parent.parse::<Jid>().ok());
            let known = self.store.picture(&jid_text).ok().flatten();
            let known_id = known.as_ref().map(|(id, _, _)| id.clone()).filter(|id| !id.is_empty());
            let known_name = known.map(|(_, name, _)| name).unwrap_or_default();
            self.pictures_in_flight += 1;
            let cache = self.media.clone();
            let tx = self.tx.clone();
            let client = client.clone();
            let profile_revision = self.profile_photo_revision;
            let epoch = self.connection_epoch;
            self.runtime.spawn(async move {
                use whatsapp_rust::{ProfilePictureRequest, ProfilePictureTarget, ProfilePictureType};
                use whatsapp_rust::ProfilePictureLookup as L;
                // Fetches a picture's bytes into the cache: its cache name.
                let fetch = |url: String| {
                    let client = client.clone();
                    let cache = cache.clone();
                    async move {
                        let bytes = client
                            .http_client()
                            .execute(whatsapp_rust::wacore::net::HttpRequest::get(url))
                            .await
                            .ok()
                            .filter(|r| r.status_code == 200 && !r.body.is_empty())
                            .map(|r| r.body)?;
                        let (_, name) = media::content_name(&bytes);
                        cache.put(&name, &bytes).ok().map(|_| name)
                    }
                };
                // SY S6: every answer is kept apart; only a found picture, a
                // confirmed absence or an unchanged one is stamped.
                let (pic_id, cache_name, outcome, backoff) = if let Some(url) = newsletter_url {
                    if known_id.as_deref() == Some(url.as_str()) && !known_name.is_empty() {
                        (url, known_name, PictureOutcome::Unchanged, None)
                    } else {
                        match fetch(url.clone()).await {
                            Some(name) => (url, name, PictureOutcome::Found, None),
                            None => (String::new(), String::new(), PictureOutcome::Failed, None),
                        }
                    }
                } else {
                    let target = match picture_route(jid.server == Server::Group, is_community) {
                        PictureRoute::Community => ProfilePictureTarget::Community(&jid),
                        PictureRoute::Group => ProfilePictureTarget::Group(&jid),
                        PictureRoute::Contact => ProfilePictureTarget::Contact(&jid),
                    };
                    let request = ProfilePictureRequest::new(target, ProfilePictureType::Preview)
                        .existing_id(known_id.as_deref())
                        .common_gid(community_parent.as_ref());
                    let lookup = match client.pictures().lookup(request).await {
                        Ok(L::Found(p)) => Ok(L::Found(p)),
                        Ok(L::Unchanged) => Ok(L::Unchanged),
                        other if is_community => {
                            // Some community parents respond on the group route if w:g2 returns empty.
                            let fallback = ProfilePictureRequest::new(
                                ProfilePictureTarget::Group(&jid),
                                ProfilePictureType::Preview,
                            ).existing_id(known_id.as_deref());
                            match client.pictures().lookup(fallback).await {
                                Ok(r) => Ok(r),
                                Err(_) => other,
                            }
                        }
                        other => other,
                    };
                    match lookup {
                        Ok(L::Found(picture)) => match fetch(picture.url.clone()).await {
                            Some(name) => (picture.id, name, PictureOutcome::Found, None),
                            None => (String::new(), String::new(), PictureOutcome::Failed, None),
                        },
                        Ok(L::Unchanged) => (known_id.clone().unwrap_or_default(), known_name.clone(), PictureOutcome::Unchanged, None),
                        Ok(L::NotFound) => (String::new(), String::new(), PictureOutcome::NotFound, None),
                        Ok(L::NotAuthorized) => (String::new(), String::new(), PictureOutcome::NotAuthorized, None),
                        Ok(_) => (String::new(), String::new(), PictureOutcome::NotFound, None),
                        Err(e) => {
                            let backoff = match &e {
                                whatsapp_rust::ContactError::Iq(whatsapp_rust::IqError::ServerError { code: 429, backoff, .. }) => {
                                    Some(backoff.unwrap_or(300))
                                }
                                _ => None,
                            };
                            log::debug!("picture lookup failed (rate limited: {})", backoff.is_some());
                            (String::new(), String::new(), PictureOutcome::Failed, backoff)
                        }
                    }
                };
                let _ = tx.send(Input::PictureFetched { epoch, jid: jid_text, pic_id, cache_name, profile_revision, outcome, backoff });
            });
        }
    }

    fn send_media(&mut self, media: OutgoingMedia) -> Result<()> {
        let chat = media.chat.clone();
        self.queue_media(&chat, vec![media])
    }

    fn queue_media(&mut self, chat: &str, items: Vec<OutgoingMedia>) -> Result<()> {
        let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
        let parent = if items.len() > 1 { Some(self.new_message_id()?) } else { None };
        let prepared = items.into_iter().map(|mut item| {
            item.chat = chat.to_owned();
            item.album = parent.clone();
            let id = self.new_message_id()?;
            self.prepare_media(item, id)
        }).collect::<Result<Vec<_>>>()?;
        let now = now_secs();
        let me = self.me();
        self.store.batch(|b| {
            b.ensure_chat(chat, chat_kind_of(&jid))?;
            if let Some(parent) = &parent {
                let images = prepared.iter().filter(|item| item.kind == content::kind::IMAGE).count() as u32;
                let videos = prepared.len() as u32 - images;
                let payload = Action::SendAlbumHeader { images, videos }.encode();
                b.enqueue_album_header(chat, parent, &payload, now)?;
            }
            for item in &prepared {
                b.upsert_message(&NewMessage {
                    chat, id: &item.id, sender: &me, from_me: true, ts: now, kind: item.kind,
                    text: item.text.as_deref(), status: status::PENDING, raw: Some(&item.raw),
                    reply_id: item.quoted.as_ref().map(|(id, _)| id.as_str()),
                    reply_sender: item.quoted.as_ref().map(|(_, info)| info.sender.as_str()),
                    reply_kind: item.quoted.as_ref().map_or(0, |(_, info)| info.kind),
                    reply_text: item.quoted.as_ref().and_then(|(_, info)| info.text.as_deref()),
                    forwarded: false,
                })?;
                if let Some(album) = &item.album {
                    b.set_album(chat, &item.id, album)?;
                }
                if item.view_once {
                    b.set_meta(&view_once_key(&item.id), "1")?;
                }
            }
            b.set_unread(chat, 0)
        })?;
        let ids = prepared.into_iter().map(|item| item.id).collect::<Vec<_>>();
        self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: ids.clone() });
        self.emit(Event::ChatsChanged);
        if parent.is_some() {
            self.pump_actions();
        } else {
            for id in ids {
                self.start_upload(chat.to_owned(), id);
            }
        }
        Ok(())
    }

    fn prepare_media(&self, m: OutgoingMedia, id: String) -> Result<QueuedMedia> {
        if m.bytes.is_empty() || m.bytes.len() as u64 > MAX_SEND_BYTES {
            return Err(anyhow!("Files up to {} MB can be sent.", MAX_SEND_BYTES / (1024 * 1024)));
        }
        let (hash, name) = media::content_name(&m.bytes);
        // Shown from the cache at once; the upload reads it from there too
        // (also after a restart).
        self.media.put(&name, &m.bytes)?;

        let quoted = match &m.reply_to {
            Some(target) => self.store.message_info(&m.chat, target)?.map(|info| (target.clone(), info)),
            None => None,
        };
        let (caption, text, mentioned) = self.format_mentions(&m.chat, m.caption.trim(), &m.mentions);
        let context = if quoted.is_some() || !mentioned.is_empty() {
            let mut context = wa::ContextInfo::default();
            if let Some((target, info)) = &quoted {
                context.stanza_id = Some(target.clone());
                context.participant = Some(info.sender.clone());
                context.quoted_message = quoted_message(info).into();
            }
            context.mentioned_jid = mentioned;
            Some(context)
        } else {
            None
        };
        let caption = (!caption.is_empty()).then_some(caption);
        let mut message = wa::Message::default();
        let mut text = (!text.is_empty()).then_some(text);
        let stored_kind = match m.kind {
            content::kind::IMAGE | content::kind::VIDEO | content::kind::VOICE | content::kind::AUDIO => m.kind,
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
        } else if m.kind == content::kind::VOICE || m.kind == content::kind::AUDIO {
            // Voice notes (ptt=true) vs standalone playable audio files (ptt=false).
            let mut audio = wa::message::AudioMessage::default();
            audio.ptt = Some(m.kind == content::kind::VOICE);
            audio.seconds = Some(m.duration_secs);
            audio.waveform = (!m.waveform.is_empty()).then(|| m.waveform.clone());
            audio.mimetype = Some(if m.mime.is_empty() { "audio/ogg; codecs=opus".into() } else { m.mime.clone() });
            audio.file_sha256 = Some(hash);
            audio.file_length = Some(m.bytes.len() as u64);
            if let Some(context) = context {
                audio.context_info = context.into();
            }
            message.audio_message = audio.into();
            text = (m.kind == content::kind::AUDIO && !m.file_name.is_empty()).then_some(m.file_name);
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
            attach_album_association(&mut message, &m.chat, parent);
        }
        use whatsapp_rust::waproto::protobuf::Message as _;
        // View once: single photos and videos only, as on the phone.
        let view_once = m.view_once && m.album.is_none() && matches!(stored_kind, content::kind::IMAGE | content::kind::VIDEO);
        Ok(QueuedMedia { id, kind: stored_kind, text, raw: message.encode_to_vec(), quoted, album: m.album, view_once })
    }

    fn send_sticker(&mut self, chat: String, from_chat: String, from_id: String, reply_to: Option<String>) -> Result<()> {
        log::debug!("sticker send: favorite={} connected={}", from_chat == FAVORITE_STICKERS, self.connected);
        let raw = if from_chat == FAVORITE_STICKERS {
            self.store.favorite_sticker(&from_id)?.ok_or_else(|| anyhow!("sticker not found"))?
        } else {
            let info = self.store.message_info(&from_chat, &from_id)?.ok_or_else(|| anyhow!("sticker not found"))?;
            // As with forwarding: content of a disappearing message stays in its chat.
            anyhow::ensure!(info.expires_at.is_none(), "Stickers from disappearing messages can't be sent again.");
            info.raw.ok_or_else(|| anyhow!("sticker has no data"))?
        };
        let meta = media::meta(&raw, &from_chat, &from_id).ok_or_else(|| anyhow!("not a sticker"))?;
        if !self.media.contains(&meta.cache_name) {
            return Err(anyhow!("The sticker is still downloading. Try again in a moment."));
        }
        use whatsapp_rust::waproto::protobuf::Message as _;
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
        let id = self.new_message_id()?;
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
            use whatsapp_rust::waproto::protobuf::Message as _;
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
                // Generous: a minute plus 20 KB/s, so only a stalled upload trips it.
                let limit = Duration::from_secs(60 + file_length / 20_000);
                let up = tokio::time::timeout(limit, client.upload_stream(source, info, kind))
                    .await
                    .map_err(|_| anyhow!("the upload stalled"))?
                    .map_err(|e| anyhow!("{e:?}"))?;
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

    fn send_done(&mut self, chat: String, id: String, epoch: u64, result: Result<(), SendFailure>) {
        if self.connection_epoch != epoch { return; }
        self.in_flight.remove(&id);
        match result {
            Err(failure) if self.awaiting_ack.contains_key(&id) => {
                self.fail_send(&self.canonical_str(&chat), &id, failure);
            }
            Ok(()) if self.awaiting_ack.contains_key(&id) => {
                self.ack_deadlines.insert(id, Instant::now() + ACK_WAIT);
            }
            _ => {}
        }
    }

    /// The watchdog's periodic pass. Every pump that needs the network
    /// returns before touching the archive while disconnected, so an offline
    /// tick costs no SQLite work: the durable inbox is drained by its own
    /// wake (`DrainDurable`), and the disconnect already reported sync state.
    fn scheduled_tick(&mut self) {
        self.check_pending_sends();
        self.sync_groups();
        self.refresh_account_state();
        self.pump_actions();
        if self.connected {
            self.drain_inbox();
        }
        self.replay_history();
        self.send_due_scheduled();
        self.fetch_business_names();
        if self.connected {
            self.retry_unresolved_lids(false);
            self.pump_contact_sync();
            self.retry_pictures();
            if self.communities_failures > 0 {
                self.refresh_communities();
            }
            if self.channels_failures > 0 {
                self.refresh_channels();
            }
        }
        self.expire_older_requests();
        self.pump_deep_history();
        self.pump_prefetch();
        // Offline ticks touch no store (ZF4); a timeout is noticed on the
        // first tick after reconnecting.
        if self.connected && let Err(e) = self.expire_full_history(now_secs()) {
            log::warn!("full history timeout: {e:#}");
        }
    }

    fn full_history_status(&self, now: i64) -> Result<crate::full_history::Status> {
        use crate::full_history as fh;
        let state = fh::State::parse(&self.store.meta(fh::STATE)?.unwrap_or_default());
        let at = self.store.meta(fh::REQUESTED_AT)?.and_then(|v| v.parse().ok());
        let in_flight = self.store.meta(fh::REQUEST_ID)?.is_some_and(|v| !v.is_empty());
        Ok(fh::status(state, at, in_flight, self.connected, now))
    }

    /// `active`: a request is in flight; `ok`: the row may ask now.
    fn report_full_history(&mut self) -> Result<()> {
        let s = self.full_history_status(now_secs())?;
        self.emit(Event::SyncStatus { kind: "full_history".into(), active: s.in_flight, ok: s.can_request, text: s.text });
        Ok(())
    }

    fn request_full_history(&mut self) -> Result<()> {
        use crate::full_history as fh;
        let now = now_secs();
        let client = self.client.clone().filter(|_| self.connected);
        if !self.full_history_status(now)?.can_request || client.is_none() {
            log::info!("full history request refused (connected={})", self.connected);
            return self.report_full_history();
        }
        let client = client.expect("checked above");
        // Stored before the send, so an answer racing it still correlates.
        let id = client.generate_message_id();
        let id_text = id.as_str().to_owned();
        self.store.batch(|b| {
            b.set_meta(fh::REQUEST_ID, &id_text)?;
            b.set_meta(fh::REQUESTED_AT, &now.to_string())?;
            b.set_meta(fh::STATE, fh::State::Requested.as_str())
        })?;
        log::info!("full history requested ({} days)", fh::DAYS);
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            if let Err(e) = client.request_full_history_sync_with_id(None, Some(fh::DAYS), &id).await {
                log::warn!("full history request failed: {e:?}");
                let _ = tx.send(Input::FullHistorySendFailed { id: id.as_str().to_owned() });
            }
        });
        self.report_full_history()
    }

    /// The phone answered (or the send failed). A stale id is ignored.
    fn finish_full_history(&mut self, id: &str, state: crate::full_history::State) -> Result<()> {
        use crate::full_history as fh;
        let current = self.store.meta(fh::REQUEST_ID)?.unwrap_or_default();
        // A phone that was asleep may answer long after we stopped waiting.
        let late = current.is_empty() && !id.is_empty() && self.store.meta(fh::TIMED_OUT_ID)?.as_deref() == Some(id);
        if current != id && !late {
            log::info!("ignoring a stale full history answer");
            return Ok(());
        }
        log::info!("full history answer: {}{}", state.as_str(), if late { " (late)" } else { "" });
        let timed_out_id = if state == fh::State::TimedOut { id } else { "" };
        self.store.batch(|b| {
            b.set_meta(fh::REQUEST_ID, "")?;
            b.set_meta(fh::TIMED_OUT_ID, timed_out_id)?;
            b.set_meta(fh::STATE, state.as_str())
        })?;
        self.report_full_history()
    }

    fn expire_full_history(&mut self, now: i64) -> Result<()> {
        use crate::full_history as fh;
        let Some(id) = self.store.meta(fh::REQUEST_ID)?.filter(|v| !v.is_empty()) else { return Ok(()) };
        let at: i64 = self.store.meta(fh::REQUESTED_AT)?.and_then(|v| v.parse().ok()).unwrap_or(0);
        if now - at >= fh::TIMEOUT_SECS {
            self.finish_full_history(&id, fh::State::TimedOut)?;
        }
        Ok(())
    }

    fn check_pending_sends(&mut self) {
        if !self.connected { return; }
        let now = Instant::now();
        let expired: Vec<_> = self.ack_deadlines.iter().filter(|(_, at)| **at <= now)
            .filter_map(|(id, _)| Some((id.clone(), self.awaiting_ack.get(id)?.clone()))).collect();
        for (id, chat) in expired {
            self.in_flight.remove(&id);
            self.fail_send(&self.canonical_str(&chat), &id, SendFailure::Retry { code: None, backoff_secs: 0 });
        }
        if self.send_backoff.values().any(|(_, at)| *at <= now) && self.flush_outbox().is_err() {
            log::warn!("could not retry queued messages");
        }
    }

    fn fail_send(&mut self, chat: &str, id: &str, failure: SendFailure) {
        self.awaiting_ack.remove(id);
        self.ack_deadlines.remove(id);
        if failure == SendFailure::Disconnected {
            self.send_backoff.insert(id.to_owned(), (chat.to_owned(), Instant::now() + WATCHDOG_TICK));
            return;
        }
        if let SendFailure::Retry { backoff_secs, .. } = failure {
            let attempts = self.attempts.entry(id.to_owned()).or_insert(0);
            *attempts += 1;
            if *attempts < MAX_SEND_ATTEMPTS {
                let delay = Duration::from_secs(u64::from(backoff_secs).max(3 * u64::from(*attempts)));
                self.send_backoff.insert(id.to_owned(), (chat.to_owned(), Instant::now() + delay));
                return;
            }
        }
        self.attempts.remove(id);
        self.send_backoff.remove(id);
        if self.store.batch(|b| b.advance_status(chat, id, status::FAILED)).unwrap_or(false) {
            self.emit(Event::MessagesChanged { chat: chat.to_owned(), ids: vec![id.to_owned()] });
            self.emit(Event::ChatsChanged);
            self.emit(Event::Error(failure.user_message()));
        }
    }
}

/// Logs where a panic happened (file and line only: a panic message can
/// quote data), then runs the previous hook. Installed once per process.
fn log_panic_locations() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| {
        let previous = std::panic::take_hook();
        std::panic::set_hook(Box::new(move |info| {
            match info.location() {
                Some(at) => log::error!("panic at {}:{}", at.file(), at.line()),
                None => log::error!("panic at an unknown location"),
            }
            previous(info);
        }));
    });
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

fn stage_logout_cleanup(dirs: &AccountDirs, confirmed: bool) -> Result<bool> {
    if !confirmed { return Ok(false); }
    std::fs::OpenOptions::new().write(true).create_new(true)
        .open(dirs.root.join(WIPE_MARKER))?.sync_all()?;
    Ok(true)
}

/// Removes an account's data if it logged out. Call before opening it.
pub fn wipe_if_logged_out(dirs: &AccountDirs, account: u32) -> Result<bool> {
    let _lock = crate::session::lock(&dirs.root)?;
    let removing = dirs.root.with_extension(WIPE_MARKER);
    if dirs.root.join(WIPE_MARKER).try_exists()? {
        // Move the marker with the account. Retrying a partial recursive delete
        // can still find the tombstone even if the marker was itself deleted.
        anyhow::ensure!(!removing.try_exists()?, "account cleanup directory is already present");
        anyhow::ensure!(!std::fs::symlink_metadata(&dirs.root)?.is_symlink(), "account directory is a symbolic link");
        std::fs::rename(&dirs.root, &removing)?;
    }
    if !removing.try_exists()? {
        return Ok(false);
    }
    anyhow::ensure!(!dirs.root.try_exists()?, "account cleanup conflicts with an existing account directory");
    crate::keystore::delete_session_key(account, &dirs.session_db())?;
    crate::keystore::delete_archive_key(&account.to_string(), &dirs.archive_db())?;
    std::fs::remove_dir_all(removing)?;
    Ok(true)
}

/// Removes everything Whatagram keeps for a data folder: each account's
/// database keys in the credential store, then the folder itself. For
/// "remove my data" on uninstall; the app must not be running.
pub fn remove_all_data(base: &Path) -> Result<()> {
    if let Ok(entries) = std::fs::read_dir(base.join("accounts")) {
        for entry in entries.flatten() {
            let name = entry.file_name();
            let name = name.to_string_lossy();
            // `<id>` or a logout's `<id>.logged-out` tombstone: keys are named
            // after `<id>` either way.
            let Ok(id) = name.strip_suffix(&format!(".{WIPE_MARKER}")).unwrap_or(&name).parse::<u32>() else {
                continue;
            };
            let dirs = account_dirs(base, id);
            crate::keystore::delete_session_key(id, &dirs.session_db())?;
            crate::keystore::delete_archive_key(&id.to_string(), &dirs.archive_db())?;
        }
    }
    match std::fs::remove_dir_all(base) {
        Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e.into()),
        _ => Ok(()),
    }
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
        GroupOp::CreateChannel { name, description } => {
            let description = Some(description.trim()).filter(|d| !d.is_empty());
            match client.newsletter().create(name.trim(), description).await {
                Ok(meta) => (meta.jid.to_string(), GroupOutcome::Created { name: meta.name.trim().to_owned() }),
                Err(e) => fail(chat, "create the channel", format!("{e:?}")),
            }
        }
        GroupOp::EditChannel { name, description } => {
            let Some(jid) = jid else { return fail(chat, "change the channel", "bad channel id".into()) };
            match client.newsletter().update(&jid, Some(name.trim()), Some(description.trim())).await {
                Ok(meta) => (chat, GroupOutcome::Channel(ChannelFacts::from_metadata(&meta))),
                Err(e) => fail(chat, "change the channel", format!("{e:?}")),
            }
        }
        GroupOp::ChannelInfo => {
            let Some(jid) = jid else { return fail(chat, "load the channel", "bad channel id".into()) };
            match client.newsletter().get_metadata(&jid).await {
                Ok(meta) => (chat, GroupOutcome::Channel(ChannelFacts::from_metadata(&meta))),
                Err(e) => {
                    log::info!("channel info failed: {e:?}");
                    (chat, GroupOutcome::Changed)
                }
            }
        }
        GroupOp::UnfollowChannel => {
            let Some(jid) = jid else { return fail(chat, "unfollow the channel", "bad channel id".into()) };
            match client.newsletter().leave(&jid).await {
                Ok(()) => (chat, GroupOutcome::Removed),
                Err(e) => fail(chat, "unfollow the channel", format!("{e:?}")),
            }
        }
        GroupOp::DeleteChannel => {
            let Some(jid) = jid else { return fail(chat, "delete the channel", "bad channel id".into()) };
            match client.newsletter().delete(&jid).await {
                Ok(()) => (chat, GroupOutcome::Removed),
                Err(e) => fail(chat, "delete the channel", format!("{e:?}")),
            }
        }
        GroupOp::Join(link) if link.contains("whatsapp.com/channel/") => {
            // CH-02: follow a channel from its link (whatsapp.com/channel/CODE).
            let code = link.split("/channel/").nth(1).unwrap_or_default()
                .split(['/', '?', '#']).next().unwrap_or_default().trim().to_owned();
            if code.is_empty() {
                return fail(chat, "follow the channel", "this is not a channel link".into());
            }
            let newsletter = client.newsletter();
            match newsletter.get_metadata_by_invite(&code).await {
                Ok(meta) => match newsletter.join(&meta.jid).await {
                    Ok(_) => (meta.jid.to_string(), GroupOutcome::Joined),
                    Err(e) => fail(chat, "follow the channel", format!("{e:?}")),
                },
                Err(e) => fail(chat, "find the channel", format!("{e:?}")),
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
                    GroupOp::Create { .. } | GroupOp::Join(_) | GroupOp::JoinInvite { .. }
                    | GroupOp::CreateChannel { .. } | GroupOp::EditChannel { .. } | GroupOp::ChannelInfo
                    | GroupOp::UnfollowChannel | GroupOp::DeleteChannel => unreachable!(),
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
