//! C++ bridge for the Qt app.
//!
//! Shape (the ZapFast Command/Event/Waker pattern, adapted for C++):
//! - The core runs on its own threads and never calls into C++ except through
//!   the *wake* callback.
//! - Events are queued; the first event after a drain calls `wake` once
//!   (coalesced), and the UI thread then drains with `poll_events()`.
//! - Reads are synchronous queries against a read-only archive connection
//!   (sub-millisecond, see docs/feasibility-m1.md E4).
//! - Everything crossing the boundary is an owned value.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use crossbeam_queue::SegQueue;
use anyhow::Context as _;
use tz_core::account::{self, Account, AccountConfig, Command, LinkState};
use tz_core::store::{Anchor, MessageRow, Reader};

#[cxx::bridge(namespace = "tz")]
mod ffi {
    /// One event for the UI. Payloads are ids; the UI re-queries the store.
    #[derive(Debug, Clone)]
    struct Event {
        /// See `EventKind` constants in bridge.h.
        kind: u32,
        account: u32,
        chat: String,
        /// Link: state name. Typing: sender. Error: message.
        text: String,
        /// Link Qr: the QR payload.
        payload: String,
        ids: Vec<String>,
        /// Typing: 1/0. SyncProgress: percent. Presence: last seen (unix, 0 = unknown).
        value: i64,
        /// Presence: online.
        flag: bool,
        /// Emission time on the shared monotonic clock (`monotonic_ns`).
        emitted_ns: u64,
    }

    #[derive(Debug, Clone)]
    struct ChatDto {
        id: String,
        title: String,
        kind: i64,
        last_ts: i64,
        unread: i64,
        pinned: bool,
        muted: bool,
        /// Unix seconds; -1 always, 0 not muted.
        muted_until: i64,
        synced_muted_until: i64,
        local_muted_until: i64,
        last_text: String,
        last_kind: i64,
        last_from_me: bool,
        last_status: i64,
        last_sender: String,
        draft: String,
        /// Disappearing-messages timer, seconds (0 = off).
        ephemeral: i64,
        /// The user marked it unread (a badge without a number).
        marked_unread: bool,
        /// Pinned on this computer only (not synced).
        local_pinned: bool,
        /// An official business account (verified badge).
        verified: bool,
    }

    #[derive(Debug, Clone)]
    struct MessageDto {
        seq: i64,
        id: String,
        sender: String,
        sender_name: String,
        from_me: bool,
        ts: i64,
        kind: i64,
        text: String,
        status: i64,
        edited: bool,
        forwarded: bool,
        /// Empty when not a reply.
        reply_id: String,
        reply_sender_name: String,
        reply_sender: String,
        reply_from_me: bool,
        reply_kind: i64,
        reply_text: String,
        reactions: Vec<ReactionDto>,
        /// -1 when the message has no media; else a content kind.
        media_kind: i64,
        media_width: u32,
        media_height: u32,
        media_duration: u32,
        media_size: u64,
        media_mime: String,
        media_file_name: String,
        /// Small embedded JPEG preview, may be empty.
        media_thumbnail: Vec<u8>,
        /// Voice notes: loudness bars (0..100) sent with the note, or empty.
        media_waveform: Vec<u8>,
        /// False for a voice note not listened to yet.
        played: bool,
        /// Photos and videos sent together share this (empty: none).
        album: String,
        starred: bool,
        /// Deleted for everyone by its sender; kept here (zapfastX).
        deleted: bool,
        /// Polls (has_poll): options, votes per option, ours, voters.
        has_poll: bool,
        poll_options: Vec<String>,
        poll_counts: Vec<i64>,
        poll_mine: Vec<bool>,
        poll_voters: i64,
        poll_multiple: bool,
        /// Stickers with sound: has one, and it is downloaded (play it with
        /// sticker_sound_path; download it as "id#audio").
        sound: bool,
        sound_cached: bool,
        /// Business messages: their buttons (label, what it does, and its
        /// address, number or code), drawn under the text.
        button_labels: Vec<String>,
        button_kinds: Vec<i32>,
        button_targets: Vec<String>,
        /// Text messages (has_preview): the link preview sent along.
        has_preview: bool,
        preview_url: String,
        preview_title: String,
        preview_description: String,
        preview_thumbnail: Vec<u8>,
        /// Locations and contacts (has_card): the card's contents.
        has_card: bool,
        card_title: String,
        card_subtitle: String,
        card_latitude: f64,
        card_longitude: f64,
        card_phone: String,
        card_thumbnail: Vec<u8>,
        /// The file is in the local cache (media_bytes / open_media work).
        media_cached: bool,
    }

    #[derive(Debug, Clone)]
    struct SearchHitDto {
        chat: String,
        chat_title: String,
        id: String,
        seq: i64,
        ts: i64,
        from_me: bool,
        sender: String,
        sender_name: String,
        text: String,
    }

    #[derive(Debug, Clone)]
    struct ContactDto {
        jid: String,
        name: String,
    }

    /// A queued message (scheduled).
    struct ScheduledDto {
        sid: i64,
        /// Unix seconds.
        at: i64,
        text: String,
        /// The first file's kind, or -1 for a text.
        kind: i64,
        files: i64,
    }

    /// A photo / video / file to send (send_album).
    struct OutgoingMediaDto {
        kind: i64,
        bytes: Vec<u8>,
        file_name: String,
        mime: String,
        width: u32,
        height: u32,
        thumbnail: Vec<u8>,
        duration_secs: u32,
        caption: String,
    }

    #[derive(Debug, Clone)]
    /// A picture of the peer's call video (empty `rgba`: none waiting).
    struct VideoFrameDto {
        width: u32,
        height: u32,
        /// Quarter turns clockwise to show it upright.
        orientation: u8,
        rgba: Vec<u8>,
    }

    struct StickerDto {
        chat: String,
        id: String,
        cached: bool,
        favorite: bool,
    }

    #[derive(Debug, Clone)]
    struct ReactionDto {
        emoji: String,
        count: i64,
        mine: bool,
    }

