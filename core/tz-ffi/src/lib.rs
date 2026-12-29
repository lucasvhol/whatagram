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

mod files;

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

    #[derive(Debug, Clone, Default)]
    struct ReleaseUpdateDto {
        tag: String,
        setup_name: String,
        setup_url: String,
        checksums_url: String,
        notes: String,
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
        /// In the archive folder.
        archived: bool,
        /// Someone's reaction to a message of ours, newer than the last
        /// message (empty: none), and that message.
        reaction_emoji: String,
        reaction_sender: String,
        reaction_kind: i64,
        reaction_text: String,
    }

    #[derive(Debug, Clone)]
    struct MessageDto {
        seq: i64,
        id: String,
        sender: String,
        sender_name: String,
        sender_saved: bool,
        chat: String,
        status_background: u32,
        status_text_color: u32,
        status_font: i32,
        from_me: bool,
        ts: i64,
        expires_at: i64,
        /// A disappearing message someone kept.
        kept: bool,
        kind: i64,
        text: String,
        status: i64,
        edited: bool,
        forwarded: bool,
        /// Forwarded 5 times or more ("Forwarded many times").
        forwarded_many: bool,
        /// The channel a forwarded channel post came from.
        forwarded_from: String,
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
        revoked_by: String,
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
        media_gif: bool,
        /// The phone no longer has the file: don't fetch it by itself.
        media_unavailable: bool,
        /// Our own view-once photo or video, still on this computer: no
        /// media here, own_view_once() has it for the viewer.
        own_view_once: bool,
        /// A sharper server thumbnail exists and is not fetched yet.
        media_thumb_wanted: bool,
    }

    #[derive(Debug, Clone)]
    struct SharedPageDto {
        ids: Vec<String>,
        has_more: bool,
        next_ts: i64,
        next_seq: i64,
    }

    struct SharedItemDto {
        id: String,
        ts: i64,
        seq: i64,
        kind: i64,
        from_me: bool,
        sender: String,
        sender_name: String,
        text: String,
        link_title: String,
        link_url: String,
        link_description: String,
        can_export: bool,
        media_kind: i64,
        media_size: u64,
        media_mime: String,
        media_file_name: String,
        media_duration: u32,
        media_thumbnail: Vec<u8>,
        media_cached: bool,
        media_gif: bool,
        media_unavailable: bool,
        media_thumb_wanted: bool,
        cached_thumbnail: String,
    }

    #[derive(Debug, Clone)]
    struct SharedMonthDto {
        year: i32,
        month: u32,
        count: i64,
        anchor_ts: i64,
        anchor_seq: i64,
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
        /// Of the caption, as in send_text.
        mentions: Vec<String>,
    }

    #[derive(Debug, Clone)]
    /// A picture of the peer's call video (empty `rgba`: none waiting).
    struct VideoFrameDto {
        width: u32,
        height: u32,
        /// Quarter turns clockwise to show it upright.
        orientation: u8,
        rgba: Vec<u8>,
        /// Group calls: who sent it (empty on a 1:1 call).
        sender: String,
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
        /// The newest reactors (at most 3), for the pill's userpics.
        senders: Vec<String>,
    }

    struct StorageCategoryDto {
        category: i32,
        files: i64,
        bytes: i64,
        clearable_files: i64,
        clearable_bytes: i64,
    }

    extern "Rust" {
        /// Random-access reads of a cached file, decrypted chunk by chunk
        /// (video and audio playback without loading the whole file).
        type MediaStream;
        fn size(self: &MediaStream) -> u64;
        /// Whether the byte at `offset` is here (a file still downloading);
        /// an error: it never will be.
        fn ready(self: &mut MediaStream, offset: u64) -> Result<bool>;
        fn read_at(self: &mut MediaStream, offset: u64, max: usize) -> Result<Vec<u8>>;
        type Core;

        /// Starts the core. `wake_fn(wake_ctx)` is called from a core thread
        /// whenever events become available after a drain.
        unsafe fn core_start(wake_fn: usize, wake_ctx: usize) -> Box<Core>;
        /// Links/opens account 1 under `data_dir` (PoC: single account).
        /// Opens account `id` (1..=3) of the data folder.
        fn open_account(self: &mut Core, data_dir: &str, device_name: &str, offline: bool, id: u32) -> Result<()>;
        /// The other linked accounts, connected in the background (their
        /// new messages and unread counts only). Returns their ids.
        /// `offline`: not connected (tests).
        fn open_background_accounts(self: &Core, data_dir: &str, device_name: &str, offline: bool) -> Vec<u32>;
        /// A background account's unread chats: [unmuted, muted].
        fn background_unread(self: &Core, id: u32) -> Result<Vec<i64>>;
        /// A background account's new message, for a notification:
        /// [chat title, sender (groups), preview]; empty when it should
        /// not notify (muted, locked, ours, gone). `me`: our name there.
        fn background_notification(self: &Core, id: u32, chat: &str, message: &str, me: &str) -> Result<Vec<String>>;
        /// The same for a reaction to a message of ours: the title, who
        /// reacted (groups), and the message's kind and text (none when it
        /// disappears).
        fn background_reaction(self: &Core, id: u32, chat: &str, message: &str, reactor: &str, me: &str) -> Result<Vec<String>>;
        /// A notification's reply from a background account (then read).
        fn background_reply(self: &Core, id: u32, chat: &str, text: &str);
        /// Drains up to `max` pending events (UI thread).
        fn poll_events(self: &Core, max: usize) -> Vec<Event>;

        /// The main list, or the archive folder's.
        fn chat_list(self: &Core, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatDto>>;
        fn chat_by_id(self: &Core, chat: &str) -> Result<Vec<ChatDto>>;
        fn unread_totals(self: &Core, messages: bool) -> Result<Vec<i64>>;
        fn chat_muted(self: &Core, chat: &str) -> Result<bool>;
        fn next_mute_expiry(self: &Core) -> Result<i64>;
        /// Archived chats: [count, how many have unread messages].
        fn archive_summary(self: &Core) -> Result<Vec<i64>>;
        /// Chats locked on the phone: [count, how many have unread messages].
        fn locked_summary(self: &Core) -> Result<Vec<i64>>;
        /// The locked folder (only shown after the user authenticated).
        fn locked_chat_list(self: &Core, offset: i64, limit: i64) -> Result<Vec<ChatDto>>;
        /// One locked chat by id (empty if it is not locked).
        fn locked_chat_by_id(self: &Core, chat: &str) -> Result<Vec<ChatDto>>;
        fn chat_title(self: &Core, chat: &str) -> Result<String>;
        /// A saved contact (its own full or first name), as `sender_saved`.
        fn contact_saved(self: &Core, jid: &str) -> Result<bool>;
        /// A contact's saved full and first name; none when not saved.
        fn contact_saved_names(self: &Core, jid: &str) -> Result<Vec<String>>;
        /// Saves or renames a contact (an empty name removes it).
        fn save_contact(self: &Core, jid: &str, full_name: &str, first_name: &str, on_phone: bool);
        fn keep_message(self: &Core, chat: &str, id: &str, keep: bool);
        /// Messages older than (anchor_ts, anchor_seq), or the newest if `!has_anchor`; oldest first.
        fn messages_before(self: &Core, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, limit: i64) -> Result<Vec<MessageDto>>;
        fn messages_after(self: &Core, chat: &str, anchor_ts: i64, anchor_seq: i64, limit: i64) -> Result<Vec<MessageDto>>;
        fn newer_release_tag(current: &str, json: &[u8]) -> Result<String>;
        fn release_update_info(current: &str, json: &[u8]) -> Result<ReleaseUpdateDto>;
        fn expected_asset_sha256(checksums_json: &[u8], asset_name: &str) -> Result<String>;
        /// Would opening a file of this name run code (exe, lnk, js, …)?
        fn is_executable_name(name: &str) -> bool;
        /// Marks a file written from received media as from the Internet.
        fn mark_from_internet(path: &str);
        /// Deletes a data folder and its accounts' keys (uninstall).
        fn remove_all_data(data_dir: &str) -> Result<()>;
        fn active_statuses(self: &Core) -> Result<Vec<MessageDto>>;
        fn my_jid(self: &Core) -> Result<String>;
        /// Is this our own phone number or privacy id (the digits alone)?
        fn is_me(self: &Core, user: &str) -> Result<bool>;
        /// A message's text with names for its "@numbers"; `me`: our name,
        /// `notice`: a group's note, which shows them without "@".
        fn with_names(self: &Core, text: &str, me: &str, notice: bool) -> Result<String>;
        /// The same for the message field: [text, then "@Ada", her JID, ...].
        fn for_editing(self: &Core, text: &str, me: &str) -> Result<Vec<String>>;
        fn status_muted(self: &Core) -> Result<Vec<String>>;
        fn status_privacy(self: &Core) -> Result<String>;
        fn publish_status(self: &Core, text: &str, color: u32, font: i32, items: Vec<OutgoingMediaDto>);
        fn revoke_status(self: &Core, id: &str);
        fn mute_status(self: &Core, sender: &str, muted: bool);
        fn read_status(self: &Core, id: &str);
        fn react_status(self: &Core, id: &str, emoji: &str);
        fn reply_status(self: &Core, id: &str, text: &str);
        fn messages_by_id(self: &Core, chat: &str, ids: Vec<String>) -> Result<Vec<MessageDto>>;
        /// Zero or one: a view-once photo or video we sent, with its media.
        /// media_bytes and open_media_stream read it; it can't be exported.
        fn own_view_once(self: &Core, chat: &str, id: &str) -> Result<Vec<MessageDto>>;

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
        /// `mentions` as in send_text.
        fn edit_message(self: &Core, chat: &str, id: &str, text: &str, mentions: Vec<String>);
        /// A text post in a channel we run; a sync status "channel_post"
        /// follows (not ok: why it was not posted).
        fn post_to_channel(self: &Core, chat: &str, text: &str);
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
            mentions: Vec<String>,
            reply_to: &str,
            view_once: bool,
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
        fn media_breakdown(self: &Core) -> Vec<StorageCategoryDto>;
        /// Removes cached media downloaded more than `days` ago (0: all),
        /// keeping kept deletions and favorite stickers; [files, bytes].
        fn clean_media(self: &Core, days: u32) -> Vec<i64>;
        fn clean_media_categories(self: &Core, days: u32, category_mask: u32) -> Vec<i64>;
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
        /// A business's profile (BusinessProfile follows, if it is one).
        fn fetch_business_profile(self: &Core, jid: &str);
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
        /// CH-02: 0 create (chat ignored), 1 edit, 2 unfollow, 3 delete.
        fn channel_op(self: &Core, chat: &str, op: u8, name: &str, description: &str);
        /// CH-02: our role in a channel as last fetched: 2 owner, 1 admin,
        /// 0 follower, -1 unknown.
        fn channel_role(self: &Core, chat: &str) -> i64;
        /// CH-02: a channel's description as last fetched.
        fn channel_about(self: &Core, chat: &str) -> String;
        /// CH-02: a channel's followers as last fetched (0: unknown).
        fn channel_followers(self: &Core, chat: &str) -> i64;
        fn join_group(self: &Core, link: &str);
        fn join_community_group(self: &Core, community: &str, group: &str);
        fn preview_community_group(self: &Core, community: &str, group: &str);
        fn create_community(self: &Core, name: &str);
        /// GRP-02: a new group inside a community (its admins).
        fn create_community_group(self: &Core, community: &str, name: &str);
        /// Calls: turn the microphone down while the speaker plays speech.
        fn set_echo_suppression(self: &Core, on: bool);
        /// Times written into messages (events): 2:00 PM instead of 14:00.
        fn set_twelve_hours(self: &Core, on: bool);
        fn set_call_devices(self: &Core, input: &str, output: &str);
        fn link_community_group(self: &Core, community: &str, group: &str, link: bool);
        /// Adds or removes a label on a chat (synced to the phone).
        fn set_chat_label(self: &Core, chat: &str, label: &str, on: bool);
        /// A square JPEG; empty removes the photo.
        fn set_group_photo(self: &Core, chat: &str, jpeg: &[u8]);
        /// Our profile (Profile follows) and changes (online only).
        fn fetch_profile(self: &Core, revision: i64) -> bool;
        fn set_profile_name(self: &Core, name: &str) -> bool;
        fn set_about(self: &Core, text: &str) -> bool;
        /// A square JPEG; empty removes the photo.
        fn set_profile_photo(self: &Core, jpeg: &[u8]) -> bool;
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
        /// The newest picture of each sender since the last call.
        fn take_call_video_frames(self: &Core) -> Vec<VideoFrameDto>;
        /// The message @mentions us or replies to one of ours.
        fn mentions_me(self: &Core, chat: &str, id: &str) -> bool;
        /// A message's earlier texts, oldest first ("unix-seconds\ttext").
        fn edit_history(self: &Core, chat: &str, id: &str) -> Vec<String>;
        /// Messages others delete for everyone: 0 removed, 1 kept, 2 kept
        /// but covered.
        fn set_keep_deleted(self: &Core, mode: u8);
        /// Keep statuses their sender deletes (shown marked deleted).
        fn set_keep_deleted_status(self: &Core, on: bool);
        /// Read groups here without sending them read receipts (zapfastX).
        fn set_sync_group_reads(self: &Core, on: bool);
        fn set_arrival_downloads(self: &Core, mask: u32);
        fn clean_old_media(self: &Core);
        fn query_send_activity(self: &Core);
        fn cancel_failed(self: &Core, chat: &str, id: &str);
        fn set_private_group_reads(self: &Core, on: bool);
        /// Block or unblock (online only); BlockedChanged follows.
        fn set_blocked(self: &Core, jid: &str, blocked: bool);
        /// Contacts we blocked.
        fn blocklist(self: &Core) -> Result<Vec<String>>;
        /// [photos and videos, files, links, voice] counts in a chat.
        fn shared_counts(self: &Core, chat: &str) -> Result<Vec<i64>>;
        /// 8-category indexed counts `[photos, videos, gifs, files, links, audio, voice, polls]`.
        fn shared_category_counts(self: &Core, chat: &str) -> Result<Vec<i64>>;
        /// Keyset-cursor paged shared items.
        fn shared_media_page(
            self: &Core,
            chat: &str,
            category: i64,
            has_cursor: bool,
            cursor_ts: i64,
            cursor_seq: i64,
            limit: i64,
            newest_first: bool,
            query: &str,
        ) -> Result<SharedPageDto>;
        fn shared_media_items(self: &Core, chat: &str, category: i64, ids: Vec<String>) -> Result<Vec<SharedItemDto>>;
        /// Month buckets with counts & anchor timestamps for quick jump-to-date.
        fn shared_media_months(self: &Core, chat: &str, category: i64) -> Result<Vec<SharedMonthDto>>;
        fn shared_media_days(self: &Core, chat: &str, category: i64, bounds: Vec<i64>, query: &str) -> Result<Vec<u8>>;
        /// Windowed gallery ids around `center` for `category_mask` bitmask.
        fn chat_media_window(
            self: &Core,
            chat: &str,
            category_mask: u32,
            has_center: bool,
            center_ts: i64,
            center_seq: i64,
            before: i64,
            after: i64,
        ) -> Result<Vec<String>>;
        /// Groups we share with a contact.
        fn common_groups(self: &Core, jid: &str) -> Result<Vec<String>>;
        /// Communities' linked groups, one row each, fields joined by U+001F:
        /// community, community name, group, subject, flags, members, joined (0/1).
        fn communities(self: &Core) -> Result<Vec<String>>;
        /// SY S7: 0 never listed (Loading), 1 listed, 2 the last list failed.
        fn communities_status(self: &Core) -> i32;
        /// SY S7: refreshes when stale; after a failure, retries now.
        fn refresh_communities(self: &Core);
        /// ZF10: [name, description, members, groups_joined, groups_total,
        /// announcements_jid]; empty when the community is unknown.
        fn community_summary(self: &Core, jid: &str) -> Result<Vec<String>>;
        /// ZF10: "group\x1fcommunity name\x1fannouncements(0/1)" per linked
        /// group, in one query, for the chat list.
        fn community_badges(self: &Core) -> Result<Vec<String>>;
        /// Labels from the phone: id, name, color, chat count (U+001F joined).
        fn labels(self: &Core) -> Result<Vec<String>>;
        /// The phone turned link previews off (synced privacy setting).
        fn link_previews_disabled(self: &Core) -> bool;
        fn label_chats(self: &Core, label: &str) -> Result<Vec<String>>;
        /// WhatsApp's Favorites list from the phone, in its order.
        fn favorite_chats(self: &Core) -> Result<Vec<String>>;
        /// Put a chat in the Favorites list or take it out (synced to the phone).
        fn set_favorite_chat(self: &Core, chat: &str, favorite: bool);
        /// [community, name] of the community a group is linked to; empty if none.
        fn community_of(self: &Core, group: &str) -> Result<Vec<String>>;
        /// [settings, our role] of a group as last fetched; empty if unknown.
        fn group_state(self: &Core, chat: &str) -> Result<Vec<i64>>;
        /// The cached picture (decrypted JPEG), empty if none yet.
        fn picture_bytes(self: &Core, jid: &str) -> Vec<u8>;
        /// Stickers seen recently, newest first, one per distinct file.
        fn recent_stickers(self: &Core) -> Result<Vec<StickerDto>>;
        /// Favorite stickers (synced from the phone), newest first.
        fn favorite_stickers(self: &Core) -> Result<Vec<StickerDto>>;
        /// Stickers others sent us, newest first (one per file).
        /// Add a sticker to our favorites or remove it (synced to the phone).
        fn set_favorite_sticker(self: &Core, chat: &str, id: &str, favorite: bool);
        /// Whether a sticker message's file is one of our favorites.
        fn sticker_is_favorite(self: &Core, chat: &str, id: &str) -> bool;
        /// A full-size profile photo (FullPicture follows with its name).
        fn fetch_full_picture(self: &Core, jid: &str);
        /// Read again what the phone keeps in sync (pins, mutes, archive…).
        fn sync_with_phone(self: &Core);
        fn request_full_history(self: &Core);
        fn full_history_status(self: &Core);
        fn set_deep_history(self: &Core, on: bool);
        fn deep_history_status(self: &Core);
        /// Pin a chat on this computer only.
        fn set_local_pin(self: &Core, chat: &str, pinned: bool);
        /// One chat's privacy overrides: 1 no read/played receipts, 2 no typing.
        fn set_chat_privacy(self: &Core, chat: &str, flags: i64);
        fn chat_privacy(self: &Core, chat: &str) -> Result<i64>;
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
        fn set_draft(self: &Core, chat: &str, text: &str, reply_to: &str, suppressed_preview: &str);
        /// Vote in a poll (empty: retract our vote).
        fn poll_vote(self: &Core, chat: &str, id: &str, options: Vec<String>);
        /// A business message's reply button was clicked (row < 0), or
        /// option `row` of its list picked.
        fn button_reply(self: &Core, chat: &str, id: &str, index: u32, row: i32);
        /// Share a contact as a contact card.
        fn send_contact(self: &Core, chat: &str, jid: &str, name: &str);
        /// Link with a phone number: the code comes as Link "pair_code".
        fn pair_with_code(self: &Core, phone: &str);
        fn cancel_pair_code(self: &Core);
        /// Share a place.
        fn send_location(self: &Core, chat: &str, latitude: f64, longitude: f64, name: &str, address: &str);
        /// The options a business list button offers, each
        /// "section\ttitle\tdescription".
        fn list_rows(self: &Core, chat: &str, id: &str, index: u32) -> Vec<String>;
        /// Create a poll (online only).
        fn create_poll(self: &Core, chat: &str, name: &str, options: Vec<String>, multiple: bool);
        fn create_event(self: &Core, chat: &str, name: &str, description: &str, location: &str, start: i64);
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
        /// Calls across chats (or only the missed ones), newest first.
        fn call_messages(self: &Core, missed: bool, limit: i64) -> Result<Vec<SearchHitDto>>;
        /// Message info: [recipient, delivered, read, played] per recipient
        /// (unix seconds, 0 = not yet).
        fn message_receipts(self: &Core, chat: &str, id: &str) -> Result<Vec<String>>;
        /// Authoritative receipt summary: [is_group, membership_known,
        /// applicable_recipients, delivered_count, read_count, played_count, aggregate_status].
        fn message_receipt_summary(self: &Core, chat: &str, id: &str) -> Result<Vec<i64>>;
        /// Who reacted to any of `ids`: [sender, emoji, "1" if us, the
        /// message] per reaction, newest first.
        fn reactors(self: &Core, chat: &str, ids: Vec<String>) -> Result<Vec<String>>;
        /// The message whose bubble stands for `id` (an album's first photo).
        fn bubble_of(self: &Core, chat: &str, id: &str) -> Result<String>;
        /// A page of messages, read off the UI thread on a connection of its
        /// own: up to `before` older than the anchor (`inclusive`: and
        /// itself), or the newest without one, then up to `after` newer.
        fn message_page(
            self: &Core, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, inclusive: bool, before: i64, after: i64,
        ) -> Result<Vec<MessageDto>>;
        /// Ids of the chat's photos and videos, oldest first.
        /// [text, reply_to, suppressed_preview] of the chat's draft, or empty.
        fn draft(self: &Core, chat: &str) -> Result<Vec<String>>;
        /// Is this phone number on WhatsApp? NumberChecked follows.
        fn check_number(self: &Core, phone: &str);
        /// Send a seen sticker (by its message) to `chat`.
        fn send_sticker(self: &Core, chat: &str, from_chat: &str, from_id: &str, reply_to: &str);
        /// Fetch a message's media; MessagesChanged follows when cached.
        fn download_media(self: &Core, chat: &str, id: &str);
        /// A photo's or video's sharper server thumbnail; MessagesChanged
        /// follows and media_thumbnail then carries it.
        fn download_thumb(self: &Core, chat: &str, id: &str);
        fn prefetch_media(self: &Core, chat: &str, ids: Vec<String>);
        /// The cached media, decrypted in memory (empty if not cached).
        fn media_bytes(self: &Core, chat: &str, id: &str) -> Result<Vec<u8>>;
        /// A stream over the cached media (error if not cached).
        fn open_media_stream(self: &Core, chat: &str, id: &str, for_export: bool) -> Result<Box<MediaStream>>;
        /// A video that is downloading now, to play what has arrived.
        fn open_arriving_stream(self: &Core, chat: &str, id: &str) -> Result<Box<MediaStream>>;
        /// Writes a plaintext copy for the system's default app (cleared on
        /// every start) and returns its path; empty if not cached.
        fn open_media(self: &Core, chat: &str, id: &str) -> Result<String>;
        fn mark_read(self: &Core, chat: &str);
        fn set_composing(self: &Core, chat: &str, composing: bool);
        fn load_older(self: &Core, chat: &str);
        fn reload_history(self: &Core, chat: &str, id: &str, from_me: bool, ts: i64);
        fn set_background_history_sync(self: &Core, enabled: bool);
        fn chat_history_state(self: &Core, chat: &str) -> Result<i64>;
        fn forward(self: &Core, chat: &str, id: &str, to: Vec<String>);
        fn forward_album(self: &Core, chat: &str, ids: Vec<String>, to: Vec<String>);
        fn set_pinned(self: &Core, chat: &str, pinned: bool);
        /// `until`: unix seconds, -1 = always, 0 = unmute.
        fn set_muted(self: &Core, chat: &str, until: i64);
        fn set_local_muted(self: &Core, chat: &str, until: i64);
        fn set_archived(self: &Core, chat: &str, archived: bool);
        /// Chat lock, synced with the phone.
        fn set_locked(self: &Core, chat: &str, locked: bool);
        /// Report a chat (its last incoming messages) or, with `message`,
        /// one message to WhatsApp.
        fn report(self: &Core, chat: &str, message: &str);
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

enum StreamSource {
    Whole(tz_core::media::CacheReader),
    Arriving(Box<tz_core::arriving::ArrivingReader>),
}

pub struct MediaStream {
    source: StreamSource,
    expires_at: Option<i64>,
}

impl MediaStream {
    fn size(&self) -> u64 {
        match &self.source {
            StreamSource::Whole(reader) => reader.len(),
            StreamSource::Arriving(reader) => reader.len(),
        }
    }

    fn ready(&mut self, offset: u64) -> anyhow::Result<bool> {
        match &mut self.source {
            StreamSource::Whole(_) => Ok(true),
            StreamSource::Arriving(reader) => reader.ready(offset),
        }
    }

    fn read_at(&mut self, offset: u64, max: usize) -> anyhow::Result<Vec<u8>> {
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs() as i64;
        anyhow::ensure!(self.expires_at.is_none_or(|expires| expires > now), "message media expired");
        match &mut self.source {
            StreamSource::Whole(reader) => reader.read_at(offset, max),
            StreamSource::Arriving(reader) => reader.read_at(offset, max),
        }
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
    pub const SEND_ACTIVITY: u32 = 25;
    pub const OUTGOING_ACK: u32 = 26;
    pub const MEDIA_FAILED: u32 = 27;
    pub const SYNC_STATUS: u32 = 28;
    pub const PROFILE_UPDATED: u32 = 29;
    pub const IDENTITY_CHANGED: u32 = 30;
    pub const BUSINESS_PROFILE: u32 = 31;
    pub const OLDER_HISTORY_FINISHED: u32 = 32;
    /// ids: the message, who reacted, the emoji.
    pub const REACTION: u32 = 33;
    pub const STRESS: u32 = 100;
}

type WakeFn = unsafe extern "C" fn(*mut c_void);

fn epoch() -> Instant {
    static EPOCH: OnceLock<Instant> = OnceLock::new();
    *EPOCH.get_or_init(Instant::now)
}

fn newer_release_tag(current: &str, json: &[u8]) -> anyhow::Result<String> {
    Ok(release_update_info(current, json)?.tag)
}

fn release_update_info(current: &str, json: &[u8]) -> anyhow::Result<ffi::ReleaseUpdateDto> {
    fn version(raw: &str) -> anyhow::Result<[u32; 3]> {
        let parts: Vec<_> = raw.split('.').collect();
        let [major, minor, patch] = parts.as_slice() else {
            anyhow::bail!("invalid release version");
        };
        let parse = |n: &str| -> anyhow::Result<u32> {
            anyhow::ensure!(!n.is_empty() && n.bytes().all(|c| c.is_ascii_digit()), "invalid release version");
            Ok(n.parse()?)
        };
        Ok([parse(major)?, parse(minor)?, parse(patch)?])
    }

    let data: serde_json::Value = serde_json::from_slice(json)?;
    anyhow::ensure!(data["draft"].as_bool() == Some(false) && data["prerelease"].as_bool() == Some(false), "expected a stable release");
    let tag = data["tag_name"].as_str().ok_or_else(|| anyhow::anyhow!("missing release tag"))?;
    let latest = version(tag.strip_prefix('v').unwrap_or(tag))?;
    if latest <= version(current)? {
        return Ok(ffi::ReleaseUpdateDto::default());
    }
    let mut dto = ffi::ReleaseUpdateDto {
        tag: tag.to_owned(),
        notes: data["body"].as_str().unwrap_or_default().to_owned(),
        ..Default::default()
    };
    const PREFIX: &str = "https://github.com/lucasvhol/whatagram/releases/download/";
    if let Some(assets) = data["assets"].as_array() {
        for asset in assets {
            let Some(name) = asset["name"].as_str() else { continue };
            let Some(url) = asset["browser_download_url"].as_str() else { continue };
            if !url.starts_with(PREFIX) {
                continue;
            }
            if name.starts_with("Whatagram-") && name.ends_with("-x64-Setup.exe") {
                dto.setup_name = name.to_owned();
                dto.setup_url = url.to_owned();
            } else if name.starts_with("Whatagram-") && name.ends_with("-checksums.json") {
                dto.checksums_url = url.to_owned();
            }
        }
    }
    Ok(dto)
}

fn expected_asset_sha256(checksums_json: &[u8], asset_name: &str) -> anyhow::Result<String> {
    let data: serde_json::Value = serde_json::from_slice(checksums_json)?;
    let artifacts = data["artifacts"].as_array().ok_or_else(|| anyhow::anyhow!("missing checksums artifacts"))?;
    for item in artifacts {
        if item["path"].as_str() == Some(asset_name) {
            let sha = item["sha256"].as_str().ok_or_else(|| anyhow::anyhow!("missing sha256"))?;
            anyhow::ensure!(sha.len() == 64 && sha.bytes().all(|c| c.is_ascii_hexdigit()), "invalid sha256");
            return Ok(sha.to_ascii_lowercase());
        }
    }
    anyhow::bail!("checksum not found for {asset_name}")
}

#[cfg(test)]
mod update_tests {
    use super::{expected_asset_sha256, newer_release_tag, release_update_info};

    #[test]
    fn stable_release_metadata_is_compared_numerically() {
        let json = |tag: &str| format!(r#"{{"draft":false,"prerelease":false,"tag_name":"{tag}"}}"#);
        assert_eq!(newer_release_tag("1.2.0", json("v1.11.0").as_bytes()).unwrap(), "v1.11.0");
        assert!(newer_release_tag("1.2.0", json("v1.2.0").as_bytes()).unwrap().is_empty());
        assert!(newer_release_tag("2.0.0", json("v1.99.0").as_bytes()).unwrap().is_empty());
        assert!(newer_release_tag("1.2.0", json("../evil").as_bytes()).is_err());
        assert!(newer_release_tag("1.2.0", br#"{"draft":false,"prerelease":true,"tag_name":"v2.0.0"}"#).is_err());
        assert!(newer_release_tag("1.2.0", br#"{"message":"rate limit exceeded"}"#).is_err());
    }

    #[test]
    fn release_update_extracts_verified_assets_and_checksums() {
        let payload = br#"{
            "draft": false,
            "prerelease": false,
            "tag_name": "v1.12.0",
            "body": "Notes",
            "assets": [
                {"name": "Whatagram-1.12.0-x64-Setup.exe", "browser_download_url": "https://github.com/lucasvhol/whatagram/releases/download/v1.12.0/Whatagram-1.12.0-x64-Setup.exe"},
                {"name": "Whatagram-1.12.0-checksums.json", "browser_download_url": "https://github.com/lucasvhol/whatagram/releases/download/v1.12.0/Whatagram-1.12.0-checksums.json"},
                {"name": "evil.exe", "browser_download_url": "https://evil.example/evil.exe"}
            ]
        }"#;
        let info = release_update_info("1.11.2", payload).unwrap();
        assert_eq!(info.tag, "v1.12.0");
        assert_eq!(info.setup_name, "Whatagram-1.12.0-x64-Setup.exe");
        assert!(info.setup_url.ends_with("Whatagram-1.12.0-x64-Setup.exe"));
        assert!(info.checksums_url.ends_with("Whatagram-1.12.0-checksums.json"));

        let checksums = br#"{"schema":1,"artifacts":[{"path":"Whatagram-1.12.0-x64-Setup.exe","sha256":"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"}]}"#;
        assert_eq!(
            expected_asset_sha256(checksums, "Whatagram-1.12.0-x64-Setup.exe").unwrap(),
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        );
        assert!(expected_asset_sha256(checksums, "missing.exe").is_err());
    }
}

fn chat_dto(c: tz_core::store::ChatListRow, now: i64) -> ChatDto {
    let mutes = tz_core::store::ChatMutes {
        synced_until: c.chat.muted_until,
        local_until: c.local_muted_until,
    };
    let (reaction_emoji, reaction_sender, reaction_kind, reaction_text) = c.reaction.map_or_else(
        || (String::new(), String::new(), -1, String::new()),
        |r| (r.emoji, r.sender_name.unwrap_or_default(), r.kind, r.text.unwrap_or_default()),
    );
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
        archived: c.chat.archived,
        id: c.chat.id,
        reaction_emoji,
        reaction_sender,
        reaction_kind,
        reaction_text,
    }
}

fn remove_all_data(data_dir: &str) -> anyhow::Result<()> {
    account::remove_all_data(std::path::Path::new(data_dir))
}

fn is_executable_name(name: &str) -> bool {
    files::is_executable_name(name)
}

fn mark_from_internet(path: &str) {
    files::mark_from_internet(std::path::Path::new(path));
}

fn monotonic_ns() -> u64 {
    epoch().elapsed().as_nanos() as u64
}

struct Waker {
    func: WakeFn,
    ctx: usize,
    /// Read-held across each callback; `kill` takes it for writing, so once
    /// it returns no callback is running or will start (`ctx` may go).
    alive: std::sync::RwLock<bool>,
    pending: AtomicBool,
    sent: AtomicU64,
}

impl Waker {
    fn wake(&self) {
        let alive = self.alive.read().unwrap_or_else(|e| e.into_inner());
        if !*alive {
            return;
        }
        if !self.pending.swap(true, Ordering::AcqRel) {
            self.sent.fetch_add(1, Ordering::Relaxed);
            // SAFETY: the read lock is held, and `kill` (called before `ctx` is
            // destroyed) waits for it. The callback only posts an event.
            unsafe { (self.func)(self.ctx as *mut c_void) }
        }
    }

    /// No callback after this returns, and none still running.
    fn kill(&self) {
        *self.alive.write().unwrap_or_else(|e| e.into_inner()) = false;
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
                    LinkState::PairError(error) => ("pair_error", error),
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
            A::BusinessProfile { jid, rows } => {
                // ids: "label\tvalue" rows, in order.
                let mut ev = event(kind::BUSINESS_PROFILE, account);
                ev.chat = jid;
                ev.ids = rows.into_iter().map(|(label, value)| format!("{label}\t{value}")).collect();
                ev
            }
            A::IdentityChanged { jid, alias } => {
                let mut ev = event(kind::IDENTITY_CHANGED, account);
                ev.chat = jid;
                ev.payload = alias.unwrap_or_default();
                ev
            }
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
            A::Profile { name, about, jid, revision } => {
                let mut ev = event(kind::PROFILE, account);
                ev.chat = jid;
                ev.text = name;
                ev.flag = about.is_some();
                ev.payload = about.unwrap_or_default();
                ev.value = revision;
                ev
            }
            A::ProfileUpdated { field, value, error } => {
                let mut ev = event(kind::PROFILE_UPDATED, account);
                ev.value = field as i64;
                ev.flag = error.is_none();
                ev.text = value;
                ev.payload = error.unwrap_or_default();
                ev
            }
            A::Call { id, peer, state, video, muted, since, reason, media, caller, participants } => {
                // chat: peer; text: state; payload: reason; ids: [call id,
                // video bits: 1 our camera, 2 peer's video, 4 peer asks
                // for video, caller, group call participants...]; flag:
                // video; value: since, negative when muted.
                let mut ev = event(kind::CALL, account);
                ev.chat = peer;
                ev.text = state;
                ev.payload = reason;
                let bits = u8::from(media.camera) | (u8::from(media.peer) << 1) | (u8::from(media.requested) << 2);
                ev.ids = vec![id, bits.to_string(), caller];
                ev.ids.extend(participants);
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
            A::SendActivity(active) => {
                let mut ev = event(kind::SEND_ACTIVITY, account);
                ev.flag = active;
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
            A::Reaction { chat, id, sender, emoji } => {
                let mut ev = event(kind::REACTION, account);
                ev.chat = chat;
                ev.ids = vec![id, sender, emoji];
                ev
            }
            A::OutgoingAck { chat, id, is_voice } => {
                let mut ev = event(kind::OUTGOING_ACK, account);
                ev.chat = chat;
                ev.ids = vec![id];
                ev.flag = is_voice;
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
            A::MediaFailed { chat, id, permanent } => {
                let mut ev = event(kind::MEDIA_FAILED, account);
                ev.chat = chat;
                ev.ids = vec![id];
                ev.flag = permanent;
                ev
            }
            A::SyncStatus { kind: k, active, ok, text } => {
                let mut ev = event(kind::SYNC_STATUS, account);
                ev.payload = k;
                ev.flag = active;
                ev.value = if ok { 1 } else { 0 };
                ev.text = text;
                ev
            }
            A::OlderHistoryFinished { chat, added, remote_state, timed_out } => {
                let mut ev = event(kind::OLDER_HISTORY_FINISHED, account);
                ev.chat = chat;
                ev.value = remote_state;
                ev.flag = timed_out;
                ev.payload = added.to_string();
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

/// An account kept connected while another is shown.
struct BackgroundAccount {
    id: u32,
    account: Account,
    reader: Mutex<Reader>,
}

/// What a background account tells the UI: new messages, list changes
/// (unread counts) and its link state; the rest is for the shown account.
struct BackgroundSink(Arc<Shared>);

impl account::EventSink for BackgroundSink {
    fn emit(&self, account: u32, e: account::Event) {
        use account::Event as A;
        match e {
            A::Incoming { .. } | A::Reaction { .. } | A::ChatsChanged | A::Link(LinkState::LoggedOut | LinkState::Connected | LinkState::Disconnected) => {
                self.0.emit(account, e);
            }
            _ => {}
        }
    }
}

// ZF7: the app reads pictures from pool threads through one Core.
const _: fn() = || {
    fn assert_sync<T: Sync>() {}
    assert_sync::<Core>();
};

pub struct Core {
    background: Mutex<Vec<BackgroundAccount>>,
    shared: Arc<Shared>,
    runtime: Option<tokio::runtime::Runtime>,
    account: Option<Account>,
    reader: Mutex<Option<Reader>>,
    shared_media_reader: Mutex<Option<Reader>>,
    /// Pages of a chat, read off the UI thread (`message_page`).
    page_reader: Mutex<Option<Reader>>,
    media: Option<Arc<tz_core::media::MediaCache>>,
    open_dir: PathBuf,
}

/// A notification's text for a message of a background account.
fn background_preview(row: &MessageRow) -> String {
    use tz_core::content::kind;
    // Disappearing content stays out of the notification centre.
    if row.expires_at.is_some() {
        return "New message".into();
    }
    let text = row.text.as_deref().map(str::trim).filter(|t| !t.is_empty());
    let label = match row.kind {
        kind::IMAGE => "Photo",
        kind::VIDEO => "Video",
        kind::VOICE => "Voice message",
        kind::AUDIO => "Audio",
        kind::DOCUMENT => "File",
        kind::STICKER => "Sticker",
        kind::LOCATION => "Location",
        kind::CONTACT => "Contact",
        kind::POLL => "Poll",
        kind::VIEW_ONCE => "View once message",
        _ => "",
    };
    match (label, text) {
        ("", Some(text)) => text.to_owned(),
        ("", None) => "New message".to_owned(),
        (label, Some(text)) if row.kind != kind::POLL => format!("{label}, {text}"),
        (label, _) => label.to_owned(),
    }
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
        background: Mutex::new(Vec::new()),
        shared: Arc::new(Shared {
            queue: SegQueue::new(),
            waker: Waker {
                func,
                ctx: wake_ctx,
                alive: std::sync::RwLock::new(true),
                pending: AtomicBool::new(false),
                sent: AtomicU64::new(0),
            },
            emitted: AtomicU64::new(0),
        }),
        runtime: Some(runtime),
        account: None,
        reader: Mutex::new(None),
        shared_media_reader: Mutex::new(None),
        page_reader: Mutex::new(None),
        media: None,
        open_dir: PathBuf::new(),
    })
}

/// A message as the media viewer reads it: with its media also when it is a
/// view-once photo or video of ours.
fn viewable(r: &Reader, chat: &str, id: &str) -> anyhow::Result<Option<MessageRow>> {
    match r.messages_by_id(chat, &[id.to_owned()])?.pop() {
        Some(row) if row.own_view_once.is_some() => r.own_view_once(chat, id),
        row => Ok(row),
    }
}

fn message_dto(m: MessageRow, cache: Option<&tz_core::media::MediaCache>) -> MessageDto {
    let mut media = m.media.clone().unwrap_or_default();
    if m.from_me && m.kind == tz_core::content::kind::AUDIO && media.file_name.is_empty() {
        media.file_name = m.text.clone().unwrap_or_default();
    }
    let has_media = m.media.is_some();
    // WhatsApp's server thumbnail, once fetched, stands in for the tiny
    // embedded one.
    let thumb_cached = !media.server_thumb.is_empty() && cache.is_some_and(|c| c.contains(&media.server_thumb));
    if thumb_cached && let Some(bytes) = cache.and_then(|c| c.get(&media.server_thumb).ok().flatten()) {
        media.thumbnail = bytes;
    }
    let thumb_wanted = !media.server_thumb.is_empty() && !thumb_cached && m.expires_at.is_none();
    MessageDto {
        seq: m.seq,
        id: m.id,
        sender: m.sender,
        sender_name: m.sender_name.unwrap_or_default(),
        sender_saved: m.sender_saved,
        chat: m.chat,
        status_background: m.status_text_style.0,
        status_text_color: m.status_text_style.1,
        status_font: m.status_text_style.2,
        from_me: m.from_me,
        ts: m.ts,
        expires_at: m.expires_at.unwrap_or_default(),
        kept: m.kept,
        kind: m.kind,
        text: m.text.unwrap_or_default(),
        status: m.status,
        edited: m.edited,
        forwarded: m.forwarded,
        forwarded_many: m.forward.score >= tz_core::content::FORWARDED_MANY_TIMES,
        forwarded_from: m.forward.channel.clone().unwrap_or_default(),
        reply_id: m.reply.as_ref().map(|r| r.id.clone()).unwrap_or_default(),
        reply_sender_name: m.reply.as_ref().and_then(|r| r.sender_name.clone()).unwrap_or_default(),
        reply_sender: m.reply.as_ref().and_then(|r| r.sender.clone()).unwrap_or_default(),
        reply_from_me: m.reply.as_ref().is_some_and(|r| r.from_me),
        reply_kind: m.reply.as_ref().map_or(0, |r| r.kind),
        reply_text: m.reply.and_then(|r| r.text).unwrap_or_default(),
        reactions: m
            .reactions
            .into_iter()
            .map(|r| ReactionDto { emoji: r.emoji, count: r.count, mine: r.mine, senders: r.senders })
            .collect(),
        media_kind: if has_media { media.kind } else { -1 },
        media_width: media.width,
        media_height: media.height,
        media_duration: media.duration_secs,
        media_size: media.size,
        media_mime: media.mime,
        media_file_name: files::clean_file_name(&media.file_name),
        media_thumbnail: media.thumbnail,
        media_waveform: media.waveform,
        played: m.played,
        album: m.album.clone().unwrap_or_default(),
        starred: m.starred,
        deleted: m.deleted,
        revoked_by: m.revoked_by.unwrap_or_default(),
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
        media_gif: media.gif,
        media_unavailable: m.media_unavailable,
        own_view_once: m.own_view_once.as_deref().is_some_and(|name| cache.is_some_and(|c| c.contains(name))),
        media_thumb_wanted: thumb_wanted,
        sound: m.sound.is_some(),
        sound_cached: m.sound.as_ref().is_some_and(|sound| cache.is_some_and(|c| c.contains(&sound.cache_name))),
    }
}

/// A safe file name for an opened copy: the document's own name when it has
/// one (sanitized), else the cache name plus an extension from the MIME type.
fn open_file_name(meta: &tz_core::media::MediaMeta) -> String {
    let clean = files::clean_file_name(&meta.file_name);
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
/// past `LOG_ROTATE_BYTES` or gets older than `LOG_MAX_AGE`. Same filter as
/// tz-cli (overridable with `RUST_LOG`). The core logs counts, states and
/// errors, never message text; phone numbers and ids in JIDs that the SDK
/// prints are masked by `redact_ids` before they reach the file.
const LOG_ROTATE_BYTES: u64 = 4 * 1024 * 1024;
const LOG_MAX_AGE: std::time::Duration = std::time::Duration::from_secs(7 * 86400);

/// Masks the user part of JIDs (`5511987654321@s.whatsapp.net`,
/// `123…@lid`, `1203…@g.us`, with an optional `:device`) and `+digits` phone
/// numbers, keeping the last two digits so lines can still be told apart.
fn redact_ids(text: &str) -> std::borrow::Cow<'_, str> {
    let bytes = text.as_bytes();
    let is_id = |b: u8| b.is_ascii_digit() || b == b':' || b == b'-';
    let mut out = String::new();
    let mut copied = 0;
    let mut i = 0;
    while i < bytes.len() {
        // A run of digits (and ':'/'-') that ends in '@' or follows '+'.
        if bytes[i].is_ascii_digit() && (i == 0 || !bytes[i - 1].is_ascii_alphanumeric()) {
            let start = i;
            let mut end = i;
            while end < bytes.len() && is_id(bytes[end]) {
                end += 1;
            }
            let digits = bytes[start..end].iter().filter(|b| b.is_ascii_digit()).count();
            let jid = end < bytes.len() && bytes[end] == b'@';
            let phone = start > 0 && bytes[start - 1] == b'+';
            if digits >= 6 && (jid || phone) {
                // Keep a device suffix (":12") visible, mask the number.
                let number_end = bytes[start..end].iter().position(|&b| b == b':').map_or(end, |p| start + p);
                let keep = number_end.saturating_sub(2).max(start);
                out.push_str(&text[copied..start]);
                out.push('…');
                out.push_str(&text[keep..end]);
                copied = end;
            }
            i = end.max(i + 1);
        } else {
            i += 1;
        }
    }
    if copied == 0 {
        return std::borrow::Cow::Borrowed(text);
    }
    out.push_str(&text[copied..]);
    std::borrow::Cow::Owned(out)
}

/// A UI-thread read longer than this (one frame at 60 Hz) is logged.
const SLOW_READ: std::time::Duration = std::time::Duration::from_millis(16);

fn note_slow_read(at: &std::panic::Location<'_>, waited: std::time::Duration, total: std::time::Duration) {
    static LAST_LOG_MS: AtomicU64 = AtomicU64::new(0);
    static SUPPRESSED: AtomicU64 = AtomicU64::new(0);
    let now = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0);
    let last = LAST_LOG_MS.load(Ordering::Relaxed);
    if now.saturating_sub(last) < 1000
        || LAST_LOG_MS.compare_exchange(last, now, Ordering::Relaxed, Ordering::Relaxed).is_err()
    {
        SUPPRESSED.fetch_add(1, Ordering::Relaxed);
        return;
    }
    let others = SUPPRESSED.swap(0, Ordering::Relaxed);
    log::warn!(
        "slow UI read at line {}: {} ms ({} ms waiting for the reader){}",
        at.line(),
        total.as_millis(),
        waited.as_millis(),
        if others > 0 { format!(", {others} more since the last report") } else { String::new() }
    );
}

fn init_logging(data_dir: &std::path::Path) {
    static INIT: OnceLock<()> = OnceLock::new();
    INIT.get_or_init(|| {
        let dir = data_dir.join("logs");
        let path = dir.join("core.log");
        let result = (|| -> std::io::Result<std::fs::File> {
            std::fs::create_dir_all(&dir)?;
            let old = dir.join("core.old.log");
            let age = |p: &std::path::Path| {
                std::fs::metadata(p)
                    .and_then(|m| m.modified())
                    .ok()
                    .and_then(|t| t.elapsed().ok())
            };
            if age(&old).is_some_and(|a| a > LOG_MAX_AGE) {
                let _ = std::fs::remove_file(&old);
            }
            let too_big = std::fs::metadata(&path).map(|m| m.len() > LOG_ROTATE_BYTES).unwrap_or(false);
            if too_big {
                std::fs::rename(&path, &old)?;
            } else if age(&path).is_some_and(|a| a > LOG_MAX_AGE) {
                std::fs::remove_file(&path)?;
            }
            std::fs::OpenOptions::new().create(true).append(true).open(&path)
        })();
        match result {
            Ok(file) => {
                use std::io::Write as _;
                let _ = env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("warn,tz_core=info,tz_ffi=info"))
                    .format(|buf, record| {
                        let message = record.args().to_string();
                        writeln!(
                            buf,
                            "[{} {:<5} {}] {}",
                            buf.timestamp(),
                            record.level(),
                            record.target(),
                            redact_ids(&message)
                        )
                    })
                    .target(env_logger::Target::Pipe(Box::new(file)))
                    .try_init();
                // The app's version (set by CMake), so logs match a release.
                log::info!("Whatagram {} core starting", option_env!("WHATAGRAM_VERSION").unwrap_or("dev"));
            }
            Err(e) => eprintln!("core log unavailable at {}: {e}", path.display()),
        }
    });
}

/// Accounts one data folder can hold (as tdesktop).
const MAX_ACCOUNTS: u32 = 3;

/// A row of the lists across chats (starred messages, calls).
fn listed_hit(h: tz_core::store::SearchHit) -> SearchHitDto {
    SearchHitDto {
        chat: h.chat,
        chat_title: h.chat_title.unwrap_or_default(),
        id: h.id,
        seq: h.seq,
        ts: h.ts,
        from_me: h.from_me,
        sender: h.sender,
        sender_name: h.sender_name.unwrap_or_default(),
        text: h.text,
    }
}

/// [text as typed, JID, ...] of mentions, two by two.
fn pairs(flat: &[String]) -> Vec<(String, String)> {
    flat.chunks_exact(2).map(|p| (p[0].clone(), p[1].clone())).collect()
}

impl Core {
    fn open_account(&mut self, data_dir: &str, device_name: &str, offline: bool, id: u32) -> anyhow::Result<()> {
        anyhow::ensure!(self.account.is_none(), "account already open");
        anyhow::ensure!((1..=MAX_ACCOUNTS).contains(&id), "no account {id}");
        init_logging(std::path::Path::new(data_dir));
        let runtime = self.runtime.as_ref().ok_or_else(|| anyhow::anyhow!("core is shut down"))?;
        // Every account logged out since the last run is removed, not
        // only the one opened now (switching may have left one behind).
        for other in 1..=MAX_ACCOUNTS {
            let dirs = account::account_dirs(&PathBuf::from(data_dir), other);
            // Accounts never created are left alone (no lock files for them).
            if other != id && !dirs.root.exists() && !dirs.root.with_extension(account::WIPE_MARKER).exists() {
                continue;
            }
            if account::wipe_if_logged_out(&dirs, other).context("removing a logged-out account")? {
                log::info!("logged-out account {other} data removed");
            }
        }
        let dirs = account::account_dirs(&PathBuf::from(data_dir), id);
        let key = tz_core::keystore::archive_key(&id.to_string(), &dirs.archive_db())?;
        let account = Account::start(
            runtime.handle().clone(),
            AccountConfig { id, dirs, device_name: device_name.to_owned(), offline },
            key,
            self.shared.clone(),
        )?;
        *self.reader.lock().unwrap() = Some(account.reader()?);
        *self.shared_media_reader.lock().unwrap() = account.reader().ok();
        *self.page_reader.lock().unwrap() = Some(account.reader()?);
        self.media = Some(account.media());
        // Plaintext copies opened in other apps are not kept between runs.
        self.open_dir = tz_core::media::open_dir(&PathBuf::from(data_dir));
        let _ = std::fs::remove_dir_all(&self.open_dir);
        self.account = Some(account);
        Ok(())
    }

    fn open_background_accounts(&self, data_dir: &str, device_name: &str, offline: bool) -> Vec<u32> {
        let Some(runtime) = self.runtime.as_ref() else { return Vec::new() };
        let shown = self.account.as_ref().map(|a| a.id());
        for id in 1..=MAX_ACCOUNTS {
            if Some(id) == shown || self.background.lock().unwrap().iter().any(|b| b.id == id) {
                continue;
            }
            let dirs = account::account_dirs(&PathBuf::from(data_dir), id);
            if !dirs.archive_db().exists() || dirs.root.with_extension(account::WIPE_MARKER).exists() {
                continue;
            }
            let opened = (|| -> anyhow::Result<BackgroundAccount> {
                let key = tz_core::keystore::archive_key(&id.to_string(), &dirs.archive_db())?;
                let account = Account::start(
                    runtime.handle().clone(),
                    AccountConfig { id, dirs: dirs.clone(), device_name: device_name.to_owned(), offline },
                    key,
                    Arc::new(BackgroundSink(self.shared.clone())),
                )?;
                let reader = account.reader()?;
                // Never linked (added, then the QR not scanned): not kept on.
                if reader.my_jid()?.is_none() {
                    let mut account = account;
                    account.shutdown();
                    anyhow::bail!("not linked");
                }
                Ok(BackgroundAccount { id, account, reader: Mutex::new(reader) })
            })();
            match opened {
                Ok(background) => {
                    log::info!("account {id} connected in the background");
                    self.background.lock().unwrap().push(background);
                }
                Err(e) => log::info!("account {id} not kept in the background: {e:#}"),
            }
        }
        self.background.lock().unwrap().iter().map(|b| b.id).collect()
    }

    fn background_reader<T>(&self, id: u32, f: impl FnOnce(&Reader) -> anyhow::Result<T>) -> anyhow::Result<T> {
        let accounts = self.background.lock().unwrap();
        let background = accounts.iter().find(|b| b.id == id)
            .ok_or_else(|| anyhow::anyhow!("account {id} is not open"))?;
        let reader = background.reader.lock().unwrap();
        f(&reader)
    }

    fn background_reply(&self, id: u32, chat: &str, text: &str) {
        if let Some(background) = self.background.lock().unwrap().iter().find(|b| b.id == id) {
            background.account.send(Command::SendText {
                chat: chat.to_owned(),
                text: text.to_owned(),
                reply_to: None,
                mentions: Vec::new(),
                preview: None,
            });
            background.account.send(Command::MarkRead { chat: chat.to_owned() });
        }
    }

    fn background_unread(&self, id: u32) -> anyhow::Result<Vec<i64>> {
        let now = now_secs();
        self.background_reader(id, |r| {
            let mut totals = vec![0, 0];
            for (_, mutes) in r.unread_chats()? {
                totals[usize::from(mutes.is_muted(now))] += 1;
            }
            Ok(totals)
        })
    }

    fn background_notification(&self, id: u32, chat: &str, message: &str, me: &str) -> anyhow::Result<Vec<String>> {
        self.background_reader(id, |r| {
            if r.chat_mutes(chat)?.is_muted(now_secs()) || r.locked_chat_row(chat)?.is_some() {
                return Ok(Vec::new());
            }
            let Some(mut row) = r.messages_by_id(chat, &[message.to_owned()])?.into_iter().next() else {
                return Ok(Vec::new());
            };
            if row.from_me {
                return Ok(Vec::new());
            }
            row.text = row.text.map(|text| r.with_names(&text, me, false)).transpose()?;
            let title = r.chat_title(chat)?.filter(|t| !t.is_empty())
                .unwrap_or_else(|| chat.split('@').next().unwrap_or_default().to_owned());
            let sender = if chat.ends_with("@g.us") {
                row.sender_name.clone().or_else(|| r.contact_name(&row.sender).ok().flatten()).unwrap_or_default()
            } else {
                String::new()
            };
            Ok(vec![title, sender, background_preview(&row)])
        })
    }

    fn background_reaction(&self, id: u32, chat: &str, message: &str, reactor: &str, me: &str) -> anyhow::Result<Vec<String>> {
        self.background_reader(id, |r| {
            if r.chat_mutes(chat)?.is_muted(now_secs()) || r.locked_chat_row(chat)?.is_some() {
                return Ok(Vec::new());
            }
            let Some(row) = r.messages_by_id(chat, &[message.to_owned()])?.into_iter().next() else {
                return Ok(Vec::new());
            };
            let number = |jid: &str| jid.split('@').next().unwrap_or_default().to_owned();
            let title = r.chat_title(chat)?.filter(|t| !t.is_empty()).unwrap_or_else(|| number(chat));
            let sender = if chat.ends_with("@g.us") {
                r.contact_name(reactor)?.unwrap_or_else(|| number(reactor))
            } else {
                String::new()
            };
            let (kind, text) = match row.expires_at {
                Some(_) => (tz_core::content::kind::UNSUPPORTED, String::new()),
                None => (row.kind, r.with_names(row.text.as_deref().unwrap_or_default(), me, false)?),
            };
            Ok(vec![title, sender, kind.to_string(), text])
        })
    }

    /// Every UI read goes through here, on the UI thread. A read that takes
    /// longer than a frame (a WAL checkpoint, a big chat) is logged with its
    /// call site, at most about once a second, with the number of slow reads
    /// since the last line (ARC-03).
    #[track_caller]
    fn with_reader<T>(&self, f: impl FnOnce(&Reader) -> anyhow::Result<T>) -> anyhow::Result<T> {
        let started = std::time::Instant::now();
        let guard = self.reader.lock().unwrap();
        let waited = started.elapsed();
        let reader = guard.as_ref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        let result = f(reader);
        drop(guard);
        let total = started.elapsed();
        if total >= SLOW_READ {
            note_slow_read(std::panic::Location::caller(), waited, total);
        }
        result
    }

    fn command(&self, command: Command) {
        if let Some(account) = &self.account {
            account.send(command);
        }
    }

    #[track_caller]
    fn with_shared_media_reader<T>(&self, read: impl FnOnce(&Reader) -> anyhow::Result<T>) -> anyhow::Result<T> {
        let guard = self.shared_media_reader.lock().unwrap();
        if let Some(reader) = guard.as_ref() {
            return read(reader);
        }
        drop(guard);
        self.with_reader(read)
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
        mentions: Vec<String>,
        reply_to: &str,
        view_once: bool,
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
            mentions: pairs(&mentions),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
            view_once,
        })));
    }

    fn search_in_chat(&self, chat: &str, query: &str, limit: i64) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.search_in_chat(chat, query, limit)?.into_iter().map(|h| h.id).collect()))
    }

    /// Reads on the second connection: a long search must not hold up the
    /// screen's own reads.
    fn search_messages(&self, query: &str, limit: i64) -> anyhow::Result<Vec<SearchHitDto>> {
        self.with_shared_media_reader(|r| {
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

    fn fetch_business_profile(&self, jid: &str) {
        self.command(Command::FetchBusinessProfile { jid: jid.to_owned() });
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

    fn channel_op(&self, chat: &str, op: u8, name: &str, description: &str) {
        let op = match op {
            0 => account::GroupOp::CreateChannel { name: name.to_owned(), description: description.to_owned() },
            1 => account::GroupOp::EditChannel { name: name.to_owned(), description: description.to_owned() },
            2 => account::GroupOp::UnfollowChannel,
            3 => account::GroupOp::DeleteChannel,
            _ => return,
        };
        self.group(chat.to_owned(), op);
    }

    fn channel_about(&self, chat: &str) -> String {
        self.with_reader(|r| Ok(r.meta(&format!("channel_facts/{chat}"))?
            .and_then(|v| v.splitn(3, '\t').nth(2).map(str::to_owned))
            .unwrap_or_default()))
            .unwrap_or_default()
    }

    fn channel_followers(&self, chat: &str) -> i64 {
        self.with_reader(|r| Ok(r.meta(&format!("channel_facts/{chat}"))?
            .and_then(|v| v.split('\t').nth(1).and_then(|n| n.parse().ok()))
            .unwrap_or(0)))
            .unwrap_or(0)
    }

    fn channel_role(&self, chat: &str) -> i64 {
        self.with_reader(|r| Ok(r.meta(&format!("channel_facts/{chat}"))?
            .and_then(|v| v.split('\t').next().and_then(|role| role.parse().ok()))
            .unwrap_or(-1)))
            .unwrap_or(-1)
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

    fn fetch_profile(&self, revision: i64) -> bool {
        self.account.as_ref().is_some_and(|a| a.try_send(Command::FetchProfile { revision }))
    }

    fn set_profile_name(&self, name: &str) -> bool {
        self.account.as_ref().is_some_and(|a| a.try_send(Command::SetProfileName(name.to_owned())))
    }

    fn set_about(&self, text: &str) -> bool {
        self.account.as_ref().is_some_and(|a| a.try_send(Command::SetAbout(text.to_owned())))
    }

    fn set_profile_photo(&self, jpeg: &[u8]) -> bool {
        self.account.as_ref().is_some_and(|a| a.try_send(Command::SetProfilePhoto(jpeg.to_vec())))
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

    fn set_sync_group_reads(&self, on: bool) {
        self.command(Command::SetSyncGroupReads(on));
    }

    fn set_arrival_downloads(&self, mask: u32) {
        self.command(Command::SetArrivalDownloads(mask));
    }

    fn clean_old_media(&self) {
        self.command(Command::CleanOldMedia);
    }

    fn query_send_activity(&self) {
        if self.account.is_some() {
            self.command(Command::QuerySendActivity);
        } else {
            account::EventSink::emit(self.shared.as_ref(), 1, account::Event::SendActivity(false));
        }
    }

    fn cancel_failed(&self, chat: &str, id: &str) {
        self.command(Command::CancelFailed { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn set_private_group_reads(&self, on: bool) {
        self.command(Command::SetPrivateGroupReads(on));
    }

    fn set_keep_deleted(&self, mode: u8) {
        self.command(Command::SetKeepDeleted(mode));
    }

    fn set_keep_deleted_status(&self, on: bool) {
        self.command(Command::SetKeepDeletedStatus(on));
    }

    fn mentions_me(&self, chat: &str, id: &str) -> bool {
        self.with_reader(|r| r.mentions_me(chat, id)).unwrap_or(false)
    }

    fn take_call_video_frames(&self) -> Vec<ffi::VideoFrameDto> {
        let Some(account) = self.account.as_ref() else { return Vec::new() };
        account.video().take_remotes().into_iter().map(|(sender, f)| ffi::VideoFrameDto {
            width: f.width,
            height: f.height,
            orientation: f.orientation,
            rgba: f.rgba,
            sender,
        }).collect()
    }

    fn set_blocked(&self, jid: &str, blocked: bool) {
        self.command(Command::Block { jid: jid.to_owned(), blocked });
    }

    fn shared_counts(&self, chat: &str) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| Ok(r.shared_counts(chat)?.to_vec()))
    }

    fn shared_category_counts(&self, chat: &str) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| Ok(r.shared_category_counts(chat)?.to_vec()))
    }

    #[allow(clippy::too_many_arguments)]
    fn shared_media_page(
        &self,
        chat: &str,
        category: i64,
        has_cursor: bool,
        cursor_ts: i64,
        cursor_seq: i64,
        limit: i64,
        newest_first: bool,
        query: &str,
    ) -> anyhow::Result<ffi::SharedPageDto> {
        let cursor = has_cursor.then_some(Anchor { ts: cursor_ts, seq: cursor_seq });
        self.with_shared_media_reader(|r| {
            let page = r.shared_media_page(chat, category, cursor, limit, newest_first, Some(query))?;
            Ok(ffi::SharedPageDto {
                ids: page.items.into_iter().map(|i| i.id).collect(),
                has_more: page.has_more,
                next_ts: page.next_ts,
                next_seq: page.next_seq,
            })
        })
    }

    fn shared_media_months(&self, chat: &str, category: i64) -> anyhow::Result<Vec<ffi::SharedMonthDto>> {
        self.with_shared_media_reader(|r| {
            Ok(r.shared_media_months(chat, category)?
                .into_iter()
                .map(|m| ffi::SharedMonthDto {
                    year: m.year,
                    month: m.month,
                    count: m.count,
                    anchor_ts: m.anchor_ts,
                    anchor_seq: m.anchor_seq,
                })
                .collect())
        })
    }

    fn shared_media_days(&self, chat: &str, category: i64, bounds: Vec<i64>, query: &str) -> anyhow::Result<Vec<u8>> {
        self.with_shared_media_reader(|r| r.shared_media_days(chat, category, &bounds, query))
    }

    fn shared_media_items(&self, chat: &str, category: i64, ids: Vec<String>) -> anyhow::Result<Vec<ffi::SharedItemDto>> {
        use tz_core::{content, media, store::shared_category};

        let rows = self.with_shared_media_reader(|r| r.shared_media_rows(chat, category, &ids))?;
        Ok(rows.into_iter().map(|row| {
            let (link_title, link_url, link_description) = if category == shared_category::LINKS {
                let preview = (row.kind == content::kind::TEXT)
                    .then(|| row.raw.as_deref().and_then(|raw| content::text_extras(raw).0))
                    .flatten();
                match preview {
                    Some(p) if !p.url.is_empty() => (p.title, p.url, p.description),
                    _ => (String::new(), content::extract_links(row.text.as_deref()).into_iter().next().unwrap_or_default(), String::new()),
                }
            } else {
                (String::new(), String::new(), String::new())
            };
            let meta = if category == shared_category::LINKS {
                None
            } else {
                row.raw.as_deref().and_then(|raw| media::meta(raw, chat, &row.id))
            };
            let media_kind = meta.as_ref().map_or(-1, |m| m.kind);
            let mut meta = meta.unwrap_or_default();
            if row.from_me && row.kind == content::kind::AUDIO && meta.file_name.is_empty() {
                meta.file_name = row.text.clone().unwrap_or_default();
            }
            let cache = self.media.as_deref();
            let media_cached = media_kind >= 0 && cache.is_some_and(|c| c.contains(&meta.cache_name));
            let thumb_cached = !meta.server_thumb.is_empty() && cache.is_some_and(|c| c.contains(&meta.server_thumb));
            let media_thumb_wanted = !media_cached && !meta.server_thumb.is_empty()
                && !thumb_cached && row.can_export && !row.media_unavailable;
            let cached_thumbnail = if thumb_cached { std::mem::take(&mut meta.server_thumb) } else { String::new() };
            ffi::SharedItemDto {
                id: row.id, ts: row.anchor.ts, seq: row.anchor.seq, kind: row.kind,
                from_me: row.from_me, sender: row.sender, sender_name: row.sender_name.unwrap_or_default(),
                text: row.text.unwrap_or_default(), link_title, link_url, link_description,
                can_export: row.can_export,
                media_kind, media_size: meta.size, media_mime: meta.mime, media_file_name: files::clean_file_name(&meta.file_name),
                media_duration: meta.duration_secs, media_thumbnail: meta.thumbnail, media_cached,
                media_gif: meta.gif, media_unavailable: row.media_unavailable, media_thumb_wanted, cached_thumbnail,
            }
        }).collect())
    }

    #[allow(clippy::too_many_arguments)]
    fn chat_media_window(
        &self,
        chat: &str,
        category_mask: u32,
        has_center: bool,
        center_ts: i64,
        center_seq: i64,
        before: i64,
        after: i64,
    ) -> anyhow::Result<Vec<String>> {
        let center = has_center.then_some(Anchor { ts: center_ts, seq: center_seq });
        self.with_reader(|r| r.chat_media_window(chat, category_mask, center, before, after))
    }

    fn communities(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.communities()?.into_iter().map(|row| {
            [row.community, row.name, row.group, row.subject, row.flags.to_string(), row.members.to_string(),
             u8::from(row.joined).to_string(), u8::from(row.subgroups_known).to_string(),
             row.description, row.community_members.to_string()].join("\u{1f}")
        }).collect()))
    }

    fn community_summary(&self, jid: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.community_summary(jid)?.map(|s| vec![
            s.name, s.description, s.members.to_string(), s.groups_joined.to_string(),
            s.groups_total.to_string(), s.announcements,
        ]).unwrap_or_default()))
    }

    fn community_badges(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.community_badges()?.into_iter()
            .map(|(group, name, announcements)| [group, name, u8::from(announcements).to_string()].join("\u{1f}"))
            .collect()))
    }

    fn communities_status(&self) -> i32 {
        self.with_reader(|r| Ok(match r.meta("communities_status")?.as_deref() {
            Some("listed") => 1,
            Some("failed") => 2,
            _ => 0,
        })).unwrap_or(0)
    }

    fn refresh_communities(&self) {
        self.command(Command::RefreshCommunities);
    }

    fn link_previews_disabled(&self) -> bool {
        self.with_reader(|r| Ok(r.meta("link_previews_disabled")?.as_deref() == Some("1"))).unwrap_or(false)
    }

    fn labels(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.labels()?.into_iter()
            .map(|(id, name, color, count, kind)| {
                [id, name, color.to_string(), count.to_string(), kind.to_string()].join("\u{1f}")
            })
            .collect()))
    }

    fn favorite_chats(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.favorites()?))
    }

    fn set_favorite_chat(&self, chat: &str, favorite: bool) {
        self.command(Command::FavoriteChat { chat: chat.to_owned(), favorite });
    }

    fn label_chats(&self, label: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.label_chats(label)?))
    }

    fn community_of(&self, group: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| Ok(r.community_of(group)?.map(|(c, n)| vec![c, n]).unwrap_or_default()))
    }

    fn set_echo_suppression(&self, on: bool) {
        tz_core::calls::set_echo_suppression(on);
    }

    fn set_twelve_hours(&self, on: bool) {
        tz_core::content::set_twelve_hours(on);
    }

    fn set_call_devices(&self, input: &str, output: &str) {
        tz_core::calls::set_call_devices(input, output);
    }

    fn create_community_group(&self, community: &str, name: &str) {
        self.command(Command::CreateCommunityGroup { community: community.to_owned(), name: name.to_owned() });
    }

    fn create_community(&self, name: &str) {
        self.command(Command::CreateCommunity { name: name.to_owned() });
    }

    fn link_community_group(&self, community: &str, group: &str, link: bool) {
        self.command(Command::LinkCommunityGroup { community: community.to_owned(), group: group.to_owned(), link });
    }

    fn set_chat_label(&self, chat: &str, label: &str, on: bool) {
        self.command(Command::SetChatLabel { chat: chat.to_owned(), label: label.to_owned(), on });
    }

    fn join_community_group(&self, community: &str, group: &str) {
        self.command(Command::JoinCommunityGroup { community: community.to_owned(), group: group.to_owned() });
    }

    fn preview_community_group(&self, community: &str, group: &str) {
        self.command(Command::PreviewCommunityGroup { community: community.to_owned(), group: group.to_owned() });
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
                mentions: Vec::new(),
                reply_to: None, view_once: false,
            })
            .collect();
        self.command(Command::Schedule {
            chat: chat.to_owned(),
            at,
            text: text.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
            mentions: pairs(&mentions),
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

    fn media_breakdown(&self) -> Vec<ffi::StorageCategoryDto> {
        let Some(account) = &self.account else { return Vec::new() };
        let Ok(mut keep) = self.with_reader(|r| r.media_to_keep()) else { return Vec::new() };
        keep.extend(account.active_download_names());
        let categories = self.with_reader(|r| r.media_cache_categories()).unwrap_or_default();
        account
            .media()
            .breakdown(&categories, &keep)
            .into_iter()
            .map(|s| ffi::StorageCategoryDto {
                category: s.category as i32,
                files: s.files as i64,
                bytes: s.bytes as i64,
                clearable_files: s.clearable_files as i64,
                clearable_bytes: s.clearable_bytes as i64,
            })
            .collect()
    }

    fn clean_media(&self, days: u32) -> Vec<i64> {
        let Some(account) = &self.account else { return vec![0, 0] };
        let Ok(mut keep) = self.with_reader(|r| r.media_to_keep()) else { return vec![0, 0] };
        keep.extend(account.active_download_names());
        let before = (days > 0).then(|| {
            std::time::SystemTime::now() - std::time::Duration::from_secs(u64::from(days) * 86_400)
        });
        let (files, bytes) = account.media().sweep(before, &keep);
        log::info!("media cleanup: {files} files");
        vec![files as i64, bytes as i64]
    }

    fn clean_media_categories(&self, days: u32, category_mask: u32) -> Vec<i64> {
        let Some(account) = &self.account else { return vec![0, 0] };
        let Ok(mut keep) = self.with_reader(|r| r.media_to_keep()) else { return vec![0, 0] };
        keep.extend(account.active_download_names());
        let categories = self.with_reader(|r| r.media_cache_categories()).unwrap_or_default();
        let before = (days > 0).then(|| {
            std::time::SystemTime::now() - std::time::Duration::from_secs(u64::from(days) * 86_400)
        });
        let (files, bytes) = account.media().sweep_categories(before, &keep, &categories, category_mask);
        log::info!("media category cleanup (mask {category_mask:#x}): {files} files");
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
                mentions: pairs(&m.mentions),
                reply_to: None, view_once: false,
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

    fn set_draft(&self, chat: &str, text: &str, reply_to: &str, suppressed_preview: &str) {
        self.command(Command::SetDraft {
            chat: chat.to_owned(),
            text: text.to_owned(),
            reply_to: (!reply_to.is_empty()).then(|| reply_to.to_owned()),
            suppressed_preview: (!suppressed_preview.is_empty()).then(|| suppressed_preview.to_owned()),
        });
    }

    fn pair_with_code(&self, phone: &str) {
        self.command(Command::PairWithCode { phone: phone.to_owned() });
    }

    fn cancel_pair_code(&self) {
        self.command(Command::CancelPairCode);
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

    fn create_event(&self, chat: &str, name: &str, description: &str, location: &str, start: i64) {
        self.command(Command::CreateEvent {
            chat: chat.to_owned(),
            event: tz_core::account::NewEvent {
                name: name.to_owned(),
                description: description.to_owned(),
                location: location.to_owned(),
                start,
                ..Default::default()
            },
        });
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
        self.with_reader(|r| Ok(r.starred_messages(limit)?.into_iter().map(listed_hit).collect()))
    }

    fn call_messages(&self, missed: bool, limit: i64) -> anyhow::Result<Vec<SearchHitDto>> {
        self.with_reader(|r| Ok(r.call_messages(missed, limit)?.into_iter().map(listed_hit).collect()))
    }

    fn message_receipts(&self, chat: &str, id: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.receipts(chat, id)?
                .into_iter()
                .flat_map(|(who, d, rd, p)| [who, d.to_string(), rd.to_string(), p.to_string()])
                .collect())
        })
    }

    fn message_receipt_summary(&self, chat: &str, id: &str) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| {
            let s = r.receipt_summary(chat, id)?;
            Ok(vec![
                i64::from(s.is_group),
                i64::from(s.membership_known),
                s.applicable_recipients,
                s.delivered_count,
                s.read_count,
                s.played_count,
                s.aggregate_status,
            ])
        })
    }

    fn reactors(&self, chat: &str, ids: Vec<String>) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.reactors(chat, &ids)?
                .into_iter()
                .flat_map(|r| [r.sender, r.emoji, if r.me { "1".into() } else { "0".into() }, r.message])
                .collect())
        })
    }

    fn bubble_of(&self, chat: &str, id: &str) -> anyhow::Result<String> {
        self.with_reader(|r| r.bubble_of(chat, id))
    }

    #[allow(clippy::too_many_arguments)]
    fn message_page(
        &self, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, inclusive: bool, before: i64, after: i64,
    ) -> anyhow::Result<Vec<MessageDto>> {
        let guard = self.page_reader.lock().unwrap();
        let reader = guard.as_ref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        let anchor = has_anchor.then_some(Anchor { ts: anchor_ts, seq: anchor_seq });
        let mut rows = Vec::new();
        if before > 0 {
            let from = anchor.map(|a| Anchor { ts: a.ts, seq: a.seq + i64::from(inclusive) });
            rows = reader.messages_before(chat, from, before)?;
        }
        if let Some(anchor) = anchor.filter(|_| after > 0) {
            rows.extend(reader.messages_after(chat, anchor, after)?);
        }
        Ok(rows.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect())
    }

    fn draft(&self, chat: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            Ok(r.draft(chat)?
                .map(|(text, reply, suppressed)| {
                    vec![text, reply.unwrap_or_default(), suppressed.unwrap_or_default()]
                })
                .unwrap_or_default())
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

    fn set_favorite_sticker(&self, chat: &str, id: &str, favorite: bool) {
        self.command(Command::FavoriteSticker { chat: chat.to_owned(), id: id.to_owned(), favorite });
    }

    fn sticker_sound_path(&self, chat: &str, id: &str) -> String {
        let Some(cache) = self.media.as_deref() else { return String::new() };
        let result: anyhow::Result<String> = (|| {
            if !self.with_reader(|r| r.can_export(chat, id))? { return Ok(String::new()); }
            let Some(raw) = self.with_reader(|r| r.message_raw(chat, id))? else { return Ok(String::new()) };
            let Some(audio) = tz_core::content::sticker_audio_raw(&raw) else { return Ok(String::new()) };
            let Some(meta) = tz_core::media::meta(&audio, chat, &format!("{id}#audio")) else { return Ok(String::new()) };
            let Some(bytes) = cache.get(&meta.cache_name)? else { return Ok(String::new()) };
            std::fs::create_dir_all(&self.open_dir)?;
            let path = self.open_dir.join(open_file_name(&meta));
            std::fs::write(&path, bytes)?;
            files::mark_from_internet(&path);
            Ok(path.to_string_lossy().into_owned())
        })();
        result.unwrap_or_default()
    }

    fn set_chat_privacy(&self, chat: &str, flags: i64) {
        self.command(Command::SetChatPrivacy { chat: chat.to_owned(), flags });
    }

    fn chat_privacy(&self, chat: &str) -> anyhow::Result<i64> {
        self.with_reader(|r| Ok(r.chat_privacy(chat)?))
    }

    fn set_local_pin(&self, chat: &str, pinned: bool) {
        self.command(Command::LocalPin { chat: chat.to_owned(), pinned });
    }

    fn sync_with_phone(&self) {
        self.command(Command::SyncWithPhone);
    }

    fn request_full_history(&self) {
        self.command(Command::RequestFullHistory);
    }

    fn full_history_status(&self) {
        self.command(Command::FullHistoryStatus);
    }

    fn set_deep_history(&self, on: bool) {
        self.command(Command::SetDeepHistory(on));
    }

    fn deep_history_status(&self) {
        self.command(Command::DeepHistoryStatus);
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

    fn download_thumb(&self, chat: &str, id: &str) {
        self.command(Command::DownloadThumb { chat: chat.to_owned(), id: id.to_owned() });
    }

    fn download_media(&self, chat: &str, id: &str) {
        if chat == account::FAVORITE_STICKERS {
            self.command(Command::DownloadFavorite { hash: id.to_owned() });
        } else {
            self.command(Command::Download { chat: chat.to_owned(), id: id.to_owned() });
        }
    }

    fn prefetch_media(&self, chat: &str, ids: Vec<String>) {
        if !ids.is_empty() && chat != account::FAVORITE_STICKERS {
            self.command(Command::PrefetchMedia { chat: chat.to_owned(), ids });
        }
    }

    fn cached_media(&self, chat: &str, id: &str) -> anyhow::Result<Option<(tz_core::media::MediaMeta, Vec<u8>)>> {
        let Some(cache) = self.media.as_deref() else { return Ok(None) };
        if chat == account::FAVORITE_STICKERS {
            let Some(raw) = self.with_reader(|r| r.favorite_sticker(id))? else { return Ok(None) };
            let Some(meta) = tz_core::media::meta(&raw, chat, id) else { return Ok(None) };
            return Ok(cache.get(&meta.cache_name)?.map(|bytes| (meta, bytes)));
        }
        let row = self.with_reader(|r| viewable(r, chat, id))?;
        let Some(meta) = row.and_then(|m| m.media) else { return Ok(None) };
        Ok(cache.get(&meta.cache_name)?.map(|bytes| (meta, bytes)))
    }

    fn open_media_stream(&self, chat: &str, id: &str, for_export: bool) -> anyhow::Result<Box<MediaStream>> {
        let cache = self.media.as_deref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        let row = self.with_reader(|r| {
            if for_export {
                anyhow::ensure!(r.can_export(chat, id)?, "media cannot be exported");
            }
            viewable(r, chat, id)
        })?;
        let message = row.ok_or_else(|| anyhow::anyhow!("no media"))?;
        if for_export {
            anyhow::ensure!(!message.deleted && message.expires_at.is_none()
                && message.kind != tz_core::content::kind::VIEW_ONCE, "media cannot be exported");
        }
        let meta = message.media.ok_or_else(|| anyhow::anyhow!("no media"))?;
        let reader = cache.open(&meta.cache_name)?.ok_or_else(|| anyhow::anyhow!("not downloaded"))?;
        Ok(Box::new(MediaStream { source: StreamSource::Whole(reader), expires_at: message.expires_at }))
    }

    fn open_arriving_stream(&self, chat: &str, id: &str) -> anyhow::Result<Box<MediaStream>> {
        let cache = self.media.as_deref().ok_or_else(|| anyhow::anyhow!("no account open"))?;
        let (rows, raw) = self.with_reader(|r| Ok((r.messages_by_id(chat, &[id.to_owned()])?, r.message_raw(chat, id)?)))?;
        let message = rows.into_iter().next().ok_or_else(|| anyhow::anyhow!("no media"))?;
        let meta = message.media.ok_or_else(|| anyhow::anyhow!("no media"))?;
        let key = raw
            .as_deref()
            .and_then(tz_core::arriving::StreamKey::from_raw)
            .ok_or_else(|| anyhow::anyhow!("can't be checked while it downloads"))?;
        let reader = tz_core::arriving::ArrivingReader::open(cache, &meta.cache_name, key)?
            .ok_or_else(|| anyhow::anyhow!("not downloading"))?;
        Ok(Box::new(MediaStream { source: StreamSource::Arriving(Box::new(reader)), expires_at: message.expires_at }))
    }

    fn media_bytes(&self, chat: &str, id: &str) -> anyhow::Result<Vec<u8>> {
        Ok(self.cached_media(chat, id)?.map(|(_, bytes)| bytes).unwrap_or_default())
    }

    fn open_media(&self, chat: &str, id: &str) -> anyhow::Result<String> {
        if chat != account::FAVORITE_STICKERS && !self.with_reader(|r| r.can_export(chat, id))? {
            return Ok(String::new());
        }
        let Some((meta, bytes)) = self.cached_media(chat, id)? else { return Ok(String::new()) };
        std::fs::create_dir_all(&self.open_dir)?;
        let name = open_file_name(&meta);
        let path = self.open_dir.join(&name);
        std::fs::write(&path, bytes)?;
        files::mark_from_internet(&path);
        Ok(path.to_string_lossy().into_owned())
    }

    fn forward(&self, chat: &str, id: &str, to: Vec<String>) {
        self.command(Command::Forward { chat: chat.to_owned(), id: id.to_owned(), to });
    }

    fn forward_album(&self, chat: &str, ids: Vec<String>, to: Vec<String>) {
        self.command(Command::ForwardAlbum { chat: chat.to_owned(), ids, to });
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

    fn set_locked(&self, chat: &str, locked: bool) {
        self.command(Command::Lock { chat: chat.to_owned(), locked });
    }

    fn report(&self, chat: &str, message: &str) {
        self.command(Command::Report { chat: chat.to_owned(), message: message.to_owned() });
    }

    fn locked_summary(&self) -> anyhow::Result<Vec<i64>> {
        self.with_reader(|r| {
            let (count, unread) = r.locked_summary()?;
            Ok(vec![count, unread])
        })
    }

    fn locked_chat_list(&self, offset: i64, limit: i64) -> anyhow::Result<Vec<ChatDto>> {
        let now = now_secs();
        self.with_reader(|r| Ok(r.locked_chat_list(offset, limit)?.into_iter().map(|c| chat_dto(c, now)).collect()))
    }

    fn locked_chat_by_id(&self, chat: &str) -> anyhow::Result<Vec<ChatDto>> {
        let now = now_secs();
        self.with_reader(|r| Ok(r.locked_chat_row(chat)?.into_iter().map(|c| chat_dto(c, now)).collect()))
    }

    fn chat_list(&self, archived: bool, offset: i64, limit: i64) -> anyhow::Result<Vec<ChatDto>> {
        let now = now_secs();
        self.with_reader(|r| Ok(r.chat_list(archived, offset, limit)?.into_iter().map(|c| chat_dto(c, now)).collect()))
    }

    // Zero or one chat: the list row of `chat`, without loading the list.
    fn chat_by_id(&self, chat: &str) -> anyhow::Result<Vec<ChatDto>> {
        let now = now_secs();
        self.with_reader(|r| Ok(r.chat_row(chat)?.into_iter().map(|c| chat_dto(c, now)).collect()))
    }

    // [unmuted, muted] unread: messages, or chats when `messages` is false.
    fn unread_totals(&self, messages: bool) -> anyhow::Result<Vec<i64>> {
        let now = now_secs();
        self.with_reader(|r| {
            let mut totals = vec![0, 0];
            for (unread, mutes) in r.unread_chats()? {
                totals[usize::from(mutes.is_muted(now))] += if messages { unread } else { 1 };
            }
            Ok(totals)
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

    fn contact_saved(&self, jid: &str) -> anyhow::Result<bool> {
        self.with_reader(|r| Ok(r.contact_saved(jid)?))
    }

    fn contact_saved_names(&self, jid: &str) -> anyhow::Result<Vec<String>> {
        let (full, first) = self.with_reader(|r| r.contact_saved_names(jid))?;
        Ok(if full.is_empty() && first.is_empty() { Vec::new() } else { vec![full, first] })
    }

    fn save_contact(&self, jid: &str, full_name: &str, first_name: &str, on_phone: bool) {
        self.command(Command::SaveContact {
            jid: jid.to_owned(),
            full_name: full_name.to_owned(),
            first_name: first_name.to_owned(),
            on_phone,
        });
    }

    fn keep_message(&self, chat: &str, id: &str, keep: bool) {
        self.command(Command::KeepMessage { chat: chat.to_owned(), id: id.to_owned(), keep });
    }

    fn messages_before(&self, chat: &str, has_anchor: bool, anchor_ts: i64, anchor_seq: i64, limit: i64) -> anyhow::Result<Vec<MessageDto>> {
        let anchor = has_anchor.then_some(Anchor { ts: anchor_ts, seq: anchor_seq });
        self.with_reader(|r| Ok(r.messages_before(chat, anchor, limit)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn messages_after(&self, chat: &str, anchor_ts: i64, anchor_seq: i64, limit: i64) -> anyhow::Result<Vec<MessageDto>> {
        let anchor = Anchor { ts: anchor_ts, seq: anchor_seq };
        self.with_reader(|r| Ok(r.messages_after(chat, anchor, limit)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn active_statuses(&self) -> anyhow::Result<Vec<MessageDto>> {
        self.with_reader(|r| Ok(r.active_statuses(now_secs())?.into_iter()
            .map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn is_me(&self, user: &str) -> anyhow::Result<bool> {
        self.with_reader(|r| Ok(r.is_me(user)?))
    }

    fn with_names(&self, text: &str, me: &str, notice: bool) -> anyhow::Result<String> {
        self.with_reader(|r| r.with_names(text, me, notice))
    }

    fn for_editing(&self, text: &str, me: &str) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| {
            let (text, mentions) = r.for_editing(text, me)?;
            Ok(std::iter::once(text).chain(mentions.into_iter().flat_map(|(name, jid)| [name, jid])).collect())
        })
    }

    fn my_jid(&self) -> anyhow::Result<String> {
        self.with_reader(|r| Ok(r.my_jid()?.unwrap_or_default()))
    }

    fn status_muted(&self) -> anyhow::Result<Vec<String>> {
        self.with_reader(|r| r.status_muted())
    }

    fn status_privacy(&self) -> anyhow::Result<String> {
        self.with_reader(|r| Ok(r.status_privacy()?.unwrap_or_default()))
    }

    fn publish_status(&self, text: &str, color: u32, font: i32, items: Vec<OutgoingMediaDto>) {
        let media = items.into_iter().next().map(|m| Box::new(account::OutgoingMedia {
            chat: tz_core::store::STATUS_CHAT.to_owned(), kind: m.kind, bytes: m.bytes, file_name: m.file_name,
            mime: m.mime, width: m.width, height: m.height, thumbnail: m.thumbnail, duration_secs: m.duration_secs,
            waveform: Vec::new(), album: None, caption: m.caption, mentions: Vec::new(), reply_to: None, view_once: false,
        }));
        self.command(Command::PublishStatus { text: text.to_owned(), color, font, media });
    }

    fn revoke_status(&self, id: &str) {
        self.command(Command::RevokeStatus { id: id.to_owned() });
    }

    fn mute_status(&self, sender: &str, muted: bool) {
        self.command(Command::MuteStatus { sender: sender.to_owned(), muted });
    }

    fn read_status(&self, id: &str) {
        self.command(Command::ReadStatus { id: id.to_owned() });
    }

    fn react_status(&self, id: &str, emoji: &str) {
        self.command(Command::ReactStatus { id: id.to_owned(), emoji: emoji.to_owned() });
    }

    fn reply_status(&self, id: &str, text: &str) {
        self.command(Command::ReplyStatus { id: id.to_owned(), text: text.to_owned() });
    }

    fn messages_by_id(&self, chat: &str, ids: Vec<String>) -> anyhow::Result<Vec<MessageDto>> {
        self.with_reader(|r| Ok(r.messages_by_id(chat, &ids)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
    }

    fn own_view_once(&self, chat: &str, id: &str) -> anyhow::Result<Vec<MessageDto>> {
        self.with_reader(|r| Ok(r.own_view_once(chat, id)?.into_iter().map(|m| message_dto(m, self.media.as_deref())).collect()))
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
            mentions: pairs(&mentions),
            preview: (!preview_url.is_empty()).then(|| tz_core::content::LinkPreview {
                url: preview_url.to_owned(),
                title: preview_title.to_owned(),
                description: preview_description.to_owned(),
                thumbnail: preview_thumbnail.to_vec(),
            }),
        });
    }

    fn edit_message(&self, chat: &str, id: &str, text: &str, mentions: Vec<String>) {
        self.command(Command::Edit {
            chat: chat.to_owned(),
            id: id.to_owned(),
            text: text.to_owned(),
            mentions: pairs(&mentions),
        });
    }

    fn post_to_channel(&self, chat: &str, text: &str) {
        self.command(Command::PostToChannel { chat: chat.to_owned(), text: text.to_owned() });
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

    fn reload_history(&self, chat: &str, id: &str, from_me: bool, ts: i64) {
        self.command(Command::ReloadHistory {
            chat: chat.to_owned(),
            id: id.to_owned(),
            from_me,
            ts,
        });
    }

    fn set_background_history_sync(&self, enabled: bool) {
        self.command(Command::SetBackgroundHistorySync(enabled));
    }

    fn chat_history_state(&self, chat: &str) -> anyhow::Result<i64> {
        self.with_reader(|r| r.chat_history_state(chat).map(|s| s as i64))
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
        self.shared.waker.kill();
        for mut background in std::mem::take(self.background.get_mut().unwrap()) {
            background.account.shutdown();
        }
        *self.reader.lock().unwrap() = None;
        *self.shared_media_reader.lock().unwrap() = None;
        *self.page_reader.lock().unwrap() = None;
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

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicUsize;

    #[test]
    fn log_lines_mask_phone_numbers_and_ids() {
        assert_eq!(redact_ids("to 5511987654321@s.whatsapp.net ok"), "to …21@s.whatsapp.net ok");
        assert_eq!(redact_ids("5511987654321:12@s.whatsapp.net"), "…21:12@s.whatsapp.net");
        assert_eq!(redact_ids("lid 123456789012345@lid, group 120363041234567890@g.us"), "lid …45@lid, group …90@g.us");
        assert_eq!(redact_ids("call +5511987654321 now"), "call +…21 now");
        // Counts, sizes, short ids and hex message ids stay readable.
        assert_eq!(redact_ids("36923 messages, 4194304 bytes, 3EB0123456789A, 1234@x"), "36923 messages, 4194304 bytes, 3EB0123456789A, 1234@x");
        assert_eq!(redact_ids("status@broadcast"), "status@broadcast");
    }

    extern "C" fn count_wake(ctx: *mut c_void) {
        let count = unsafe { &*(ctx as *const AtomicUsize) };
        count.fetch_add(1, Ordering::SeqCst);
    }

    #[test]
    fn waker_skips_callback_after_shutdown() {
        let count = AtomicUsize::new(0);
        let waker = Waker {
            func: count_wake,
            ctx: (&count as *const AtomicUsize) as usize,
            alive: std::sync::RwLock::new(true),
            pending: AtomicBool::new(false),
            sent: AtomicU64::new(0),
        };
        waker.wake();
        assert_eq!(count.load(Ordering::SeqCst), 1);
        waker.pending.store(false, Ordering::Release);
        waker.kill();
        waker.wake();
        assert_eq!(count.load(Ordering::SeqCst), 1);
    }

    extern "C" fn slow_wake(ctx: *mut c_void) {
        let state = unsafe { &*(ctx as *const (AtomicUsize, AtomicBool)) };
        state.0.fetch_add(1, Ordering::SeqCst);
        std::thread::sleep(Duration::from_millis(200));
        // `kill` must not have returned while this ran.
        state.1.store(true, Ordering::SeqCst);
    }

    #[test]
    fn shutdown_waits_for_a_running_wake() {
        let state = Box::leak(Box::new((AtomicUsize::new(0), AtomicBool::new(false))));
        let waker = std::sync::Arc::new(Waker {
            func: slow_wake,
            ctx: (state as *const (AtomicUsize, AtomicBool)) as usize,
            alive: std::sync::RwLock::new(true),
            pending: AtomicBool::new(false),
            sent: AtomicU64::new(0),
        });
        let thread = {
            let waker = waker.clone();
            std::thread::spawn(move || waker.wake())
        };
        while state.0.load(Ordering::SeqCst) == 0 {
            std::thread::yield_now();
        }
        waker.kill();
        assert!(state.1.load(Ordering::SeqCst), "kill returned while the callback ran");
        thread.join().unwrap();
        waker.pending.store(false, Ordering::Release);
        waker.wake();
        assert_eq!(state.0.load(Ordering::SeqCst), 1, "no callback after kill");
    }
}