    extern "Rust" {
        /// Random-access reads of a cached file, decrypted chunk by chunk
        /// (video and audio playback without loading the whole file).
        type MediaStream;
        fn size(self: &MediaStream) -> u64;
        fn read_at(self: &mut MediaStream, offset: u64, max: usize) -> Result<Vec<u8>>;
        type Core;

        /// Starts the core. `wake_fn(wake_ctx)` is called from a core thread
        /// whenever events become available after a drain.
        unsafe fn core_start(wake_fn: usize, wake_ctx: usize) -> Box<Core>;
        /// Links/opens account 1 under `data_dir` (PoC: single account).
        fn open_account(self: &mut Core, data_dir: &str, device_name: &str, offline: bool) -> Result<()>;
        /// Drains up to `max` pending events (UI thread).
        fn poll_events(self: &Core, max: usize) -> Vec<Event>;

        /// The main list, or the archive folder's.
        fn chat_list(self: &Core, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatDto>>;
        fn chat_muted(self: &Core, chat: &str) -> Result<bool>;
        fn next_mute_expiry(self: &Core) -> Result<i64>;
        /// Archived chats: [count, how many have unread messages].
        fn archive_summary(self: &Core) -> Result<Vec<i64>>;
        fn chat_title(self: &Core, chat: &str) -> Result<String>;
        /// Messages older than (anchor_ts, anchor_seq), or the newest if `!has_anchor`; oldest first.
        fn messages_before(self: &Core, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, limit: i64) -> Result<Vec<MessageDto>>;
        fn messages_after(self: &Core, chat: &str, anchor_ts: i64, anchor_seq: i64, limit: i64) -> Result<Vec<MessageDto>>;
        fn messages_by_id(self: &Core, chat: &str, ids: Vec<String>) -> Result<Vec<MessageDto>>;

        /// `reply_to`: id of the quoted message, or empty.
        /// `mentions`: [text as typed, JID, ...] for each @mention;
        /// `preview_url` empty: no link preview.
        #[allow(clippy::too_many_arguments)]
        fn send_text(
            self: &Core,
            chat: &str,
            text: &str,
            reply_to: &str,
            mentions: Vec<String>,
            preview_url: &str,
            preview_title: &str,
            preview_description: &str,
            preview_thumbnail: &[u8],
        );
        /// Our text messages only; WhatsApp allows about 15 minutes.
        fn edit_message(self: &Core, chat: &str, id: &str, text: &str);
        /// Delete for everyone (ours, or as a group admin).
        fn revoke_message(self: &Core, chat: &str, id: &str);
        fn delete_for_me(self: &Core, chat: &str, id: &str);
        /// Empty emoji removes our reaction.
        fn react(self: &Core, chat: &str, id: &str, emoji: &str);
        /// Send a photo (kind 1, compressed JPEG), a video (2), a voice
        /// note (3, Opus in Ogg) or a file (5).
        #[allow(clippy::too_many_arguments)]
        fn send_media(
            self: &Core,
            chat: &str,
            kind: i64,
            bytes: &[u8],
            file_name: &str,
            mime: &str,
            width: u32,
            height: u32,
            thumbnail: &[u8],
            duration_secs: u32,
            waveform: &[u8],
            caption: &str,
            reply_to: &str,
        );
        /// Several photos / videos as one album; `reply_to` goes on the first.
        fn send_album(self: &Core, chat: &str, items: Vec<OutgoingMediaDto>, reply_to: &str);
        /// Scheduled messages (zapfastX): sent at `at` (unix seconds) while
        /// connected, or once connected again. `files` empty: the text alone.
        fn schedule_message(
            self: &Core,
            chat: &str,
            at: i64,
            text: &str,
            reply_to: &str,
            mentions: Vec<String>,
            files: Vec<OutgoingMediaDto>,
        );
        fn scheduled(self: &Core, chat: &str) -> Result<Vec<ScheduledDto>>;
        fn cancel_scheduled(self: &Core, sid: i64);
        /// [files, bytes] in the media cache.
        fn media_usage(self: &Core) -> Vec<i64>;
        /// Removes cached media downloaded more than `days` ago (0: all),
        /// keeping kept deletions and favorite stickers; [files, bytes].
        fn clean_media(self: &Core, days: u32) -> Vec<i64>;
        fn send_scheduled_now(self: &Core, sid: i64);
        /// Disappearing messages for a chat: seconds (0 = off).
        fn set_ephemeral(self: &Core, chat: &str, secs: u32);
        /// Show "recording audio..." in a chat (false: stop).
        fn set_recording(self: &Core, chat: &str, recording: bool);
        /// Full-text message search (every word, as prefixes), newest first.
        fn search_messages(self: &Core, query: &str, limit: i64) -> Result<Vec<SearchHitDto>>;
        /// Ids of the chat's messages matching `query`, newest first.
        fn search_in_chat(self: &Core, chat: &str, query: &str, limit: i64) -> Result<Vec<String>>;
        /// Ask for a chat's details for the info panel (ChatInfo follows).
        fn fetch_chat_info(self: &Core, chat: &str);
        /// Ask for a contact's or group's picture (PictureChanged follows).
        fn fetch_picture(self: &Core, jid: &str);
        /// Groups (online only; errors come as Error events). OpenChat
        /// follows creating or joining; GroupChanged follows changes.
        fn create_group(self: &Core, name: &str, members: Vec<String>);
        fn set_group_subject(self: &Core, chat: &str, subject: &str);
        fn set_group_description(self: &Core, chat: &str, text: &str);
        /// `change`: 0 add, 1 remove, 2 make admin, 3 dismiss as admin.
        fn change_group_members(self: &Core, chat: &str, members: Vec<String>, change: u32);
        /// `setting`: one bit of ChatInfo's settings.
        fn set_group_setting(self: &Core, chat: &str, setting: i64, on: bool);
        /// InviteLink follows.
        fn group_invite_link(self: &Core, chat: &str, reset: bool);
        /// The group's pending requests to join (JoinRequests follows).
        fn join_requests(self: &Core, chat: &str);
        /// Approve or reject requests to join (JoinRequests follows).
        fn answer_join_requests(self: &Core, chat: &str, members: Vec<String>, approve: bool);
        fn leave_group(self: &Core, chat: &str);
        fn join_group(self: &Core, link: &str);
        /// A square JPEG; empty removes the photo.
        fn set_group_photo(self: &Core, chat: &str, jpeg: &[u8]);
        /// Our profile (Profile follows) and changes (online only).
        fn fetch_profile(self: &Core);
        fn set_profile_name(self: &Core, name: &str);
        fn set_about(self: &Core, text: &str);
        /// A square JPEG; empty removes the photo.
        fn set_profile_photo(self: &Core, jpeg: &[u8]);
        /// Privacy settings (Privacy follows); one change by wire names.
        fn fetch_privacy(self: &Core);
        fn set_privacy(self: &Core, category: &str, value: &str);
        /// Default disappearing timer for new chats, seconds (0 = off).
        fn set_default_timer(self: &Core, secs: u32);
        /// Unlink this device; its data is wiped on the next start.
        fn logout(self: &Core);
        /// Calls (one at a time); Call events follow.
        fn start_call(self: &Core, peer: &str, video: bool);
        fn accept_call(self: &Core);
        fn reject_call(self: &Core);
        fn end_call(self: &Core);
        fn set_call_muted(self: &Core, muted: bool);
        /// Our camera in the call on or off (on also accepts the peer's
        /// request to switch to video).
        fn set_call_video(self: &Core, on: bool);
        /// A camera picture, tightly packed RGBA (sent while our video is on).
        fn push_camera_frame(self: &Core, width: u32, height: u32, rgba: &[u8]);
        /// The newest picture of the peer's video, once (CallVideoFrame tells).
        fn take_call_video_frame(self: &Core) -> VideoFrameDto;
        /// The message @mentions us or replies to one of ours.
        fn mentions_me(self: &Core, chat: &str, id: &str) -> bool;
        /// A message's earlier texts, oldest first ("unix-seconds\ttext").
        fn edit_history(self: &Core, chat: &str, id: &str) -> Vec<String>;
        /// Messages others delete for everyone: 0 removed, 1 kept, 2 kept
        /// but covered.
        fn set_keep_deleted(self: &Core, mode: u8);
        /// Read groups here without sending them read receipts (zapfastX).
        fn set_private_group_reads(self: &Core, on: bool);
        /// Block or unblock (online only); BlockedChanged follows.
        fn set_blocked(self: &Core, jid: &str, blocked: bool);
        /// Contacts we blocked.
        fn blocklist(self: &Core) -> Result<Vec<String>>;
        /// [photos and videos, files, links, voice] counts in a chat.
        fn shared_counts(self: &Core, chat: &str) -> Result<Vec<i64>>;
        /// Message ids of one category (0..=3, as counted), newest first.
        fn shared_media(self: &Core, chat: &str, category: u32, offset: i64, limit: i64) -> Result<Vec<String>>;
        /// Groups we share with a contact.
        fn common_groups(self: &Core, jid: &str) -> Result<Vec<String>>;
        /// [settings, our role] of a group as last fetched; empty if unknown.
        fn group_state(self: &Core, chat: &str) -> Result<Vec<i64>>;
        /// The cached picture (decrypted JPEG), empty if none yet.
        fn picture_bytes(self: &Core, jid: &str) -> Vec<u8>;
        /// Stickers seen recently, newest first, one per distinct file.
        fn recent_stickers(self: &Core) -> Result<Vec<StickerDto>>;
        /// Favorite stickers (synced from the phone), newest first.
        fn favorite_stickers(self: &Core) -> Result<Vec<StickerDto>>;
        /// Stickers others sent us, newest first (one per file).
        fn received_stickers(self: &Core) -> Result<Vec<StickerDto>>;
        /// Add a sticker to our favorites or remove it (synced to the phone).
        fn set_favorite_sticker(self: &Core, chat: &str, id: &str, favorite: bool);
        /// Whether a sticker message's file is one of our favorites.
        fn sticker_is_favorite(self: &Core, chat: &str, id: &str) -> bool;
        /// A full-size profile photo (FullPicture follows with its name).
        fn fetch_full_picture(self: &Core, jid: &str);
        /// Read again what the phone keeps in sync (pins, mutes, archive…).
        fn sync_with_phone(self: &Core);
        /// Pin a chat on this computer only.
        fn set_local_pin(self: &Core, chat: &str, pinned: bool);
        /// A file of the media cache by its name (a full profile photo).
        fn cached_file(self: &Core, name: &str) -> Vec<u8>;
        /// A downloaded sticker sound as a file to play (empty: not there).
        fn sticker_sound_path(self: &Core, chat: &str, id: &str) -> String;
        /// People to start a new chat with (address book and push names).
        fn contacts(self: &Core) -> Result<Vec<ContactDto>>;
        /// Send a failed message of ours again.
        fn retry(self: &Core, chat: &str, id: &str);
        /// Stop a media transfer (an upload also drops the unsent message).
        fn cancel_transfer(self: &Core, chat: &str, id: &str);
        /// We listened to a voice note (sends the "played" receipt).
        fn mark_played(self: &Core, chat: &str, id: &str);
        /// Save (empty text and reply: remove) the chat's unsent text.
        fn set_draft(self: &Core, chat: &str, text: &str, reply_to: &str);
        /// Vote in a poll (empty: retract our vote).
        fn poll_vote(self: &Core, chat: &str, id: &str, options: Vec<String>);
        /// A business message's reply button was clicked (row < 0), or
        /// option `row` of its list picked.
        fn button_reply(self: &Core, chat: &str, id: &str, index: u32, row: i32);
        /// Share a contact as a contact card.
        fn send_contact(self: &Core, chat: &str, jid: &str, name: &str);
        /// Link with a phone number: the code comes as Link "pair_code".
        fn pair_with_code(self: &Core, phone: &str);
        /// Share a place.
        fn send_location(self: &Core, chat: &str, latitude: f64, longitude: f64, name: &str, address: &str);
        /// The options a business list button offers, each
        /// "section\ttitle\tdescription".
        fn list_rows(self: &Core, chat: &str, id: &str, index: u32) -> Vec<String>;
        /// Create a poll (online only).
        fn create_poll(self: &Core, chat: &str, name: &str, options: Vec<String>, multiple: bool);
        /// Pin a message for `secs` (86400, 604800 or 2592000; 0 unpins).
        fn pin_message(self: &Core, chat: &str, id: &str, secs: u32);
        /// Mark a chat unread (or read), clear its history, delete it.
        fn mark_unread(self: &Core, chat: &str, unread: bool);
        fn clear_chat(self: &Core, chat: &str);
        fn delete_chat(self: &Core, chat: &str);
        /// The chat's pinned messages, newest pin first.
        fn pinned_messages(self: &Core, chat: &str) -> Result<Vec<MessageDto>>;
        /// Star or unstar a message (synced to the phone).
        fn star(self: &Core, chat: &str, id: &str, starred: bool);
        /// Starred messages across chats, newest first.
        fn starred_messages(self: &Core, limit: i64) -> Result<Vec<SearchHitDto>>;
        /// Message info: [recipient, delivered, read, played] per recipient
        /// (unix seconds, 0 = not yet).
        fn message_receipts(self: &Core, chat: &str, id: &str) -> Result<Vec<String>>;
        /// Who reacted: [sender, emoji, "1" if us] per reaction, newest first.
        fn reactors(self: &Core, chat: &str, id: &str) -> Result<Vec<String>>;
        /// Ids of the chat's photos and videos, oldest first.
        fn chat_media_ids(self: &Core, chat: &str) -> Result<Vec<String>>;
        /// [text, reply_to] of the chat's draft, or empty.
        fn draft(self: &Core, chat: &str) -> Result<Vec<String>>;
        /// Is this phone number on WhatsApp? NumberChecked follows.
        fn check_number(self: &Core, phone: &str);
        /// Send a seen sticker (by its message) to `chat`.
        fn send_sticker(self: &Core, chat: &str, from_chat: &str, from_id: &str, reply_to: &str);
        /// Fetch a message's media; MessagesChanged follows when cached.
        fn download_media(self: &Core, chat: &str, id: &str);
        /// The cached media, decrypted in memory (empty if not cached).
        fn media_bytes(self: &Core, chat: &str, id: &str) -> Result<Vec<u8>>;
        /// A stream over the cached media (error if not cached).
        fn open_media_stream(self: &Core, chat: &str, id: &str) -> Result<Box<MediaStream>>;
        /// Writes a plaintext copy for the system's default app (cleared on
        /// every start) and returns its path; empty if not cached.
        fn open_media(self: &Core, chat: &str, id: &str) -> Result<String>;
        fn mark_read(self: &Core, chat: &str);
        fn set_composing(self: &Core, chat: &str, composing: bool);
        fn load_older(self: &Core, chat: &str);
        fn forward(self: &Core, chat: &str, id: &str, to: Vec<String>);
        fn set_pinned(self: &Core, chat: &str, pinned: bool);
        /// `until`: unix seconds, -1 = always, 0 = unmute.
        fn set_muted(self: &Core, chat: &str, until: i64);
        fn set_local_muted(self: &Core, chat: &str, until: i64);
        fn set_archived(self: &Core, chat: &str, archived: bool);
        /// Window focus: announce available only while focused.
        fn set_active(self: &Core, active: bool);
        /// Follow the open chat's online / last-seen state.
        fn watch_presence(self: &Core, chat: &str);

        /// Bridge stress source (E3): emit `count` events at `per_second`.
        fn stress(self: &Core, count: u64, per_second: u64);
        fn events_emitted(self: &Core) -> u64;
        fn wakes_sent(self: &Core) -> u64;
        fn shutdown(self: &mut Core);

        /// Monotonic nanoseconds since process start, shared by both sides.
        fn monotonic_ns() -> u64;
    }
}

use ffi::{ChatDto, ContactDto, Event, MessageDto, OutgoingMediaDto, ReactionDto, SearchHitDto, StickerDto};

pub struct MediaStream {
    reader: tz_core::media::CacheReader,
}

impl MediaStream {
    fn size(&self) -> u64 {
        self.reader.len()
    }

    fn read_at(&mut self, offset: u64, max: usize) -> anyhow::Result<Vec<u8>> {
        self.reader.read_at(offset, max)
    }
}

pub mod kind {
    pub const LINK: u32 = 1;
    pub const CHATS_CHANGED: u32 = 2;
    pub const MESSAGES_CHANGED: u32 = 3;
    pub const TYPING: u32 = 4;
    pub const SYNC_PROGRESS: u32 = 5;
    pub const ERROR: u32 = 6;
    pub const PRESENCE: u32 = 7;
    pub const INCOMING: u32 = 8;
    pub const PICTURE: u32 = 9;
    pub const CHAT_INFO: u32 = 10;
    pub const NUMBER_CHECKED: u32 = 11;
    pub const MEDIA_PROGRESS: u32 = 12;
    pub const OPEN_CHAT: u32 = 13;
    pub const INVITE_LINK: u32 = 14;
    pub const GROUP_CHANGED: u32 = 15;
    pub const BLOCKED_CHANGED: u32 = 16;
    pub const PROFILE: u32 = 17;
    pub const PRIVACY: u32 = 18;
    pub const CALL: u32 = 19;
    pub const STICKERS_CHANGED: u32 = 20;
    pub const CALL_VIDEO_FRAME: u32 = 21;
    pub const SCHEDULED_CHANGED: u32 = 22;
    pub const JOIN_REQUESTS: u32 = 23;
    pub const FULL_PICTURE: u32 = 24;
    pub const STRESS: u32 = 100;
}

type WakeFn = unsafe extern "C" fn(*mut c_void);

fn epoch() -> Instant {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    *EPOCH.get_or_init(Instant::now)
}

fn monotonic_ns() -> u64 {
    epoch().elapsed().as_nanos() as u64
}

struct Waker {
    func: WakeFn,
    ctx: usize,
    pending: AtomicBool,
    sent: AtomicU64,
}

impl Waker {
    fn wake(&self) {
        if !self.pending.swap(true, Ordering::AcqRel) {
            self.sent.fetch_add(1, Ordering::Relaxed);
            // SAFETY: the C++ side guarantees `func(ctx)` stays valid until
            // `shutdown()` returns, and the callback is thread-safe.
            unsafe { (self.func)(self.ctx as *mut c_void) }
        }
    }
}

struct Shared {
    queue: SegQueue<Event>,
    waker: Waker,
    emitted: AtomicU64,
}

impl Shared {
    fn push(&self, event: Event) {
        self.queue.push(event);
        self.emitted.fetch_add(1, Ordering::Relaxed);
        self.waker.wake();
    }
}

fn event(kind: u32, account: u32) -> Event {
    Event {
        kind,
        account,
        chat: String::new(),
        text: String::new(),
        payload: String::new(),
        ids: Vec::new(),
        value: 0,
        flag: false,
        emitted_ns: monotonic_ns(),
    }
}

impl account::EventSink for Shared {
    fn emit(&self, account: u32, e: account::Event) {
        use account::Event as A;
        let out = match e {
            A::Link(state) => {
                let mut ev = event(kind::LINK, account);
                let (name, payload) = match state {
                    LinkState::Starting => ("starting", String::new()),
                    LinkState::Qr(code) => ("qr", code),
                    LinkState::PairCode(code) => ("pair_code", code),
                    LinkState::Connecting => ("connecting", String::new()),
                    LinkState::Connected => ("connected", String::new()),
                    LinkState::Disconnected => ("disconnected", String::new()),
                    LinkState::LoggedOut => ("logged_out", String::new()),
                    LinkState::Failed(why) => ("failed", why),
                };
                ev.text = name.to_owned();
                ev.payload = payload;
                ev
            }
            A::ChatsChanged => event(kind::CHATS_CHANGED, account),
            A::MessagesChanged { chat, ids } => {
                let mut ev = event(kind::MESSAGES_CHANGED, account);
                ev.chat = chat;
                ev.ids = ids;
                ev
            }
            A::Typing { chat, sender, active } => {
                let mut ev = event(kind::TYPING, account);
                ev.chat = chat;
                ev.text = sender;
                ev.value = active as i64;
                ev
            }
            A::MediaProgress { chat, id, done, total } => {
                let mut ev = event(kind::MEDIA_PROGRESS, account);
                ev.chat = chat;
                ev.ids = vec![id];
                ev.payload = format!("{done}/{total}");
                ev
            }
            A::NumberChecked { query, jid } => {
                let mut ev = event(kind::NUMBER_CHECKED, account);
                ev.text = query;
                ev.chat = jid;
                ev
            }
            A::ChatInfo { chat, about, members, my_role, settings, me } => {
                // ids: member JIDs; payload: their roles, comma-separated;
                // value: settings bits, and our role + 1 from bit 8.
                let mut ev = event(kind::CHAT_INFO, account);
                ev.chat = chat;
                ev.text = about;
                ev.value = settings | ((my_role + 1) << 8);
                // payload: "roles;our JID".
                ev.payload = members.iter().map(|(_, r)| r.to_string()).collect::<Vec<_>>().join(",") + ";" + &me;
                ev.ids = members.into_iter().map(|(j, _)| j).collect();
                ev
            }
            A::OpenChat { chat } => {
                let mut ev = event(kind::OPEN_CHAT, account);
                ev.chat = chat;
                ev
            }
            A::FullPicture { jid, name } => {
                let mut ev = event(kind::FULL_PICTURE, account);
                ev.chat = jid;
                ev.text = name;
                ev
            }
            A::JoinRequests { chat, requests } => {
                // ids: the JIDs; payload: when each asked, comma-separated.
                let mut ev = event(kind::JOIN_REQUESTS, account);
                ev.chat = chat;
                ev.payload = requests.iter().map(|(_, at)| at.to_string()).collect::<Vec<_>>().join(",");
                ev.ids = requests.into_iter().map(|(j, _)| j).collect();
                ev
            }
            A::InviteLink { chat, link } => {
                let mut ev = event(kind::INVITE_LINK, account);
                ev.chat = chat;
                ev.text = link;
                ev
            }
            A::BlockedChanged => event(kind::BLOCKED_CHANGED, account),
            A::Profile { name, about, jid } => {
                let mut ev = event(kind::PROFILE, account);
                ev.chat = jid;
                ev.text = name;
                ev.payload = about;
                ev
            }
            A::Call { id, peer, state, video, muted, since, reason, media } => {
                // chat: peer; text: state; payload: reason; ids: [call id,
                // video bits: 1 our camera, 2 peer's video, 4 peer asks
                // for video]; flag: video; value: since, negative when muted.
                let mut ev = event(kind::CALL, account);
                ev.chat = peer;
                ev.text = state;
                ev.payload = reason;
                let bits = u8::from(media.camera) | (u8::from(media.peer) << 1) | (u8::from(media.requested) << 2);
                ev.ids = vec![id, bits.to_string()];
                ev.flag = video;
                ev.value = if muted { -since - 1 } else { since };
                ev
            }
            A::StickersChanged => event(kind::STICKERS_CHANGED, account),
            A::CallVideoFrame => event(kind::CALL_VIDEO_FRAME, account),
            A::ScheduledChanged { chat } => {
                let mut ev = event(kind::SCHEDULED_CHANGED, account);
                ev.chat = chat;
                ev
            }
            A::Privacy(settings) => {
                // ids: "category=value".
                let mut ev = event(kind::PRIVACY, account);
                ev.ids = settings.into_iter().map(|(c, v)| format!("{c}={v}")).collect();
                ev
            }
            A::GroupChanged { chat } => {
                let mut ev = event(kind::GROUP_CHANGED, account);
                ev.chat = chat;
                ev
            }
            A::PictureChanged { jid } => {
                let mut ev = event(kind::PICTURE, account);
                ev.chat = jid;
                ev
            }
            A::Incoming { chat, id } => {
                let mut ev = event(kind::INCOMING, account);
                ev.chat = chat;
                ev.ids = vec![id];
                ev
            }
            A::Presence { chat, online, last_seen } => {
                let mut ev = event(kind::PRESENCE, account);
                ev.chat = chat;
                ev.flag = online;
                ev.value = last_seen;
                ev
            }
            A::SyncProgress(p) => {
                let mut ev = event(kind::SYNC_PROGRESS, account);
                ev.value = p as i64;
                ev
            }
            A::Error(text) => {
                let mut ev = event(kind::ERROR, account);
                ev.text = text;
                ev
            }
        };
        self.push(out);
    }
}

pub struct Core {
    shared: Arc<Shared>,
    runtime: Option<tokio::runtime::Runtime>,
    account: Option<Account>,
    reader: Mutex<Option<Reader>>,
    media: Option<Arc<tz_core::media::MediaCache>>,
    open_dir: PathBuf,
}

unsafe fn core_start(wake_fn: usize, wake_ctx: usize) -> Box<Core> {
    epoch();
    // SAFETY: caller passes a valid `void (*)(void*)` as an integer.
    let func: WakeFn = unsafe { std::mem::transmute::<usize, WakeFn>(wake_fn) };
    let runtime = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(2)
        .thread_name("tz-core")
        .enable_all()
        .build()
        .expect("tokio runtime");
    Box::new(Core {
        shared: Arc::new(Shared {
            queue: SegQueue::new(),
            waker: Waker { func, ctx: wake_ctx, pending: AtomicBool::new(false), sent: AtomicU64::new(0) },
            emitted: AtomicU64::new(0),
        }),
        runtime: Some(runtime),
        account: None,
        reader: Mutex::new(None),
        media: None,
        open_dir: PathBuf::new(),
    })
}

fn message_dto(m: MessageRow, cache: Option<&tz_core::media::MediaCache>) -> MessageDto {
    let media = m.media.clone().unwrap_or_default();
    let has_media = m.media.is_some();
    MessageDto {
        seq: m.seq,
        id: m.id,
        sender: m.sender,
        sender_name: m.sender_name.unwrap_or_default(),
        from_me: m.from_me,
        ts: m.ts,
        kind: m.kind,
        text: m.text.unwrap_or_default(),
        status: m.status,
        edited: m.edited,
        forwarded: m.forwarded,
        reply_id: m.reply.as_ref().map(|r| r.id.clone()).unwrap_or_default(),
        reply_sender_name: m.reply.as_ref().and_then(|r| r.sender_name.clone()).unwrap_or_default(),
        reply_sender: m.reply.as_ref().and_then(|r| r.sender.clone()).unwrap_or_default(),
        reply_from_me: m.reply.as_ref().is_some_and(|r| r.from_me),
        reply_kind: m.reply.as_ref().map_or(0, |r| r.kind),
        reply_text: m.reply.and_then(|r| r.text).unwrap_or_default(),
        reactions: m
            .reactions
            .into_iter()
            .map(|r| ReactionDto { emoji: r.emoji, count: r.count, mine: r.mine })
            .collect(),
        media_kind: if has_media { media.kind } else { -1 },
        media_width: media.width,
        media_height: media.height,
        media_duration: media.duration_secs,
        media_size: media.size,
        media_mime: media.mime,
        media_file_name: media.file_name,
        media_thumbnail: media.thumbnail,
        media_waveform: media.waveform,
        played: m.played,
        album: m.album.clone().unwrap_or_default(),
        starred: m.starred,
        deleted: m.deleted,
        button_labels: m.buttons.iter().map(|b| b.label.clone()).collect(),
        button_kinds: m.buttons.iter().map(|b| b.kind).collect(),
        button_targets: m.buttons.iter().map(|b| b.target.clone()).collect(),
        has_poll: m.poll.is_some(),
        poll_options: m.poll.as_ref().map(|p| p.options.clone()).unwrap_or_default(),
        poll_counts: m.poll.as_ref().map(|p| p.counts.clone()).unwrap_or_default(),
        poll_mine: m.poll.as_ref().map(|p| p.mine.clone()).unwrap_or_default(),
        poll_voters: m.poll.as_ref().map_or(0, |p| p.voters),
        poll_multiple: m.poll.as_ref().is_some_and(|p| p.selectable != 1),
        has_preview: m.preview.is_some(),
        preview_url: m.preview.as_ref().map(|p| p.url.clone()).unwrap_or_default(),
        preview_title: m.preview.as_ref().map(|p| p.title.clone()).unwrap_or_default(),
        preview_description: m.preview.as_ref().map(|p| p.description.clone()).unwrap_or_default(),
        preview_thumbnail: m.preview.as_ref().map(|p| p.thumbnail.clone()).unwrap_or_default(),
        has_card: m.card.is_some(),
        card_title: m.card.as_ref().map(|c| c.title.clone()).unwrap_or_default(),
        card_subtitle: m.card.as_ref().map(|c| c.subtitle.clone()).unwrap_or_default(),
        card_latitude: m.card.as_ref().map_or(0., |c| c.latitude),
        card_longitude: m.card.as_ref().map_or(0., |c| c.longitude),
        card_phone: m.card.as_ref().map(|c| c.phone.clone()).unwrap_or_default(),
        card_thumbnail: m.card.as_ref().map(|c| c.thumbnail.clone()).unwrap_or_default(),
        media_cached: has_media && cache.is_some_and(|c| c.contains(&media.cache_name)),
        sound: m.sound.is_some(),
        sound_cached: m.sound.as_ref().is_some_and(|sound| cache.is_some_and(|c| c.contains(&sound.cache_name))),
    }
}

/// A safe file name for an opened copy: the document's own name when it has
/// one (sanitized), else the cache name plus an extension from the MIME type.
fn open_file_name(meta: &tz_core::media::MediaMeta) -> String {
    let clean: String = meta
        .file_name
        .chars()
        .filter(|c| !matches!(c, '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|') && !c.is_control())
        .collect();
    let clean = clean.trim().trim_start_matches('.');
    if !clean.is_empty() {
        return format!("{}-{clean}", &meta.cache_name[..8.min(meta.cache_name.len())]);
    }
    let ext = match meta.mime.split(';').next().unwrap_or("") {
        "image/jpeg" => "jpg",
        "image/png" => "png",
        "image/webp" => "webp",
        "image/gif" => "gif",
        "video/mp4" => "mp4",
        "audio/ogg" => "ogg",
        "audio/mpeg" => "mp3",
        "audio/mp4" => "m4a",
        "application/pdf" => "pdf",
        _ => "bin",
    };
    format!("{}.{ext}", meta.cache_name)
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

/// Core log: `<data>/logs/core.log`, the previous run's kept once it grows
/// past `LOG_ROTATE_BYTES`. Same filter as tz-cli (overridable with
/// `RUST_LOG`). The core logs counts, states and errors, never message text.
const LOG_ROTATE_BYTES: u64 = 4 * 1024 * 1024;

fn init_logging(data_dir: &std::path::Path) {
    static INIT: OnceLock<()> = OnceLock::new();
    INIT.get_or_init(|| {
        let dir = data_dir.join("logs");
        let path = dir.join("core.log");
        let result = (|| -> std::io::Result<std::fs::File> {
            std::fs::create_dir_all(&dir)?;
            if std::fs::metadata(&path).map(|m| m.len() > LOG_ROTATE_BYTES).unwrap_or(false) {
                std::fs::rename(&path, dir.join("core.old.log"))?;
            }
            std::fs::OpenOptions::new().create(true).append(true).open(&path)
        })();
        match result {
            Ok(file) => {
                let _ = env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("warn,tz_core=info,tz_ffi=info"))
                    .target(env_logger::Target::Pipe(Box::new(file)))
                    .try_init();
                log::info!("Telezap core {} starting", env!("CARGO_PKG_VERSION"));
            }
            Err(e) => eprintln!("core log unavailable at {}: {e}", path.display()),
        }
    });
}

impl Core {
    fn open_account(&mut self, data_dir: &str, device_name: &str, offline: bool) -> anyhow::Result<()> {
        anyhow::ensure!(self.account.is_none(), "account already open");
        init_logging(std::path::Path::new(data_dir));
        let runtime = self.runtime.as_ref().ok_or_else(|| anyhow::anyhow!("core is shut down"))?;
        let dirs = account::account_dirs(&PathBuf::from(data_dir), 1);
        if account::wipe_if_logged_out(&dirs).context("removing the logged-out account")? {
            log::info!("logged-out account data removed");
        }
        let key = tz_core::keystore::archive_key("1", &dirs.archive_db())?;
        let account = Account::start(
            runtime.handle().clone(),
            AccountConfig { id: 1, dirs, device_name: device_name.to_owned(), offline },
            key,
            self.shared.clone(),
        )?;
        *self.reader.lock().unwrap() = Some(account.reader()?);
        self.media = Some(account.media());
        // Plaintext copies opened in other apps are not kept between runs.
        self.open_dir = tz_core::media::open_dir(&PathBuf::from(data_dir));
        let _ = std::fs::remove_dir_all(&self.open_dir);
        self.account = Some(account);
        Ok(())
    }

    fn with_reader<T>(&self, f: impl FnOnce(&Reader) -> anyhow::Result<T>) -> anyhow::Result<T> {
        let guard = self.reader.lock().unwrap();
        let reader = guard.as_ref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        f(reader)
    }

    fn command(&self, command: Command) {
        if let Some(account) = &self.account {
            account.send(command);
        }
    }

    fn poll_events(&self, max: usize) -> Vec<Event> {
        // Clear before draining: an event pushed during the drain re-arms the
        // wake, so nothing can be stranded in the queue.
        self.shared.waker.pending.store(false, Ordering::Release);
        let mut out = Vec::with_capacity(max.min(self.shared.queue.len()));
        while out.len() < max {
            match self.shared.queue.pop() {
                Some(e) => out.push(e),
                None => break,
            }
        }
        if !self.shared.queue.is_empty() {
            self.shared.waker.wake();
        }
        out
    }

    fn archive_summary(&self) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| {
            let (count, unread) = r.archive_summary()?;
            Ok(vec![count, unread])
        })
    }

    #[allow(clippy::too_many_arguments)]
    fn send_media(
        &self,
        chat: &str,
        kind: i64,
        bytes: &[u8],
        file_name: &str,
        mime: &str,
        width: u32,
        height: u32,
        thumbnail: &[u8],
        duration_secs: u32,
        waveform: &[u8],
        caption: &str,
        reply_to: &str,
    ) {
        self.command(Command::SendMedia(Box::new(account::OutgoingMedia {
            chat: chat.to_owned(),
            kind,
            bytes: bytes.to_vec(),
            file_name: file_name.to_owned(),
            mime: mime.to_owned(),
            width,
            height,
            thumbnail: thumbnail.to_vec(),
            duration_secs,
            waveform: waveform.to_vec(),
            album: None,
            caption: caption.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
        })));
    }

    fn search_in_chat(&self, chat: &str, query: &str, limit: i64) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.search_in_chat(chat, query, limit)?.into_iter().map(|h| h.id).collect()))
    }

    fn search_messages(&self, query: &str, limit: i64) -> anyhow::Result<Vec<SearchHitDto>> {
        self.with_reader(|r| {
            Ok(r.search_messages(query, limit)?
                .into_iter()
                .map(|h| SearchHitDto {
                    chat: h.chat,
                    chat_title: h.chat_title.unwrap_or_default(),
                    id: h.id,
                    seq: h.seq,
                    ts: h.ts,
                    from_me: h.from_me,
                    sender: h.sender,
                    sender_name: h.sender_name.unwrap_or_default(),
                    text: h.text,
                })
                .collect())
        })
    }

    fn fetch_chat_info(&self, chat: &str) {
        self.command(Command::FetchChatInfo { chat: chat.to_owned() });
    }

    fn create_group(&self, name: &str, members: Vec<String>) {
        self.group(String::new(), account::GroupOp::Create { name: name.trim().to_owned(), members });
    }

    fn set_group_subject(&self, chat: &str, subject: &str) {
        self.group(chat.to_owned(), account::GroupOp::Subject(subject.trim().to_owned()));
    }

    fn set_group_description(&self, chat: &str, text: &str) {
        self.group(chat.to_owned(), account::GroupOp::Description(text.trim().to_owned()));
    }

    fn change_group_members(&self, chat: &str, members: Vec<String>, change: u32) {
        use account::MemberChange as M;
        let change = match change {
            0 => M::Add,
            1 => M::Remove,
            2 => M::Promote,
            _ => M::Demote,
        };
        self.group(chat.to_owned(), account::GroupOp::Members { members, change });
    }

    fn set_group_setting(&self, chat: &str, setting: i64, on: bool) {
        self.group(chat.to_owned(), account::GroupOp::Setting { setting, on });
    }

    fn join_requests(&self, chat: &str) {
        self.group(chat.to_owned(), account::GroupOp::Requests);
    }

    fn answer_join_requests(&self, chat: &str, members: Vec<String>, approve: bool) {
        self.group(chat.to_owned(), account::GroupOp::AnswerRequests { members, approve });
    }

    fn group_invite_link(&self, chat: &str, reset: bool) {
        self.group(chat.to_owned(), account::GroupOp::Invite { reset });
    }

    fn leave_group(&self, chat: &str) {
        self.group(chat.to_owned(), account::GroupOp::Leave);
    }

    fn join_group(&self, link: &str) {
        self.group(String::new(), account::GroupOp::Join(link.trim().to_owned()));
    }

    fn set_group_photo(&self, chat: &str, jpeg: &[u8]) {
        self.group(chat.to_owned(), account::GroupOp::Photo(jpeg.to_vec()));
    }

    fn fetch_profile(&self) {
        self.command(Command::FetchProfile);
    }

    fn set_profile_name(&self, name: &str) {
        self.command(Command::SetProfileName(name.to_owned()));
    }

    fn set_about(&self, text: &str) {
        self.command(Command::SetAbout(text.to_owned()));
    }

    fn set_profile_photo(&self, jpeg: &[u8]) {
        self.command(Command::SetProfilePhoto(jpeg.to_vec()));
    }

    fn fetch_privacy(&self) {
        self.command(Command::FetchPrivacy);
    }

    fn set_privacy(&self, category: &str, value: &str) {
        self.command(Command::SetPrivacy { category: category.to_owned(), value: value.to_owned() });
    }

    fn set_default_timer(&self, secs: u32) {
        self.command(Command::SetDefaultTimer(secs));
    }

    fn logout(&self) {
        self.command(Command::Logout);
    }

    fn start_call(&self, peer: &str, video: bool) {
        self.command(Command::StartCall { peer: peer.to_owned(), video });
    }

    fn accept_call(&self) {
        self.command(Command::AcceptCall);
    }

    fn reject_call(&self) {
        self.command(Command::RejectCall);
    }

    fn end_call(&self) {
        self.command(Command::EndCall);
    }

    fn set_call_muted(&self, muted: bool) {
        self.command(Command::MuteCall(muted));
    }

    fn set_call_video(&self, on: bool) {
        self.command(Command::SetCallVideo(on));
    }

    fn push_camera_frame(&self, width: u32, height: u32, rgba: &[u8]) {
        if let Some(account) = &self.account {
            account.video().push_camera(tz_core::video::Frame {
                width,
                height,
                orientation: 0,
                rgba: rgba.to_vec(),
            });
        }
    }

    fn edit_history(&self, chat: &str, id: &str) -> Vec<String> {
        self.with_reader(|r| r.edit_history(chat, id))
            .unwrap_or_default()
            .into_iter()
            .map(|(ts, text)| format!("{ts}\t{text}"))
            .collect()
    }

    fn set_private_group_reads(&self, on: bool) {
        self.command(Command::SetPrivateGroupReads(on));
    }

    fn set_keep_deleted(&self, mode: u8) {
        self.command(Command::SetKeepDeleted(mode));
    }

    fn mentions_me(&self, chat: &str, id: &str) -> bool {
        self.with_reader(|r| r.mentions_me(chat, id)).unwrap_or(false)
    }

    fn take_call_video_frame(&self) -> ffi::VideoFrameDto {
        let frame = self.account.as_ref().and_then(|a| a.video().take_remote());
        match frame {
            Some(f) => ffi::VideoFrameDto { width: f.width, height: f.height, orientation: f.orientation, rgba: f.rgba },
            None => ffi::VideoFrameDto { width: 0, height: 0, orientation: 0, rgba: Vec::new() },
        }
    }

    fn set_blocked(&self, jid: &str, blocked: bool) {
        self.command(Command::Block { jid: jid.to_owned(), blocked });
    }

    fn shared_counts(&self, chat: &str) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| Ok(r.shared_counts(chat)?.to_vec()))
    }

    fn shared_media(&self, chat: &str, category: u32, offset: i64, limit: i64) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.shared_media(chat, category as usize, offset, limit)?))
    }

    fn common_groups(&self, jid: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.common_groups(jid)?))
    }

    fn blocklist(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.blocklist()?))
    }

    fn group_state(&self, chat: &str) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| Ok(r.group_state(chat)?.map(|(s, m)| vec![s, m]).unwrap_or_default()))
    }

    fn group(&self, chat: String, op: account::GroupOp) {
        self.command(Command::Group { chat, op });
    }

    fn fetch_picture(&self, jid: &str) {
        self.command(Command::FetchPicture { jid: jid.to_owned() });
    }

    fn picture_bytes(&self, jid: &str) -> Vec<u8> {
        let Some(cache) = self.media.as_deref() else { return Vec::new() };
        self.with_reader(|r| r.picture_name(jid))
            .ok()
            .flatten()
            .and_then(|name| cache.get(&name).ok().flatten())
            .unwrap_or_default()
    }

    fn contacts(&self) -> anyhow::Result<Vec<ContactDto>> {
        self.with_reader(|r| {
            Ok(r.contacts()?.into_iter().map(|(jid, name)| ContactDto { jid, name }).collect())
        })
    }

    fn cancel_transfer(&self, chat: &str, id: &str) {
        self.command(Command::CancelTransfer { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn schedule_message(
        &self,
        chat: &str,
        at: i64,
        text: &str,
        reply_to: &str,
        mentions: Vec<String>,
        files: Vec<OutgoingMediaDto>,
    ) {
        let files = files
            .into_iter()
            .map(|m| account::OutgoingMedia {
                chat: chat.to_owned(),
                kind: m.kind,
                bytes: m.bytes,
                file_name: m.file_name,
                mime: m.mime,
                width: m.width,
                height: m.height,
                thumbnail: m.thumbnail,
                duration_secs: m.duration_secs,
                waveform: Vec::new(),
                album: None,
                caption: m.caption,
                reply_to: None,
            })
            .collect();
        self.command(Command::Schedule {
            chat: chat.to_owned(),
            at,
            text: text.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
            mentions: mentions.chunks_exact(2).map(|p| (p[0].clone(), p[1].clone())).collect(),
            files,
        });
    }

    fn scheduled(&self, chat: &str) -> anyhow::Result<Vec<ffi::ScheduledDto>> {
        self.with_reader(|r| {
            Ok(r.scheduled(chat)?
                .into_iter()
                .map(|(sid, at, text, kind, files)| ffi::ScheduledDto { sid, at, text, kind, files })
                .collect())
        })
    }

    fn media_usage(&self) -> Vec<i64> {
        let (files, bytes) = self.account.as_ref().map_or((0, 0), |a| a.media().usage());
        vec![files as i64, bytes as i64]
    }

    fn clean_media(&self, days: u32) -> Vec<i64> {
        let Some(account) = &self.account else { return vec![0, 0] };
        let Ok(keep) = self.with_reader(|r| r.media_to_keep()) else { return vec![0, 0] };
        let before = (days > 0).then(|| {
            std::time::SystemTime::now() - std::time::Duration::from_secs(u64::from(days) * 86_400)
        });
        let (files, bytes) = account.media().sweep(before, &keep);
        log::info!("media cleanup: {files} files");
        vec![files as i64, bytes as i64]
    }

    fn cancel_scheduled(&self, sid: i64) {
        self.command(Command::CancelScheduled(sid));
    }

    fn send_scheduled_now(&self, sid: i64) {
        self.command(Command::SendScheduledNow(sid));
    }

    fn send_album(&self, chat: &str, items: Vec<OutgoingMediaDto>, reply_to: &str) {
        let items = items
            .into_iter()
            .map(|m| account::OutgoingMedia {
                chat: chat.to_owned(),
                kind: m.kind,
                bytes: m.bytes,
                file_name: m.file_name,
                mime: m.mime,
                width: m.width,
                height: m.height,
                thumbnail: m.thumbnail,
                duration_secs: m.duration_secs,
                waveform: Vec::new(),
                album: None,
                caption: m.caption,
                reply_to: None,
            })
            .collect();
        self.command(Command::SendAlbum {
            chat: chat.to_owned(),
            items,
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
        });
    }

    fn set_ephemeral(&self, chat: &str, secs: u32) {
        self.command(Command::SetEphemeral { chat: chat.to_owned(), secs });
    }

    fn set_recording(&self, chat: &str, recording: bool) {
        self.command(Command::SetRecording { chat: chat.to_owned(), recording });
    }

    fn mark_played(&self, chat: &str, id: &str) {
        self.command(Command::MarkPlayed { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn retry(&self, chat: &str, id: &str) {
        self.command(Command::Retry { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn set_draft(&self, chat: &str, text: &str, reply_to: &str) {
        self.command(Command::SetDraft {
            chat: chat.to_owned(),
            text: text.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
        });
    }

    fn pair_with_code(&self, phone: &str) {
        self.command(Command::PairWithCode { phone: phone.to_owned() });
    }

    fn send_contact(&self, chat: &str, jid: &str, name: &str) {
        self.command(Command::SendContact { chat: chat.to_owned(), jid: jid.to_owned(), name: name.to_owned() });
    }

    fn send_location(&self, chat: &str, latitude: f64, longitude: f64, name: &str, address: &str) {
        self.command(Command::SendLocation {
            chat: chat.to_owned(),
            latitude,
            longitude,
            name: name.to_owned(),
            address: address.to_owned(),
        });
    }

    fn button_reply(&self, chat: &str, id: &str, index: u32, row: i32) {
        self.command(Command::ButtonReply {
            chat: chat.to_owned(),
            id: id.to_owned(),
            index: index as usize,
            row: usize::try_from(row).ok(),
        });
    }

    fn list_rows(&self, chat: &str, id: &str, index: u32) -> Vec<String> {
        self.with_reader(|r| r.message_raw(chat, id))
            .ok()
            .flatten()
            .map(|raw| tz_core::content::list_rows(&raw, index as usize))
            .unwrap_or_default()
            .into_iter()
            .map(|r| format!("{}\t{}\t{}", r.section.replace('\t', " "), r.title.replace('\t', " "), r.description.replace('\t', " ")))
            .collect()
    }

    fn poll_vote(&self, chat: &str, id: &str, options: Vec<String>) {
        self.command(Command::PollVote { chat: chat.to_owned(), id: id.to_owned(), options });
    }

    fn create_poll(&self, chat: &str, name: &str, options: Vec<String>, multiple: bool) {
        self.command(Command::CreatePoll { chat: chat.to_owned(), name: name.to_owned(), options, multiple });
    }

    fn mark_unread(&self, chat: &str, unread: bool) {
        self.command(Command::MarkUnread { chat: chat.to_owned(), unread });
    }

    fn clear_chat(&self, chat: &str) {
        self.command(Command::ClearChat { chat: chat.to_owned() });
    }

    fn delete_chat(&self, chat: &str) {
        self.command(Command::DeleteChat { chat: chat.to_owned() });
    }

    fn pin_message(&self, chat: &str, id: &str, secs: u32) {
        self.command(Command::PinMessage { chat: chat.to_owned(), id: id.to_owned(), secs });
    }

    fn pinned_messages(&self, chat: &str) -> anyhow::Result<Vec<MessageDto>> {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs() as i64;
        let ids = self.with_reader(|r| r.pins(chat, now))?;
        if ids.is_empty() {
            return Ok(Vec::new());
        }
        let cache = self.media.as_deref();
        let rows = self.with_reader(|r| r.messages_by_id(chat, &ids))?;
        // Keep the pins' order (newest first).
        let mut out: Vec<MessageDto> = Vec::new();
        for id in &ids {
            if let Some(row) = rows.iter().find(|m| &m.id == id) {
                out.push(message_dto(row.clone(), cache));
            }
        }
        Ok(out)
    }

    fn star(&self, chat: &str, id: &str, starred: bool) {
        self.command(Command::Star { chat: chat.to_owned(), id: id.to_owned(), starred });
    }

    fn starred_messages(&self, limit: i64) -> anyhow::Result<Vec<SearchHitDto>> {
        self.with_reader(|r| {
            Ok(r.starred_messages(limit)?
                .into_iter()
                .map(|h| SearchHitDto {
                    chat: h.chat,
                    chat_title: h.chat_title.unwrap_or_default(),
                    id: h.id,
                    seq: h.seq,
                    ts: h.ts,
                    from_me: h.from_me,
                    sender: h.sender,
                    sender_name: h.sender_name.unwrap_or_default(),
                    text: h.text,
                })
                .collect())
        })
    }

    fn message_receipts(&self, chat: &str, id: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.receipts(chat, id)?
                .into_iter()
                .flat_map(|(who, d, rd, p)| [who, d.to_string(), rd.to_string(), p.to_string()])
                .collect())
        })
    }

    fn reactors(&self, chat: &str, id: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.reactors(chat, id)?
                .into_iter()
                .flat_map(|(sender, emoji, me)| [sender, emoji, if me { "1".into() } else { "0".into() }])
                .collect())
        })
    }

    fn chat_media_ids(&self, chat: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| r.chat_media_ids(chat))
    }

    fn draft(&self, chat: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.draft(chat)?.map(|(text, reply)| vec![text, reply.unwrap_or_default()]).unwrap_or_default())
        })
    }

    fn check_number(&self, phone: &str) {
        self.command(Command::CheckNumber { phone: phone.to_owned() });
    }

    fn recent_stickers(&self) -> anyhow::Result<Vec<StickerDto>> {
        let cache = self.media.as_deref();
        self.with_reader(|r| {
            Ok(r.recent_stickers(60, 2000)?
                .into_iter()
                .map(|(chat, id, name)| StickerDto {
                    cached: cache.is_some_and(|c| c.contains(&name)),
                    chat,
                    id,
                    favorite: false,
                })
                .collect())
        })
    }

    fn received_stickers(&self) -> anyhow::Result<Vec<StickerDto>> {
        let cache = self.media.as_deref();
        self.with_reader(|r| {
            Ok(r.received_stickers(120, 4000)?
                .into_iter()
                .map(|(chat, id, name)| StickerDto {
                    cached: cache.is_some_and(|c| c.contains(&name)),
                    chat,
                    id,
                    favorite: false,
                })
                .collect())
        })
    }

    fn set_favorite_sticker(&self, chat: &str, id: &str, favorite: bool) {
        self.command(Command::FavoriteSticker { chat: chat.to_owned(), id: id.to_owned(), favorite });
    }

    fn sticker_sound_path(&self, chat: &str, id: &str) -> String {
        let Some(cache) = self.media.as_deref() else { return String::new() };
        let result: anyhow::Result<String> = (|| {
            let Some(raw) = self.with_reader(|r| r.message_raw(chat, id))? else { return Ok(String::new()) };
            let Some(audio) = tz_core::content::sticker_audio_raw(&raw) else { return Ok(String::new()) };
            let Some(meta) = tz_core::media::meta(&audio, chat, &format!("{id}#audio")) else { return Ok(String::new()) };
            let Some(bytes) = cache.get(&meta.cache_name)? else { return Ok(String::new()) };
            std::fs::create_dir_all(&self.open_dir)?;
            let path = self.open_dir.join(open_file_name(&meta));
            std::fs::write(&path, bytes)?;
            Ok(path.to_string_lossy().into_owned())
        })();
        result.unwrap_or_default()
    }

    fn set_local_pin(&self, chat: &str, pinned: bool) {
        self.command(Command::LocalPin { chat: chat.to_owned(), pinned });
    }

    fn sync_with_phone(&self) {
        self.command(Command::SyncWithPhone);
    }

    fn fetch_full_picture(&self, jid: &str) {
        self.command(Command::FetchFullPicture { jid: jid.to_owned() });
    }

    fn cached_file(&self, name: &str) -> Vec<u8> {
        self.media
            .as_deref()
            .and_then(|c| c.get(name).ok().flatten())
            .unwrap_or_default()
    }

    fn sticker_is_favorite(&self, chat: &str, id: &str) -> bool {
        if chat == account::FAVORITE_STICKERS {
            return true;
        }
        self.with_reader(|r| {
            let Some(raw) = r.message_raw(chat, id)? else { return Ok(false) };
            let Some(meta) = tz_core::media::meta(&raw, chat, id) else { return Ok(false) };
            Ok(r.favorite_sticker(&meta.cache_name)?.is_some())
        })
        .unwrap_or(false)
    }

    fn favorite_stickers(&self) -> anyhow::Result<Vec<StickerDto>> {
        let cache = self.media.as_deref();
        self.with_reader(|r| {
            Ok(r.favorite_stickers()?
                .into_iter()
                .filter_map(|(hash, _, gone)| {
                    let cached = cache.is_some_and(|c| c.contains(&hash));
                    // A file gone from the server shows again once a chat
                    // brings it (it is cached then).
                    (cached || !gone).then(|| StickerDto {
                        cached,
                        chat: account::FAVORITE_STICKERS.to_owned(),
                        id: hash,
                        favorite: true,
                    })
                })
                .collect())
        })
    }

    fn send_sticker(&self, chat: &str, from_chat: &str, from_id: &str, reply_to: &str) {
        self.command(Command::SendSticker {
            chat: chat.to_owned(),
            from_chat: from_chat.to_owned(),
            from_id: from_id.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
        });
    }

    fn download_media(&self, chat: &str, id: &str) {
        if chat == account::FAVORITE_STICKERS {
            self.command(Command::DownloadFavorite { hash: id.to_owned() });
        } else {
            self.command(Command::Download { chat: chat.to_owned(), id: id.to_owned() });
        }
    }

    fn cached_media(&self, chat: &str, id: &str) -> anyhow::Result<Option<(tz_core::media::MediaMeta, Vec<u8>)>> {
        let Some(cache) = self.media.as_deref() else { return Ok(None) };
        if chat == account::FAVORITE_STICKERS {
            let Some(raw) = self.with_reader(|r| r.favorite_sticker(id))? else { return Ok(None) };
            let Some(meta) = tz_core::media::meta(&raw, chat, id) else { return Ok(None) };
            return Ok(cache.get(&meta.cache_name)?.map(|bytes| (meta, bytes)));
        }
        let rows = self.with_reader(|r| r.messages_by_id(chat, &[id.to_owned()]))?;
        let Some(meta) = rows.into_iter().next().and_then(|m| m.media) else { return Ok(None) };
        Ok(cache.get(&meta.cache_name)?.map(|bytes| (meta, bytes)))
    }

    fn open_media_stream(&self, chat: &str, id: &str) -> anyhow::Result<Box<MediaStream>> {
        let cache = self.media.as_deref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        let rows = self.with_reader(|r| r.messages_by_id(chat, &[id.to_owned()]))?;
        let meta = rows.into_iter().next().and_then(|m| m.media).ok_or_else(|| anyhow::anyhow!("no media"))?;
        let reader = cache.open(&meta.cache_name)?.ok_or_else(|| anyhow::anyhow!("not downloaded"))?;
        Ok(Box::new(MediaStream { reader }))
    }

    fn media_bytes(&self, chat: &str, id: &str) -> anyhow::Result<Vec<u8>> {
        Ok(self.cached_media(chat, id)?.map(|(_, bytes)| bytes).unwrap_or_default())
    }

    fn open_media(&self, chat: &str, id: &str) -> anyhow::Result<String> {
        let Some((meta, bytes)) = self.cached_media(chat, id)? else { return Ok(String::new()) };
        std::fs::create_dir_all(&self.open_dir)?;
        let name = open_file_name(&meta);
        let path = self.open_dir.join(&name);
        std::fs::write(&path, bytes)?;
        Ok(path.to_string_lossy().into_owned())
    }

    fn forward(&self, chat: &str, id: &str, to: Vec<String>) {
        self.command(Command::Forward { chat: chat.to_owned(), id: id.to_owned(), to });
    }

    fn set_pinned(&self, chat: &str, pinned: bool) {
        self.command(Command::Pin { chat: chat.to_owned(), pinned });
    }

    fn set_muted(&self, chat: &str, until: i64) {
        self.command(Command::Mute { chat: chat.to_owned(), until });
    }

    fn set_local_muted(&self, chat: &str, until: i64) {
        self.command(Command::MuteLocally { chat: chat.to_owned(), until });
    }

    fn set_archived(&self, chat: &str, archived: bool) {
        self.command(Command::Archive { chat: chat.to_owned(), archived });
    }

    fn chat_list(&self, archived: bool, offset: i64, limit: i64) -> anyhow::Result<Vec<ChatDto>> {
        let now = now_secs();
        self.with_reader(|r| {
            Ok(r.chat_list(archived, offset, limit)?
                .into_iter()
                .map(|c| {
                    let mutes = tz_core::store::ChatMutes {
                        synced_until: c.chat.muted_until,
                        local_until: c.local_muted_until,
                    };
                    ChatDto {
                        title: c.title.unwrap_or_default(),
                        kind: c.chat.kind,
                        last_ts: c.chat.last_ts,
                        unread: c.chat.unread,
                        pinned: c.chat.pinned != 0,
                        muted: mutes.is_muted(now),
                        muted_until: mutes.effective_until(),
                        synced_muted_until: mutes.synced_until,
                        local_muted_until: mutes.local_until,
                        last_text: c.last_text.unwrap_or_default(),
                        last_kind: c.last_kind,
                        last_from_me: c.last_from_me,
                        last_status: c.last_status,
                        last_sender: c.last_sender_name.unwrap_or_default(),
                        draft: c.draft.unwrap_or_default(),
                        ephemeral: c.ephemeral,
                        marked_unread: c.marked_unread,
                        local_pinned: c.local_pinned,
                        verified: c.verified,
                        id: c.chat.id,
                    }
                })
                .collect())
        })
    }

    fn chat_muted(&self, chat: &str) -> anyhow::Result<bool> {
        self.with_reader(|r| Ok(r.chat_mutes(chat)?.is_muted(now_secs())))
    }

    fn next_mute_expiry(&self) -> anyhow::Result<i64> {
        self.with_reader(|r| Ok(r.next_mute_expiry(now_secs())?.unwrap_or_default()))
    }

    fn chat_title(&self, chat: &str) -> anyhow::Result<String> {
        self.with_reader(|r| Ok(r.chat_title(chat)?.unwrap_or_default()))
    }

    fn messages_before(&self, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, limit: i64) -> anyhow::Result<Vec<MessageDto>> {
        let anchor = has_anchor.then_some(Anchor { ts: anchor_ts, seq: anchor_seq });
        self.with_reader(|r| Ok(r.messages_before(chat, anchor, limit)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn messages_after(&self, chat: &str, anchor_ts: i64, anchor_seq: i64, limit: i64) -> anyhow::Result<Vec<MessageDto>> {
        let anchor = Anchor { ts: anchor_ts, seq: anchor_seq };
        self.with_reader(|r| Ok(r.messages_after(chat, anchor, limit)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn messages_by_id(&self, chat: &str, ids: Vec<String>) -> anyhow::Result<Vec<MessageDto>> {
        self.with_reader(|r| Ok(r.messages_by_id(chat, &ids)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    #[allow(clippy::too_many_arguments)]
    fn send_text(
        &self,
        chat: &str,
        text: &str,
        reply_to: &str,
        mentions: Vec<String>,
        preview_url: &str,
        preview_title: &str,
        preview_description: &str,
        preview_thumbnail: &[u8],
    ) {
        self.command(Command::SendText {
            chat: chat.to_owned(),
            text: text.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
            mentions: mentions.chunks_exact(2).map(|p| (p[0].clone(), p[1].clone())).collect(),
            preview: (!preview_url.is_empty()).then(|| tz_core::content::LinkPreview {
                url: preview_url.to_owned(),
                title: preview_title.to_owned(),
                description: preview_description.to_owned(),
                thumbnail: preview_thumbnail.to_vec(),
            }),
        });
    }

    fn edit_message(&self, chat: &str, id: &str, text: &str) {
        self.command(Command::Edit { chat: chat.to_owned(), id: id.to_owned(), text: text.to_owned() });
    }

    fn revoke_message(&self, chat: &str, id: &str) {
        self.command(Command::Revoke { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn delete_for_me(&self, chat: &str, id: &str) {
        self.command(Command::DeleteForMe { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn react(&self, chat: &str, id: &str, emoji: &str) {
        self.command(Command::React { chat: chat.to_owned(), id: id.to_owned(), emoji: emoji.to_owned() });
    }

    fn mark_read(&self, chat: &str) {
        self.command(Command::MarkRead { chat: chat.to_owned() });
    }

    fn set_composing(&self, chat: &str, composing: bool) {
        self.command(Command::SetComposing { chat: chat.to_owned(), composing });
    }

    fn load_older(&self, chat: &str) {
        self.command(Command::LoadOlder { chat: chat.to_owned() });
    }

    fn set_active(&self, active: bool) {
        self.command(Command::SetActive(active));
    }

    fn watch_presence(&self, chat: &str) {
        self.command(Command::WatchPresence { chat: chat.to_owned() });
    }

    fn stress(&self, count: u64, per_second: u64) {
        let shared = self.shared.clone();
        let Some(rt) = self.runtime.as_ref() else { return };
        rt.spawn(async move {
            let period = Duration::from_nanos(1_000_000_000 / per_second.max(1));
            let mut tick = tokio::time::interval(period);
            tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Burst);
            for i in 0..count {
                tick.tick().await;
                let mut ev = event(kind::STRESS, 0);
                ev.chat = "e3@s.whatsapp.net".to_owned();
                ev.ids = vec![format!("E3-{i}")];
                shared.push(ev);
            }
        });
    }

    fn events_emitted(&self) -> u64 {
        self.shared.emitted.load(Ordering::Relaxed)
    }

    fn wakes_sent(&self) -> u64 {
        self.shared.waker.sent.load(Ordering::Relaxed)
    }

    fn shutdown(&mut self) {
        *self.reader.lock().unwrap() = None;
        if let Some(mut account) = self.account.take() {
            account.shutdown();
        }
        if let Some(rt) = self.runtime.take() {
            rt.shutdown_timeout(Duration::from_secs(3));
        }
    }
}

impl Drop for Core {
    fn drop(&mut self) {
        self.shutdown();
    }
}
