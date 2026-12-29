//! Encrypted local archive: chats and messages, paged for the UI.
//!
//! One writer connection is owned by the core's account worker. The UI reads
//! through separate read-only connections (WAL mode lets them run while the
//! writer commits), so opening or scrolling a chat never waits for sync.
//!
//! Schema design notes (independent implementation; ZapFast's archive was used
//! as a reference for what WhatsApp data must be kept):
//! - `messages.raw` keeps the original protobuf, because media keys and
//!   anything not yet modelled live there and must survive app upgrades.
//! - Paging uses the keyset `(chat, ts, seq)`, never OFFSET, so the cost of
//!   loading a page does not depend on how deep in history it is.
//! - Chat ids are canonical JIDs: a privacy id (`@lid`) is stored under its
//!   phone-number JID once the mapping is known (see `lids`). A chat stored
//!   under its `@lid` before the mapping arrived is merged (`merge_lid`).
//! - Delivery is unordered: history sync chunks, live messages, offline
//!   bursts and on-demand answers can each carry the same message, or an
//!   edit/revoke/receipt before the message it targets. Writes are therefore
//!   idempotent, and operations on a message that is not stored yet wait in
//!   `pending_ops` until it is. A re-delivered original never undoes an edit
//!   or a revoke.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::HashMap;
use std::path::Path;

use anyhow::{Context, Result, bail};
use rusqlite::{Connection, OpenFlags, OptionalExtension, params};
use zeroize::Zeroizing;

use crate::content;

/// How long an operation waits for its target message.
const PENDING_OP_TTL_SECS: i64 = 14 * 24 * 3600;

/// Kinds of `pending_ops` rows.
mod pending_op {
    pub const EDIT: i64 = 1;
    pub const REVOKE: i64 = 2;
    pub const STATUS: i64 = 3;
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

/// Remote history availability for a chat, derived from WhatsApp's
/// `EndOfHistoryTransferType` without conflating empty responses or timeouts
/// with remote exhaustion.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
#[repr(i64)]
pub enum RemoteHistoryState {
    #[default]
    Unknown = 0,
    MoreAvailable = 1,
    NoMore = 2,
    NoAccess = 3,
}

impl RemoteHistoryState {
    pub fn from_i64(v: i64) -> Self {
        match v {
            1 => Self::MoreAvailable,
            2 => Self::NoMore,
            3 => Self::NoAccess,
            _ => Self::Unknown,
        }
    }
}

/// Result of `Reader::integrity`. The first four fields are sizes; the
/// rest count invariant violations and must be zero.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Integrity {
    pub messages: i64,
    pub chats: i64,
    /// Our messages waiting for a server ack.
    pub outbox: i64,
    /// Operations waiting for their target message.
    pub pending_ops: i64,
    /// Breakdown of `pending_ops` (usually targets older than the synced history).
    pub pending_edits: i64,
    pub pending_revokes: i64,
    pub pending_receipts: i64,
    /// A revoked message still holds text or protobuf.
    pub revoked_with_content: i64,
    /// A chat stored under a privacy id whose phone number is known
    /// (the same person would show twice).
    pub mapped_lid_chats: i64,
    /// A message sender stored under a privacy id whose phone number is known.
    pub mapped_lid_senders: i64,
    /// A waiting operation whose target is stored (it should have applied).
    pub stale_pending_ops: i64,
    /// Chats that have messages but no chat row.
    pub orphan_messages: i64,
    /// A chat's last_ts is older than its newest message (wrong list order).
    pub chat_ts_behind: i64,
    /// An out-of-range status, or a status on an incoming message.
    pub bad_status: i64,
    pub negative_unread: i64,
}

impl Integrity {
    pub fn violations(&self) -> i64 {
        self.revoked_with_content
            + self.mapped_lid_chats
            + self.mapped_lid_senders
            + self.stale_pending_ops
            + self.orphan_messages
            + self.chat_ts_behind
            + self.bad_status
            + self.negative_unread
    }
}

/// A message of ours waiting for the server's ack.
#[derive(Debug, Clone, PartialEq)]
pub struct OutboxRow {
    pub chat: String,
    pub id: String,
    pub text: Option<String>,
    pub raw: Option<Vec<u8>>,
}

/// SY S2: the one display-name precedence, as a SQL expression. `$c` is a
/// `contacts` alias joined on `$jid`. Saved full name, saved first name,
/// business name, then push name (as `~Name` for a LID nobody resolved yet).
/// Empty strings never count. NULL means the UI's fallback title: the
/// phone number for a PN, "Unknown contact" for a LID.
macro_rules! display_name {
    ($c:literal, $jid:literal) => {
        concat!(
            "coalesce(nullif(", $c, ".full_name, ''), nullif(", $c, ".first_name, ''), ",
            "(SELECT nullif(name, '') FROM business_names WHERE jid = ", $jid, "), ",
            "CASE WHEN ", $jid, " LIKE '%@lid' THEN '~' || nullif(", $c, ".push_name, '') ",
            "ELSE nullif(", $c, ".push_name, '') END)"
        )
    };
}

/// What recording a LID↔PN pair did (SY S3).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LidLink {
    New,
    /// Already stored, same pair.
    Known,
    /// The LID or the number is mapped to something else: first wins.
    Conflict,
}

/// The chat list's columns (see `chat_list_row`).
const CHAT_LIST_SELECT: &str = concat!("SELECT ch.id, ch.name, ch.kind, ch.last_ts, ch.unread, ch.pinned, ch.muted_until, ch.archived,
                    coalesce(nullif(ch.name, ''), ", display_name!("ct", "ch.id"), "),
                    -- A kept deletion shown covered (2) or folded (3) stays hidden here too.
                    CASE WHEN m.revoked = 2 AND (SELECT value FROM meta WHERE key = 'keep_revoked') IN ('2', '3')
                         THEN NULL ELSE m.text END,
                    CASE WHEN m.revoked = 2 AND (SELECT value FROM meta WHERE key = 'keep_revoked') IN ('2', '3')
                         THEN 10 ELSE m.kind END,
                    m.from_me, m.status,
                    ", display_name!("mc", "m.sender"), ",
                    d.text, ch.ephemeral, ch.marked_unread, lp.ts IS NOT NULL, coalesce(bn.verified, 0), ch.local_muted_until,
                    -- A reaction to a message of ours, newer than the last message.
                    CASE WHEN rm.from_me = 1 AND rm.revoked = 0 AND lr.ts >= coalesce(m.ts, 0) * 1000
                              AND lr.sender NOT IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))
                         THEN lr.emoji END,
                    ", display_name!("rc", "lr.sender"), ", rm.kind, rm.text
             FROM chats ch
             LEFT JOIN local_pins lp ON lp.chat = ch.id
             LEFT JOIN business_names bn ON bn.jid = ch.id
             LEFT JOIN contacts ct ON ct.jid = ch.id
             LEFT JOIN drafts d ON d.chat = ch.id
             LEFT JOIN messages m ON m.seq = (
                -- 15: a system note is not the chat's last message.
                SELECT seq FROM messages WHERE chat = ch.id AND kind != 15 AND (expires_at IS NULL OR expires_at > unixepoch())
                ORDER BY ts DESC, seq DESC LIMIT 1)
             LEFT JOIN contacts mc ON mc.jid = m.sender
             LEFT JOIN reactions lr ON lr.rowid = (
                SELECT rowid FROM reactions WHERE chat = ch.id AND emoji <> '' ORDER BY ts DESC LIMIT 1)
             LEFT JOIN messages rm ON rm.seq = coalesce(
                (SELECT seq FROM messages WHERE chat = ch.id AND id = lr.msg_id),
                -- To an album as a whole: its first photo (see `ALBUM_LEAD`).
                (SELECT seq FROM messages WHERE chat = ch.id AND album = lr.msg_id AND revoked != 1 ORDER BY ts, seq LIMIT 1))
             LEFT JOIN contacts rc ON rc.jid = lr.sender");

/// Chats the list shows: not communities' hidden parents, not status, not
/// locked on the phone.
/// ZF10: a community parent is never a chat row (its groups are).
const CHAT_LIST_VISIBLE: &str = "ch.kind != 4 AND ch.id != 'status@broadcast' AND ch.locked = 0
    AND ch.id NOT IN (SELECT jid FROM communities)
    AND NOT EXISTS (SELECT 1 FROM group_info pg WHERE pg.jid = ch.id AND pg.is_parent = 1)";
/// The same, for the locked folder (the caller adds `ch.locked = 1`).
const CHAT_LIST_LOCKED: &str = "ch.kind != 4 AND ch.id != 'status@broadcast'
    AND ch.id NOT IN (SELECT jid FROM communities)
    AND NOT EXISTS (SELECT 1 FROM group_info pg WHERE pg.jid = ch.id AND pg.is_parent = 1)";

fn chat_list_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<ChatListRow> {
    Ok(ChatListRow {
        chat: ChatRow {
            id: r.get(0)?,
            name: r.get(1)?,
            kind: r.get(2)?,
            last_ts: r.get(3)?,
            unread: r.get(4)?,
            pinned: r.get(5)?,
            muted_until: r.get(6)?,
            archived: r.get(7)?,
        },
        title: r.get(8)?,
        last_text: r.get(9)?,
        last_kind: r.get::<_, Option<i64>>(10)?.unwrap_or(-1),
        last_from_me: r.get::<_, Option<bool>>(11)?.unwrap_or(false),
        last_status: r.get::<_, Option<i64>>(12)?.unwrap_or(0),
        last_sender_name: r.get(13)?,
        draft: r.get(14)?,
        ephemeral: r.get(15)?,
        marked_unread: r.get(16)?,
        local_pinned: r.get(17)?,
        verified: r.get(18)?,
        local_muted_until: r.get(19)?,
        reaction: match r.get::<_, Option<String>>(20)? {
            Some(emoji) => Some(LastReaction { emoji, sender_name: r.get(21)?, kind: r.get(22)?, text: r.get(23)? }),
            None => None,
        },
    })
}

/// 32-byte SQLCipher key. Passed as a raw key (`x'..'`), so no KDF runs on open.
pub struct StoreKey(Zeroizing<[u8; 32]>);

impl StoreKey {
    pub fn from_bytes(bytes: [u8; 32]) -> Self {
        Self(Zeroizing::new(bytes))
    }

    pub fn clone_key(&self) -> Self {
        Self(Zeroizing::new(*self.0))
    }

    /// Raw key bytes, for deriving sibling keys (the media cache).
    pub(crate) fn bytes(&self) -> &[u8; 32] {
        &self.0
    }

    pub(crate) fn cipher_literal(&self) -> Zeroizing<String> {
        use std::fmt::Write;
        let mut s = Zeroizing::new(String::with_capacity(67));
        s.push_str("x'");
        for b in self.0.iter() {
            write!(&mut *s, "{b:02x}").expect("write to String");
        }
        s.push('\'');
        s
    }
}

pub mod shared_category {
    pub const PHOTOS: i64 = 0;
    pub const VIDEOS: i64 = 1;
    pub const GIFS: i64 = 2;
    pub const FILES: i64 = 3;
    pub const LINKS: i64 = 4;
    pub const AUDIO: i64 = 5;
    pub const VOICE: i64 = 6;
    pub const POLLS: i64 = 7;
    pub const COUNT: usize = 8;
    pub const MEDIA: i64 = 8;
    pub const FILES_AND_AUDIO: i64 = 9;
    pub const PHOTO_VIDEO: i64 = 10;

    pub(super) fn buckets(category: i64) -> Vec<i64> {
        match category {
            MEDIA => vec![PHOTOS, VIDEOS, GIFS],
            FILES_AND_AUDIO => vec![FILES, AUDIO],
            PHOTO_VIDEO => vec![PHOTOS, VIDEOS],
            _ => vec![category],
        }
    }
}

/// One indexed item inside a shared media category.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SharedMediaEntry {
    pub id: String,
    pub category: i64,
    pub ts: i64,
    pub seq: i64,
}

/// Keyset-paged shared media query result.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct SharedMediaPage {
    pub items: Vec<SharedMediaEntry>,
    pub has_more: bool,
    pub next_ts: i64,
    pub next_seq: i64,
}

pub struct SharedMediaRow {
    pub id: String,
    pub anchor: Anchor,
    pub kind: i64,
    pub from_me: bool,
    pub sender: String,
    pub sender_name: Option<String>,
    pub text: Option<String>,
    pub raw: Option<Vec<u8>>,
    pub can_export: bool,
    pub media_unavailable: bool,
}

const SCHEMA_VERSION: i64 = 44;
const INBOX_MAX_ATTEMPTS: i64 = 6;
/// Business lookups take the authors of each group's newest messages, in
/// groups active this recently.
const BUSINESS_RECENT_GROUP_MESSAGES: i64 = 50;
const BUSINESS_RECENT_GROUP_SECS: i64 = 30 * 86_400;
const INBOX_GIVE_UP_SECS: i64 = 86_400;

pub mod app_state_flag {
    pub const PIN: i64 = 1 << 0;
    pub const ARCHIVE: i64 = 1 << 1;
    pub const MUTE: i64 = 1 << 2;
    pub const READ: i64 = 1 << 3;
}

const SCHEMA: &str = "
CREATE TABLE IF NOT EXISTS meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS chats (
    id          TEXT PRIMARY KEY,
    name        TEXT,
    kind        INTEGER NOT NULL DEFAULT 0,   -- ChatKind
    last_ts     INTEGER NOT NULL DEFAULT 0,
    unread      INTEGER NOT NULL DEFAULT 0,
    pinned      INTEGER NOT NULL DEFAULT 0,   -- pin timestamp, 0 = not pinned
    muted_until INTEGER NOT NULL DEFAULT 0,
    local_muted_until INTEGER NOT NULL DEFAULT 0,
    archived    INTEGER NOT NULL DEFAULT 0,
    ephemeral   INTEGER NOT NULL DEFAULT 0,   -- disappearing messages timer, seconds (0 = off)
    ephemeral_at INTEGER NOT NULL DEFAULT 0,
    marked_unread INTEGER NOT NULL DEFAULT 0, -- the user marked it unread
    app_state_flags INTEGER NOT NULL DEFAULT 0 -- bitmask of fields set by authoritative AppState
);
CREATE INDEX IF NOT EXISTS chats_order ON chats(archived, pinned DESC, last_ts DESC);
CREATE INDEX IF NOT EXISTS chats_mute_expiry ON chats(muted_until) WHERE muted_until > 0;
CREATE INDEX IF NOT EXISTS chats_local_mute_expiry ON chats(local_muted_until) WHERE local_muted_until > 0;

CREATE TABLE IF NOT EXISTS contact_ephemeral (
    jid TEXT PRIMARY KEY, duration INTEGER NOT NULL, changed_at INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS sync_inbox (
    seq INTEGER PRIMARY KEY,
    kind INTEGER NOT NULL, chat TEXT NOT NULL, sender TEXT NOT NULL, id TEXT NOT NULL,
    digest BLOB NOT NULL, payload BLOB NOT NULL, inserted INTEGER NOT NULL DEFAULT (unixepoch()),
    retry_after INTEGER NOT NULL DEFAULT 0, applied INTEGER NOT NULL DEFAULT 0,
    attempts INTEGER NOT NULL DEFAULT 0,
    dead INTEGER NOT NULL DEFAULT 0,       -- a history notification that never replayed: kept, not retried
    session_id TEXT,                       -- peer_data_request_session_id for on-demand history correlation
    UNIQUE(kind, chat, sender, id)
);
CREATE TABLE IF NOT EXISTS chat_history_state (
    chat TEXT PRIMARY KEY,
    remote_state INTEGER NOT NULL DEFAULT 0,
    updated_at INTEGER NOT NULL DEFAULT 0
);
-- Media the phone no longer has: not asked for again automatically.
CREATE TABLE IF NOT EXISTS media_unavailable (
    chat TEXT NOT NULL, id TEXT NOT NULL, at INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY (chat, id)
);
CREATE INDEX IF NOT EXISTS sync_inbox_kind ON sync_inbox(kind, seq);
-- v40: running totals of sync_inbox, kept by triggers so the inbox writer
-- and the archive writer (two connections) keep them exact; the capacity
-- check reads one row instead of scanning the inbox.
CREATE TABLE IF NOT EXISTS sync_inbox_usage (
    id INTEGER PRIMARY KEY CHECK (id = 0),
    records INTEGER NOT NULL, bytes INTEGER NOT NULL
);
CREATE TRIGGER IF NOT EXISTS sync_inbox_usage_insert AFTER INSERT ON sync_inbox BEGIN
    UPDATE sync_inbox_usage SET records = records + 1, bytes = bytes + length(NEW.payload);
END;
CREATE TRIGGER IF NOT EXISTS sync_inbox_usage_delete AFTER DELETE ON sync_inbox BEGIN
    UPDATE sync_inbox_usage SET records = records - 1, bytes = bytes - length(OLD.payload);
END;
CREATE TRIGGER IF NOT EXISTS sync_inbox_usage_update AFTER UPDATE OF payload ON sync_inbox BEGIN
    UPDATE sync_inbox_usage SET bytes = bytes - length(OLD.payload) + length(NEW.payload);
END;
CREATE TABLE IF NOT EXISTS sync_history_done (
    chat TEXT NOT NULL, sender TEXT NOT NULL, id TEXT NOT NULL, digest BLOB NOT NULL,
    inserted INTEGER NOT NULL DEFAULT (unixepoch()),
    PRIMARY KEY(chat, sender, id)
);
CREATE INDEX IF NOT EXISTS sync_history_digest ON sync_history_done(digest);
CREATE TABLE IF NOT EXISTS protected_cache_cleanup (name TEXT PRIMARY KEY);

CREATE TABLE IF NOT EXISTS messages (
    seq       INTEGER PRIMARY KEY,            -- local insertion order, keyset tiebreak
    chat      TEXT NOT NULL,
    id        TEXT NOT NULL,
    sender    TEXT NOT NULL,
    from_me   INTEGER NOT NULL,
    ts        INTEGER NOT NULL,
    kind      INTEGER NOT NULL,               -- content::Kind
    text      TEXT,
    status    INTEGER NOT NULL DEFAULT 0,     -- Status
    edited    INTEGER NOT NULL DEFAULT 0,
    raw       BLOB,                           -- original protobuf
    edit_ts   INTEGER NOT NULL DEFAULT 0,     -- timestamp of the applied edit
    revoked   INTEGER NOT NULL DEFAULT 0,
    stub      INTEGER NOT NULL DEFAULT 0,     -- built from an edit; the original was not seen
    reply_id     TEXT,                        -- quoted message id
    reply_sender TEXT,                        -- quoted sender (canonical), when known
    reply_kind   INTEGER NOT NULL DEFAULT 0,  -- snapshot, used when the original is not stored
    reply_text   TEXT,
    forwarded    INTEGER NOT NULL DEFAULT 0,
    revoked_by   TEXT,
    send_ttl     INTEGER,
    expires_at   INTEGER,                     -- disappearing message: deleted after (unix s)
    kept_expiry  INTEGER,                     -- kept in chat: the deadline it had (restored on undo)
    played       INTEGER NOT NULL DEFAULT 1,  -- 0: a voice note we have not listened to (v9)
    album        TEXT,                        -- the album's parent message id (v10)
    starred      INTEGER NOT NULL DEFAULT 0,  -- (v11)
    UNIQUE (chat, id)
);
CREATE INDEX IF NOT EXISTS messages_expiry ON messages(expires_at) WHERE expires_at IS NOT NULL;
CREATE TABLE IF NOT EXISTS album_headers (
    chat TEXT NOT NULL, id TEXT NOT NULL, payload TEXT NOT NULL, state INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (chat, id)
);
CREATE TABLE IF NOT EXISTS status_mutes (jid TEXT PRIMARY KEY, muted INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS status_audiences (id TEXT PRIMARY KEY, audience TEXT NOT NULL, expires_at INTEGER NOT NULL);

-- One reaction per sender per message (WhatsApp's rule). Kept even when the
-- message is not stored (yet): the row is shown once it arrives.
CREATE TABLE IF NOT EXISTS reactions (
    chat    TEXT NOT NULL,
    msg_id  TEXT NOT NULL,
    sender  TEXT NOT NULL,
    emoji   TEXT NOT NULL,
    ts      INTEGER NOT NULL,                 -- ms; the newest reaction wins
    PRIMARY KEY (chat, msg_id, sender)
);
CREATE INDEX IF NOT EXISTS reactions_lid_sender ON reactions(sender) WHERE sender LIKE '%@lid';
-- A chat's newest reaction, for the chat list.
CREATE INDEX IF NOT EXISTS reactions_newest ON reactions(chat, ts) WHERE emoji <> '';
CREATE INDEX IF NOT EXISTS messages_lid_reply ON messages(reply_sender) WHERE reply_sender LIKE '%@lid';

-- Full-text search over message text (external content: no second copy of
-- the text). unicode61 with diacritics removed: cafe finds café.
CREATE VIRTUAL TABLE IF NOT EXISTS messages_fts USING fts5(
    text,
    content = 'messages',
    content_rowid = 'seq',
    tokenize = 'unicode61 remove_diacritics 2'
);
CREATE TRIGGER IF NOT EXISTS messages_fts_insert AFTER INSERT ON messages
WHEN new.text IS NOT NULL BEGIN
    INSERT INTO messages_fts (rowid, text) VALUES (new.seq, new.text);
END;
CREATE TRIGGER IF NOT EXISTS messages_fts_delete AFTER DELETE ON messages
WHEN old.text IS NOT NULL BEGIN
    INSERT INTO messages_fts (messages_fts, rowid, text) VALUES ('delete', old.seq, old.text);
END;
CREATE TRIGGER IF NOT EXISTS messages_fts_update AFTER UPDATE OF text ON messages BEGIN
    INSERT INTO messages_fts (messages_fts, rowid, text)
        SELECT 'delete', old.seq, old.text WHERE old.text IS NOT NULL;
    INSERT INTO messages_fts (rowid, text)
        SELECT new.seq, new.text WHERE new.text IS NOT NULL;
END;

-- Profile pictures (previews) of contacts and groups. The image itself is
-- in the encrypted media cache under `cache_name`; `pic_id` lets the next
-- lookup answer unchanged. An empty cache_name: none, or not visible.
CREATE TABLE IF NOT EXISTS pictures (
    jid        TEXT PRIMARY KEY,
    pic_id     TEXT NOT NULL DEFAULT '',
    cache_name TEXT NOT NULL DEFAULT '',
    checked    INTEGER NOT NULL DEFAULT 0
);

-- Full-size profile pictures cached for instant lightbox display.
CREATE TABLE IF NOT EXISTS full_pictures (
    jid        TEXT PRIMARY KEY,
    pic_id     TEXT NOT NULL DEFAULT '',
    cache_name TEXT NOT NULL DEFAULT '',
    checked    INTEGER NOT NULL DEFAULT 0
);

-- Messages deleted for me: history sync must not bring them back.
CREATE TABLE IF NOT EXISTS deleted (
    chat    TEXT NOT NULL,
    id      TEXT NOT NULL,
    expired INTEGER NOT NULL DEFAULT 0,   -- disappeared (not deleted for me): quotes of it are hidden
    PRIMARY KEY (chat, id)
);
CREATE TABLE IF NOT EXISTS shared_media_index (
    chat     TEXT NOT NULL,
    category INTEGER NOT NULL,
    ts       INTEGER NOT NULL,
    seq      INTEGER NOT NULL,
    msg_id   TEXT NOT NULL,
    PRIMARY KEY (chat, category, msg_id)
);
CREATE INDEX IF NOT EXISTS shared_media_cursor ON shared_media_index(chat, category, ts DESC, seq DESC);
CREATE INDEX IF NOT EXISTS shared_media_message ON shared_media_index(chat, msg_id);
CREATE TABLE IF NOT EXISTS shared_media_counts (
    chat TEXT NOT NULL,
    category INTEGER NOT NULL,
    count INTEGER NOT NULL,
    PRIMARY KEY (chat, category)
) WITHOUT ROWID;
CREATE TRIGGER IF NOT EXISTS shared_media_count_insert AFTER INSERT ON shared_media_index BEGIN
    INSERT INTO shared_media_counts (chat, category, count) VALUES (new.chat, new.category, 1)
    ON CONFLICT (chat, category) DO UPDATE SET count = count + 1;
END;
CREATE TRIGGER IF NOT EXISTS shared_media_count_delete AFTER DELETE ON shared_media_index BEGIN
    UPDATE shared_media_counts SET count = count - 1 WHERE chat = old.chat AND category = old.category;
    DELETE FROM shared_media_counts WHERE chat = old.chat AND category = old.category AND count = 0;
END;
-- View-once photos and videos sent from here (the protobuf, before it was
-- wrapped): only the media viewer reads them. Their messages row stays a
-- placeholder without content, as for received ones, which never get here.
CREATE TABLE IF NOT EXISTS own_view_once (
    chat       TEXT NOT NULL,
    id         TEXT NOT NULL,
    raw        BLOB NOT NULL,
    cache_name TEXT NOT NULL,
    PRIMARY KEY (chat, id)
) WITHOUT ROWID;
CREATE TRIGGER IF NOT EXISTS own_view_once_deleted AFTER DELETE ON messages WHEN old.kind = 12 BEGIN
    DELETE FROM own_view_once WHERE chat = old.chat AND id = old.id;
END;
CREATE TRIGGER IF NOT EXISTS own_view_once_revoked AFTER UPDATE OF revoked ON messages
WHEN old.kind = 12 AND new.revoked != 0 BEGIN
    DELETE FROM own_view_once WHERE chat = old.chat AND id = old.id;
END;
CREATE TRIGGER IF NOT EXISTS own_view_once_moved AFTER UPDATE OF chat ON messages WHEN old.kind = 12 BEGIN
    UPDATE own_view_once SET chat = new.chat WHERE chat = old.chat AND id = old.id;
END;
CREATE TRIGGER IF NOT EXISTS own_view_once_file AFTER DELETE ON own_view_once BEGIN
    INSERT OR IGNORE INTO protected_cache_cleanup VALUES (old.cache_name);
END;
CREATE INDEX IF NOT EXISTS messages_page ON messages(chat, ts, seq);
-- Our messages not acked by the server yet (the outbox).
CREATE INDEX IF NOT EXISTS messages_outbox ON messages(ts, seq) WHERE from_me = 1 AND status = 1;
-- Calls (content::kind::CALL) of every chat, for the calls list.
CREATE INDEX IF NOT EXISTS messages_calls ON messages(ts, seq) WHERE kind = 13;
-- Senders still stored under a privacy id, rewritten once the mapping is known.
CREATE INDEX IF NOT EXISTS messages_lid_sender ON messages(sender) WHERE sender LIKE '%@lid';

-- An edit, revoke or receipt that arrived before its target message.
CREATE TABLE IF NOT EXISTS pending_ops (
    chat     TEXT NOT NULL,
    target   TEXT NOT NULL,
    op       INTEGER NOT NULL,                -- pending_op::*
    author   TEXT NOT NULL DEFAULT '',        -- who sent the edit/revoke
    text     TEXT,
    ts       INTEGER NOT NULL DEFAULT 0,
    status   INTEGER NOT NULL DEFAULT 0,
    created  INTEGER NOT NULL,
    -- Per author: a forged operation must not displace the real one.
    PRIMARY KEY (chat, target, op, author)
);

CREATE TABLE IF NOT EXISTS contacts (
    jid        TEXT PRIMARY KEY,
    push_name  TEXT,
    full_name  TEXT,
    first_name TEXT,
    about TEXT
);

-- User actions waiting for the server (edits, reactions, chat state...),
-- replayed in order when connected. See actions.rs.
CREATE TABLE IF NOT EXISTS actions (
    seq      INTEGER PRIMARY KEY,
    chat     TEXT NOT NULL,
    target   TEXT NOT NULL DEFAULT '',        -- message id, or '' for chat actions
    payload  TEXT NOT NULL,                   -- actions::Action as JSON
    attempts INTEGER NOT NULL DEFAULT 0,
    created  INTEGER NOT NULL,
    retry_at INTEGER NOT NULL DEFAULT 0,
    stanza_id TEXT
);

CREATE TABLE IF NOT EXISTS read_receipt_items (
    action INTEGER NOT NULL, position INTEGER NOT NULL, id TEXT NOT NULL, sender TEXT NOT NULL,
    PRIMARY KEY(action, position)
);
CREATE INDEX IF NOT EXISTS read_receipt_sender ON read_receipt_items(action, sender, position);
CREATE TABLE IF NOT EXISTS read_watermarks (
    chat TEXT PRIMARY KEY, timestamp INTEGER NOT NULL, position INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS deferred_own_reads (
    chat TEXT NOT NULL, id TEXT NOT NULL, observed INTEGER NOT NULL,
    PRIMARY KEY(chat, id)
);
-- v41: a voice note our own other device played before it was filed here.
-- Applied when the note lands; purged after PENDING_OP_TTL_SECS.
CREATE TABLE IF NOT EXISTS deferred_own_played (
    chat TEXT NOT NULL, id TEXT NOT NULL, observed INTEGER NOT NULL,
    PRIMARY KEY(chat, id)
);
CREATE TABLE IF NOT EXISTS app_state_versions (
    chat TEXT NOT NULL, field TEXT NOT NULL, target TEXT NOT NULL, timestamp INTEGER NOT NULL,
    PRIMARY KEY(chat, field, target)
);
CREATE TABLE IF NOT EXISTS synced_stars (
    chat TEXT NOT NULL, id TEXT NOT NULL, starred INTEGER NOT NULL, PRIMARY KEY(chat, id)
);

-- Favorite stickers (v18), synced from the phone: the sticker as a
-- message protobuf (to download and send it), keyed by its file hash (hex,
-- the media cache's name for it).
-- Businesses' verified names (sent with their messages, or asked for):
-- shown when the contact is not saved; `verified` for an official account.
CREATE TABLE IF NOT EXISTS business_names (
    jid      TEXT PRIMARY KEY,
    name     TEXT NOT NULL,
    verified INTEGER NOT NULL DEFAULT 0,
    ts       INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS business_checks (
    jid        TEXT PRIMARY KEY,
    checked_at INTEGER NOT NULL
);
-- Lookups in a row that came back without this address: each one waits
-- longer. Added without a schema bump, so older builds still open the archive.
CREATE TABLE IF NOT EXISTS business_misses (
    jid    TEXT PRIMARY KEY,
    misses INTEGER NOT NULL
);
-- Chats pinned on this computer only (past WhatsApp's 3 pins, not synced):
-- shown after the phone's pins, newest pin first.
CREATE TABLE IF NOT EXISTS local_pins (
    chat TEXT PRIMARY KEY,
    ts   INTEGER NOT NULL
);
-- Privacy for one chat (v44, zapfast-plus's per-chat overrides): bit 1 = send
-- no read or played receipts, bit 2 = show no typing or recording.
CREATE TABLE IF NOT EXISTS chat_privacy (
    chat  TEXT PRIMARY KEY,
    flags INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS favorite_stickers (
    hash TEXT PRIMARY KEY,
    raw  BLOB NOT NULL,
    ts   INTEGER NOT NULL DEFAULT 0
);
-- Favorite stickers whose file is gone from the server (v19): hidden and
-- not fetched again until a chat brings the same file.
-- Messages to send later (v21, zapfastX's scheduled messages): the text,
-- and the files' details as JSON with their bytes in scheduled_files.
CREATE TABLE IF NOT EXISTS scheduled (
    sid      INTEGER PRIMARY KEY,
    chat     TEXT NOT NULL,
    at       INTEGER NOT NULL,
    text     TEXT NOT NULL,
    reply_to TEXT,
    mentions TEXT NOT NULL DEFAULT '[]',
    files    TEXT NOT NULL DEFAULT '[]'
);
CREATE INDEX IF NOT EXISTS scheduled_at ON scheduled(at);
CREATE TABLE IF NOT EXISTS scheduled_files (
    sid       INTEGER NOT NULL,
    idx       INTEGER NOT NULL,
    bytes     BLOB NOT NULL,
    thumbnail BLOB,
    PRIMARY KEY (sid, idx)
);
-- Earlier texts of edited messages (v20), as zapfastX keeps them.
CREATE TABLE IF NOT EXISTS edit_history (
    chat TEXT NOT NULL,
    id   TEXT NOT NULL,
    ts   INTEGER NOT NULL, -- when that text was replaced
    text TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS edit_history_message ON edit_history(chat, id);
CREATE TABLE IF NOT EXISTS unavailable_stickers (
    hash TEXT PRIMARY KEY
);
-- Stickers taken off the recent list on a device (v18): hash -> until.
CREATE TABLE IF NOT EXISTS removed_recent_stickers (
    hash TEXT PRIMARY KEY,
    ts   INTEGER NOT NULL DEFAULT 0
);

-- Contacts we blocked (v17), as the server last listed them.
CREATE TABLE IF NOT EXISTS blocked (
    jid TEXT PRIMARY KEY
);

-- Groups' details as last fetched (v16): the info panel offline.
CREATE TABLE IF NOT EXISTS group_info (
    jid         TEXT PRIMARY KEY,
    description TEXT NOT NULL DEFAULT '',
    settings    INTEGER NOT NULL DEFAULT 0,   -- account::group_setting bits
    my_role     INTEGER NOT NULL DEFAULT -1,  -- -1 not a member
    fetched     INTEGER NOT NULL DEFAULT 0,
    -- v43 (ZF10): the group's own community link, from its metadata or
    -- the community's subgroup list, whichever came later.
    parent      TEXT,
    is_parent   INTEGER NOT NULL DEFAULT 0,
    is_announcements INTEGER NOT NULL DEFAULT 0
);
-- Communities (v35, GRP-01): each community we belong to and the groups
-- linked to it that the server shows us. flags: 1 announcements group,
-- 2 general chat, 4 hidden from non-members.
CREATE TABLE IF NOT EXISTS communities (
    jid     TEXT PRIMARY KEY,
    name    TEXT NOT NULL DEFAULT '',
    fetched INTEGER NOT NULL DEFAULT 0,
    -- v42 (SY S7): 1 once a subgroup list was stored; 0 shows Loading.
    subgroups_known INTEGER NOT NULL DEFAULT 0,
    -- v43 (ZF10): from the participating metadata, when the server sent it.
    description TEXT,
    members INTEGER
);
-- WhatsApp labels synced from the phone (v36, FOLD-01, read-only here).
CREATE TABLE IF NOT EXISTS labels (
    id    TEXT PRIMARY KEY,
    name  TEXT NOT NULL DEFAULT '',
    color INTEGER NOT NULL DEFAULT 0,
    ord   INTEGER NOT NULL DEFAULT 0,
    -- The phone's list type (LabelEditAction.ListType): 5 custom, 6 communities...
    kind  INTEGER NOT NULL DEFAULT 0
);
-- WhatsApp's Favorites list from the phone, in its order (v38).
CREATE TABLE IF NOT EXISTS favorites (
    chat TEXT PRIMARY KEY,
    ord  INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS chat_labels (
    label TEXT NOT NULL,
    chat  TEXT NOT NULL,
    PRIMARY KEY (label, chat)
);
CREATE TABLE IF NOT EXISTS community_groups (
    parent  TEXT NOT NULL,
    child   TEXT NOT NULL,
    subject TEXT NOT NULL DEFAULT '',
    flags   INTEGER NOT NULL DEFAULT 0,
    members INTEGER,
    PRIMARY KEY (parent, child)
);
CREATE INDEX IF NOT EXISTS community_groups_child ON community_groups(child);
CREATE TABLE IF NOT EXISTS group_members (
    jid    TEXT NOT NULL,
    member TEXT NOT NULL,
    role   INTEGER NOT NULL DEFAULT 0,        -- 1 admin, 2 owner
    PRIMARY KEY (jid, member)
);
CREATE INDEX IF NOT EXISTS group_members_lid ON group_members(member) WHERE member LIKE '%@lid';

-- Receipts per recipient for our messages (v14): message info.
-- Our edits' own message ids -> the message they edit (zapfastX): people
-- reading after an edit send their receipt for the edit's id.
CREATE TABLE IF NOT EXISTS edit_ids (
    chat    TEXT NOT NULL,
    edit_id TEXT NOT NULL,
    target  TEXT NOT NULL,
    PRIMARY KEY (chat, edit_id)
);
CREATE TABLE IF NOT EXISTS receipts (
    chat        TEXT NOT NULL,
    id          TEXT NOT NULL,
    participant TEXT NOT NULL,
    delivered   INTEGER NOT NULL DEFAULT 0,   -- unix s, 0 = not yet
    read        INTEGER NOT NULL DEFAULT 0,
    played      INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (chat, id, participant)
);

-- Poll votes (v13): each voter's latest choice, options by SHA-256.
CREATE TABLE IF NOT EXISTS poll_votes (
    chat    TEXT NOT NULL,
    poll_id TEXT NOT NULL,
    voter   TEXT NOT NULL,
    options BLOB NOT NULL,                    -- 32-byte hashes, concatenated
    ts      INTEGER NOT NULL,                 -- ms; a newer vote replaces
    PRIMARY KEY (chat, poll_id, voter)
);

-- Messages pinned in a chat (v12): WhatsApp keeps up to 3, each for a
-- while (24 h, 7 or 30 days).
CREATE TABLE IF NOT EXISTS pins (
    chat       TEXT NOT NULL,
    id         TEXT NOT NULL,
    pinned_at  INTEGER NOT NULL,
    expires_at INTEGER NOT NULL,
    PRIMARY KEY (chat, id)
);

-- Unsent text per chat (v8), like tdesktop's cloud drafts but local.
CREATE TABLE IF NOT EXISTS drafts (
    chat               TEXT PRIMARY KEY,
    text               TEXT NOT NULL,
    reply_to           TEXT,                            -- id of the message being answered
    suppressed_preview TEXT,                            -- normalized URL whose preview was dismissed
    updated            INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS lids (
    lid TEXT PRIMARY KEY,                     -- user part of the @lid JID
    pn  TEXT NOT NULL                         -- user part of the phone-number JID
);
CREATE INDEX IF NOT EXISTS lids_pn ON lids(pn);
";

pub mod chat_kind {
    pub const USER: i64 = 0;
    pub const GROUP: i64 = 1;
    pub const BROADCAST: i64 = 2;
    pub const NEWSLETTER: i64 = 3;
    /// Contacts' statuses (stories), kept 24 hours; not in the chat list.
    pub const STATUS: i64 = 4;
}

/// The chat statuses are stored in.
pub const STATUS_CHAT: &str = "status@broadcast";

/// Bits of `chat_privacy.flags` (zapfast-plus's per-chat privacy overrides).
pub mod chat_privacy {
    /// Send no read or played receipts in this chat; reads still sync to
    /// our own devices.
    pub const NO_RECEIPTS: i64 = 1;
    /// Show no typing or recording in this chat.
    pub const NO_TYPING: i64 = 2;
    pub const ALL: i64 = NO_RECEIPTS | NO_TYPING;
}

fn chat_privacy_of(conn: &Connection, chat: &str) -> Result<i64> {
    Ok(conn
        .prepare_cached("SELECT flags FROM chat_privacy WHERE chat = ?1")?
        .query_row([chat], |r| r.get(0))
        .optional()?
        .unwrap_or(0))
}
/// The official WhatsApp account that sends service notices.
pub const OFFICIAL_WHATSAPP_JID: &str = "0@s.whatsapp.net";

/// Delivery state of a message we sent. Only ever moves forward.
pub mod status {
    pub const NONE: i64 = 0; // incoming, or unknown
    pub const PENDING: i64 = 1; // queued locally, not acked by the server
    pub const SENT: i64 = 2; // server ack
    pub const DELIVERED: i64 = 3; // recipient device ack
    pub const READ: i64 = 4; // read receipt
    pub const FAILED: i64 = -1;
}

/// Authoritative per-message receipt summary (shared by bubbles, context menu, and Message Info).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MessageReceiptSummary {
    pub is_group: bool,
    pub membership_known: bool,
    pub applicable_recipients: i64,
    pub delivered_count: i64,
    pub read_count: i64,
    pub played_count: i64,
    pub aggregate_status: i64,
}

fn compute_receipt_summary(conn: &Connection, chat: &str, id: &str) -> Result<MessageReceiptSummary> {
    let is_group = chat.ends_with("@g.us");
    let msg: Option<(i64, i64)> = conn
        .prepare_cached("SELECT from_me, status FROM messages WHERE chat = ?1 AND id = ?2")?
        .query_row(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?;
    let (from_me, current_status) = msg.unwrap_or((1, status::NONE));
    let applicable_recipients = if is_group { group_recipient_count(conn, chat)? } else { 1 };
    let membership_known = applicable_recipients > 0;
    let (delivered_count, read_count, played_count) =
        receipt_counts(conn, chat, id, is_group && membership_known)?;

    let aggregate_status = if from_me == 0 || current_status <= status::PENDING {
        current_status
    } else if is_group {
        group_receipt_status(applicable_recipients, delivered_count, read_count)
    } else if read_count > 0 {
        current_status.max(status::READ)
    } else if delivered_count > 0 {
        current_status.max(status::DELIVERED)
    } else {
        current_status
    };

    Ok(MessageReceiptSummary {
        is_group,
        membership_known,
        applicable_recipients,
        delivered_count,
        read_count,
        played_count,
        aggregate_status,
    })
}

fn receipt_counts(conn: &Connection, chat: &str, id: &str, members_only: bool) -> Result<(i64, i64, i64)> {
    Ok(conn
        .prepare_cached(
            "SELECT
                COUNT(CASE WHEN delivered > 0 OR read > 0 OR played > 0 THEN 1 END),
                COUNT(CASE WHEN read > 0 OR played > 0 THEN 1 END),
                COUNT(CASE WHEN played > 0 THEN 1 END)
             FROM receipts r
             WHERE r.chat = ?1 AND r.id = ?2
               AND r.participant NOT IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))
               AND (NOT ?3 OR EXISTS (SELECT 1 FROM group_members m WHERE m.jid = r.chat AND m.member = r.participant))",
        )?
        .query_row(params![chat, id, members_only], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?)
}

fn group_recipient_count(conn: &Connection, chat: &str) -> Result<i64> {
    Ok(conn
        .prepare_cached(
            "SELECT COUNT(*) FROM group_members
             WHERE jid = ?1
               AND member NOT IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))",
        )?
        .query_row([chat], |r| r.get(0))?)
}

fn group_receipt_status(recipients: i64, delivered: i64, read: i64) -> i64 {
    if recipients == 0 {
        status::SENT
    } else if read >= recipients {
        status::READ
    } else if delivered >= recipients {
        status::DELIVERED
    } else {
        status::SENT
    }
}

/// A queued user action (see actions.rs).
#[derive(Debug, Clone, PartialEq)]
pub struct ActionRow {
    pub seq: i64,
    pub chat: String,
    pub target: String,
    pub payload: String,
    pub attempts: i64,
    pub stanza_id: Option<String>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct ChatRow {
    pub id: String,
    pub name: Option<String>,
    pub kind: i64,
    pub last_ts: i64,
    pub unread: i64,
    pub pinned: i64,
    pub muted_until: i64,
    pub archived: bool,
}

/// A chat-list row: the chat plus a preview of its newest message.
/// A group's details, as the info panel shows them.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct GroupInfo {
    pub description: String,
    pub settings: i64,
    pub my_role: i64,
    /// (member JID, role: 0 member, 1 admin, 2 owner).
    pub members: Vec<(String, i64)>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct ChatListRow {
    pub chat: ChatRow,
    pub local_muted_until: i64,
    /// Display name: chat name, else the contact's name, else None (UI shows the number).
    pub title: Option<String>,
    /// Marked as unread by the user (shown as a badge without a number).
    pub marked_unread: bool,
    pub last_text: Option<String>,
    pub last_kind: i64,
    pub last_from_me: bool,
    pub last_status: i64,
    pub last_sender_name: Option<String>,
    /// Unsent text typed in this chat.
    pub draft: Option<String>,
    /// Disappearing-messages timer (seconds, 0 = off).
    pub ephemeral: i64,
    /// Pinned on this computer only.
    pub local_pinned: bool,
    /// An official business account (WhatsApp's verified badge).
    pub verified: bool,
    /// Someone's reaction to a message of ours, newer than the last message.
    pub reaction: Option<LastReaction>,
}

/// A reaction as the chat list tells it, with the message it was given to.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LastReaction {
    pub emoji: String,
    pub sender_name: Option<String>,
    pub kind: i64,
    pub text: Option<String>,
}

/// Mute expiries in Unix seconds. A negative value is an indefinite mute.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct ChatMutes {
    pub synced_until: i64,
    pub local_until: i64,
}

impl ChatMutes {
    pub fn effective_until(self) -> i64 {
        if self.synced_until < 0 || self.local_until < 0 {
            -1
        } else {
            self.synced_until.max(self.local_until)
        }
    }

    pub fn is_muted(self, now: i64) -> bool {
        let until = self.effective_until();
        until < 0 || until > now
    }
}

fn read_chat_mutes(conn: &Connection, chat: &str) -> Result<ChatMutes> {
    Ok(conn
        .prepare_cached("SELECT muted_until, local_muted_until FROM chats WHERE id = ?1")?
        .query_row([chat], |r| Ok(ChatMutes { synced_until: r.get(0)?, local_until: r.get(1)? }))
        .optional()?
        .unwrap_or_default())
}

#[derive(Debug, Clone, PartialEq)]
pub struct MessageRow {
    pub seq: i64,
    pub chat: String,
    pub id: String,
    pub sender: String,
    pub sender_name: Option<String>,
    pub sender_saved: bool,
    pub from_me: bool,
    pub ts: i64,
    pub expires_at: Option<i64>,
    /// A disappearing message someone kept in the chat.
    pub kept: bool,
    pub kind: i64,
    pub text: Option<String>,
    pub status: i64,
    pub edited: bool,
    pub forwarded: bool,
    /// A forward's score and source channel, from the protobuf.
    pub forward: content::ForwardInfo,
    pub reply: Option<ReplyPreview>,
    /// Grouped by emoji, most used first.
    pub reactions: Vec<ReactionCount>,
    /// Photo, video, voice, document or sticker facts, from the protobuf.
    pub media: Option<crate::media::MediaMeta>,
    /// False for a voice note not listened to yet.
    pub played: bool,
    /// Photos and videos sent together share their album's id.
    pub album: Option<String>,
    pub starred: bool,
    /// Deleted for everyone by its sender, kept here (zapfastX).
    pub deleted: bool,
    pub revoked_by: Option<String>,
    /// The phone no longer has the file: not downloaded automatically.
    pub media_unavailable: bool,
    /// Our own view-once photo or video, still here: its cache file. The row
    /// has no `media`; `Reader::own_view_once` does.
    pub own_view_once: Option<String>,
    pub status_text_style: (u32, u32, i32),
    /// Locations and contacts: what the card shows.
    pub card: Option<content::Card>,
    /// Text messages: the link preview sent along.
    pub preview: Option<content::LinkPreview>,
    /// Business messages: their buttons, drawn under the text.
    pub buttons: Vec<content::Button>,
    /// Stickers with sound: the sound's media facts.
    pub sound: Option<crate::media::MediaMeta>,
    /// Polls: options and tally.
    pub poll: Option<content::Poll>,
}

/// The quoted message shown above a reply: the stored original when we have
/// it (so edits and deletions show), else the snapshot carried by the reply.
#[derive(Debug, Clone, PartialEq)]
pub struct ReplyPreview {
    pub id: String,
    pub sender: Option<String>,
    pub sender_name: Option<String>,
    pub from_me: bool,
    pub kind: i64,
    pub text: Option<String>,
}

#[derive(Debug, Clone, PartialEq)]
pub struct ReactionCount {
    pub emoji: String,
    pub count: i64,
    /// One of them is ours.
    pub mine: bool,
    /// Who reacted with it, newest first, at most `REACTION_SENDERS_MAX`
    /// (the UI shows their userpics in the pill, as Telegram Desktop).
    pub senders: Vec<String>,
}

/// How many reactors a grouped reaction carries (tdesktop's
/// kMaxRecentUserpics).
pub const REACTION_SENDERS_MAX: usize = 3;

/// What the account needs to act on a stored message (reply, edit, react…).
#[derive(Debug, Clone, PartialEq)]
pub struct MessageInfo {
    pub sender: String,
    pub from_me: bool,
    pub ts: i64,
    pub kind: i64,
    pub text: Option<String>,
    pub raw: Option<Vec<u8>>,
    pub revoked: bool,
    pub expires_at: Option<i64>,
}

/// (chat, id, raw protobuf) of media marked unavailable (ZF6 recheck).
pub type UnavailableMedia = (String, String, Option<Vec<u8>>);

/// A message found by search.
#[derive(Debug, Clone, PartialEq)]
pub struct SearchHit {
    pub chat: String,
    pub chat_title: Option<String>,
    pub id: String,
    pub seq: i64,
    pub ts: i64,
    pub from_me: bool,
    pub sender: String,
    pub sender_name: Option<String>,
    pub text: String,
}

/// A row of the lists across chats (starred messages, calls).
fn listed_hit(r: &rusqlite::Row<'_>) -> rusqlite::Result<SearchHit> {
    Ok(SearchHit {
        chat: r.get(0)?,
        chat_title: r.get(1)?,
        id: r.get(2)?,
        seq: r.get(3)?,
        ts: r.get(4)?,
        from_me: r.get(5)?,
        sender: r.get(6)?,
        sender_name: r.get(7)?,
        text: r.get(8)?,
    })
}

/// FTS5 query from what the user typed: every word must match, each as a
/// prefix ("hel" finds "hello"); quotes keep punctuation literal.
fn fts_query(input: &str) -> Option<String> {
    let words: Vec<String> = input
        .split_whitespace()
        .map(|w| w.replace('"', ""))
        .filter(|w| !w.is_empty())
        .map(|w| format!("\"{w}\"*"))
        .collect();
    (!words.is_empty()).then(|| words.join(" "))
}

/// A position in a chat's history: messages are ordered by `(ts, seq)`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Anchor {
    pub ts: i64,
    pub seq: i64,
}

impl MessageRow {
    pub fn anchor(&self) -> Anchor {
        Anchor { ts: self.ts, seq: self.seq }
    }
}

/// A message to insert or replace (keyed by `(chat, id)`).
#[derive(Debug, Clone, Default)]
pub struct NewMessage<'a> {
    pub chat: &'a str,
    pub id: &'a str,
    pub sender: &'a str,
    pub from_me: bool,
    pub ts: i64,
    pub kind: i64,
    pub text: Option<&'a str>,
    pub status: i64,
    pub raw: Option<&'a [u8]>,
    pub reply_id: Option<&'a str>,
    pub reply_sender: Option<&'a str>,
    pub reply_kind: i64,
    pub reply_text: Option<&'a str>,
    pub forwarded: bool,
}

pub(crate) fn open_keyed(path: &Path, key: &StoreKey, flags: OpenFlags) -> Result<Connection> {
    let conn = Connection::open_with_flags(path, flags)
        .with_context(|| format!("open {}", path.display()))?;
    let cipher: String = conn.query_row("PRAGMA cipher_version", [], |r| r.get(0))
        .context("SQLCipher is unavailable")?;
    anyhow::ensure!(!cipher.is_empty(), "SQLCipher is unavailable");
    conn.pragma_update(None, "key", key.cipher_literal().as_str())
        .map_err(|_| anyhow::anyhow!("SQLCipher key initialization failed"))?;
    // Fails with "file is not a database" if the key is wrong or the file is plaintext.
    conn.query_row("SELECT count(*) FROM sqlite_master", [], |_| Ok(()))
        .context("database key rejected")?;
    conn.busy_timeout(std::time::Duration::from_secs(2))?;
    Ok(conn)
}

/// The writer side. Exactly one per account archive.
pub struct Store {
    conn: Connection,
    /// An outer transaction from `begin_outer` is open: `batch` nests in a
    /// savepoint and commits with it.
    outer: bool,
    #[cfg(any(test, feature = "bench"))]
    stats: std::sync::Arc<counters::StoreStats>,
}

/// Commit and statement counters for benchmarks. Compiled only into tests
/// and `--features bench`; release builds carry no field and no hook.
#[cfg(any(test, feature = "bench"))]
pub mod counters {
    use std::sync::Arc;
    use std::sync::atomic::{AtomicU64, Ordering};

    #[derive(Default, Debug)]
    pub struct StoreStats {
        pub commits: AtomicU64,
        pub statements: AtomicU64,
    }

    #[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
    pub struct Snapshot {
        pub commits: u64,
        pub statements: u64,
    }

    impl StoreStats {
        pub fn snapshot(&self) -> Snapshot {
            Snapshot { commits: self.commits.load(Ordering::Relaxed), statements: self.statements.load(Ordering::Relaxed) }
        }
    }

    impl std::ops::Sub for Snapshot {
        type Output = Snapshot;
        fn sub(self, o: Snapshot) -> Snapshot {
            Snapshot { commits: self.commits - o.commits, statements: self.statements - o.statements }
        }
    }

    unsafe extern "C" fn on_statement(
        _mask: std::os::raw::c_uint, context: *mut std::os::raw::c_void,
        _p: *mut std::os::raw::c_void, _x: *mut std::os::raw::c_void,
    ) -> std::os::raw::c_int {
        // SAFETY: `context` is the `StoreStats` kept alive by `install`'s caller
        // for as long as the connection exists.
        unsafe { (*(context as *const StoreStats)).statements.fetch_add(1, Ordering::Relaxed) };
        0
    }

    /// Counts every statement `conn` starts (SQLITE_TRACE_STMT). The returned
    /// stats must outlive the connection; Store keeps both.
    pub(crate) fn install(conn: &rusqlite::Connection) -> Arc<StoreStats> {
        let stats = Arc::new(StoreStats::default());
        // SAFETY: the handle is valid while `conn` lives; the context pointer
        // stays valid because the Store holds the Arc next to the connection.
        unsafe {
            rusqlite::ffi::sqlite3_trace_v2(conn.handle(), rusqlite::ffi::SQLITE_TRACE_STMT as _,
                Some(on_statement), Arc::as_ptr(&stats) as *mut _);
        }
        stats
    }
}

/// One row of `communities_rows`.
#[derive(Debug, Clone, PartialEq)]
pub struct CommunityRow {
    pub community: String,
    pub name: String,
    /// Empty for a parent with no visible subgroup (SY S7).
    pub group: String,
    pub subject: String,
    pub flags: i64,
    pub members: i64,
    pub joined: bool,
    /// False until a subgroup list was stored: the UI says "Loading…".
    pub subgroups_known: bool,
    /// ZF10: the community's description and member count, when known
    /// (empty and -1 otherwise).
    pub description: String,
    pub community_members: i64,
}

/// ZF10: one community at a glance (the info card and the switcher).
#[derive(Debug, Clone, PartialEq, Default)]
pub struct CommunitySummary {
    pub name: String,
    pub description: String,
    /// -1 when unknown.
    pub members: i64,
    pub groups_joined: i64,
    pub groups_total: i64,
    /// Empty when the list has no announcements group.
    pub announcements: String,
}

/// ZF10: a group's own community link, from its metadata.
#[derive(Debug, Clone, PartialEq)]
pub struct GroupLink {
    pub group: String,
    pub parent: Option<String>,
    pub is_parent: bool,
    pub announcements: bool,
    pub subject: Option<String>,
}

fn community_of_row(conn: &rusqlite::Connection, group: &str) -> Result<Option<(String, String)>> {
    // The group's own link first, then the community's subgroup list.
    Ok(conn.prepare_cached(
        "SELECT c.jid, c.name FROM communities c
         WHERE c.jid = coalesce((SELECT parent FROM group_info WHERE jid = ?1),
                                (SELECT parent FROM community_groups WHERE child = ?1 LIMIT 1))",
    )?.query_row([group], |r| Ok((r.get(0)?, r.get(1)?))).optional()?)
}

fn community_summary_row(conn: &rusqlite::Connection, jid: &str) -> Result<Option<CommunitySummary>> {
    let rows = communities_rows(conn)?;
    let mut rows = rows.into_iter().filter(|r| r.community == jid).peekable();
    let Some(first) = rows.peek().cloned() else { return Ok(None) };
    let mut summary = CommunitySummary {
        name: first.name, description: first.description, members: first.community_members, ..Default::default()
    };
    for row in rows.filter(|r| !r.group.is_empty()) {
        summary.groups_total += 1;
        summary.groups_joined += i64::from(row.joined);
        if row.flags & 1 != 0 && summary.announcements.is_empty() {
            summary.announcements = row.group;
        }
    }
    Ok(Some(summary))
}

/// ZF10: (group, community name, announcements) for every linked group,
/// in one statement, for the chat list's badges.
fn community_badge_rows(conn: &rusqlite::Connection) -> Result<Vec<(String, String, bool)>> {
    let mut stmt = conn.prepare_cached(
        "SELECT g.child, c.name, (g.flags & 1) != 0 FROM community_groups g JOIN communities c ON c.jid = g.parent",
    )?;
    let rows = stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

/// Communities and their linked groups, one row per group, and one row
/// with an empty group for a parent without any (SY S7: the parent shows).
/// Hidden groups are listed only when we are in them.
fn communities_rows(conn: &rusqlite::Connection) -> Result<Vec<CommunityRow>> {
    let mut stmt = conn.prepare_cached(
        "SELECT c.jid, c.name, coalesce(g.child, ''), coalesce(nullif(ch.name, ''), g.subject, ''), coalesce(g.flags, 0),
                coalesce(g.members, -1),
                g.child IS NOT NULL AND (coalesce(gi.my_role, -1) >= 0 OR ch.id IS NOT NULL AND gi.jid IS NULL),
                c.subgroups_known, coalesce(c.description, ''), coalesce(c.members, -1)
         FROM communities c LEFT JOIN community_groups g ON g.parent = c.jid
         LEFT JOIN chats ch ON ch.id = g.child
         LEFT JOIN group_info gi ON gi.jid = g.child
         ORDER BY lower(c.name), (g.flags & 1) DESC, (g.flags & 2) DESC, lower(g.subject)",
    )?;
    let rows = stmt.query_map([], |r| Ok(CommunityRow {
        community: r.get(0)?, name: r.get(1)?, group: r.get(2)?, subject: r.get(3)?, flags: r.get(4)?,
        members: r.get(5)?, joined: r.get(6)?, subgroups_known: r.get(7)?,
        description: r.get(8)?, community_members: r.get(9)?,
    }))?;
    let rows: Vec<CommunityRow> = rows.collect::<rusqlite::Result<_>>()?;
    // Hidden groups we are not in drop out; a parent whose every group was
    // hidden keeps one empty row so it still shows.
    let mut out: Vec<CommunityRow> = Vec::with_capacity(rows.len());
    for row in rows {
        let visible = row.joined || row.flags & 4 == 0;
        if visible {
            out.push(row);
        } else if !rows_has(&out, &row.community) {
            out.push(CommunityRow { group: String::new(), subject: String::new(), flags: 0, members: -1, joined: false, ..row });
        }
    }
    // An empty placeholder gives way to a real group of the same parent.
    let real: std::collections::HashSet<String> = out.iter().filter(|r| !r.group.is_empty()).map(|r| r.community.clone()).collect();
    out.retain(|r| !r.group.is_empty() || !real.contains(&r.community));
    Ok(out)
}

fn rows_has(rows: &[CommunityRow], community: &str) -> bool {
    rows.iter().any(|r| r.community == community)
}


fn favorites_of(conn: &Connection) -> Result<Vec<String>> {
    let mut stmt = conn.prepare_cached("SELECT chat FROM favorites ORDER BY ord")?;
    let rows = stmt.query_map([], |r| r.get(0))?;
    Ok(rows.collect::<rusqlite::Result<_>>()?)
}

impl Store {
    pub fn chat_locked(&self, id: &str) -> bool {
        self.conn.prepare_cached("SELECT 1 FROM chats WHERE id = ?1 AND locked = 1")
            .and_then(|mut s| s.exists([id]))
            .unwrap_or(false)
    }

    pub fn chat_exists(&self, id: &str) -> Result<bool> {
        Ok(self.conn.prepare_cached("SELECT 1 FROM chats WHERE id = ?1")?.exists([id])?)
    }

    pub fn communities(&self) -> Result<Vec<CommunityRow>> {
        communities_rows(&self.conn)
    }

    pub(crate) fn contact_about_text(&self, jid: &str) -> Result<Option<String>> {
        Ok(self.conn.query_row("SELECT about FROM contacts WHERE jid = ?1", [jid], |r| r.get(0)).optional()?.flatten())
    }

    pub(crate) fn next_expiry(&self) -> Result<Option<i64>> {
        Ok(self.conn.query_row("SELECT min(expires_at) FROM messages WHERE expires_at IS NOT NULL", [], |r| r.get(0))?)
    }

    pub(crate) fn inbox_next(&self, notification: bool) -> Result<Option<crate::inbox::Record>> {
        Ok(self.conn.query_row(
            "SELECT seq, kind, chat, sender, id, payload, applied, session_id FROM sync_inbox
             WHERE (kind = 2) = ?1 AND dead = 0 AND retry_after <= unixepoch()
             ORDER BY seq LIMIT 1", [notification], |r| Ok(crate::inbox::Record {
                 seq: r.get(0)?, kind: r.get(1)?,
                 key: whatsapp_rust::HistorySyncKey::new(r.get::<_, String>(2)?, r.get::<_, String>(3)?, r.get::<_, String>(4)?),
                 payload: r.get(5)?,
                 applied: r.get(6)?,
                 session_id: r.get(7)?,
             }),
        ).optional()?)
    }

    pub fn chat_history_state(&self, chat: &str) -> Result<RemoteHistoryState> {
        Ok(self.conn.query_row(
            "SELECT remote_state FROM chat_history_state WHERE chat = ?1",
            [chat],
            |r| Ok(RemoteHistoryState::from_i64(r.get(0)?)),
        ).optional()?.unwrap_or(RemoteHistoryState::Unknown))
    }

    pub fn recent_prefetch_chats(&self, limit: i64) -> Result<Vec<(String, RemoteHistoryState)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT c.id, coalesce(h.remote_state, 0)
             FROM chats c
             LEFT JOIN chat_history_state h ON h.chat = c.id
             WHERE c.archived = 0 AND c.locked = 0 AND c.id <> ?1 AND c.id NOT LIKE '%@newsletter'
             ORDER BY c.last_ts DESC
             LIMIT ?2",
        )?;
        let rows = stmt
            .query_map(params![STATUS_CHAT, limit], |r| {
                Ok((r.get::<_, String>(0)?, RemoteHistoryState::from_i64(r.get(1)?)))
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    /// For the older-messages download (`deep_history.rs`): the chats that may
    /// have more on the phone, newest first, and how many are complete.
    pub fn deep_history_chats(&self) -> Result<(Vec<String>, usize)> {
        let mut stmt = self.conn.prepare(
            "SELECT c.id, coalesce(h.remote_state, 0)
             FROM chats c
             LEFT JOIN chat_history_state h ON h.chat = c.id
             WHERE c.kind IN (?1, ?2) AND EXISTS (SELECT 1 FROM messages m WHERE m.chat = c.id)
             ORDER BY c.last_ts DESC, c.id",
        )?;
        let rows = stmt
            .query_map(params![chat_kind::USER, chat_kind::GROUP], |r| {
                Ok((r.get::<_, String>(0)?, RemoteHistoryState::from_i64(r.get(1)?)))
            })?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        let total = rows.len();
        let pending: Vec<_> = rows
            .into_iter()
            .filter(|(_, state)| !matches!(state, RemoteHistoryState::NoMore | RemoteHistoryState::NoAccess))
            .map(|(id, _)| id)
            .collect();
        let finished = total - pending.len();
        Ok((pending, finished))
    }

    pub(crate) fn inbox_pending(&self) -> Result<bool> {
        Ok(self.conn.query_row("SELECT EXISTS(SELECT 1 FROM sync_inbox WHERE dead = 0)", [], |r| r.get(0))?)
    }

    /// True if any inbox work is actively pending (live messages/chunks, or a
    /// history notification not currently sleeping in exponential backoff).
    pub(crate) fn inbox_active(&self) -> Result<bool> {
        Ok(self.conn.query_row(
            "SELECT EXISTS(SELECT 1 FROM sync_inbox
              WHERE dead = 0 AND (kind != 2 OR attempts = 0 OR retry_after <= unixepoch()))",
            [],
            |r| r.get(0),
        )?)
    }

    /// Of `names`, the cache files a live message still uses: a cache file is
    /// named by its content hash, so the same photo can sit in a disappearing
    /// chat and an ordinary one, and expiring one must not delete the other.
    pub(crate) fn cache_names_in_use(
        &self,
        names: &std::collections::HashSet<String>,
    ) -> Result<std::collections::HashSet<String>> {
        let mut used = std::collections::HashSet::new();
        if names.is_empty() {
            return Ok(used);
        }
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, raw FROM messages
             WHERE raw IS NOT NULL AND kind != ?1 AND (expires_at IS NULL OR expires_at > unixepoch())",
        )?;
        let rows = stmt.query_map([content::kind::VIEW_ONCE], |r| {
            Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?))
        })?;
        for row in rows {
            let (chat, id, raw) = row?;
            let Some(meta) = crate::media::meta(&raw, &chat, &id) else { continue };
            if names.contains(&meta.cache_name) {
                used.insert(meta.cache_name);
                if used.len() == names.len() {
                    break;
                }
            }
        }
        Ok(used)
    }

    pub(crate) fn protected_cache_cleanup(&self) -> Result<Vec<String>> {
        let mut statement = self.conn.prepare_cached("SELECT name FROM protected_cache_cleanup")?;
        Ok(statement.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?)
    }

    pub(crate) fn history_captured(&self, compressed: &[u8]) -> Result<bool> {
        use sha2::{Digest, Sha256};
        let digest = Sha256::digest(compressed);
        Ok(self.conn.query_row("SELECT EXISTS(SELECT 1 FROM sync_history_done WHERE digest = ?1
            UNION ALL SELECT 1 FROM sync_inbox WHERE kind = 1 AND digest = ?1)", [digest.as_slice()], |r| r.get(0))?)
    }

    /// For each wanted sticker file (cache name), a message carrying the same
    /// file, newest first: (chat, id). Favorites have no message of their
    /// own, and their synced links expire; a message's copy can be fetched
    /// (or re-uploaded by the phone).
    pub fn sticker_messages_for(
        &self,
        wanted: &std::collections::HashSet<String>,
    ) -> Result<std::collections::HashMap<String, (String, String)>> {
        let mut found = std::collections::HashMap::new();
        if wanted.is_empty() {
            return Ok(found);
        }
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, raw FROM messages
             WHERE kind = ?1 AND revoked = 0 AND raw IS NOT NULL
             ORDER BY ts DESC, seq DESC",
        )?;
        let rows = stmt.query_map([content::kind::STICKER], |r| {
            Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?))
        })?;
        for row in rows {
            let (chat, id, raw) = row?;
            let Some(meta) = crate::media::meta(&raw, &chat, &id) else { continue };
            if wanted.contains(&meta.cache_name) && !found.contains_key(&meta.cache_name) {
                found.insert(meta.cache_name, (chat, id));
                if found.len() == wanted.len() {
                    break;
                }
            }
        }
        Ok(found)
    }

    /// Stickers worth having ready: every favorite (hash, raw) and our
    /// recently sent ones as (chat, id, cache name), newest first.
    pub fn stickers_to_prefetch(&self, recent: usize) -> Result<(Vec<(String, Vec<u8>)>, Vec<(String, String, String)>)> {
        let favorites = {
            let mut stmt = self.conn.prepare_cached(
                "SELECT hash, raw FROM favorite_stickers
                 WHERE hash NOT IN (SELECT hash FROM unavailable_stickers) ORDER BY ts DESC",
            )?;
            stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<Vec<_>>>()?
        };
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, raw FROM messages
             WHERE kind = ?1 AND from_me = 1 AND revoked = 0 AND raw IS NOT NULL
             ORDER BY ts DESC, seq DESC LIMIT 400",
        )?;
        let rows = stmt.query_map([content::kind::STICKER], |r| {
            Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?))
        })?;
        let mut seen = std::collections::HashSet::new();
        let mut recents = Vec::new();
        for row in rows {
            let (chat, id, raw) = row?;
            let Some(meta) = crate::media::meta(&raw, &chat, &id) else { continue };
            if seen.insert(meta.cache_name.clone()) {
                recents.push((chat, id, meta.cache_name));
                if recents.len() >= recent {
                    break;
                }
            }
        }
        Ok((favorites, recents))
    }

    pub fn favorite_sticker(&self, hash: &str) -> Result<Option<Vec<u8>>> {
        Ok(self
            .conn
            .query_row("SELECT raw FROM favorite_stickers WHERE hash = ?1", [hash], |r| r.get(0))
            .optional()?)
    }

    /// One-to-one chats, and nameless people who recently wrote in a group,
    /// due for a business/username lookup. Silent members of large groups are
    /// not asked for here (thousands of them got the account rate limited);
    /// see `business_lookup_members`.
    pub fn business_lookup_chats(&self, limit: i64) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT jid FROM (
                SELECT ch.id AS jid, ch.last_ts AS ts, 0 AS prio
                FROM chats ch
                LEFT JOIN business_checks bc ON bc.jid = ch.id
                WHERE ch.kind = 0 AND (ch.id LIKE '%@s.whatsapp.net' OR ch.id LIKE '%@lid')
                  AND ch.id != '0@s.whatsapp.net'
                  AND (bc.checked_at IS NULL OR bc.checked_at < ?2)
                UNION ALL
                SELECT m.sender AS jid, m.ts AS ts, 1 AS prio
                FROM chats ch
                CROSS JOIN messages m ON m.seq IN (
                    SELECT seq FROM messages WHERE chat = ch.id ORDER BY ts DESC, seq DESC LIMIT ?3)
                LEFT JOIN contacts c ON c.jid = m.sender
                LEFT JOIN business_checks bc ON bc.jid = m.sender
                WHERE ch.kind = 1 AND ch.last_ts >= ?4 AND m.from_me = 0
                  AND (m.sender LIKE '%@s.whatsapp.net' OR m.sender LIKE '%@lid')
                  AND m.sender != '0@s.whatsapp.net'
                  AND coalesce(nullif(c.full_name, ''), nullif(c.first_name, ''), nullif(c.push_name, '')) IS NULL
                  AND (bc.checked_at IS NULL OR bc.checked_at < ?2)
             )
             GROUP BY jid
             ORDER BY min(prio), max(ts) DESC, jid
             LIMIT ?1",
        )?;
        let now = now_secs();
        let rows = stmt.query_map(
            params![limit, now - 7 * 86400, BUSINESS_RECENT_GROUP_MESSAGES, now - BUSINESS_RECENT_GROUP_SECS],
            |r| r.get(0),
        )?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// A group's nameless members due for a lookup: asked when its info opens.
    pub fn business_lookup_members(&self, group: &str, limit: i64) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT gm.member FROM group_members gm
             LEFT JOIN contacts c ON c.jid = gm.member
             LEFT JOIN business_checks bc ON bc.jid = gm.member
             WHERE gm.jid = ?1
               AND (gm.member LIKE '%@s.whatsapp.net' OR gm.member LIKE '%@lid')
               AND gm.member != '0@s.whatsapp.net'
               AND coalesce(nullif(c.full_name, ''), nullif(c.first_name, ''), nullif(c.push_name, '')) IS NULL
               AND (bc.checked_at IS NULL OR bc.checked_at < ?2)
             ORDER BY gm.member LIMIT ?3",
        )?;
        let rows = stmt.query_map(params![group, now_secs() - 7 * 86400, limit], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// A 1:1 chat with no business check in the last week (SY S5).
    pub fn business_check_due(&self, chat: &str) -> Result<bool> {
        Ok(self.conn.prepare_cached(
            "SELECT NOT EXISTS (SELECT 1 FROM business_checks WHERE jid = ?1 AND checked_at >= ?2)",
        )?.query_row(params![chat, now_secs() - 7 * 86400], |r| r.get(0))?)
    }

    /// Top recent non-archived 1:1 chats for background presence subscription.
    pub fn recent_user_chats(&self, limit: i64) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT id FROM chats
             WHERE kind = 0 AND archived = 0
               AND (id LIKE '%@s.whatsapp.net' OR id LIKE '%@lid')
             ORDER BY pinned DESC, last_ts DESC, id LIMIT ?1",
        )?;
        let rows = stmt.query_map([limit], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn open(path: &Path, key: &StoreKey) -> Result<Self> {
        let flags = OpenFlags::SQLITE_OPEN_READ_WRITE
            | OpenFlags::SQLITE_OPEN_CREATE
            | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = open_keyed(path, key, flags)?;
        conn.execute_batch(
            "PRAGMA journal_mode = WAL;
             PRAGMA synchronous = NORMAL;
             PRAGMA secure_delete = ON;",
        )?;
        let version: i64 = conn.query_row("PRAGMA user_version", [], |r| r.get(0))?;
        if version > SCHEMA_VERSION {
            bail!("archive schema {version} is newer than this build ({SCHEMA_VERSION})");
        }
        conn.execute_batch("BEGIN IMMEDIATE;")?;
        let migrated = (|| -> Result<()> {
            if version == 1 {
                // v2: edit/revoke bookkeeping. v1 marked revoked rows by kind only.
                conn.execute_batch(&format!(
                    "ALTER TABLE messages ADD COLUMN edit_ts INTEGER NOT NULL DEFAULT 0;
                     ALTER TABLE messages ADD COLUMN revoked INTEGER NOT NULL DEFAULT 0;
                     UPDATE messages SET revoked = 1 WHERE kind = {};",
                    content::kind::REVOKED
                ))?;
            }
            if (1..=2).contains(&version) {
                conn.execute_batch("ALTER TABLE messages ADD COLUMN stub INTEGER NOT NULL DEFAULT 0;")?;
            }
            if (1..=3).contains(&version) {
                // v4: replies, forwards (reactions and deleted are new tables).
                conn.execute_batch(
                    "ALTER TABLE messages ADD COLUMN reply_id TEXT;
                     ALTER TABLE messages ADD COLUMN reply_sender TEXT;
                     ALTER TABLE messages ADD COLUMN reply_kind INTEGER NOT NULL DEFAULT 0;
                     ALTER TABLE messages ADD COLUMN reply_text TEXT;
                     ALTER TABLE messages ADD COLUMN forwarded INTEGER NOT NULL DEFAULT 0;",
                )?;
            }
            if (1..=6).contains(&version) {
                // v7: disappearing messages.
                conn.execute_batch(
                    "ALTER TABLE chats ADD COLUMN ephemeral INTEGER NOT NULL DEFAULT 0;
                     ALTER TABLE messages ADD COLUMN expires_at INTEGER;",
                )?;
            }
            if (1..=8).contains(&version) {
                // v9: unheard voice notes. Everything already stored counts
                // as heard (history sync does not say).
                conn.execute_batch("ALTER TABLE messages ADD COLUMN played INTEGER NOT NULL DEFAULT 1;")?;
            }
            if (1..=9).contains(&version) {
                // v10: albums.
                conn.execute_batch("ALTER TABLE messages ADD COLUMN album TEXT;")?;
            }
            if (1..=10).contains(&version) {
                // v11: starred messages.
                conn.execute_batch("ALTER TABLE messages ADD COLUMN starred INTEGER NOT NULL DEFAULT 0;")?;
            }
            if (1..=14).contains(&version) {
                // v15: chats marked as unread (on any of our devices).
                conn.execute_batch("ALTER TABLE chats ADD COLUMN marked_unread INTEGER NOT NULL DEFAULT 0;")?;
            }
            if (1..=21).contains(&version) {
                conn.execute_batch("ALTER TABLE chats ADD COLUMN local_muted_until INTEGER NOT NULL DEFAULT 0;")?;
            }
            if (1..=23).contains(&version) {
                conn.execute_batch("ALTER TABLE messages ADD COLUMN revoked_by TEXT;
                                    ALTER TABLE messages ADD COLUMN send_ttl INTEGER;")?;
            }
            let had_shared_counts: bool = conn.query_row(
                "SELECT EXISTS(SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'shared_media_counts')",
                [],
                |row| row.get(0),
            )?;
            conn.execute_batch(SCHEMA)?;
            if (1..=24).contains(&version) {
                let has_suppressed: bool = conn.query_row(
                    "SELECT EXISTS(SELECT 1 FROM pragma_table_info('drafts') WHERE name = 'suppressed_preview')",
                    [],
                    |r| r.get(0),
                )?;
                if !has_suppressed {
                    conn.execute_batch("ALTER TABLE drafts ADD COLUMN suppressed_preview TEXT;")?;
                }
            }
            if version < 23 {
                conn.execute_batch(
                    "UPDATE chats SET kind = 4 WHERE id = 'status@broadcast';
                     UPDATE messages SET expires_at = ts + 86400 WHERE chat = 'status@broadcast';
                     INSERT OR IGNORE INTO album_headers(chat, id, payload)
                         SELECT chat, target, payload FROM actions
                         WHERE CASE WHEN json_valid(payload) THEN json_extract(payload, '$.op') = 'send_album_header' END;",
                )?;
            }
            if (1..=2).contains(&version) {
                // v3: edits parked by v2's history sync were usually the only
                // copy of an edited message; turn them into stub messages.
                conn.execute_batch(&format!(
                    "INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, status, edited, edit_ts, stub)
                     SELECT p.chat, p.target, p.author, from_me, p.ts, {text}, p.text,
                            CASE WHEN from_me THEN {sent} ELSE 0 END, 1, p.ts, 1
                     FROM (SELECT *, author IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid')) AS from_me
                           FROM pending_ops WHERE op = {edit} AND text IS NOT NULL) p
                     WHERE EXISTS (SELECT 1 FROM chats WHERE id = p.chat)
                     ORDER BY p.ts
                     ON CONFLICT(chat, id) DO NOTHING;
                     DELETE FROM pending_ops WHERE op = {edit}
                        AND EXISTS (SELECT 1 FROM messages m WHERE m.chat = pending_ops.chat AND m.id = pending_ops.target);
                     UPDATE chats SET last_ts = max(last_ts, (SELECT max(ts) FROM messages WHERE chat = chats.id))
                        WHERE EXISTS (SELECT 1 FROM messages WHERE chat = chats.id);",
                    text = content::kind::TEXT,
                    sent = status::SENT,
                    edit = pending_op::EDIT,
                ))?;
            }
            if (1..=4).contains(&version) {
                // v5: index the messages already stored.
                conn.execute_batch("INSERT INTO messages_fts (messages_fts) VALUES ('rebuild');")?;
            }
            if (1..=25).contains(&version) {
                rebuild_shared_media_index(&conn)?;
            }
            if version == 26 || (version >= 26 && !had_shared_counts) {
                conn.execute_batch(
                    "DROP INDEX IF EXISTS shared_media_chrono;
                     DELETE FROM shared_media_index AS s
                        WHERE NOT EXISTS (SELECT 1 FROM messages m
                            WHERE m.seq = s.seq AND m.chat = s.chat AND m.stub = 0 AND m.revoked = 0);"
                )?;
                if !had_shared_counts {
                    conn.execute_batch(
                        "INSERT INTO shared_media_counts (chat, category, count)
                         SELECT chat, category, count(*) FROM shared_media_index GROUP BY chat, category;",
                    )?;
                }
            }
            if version < 28 {
                let has_flags: bool = conn
                    .prepare("SELECT 1 FROM pragma_table_info('chats') WHERE name = 'app_state_flags'")?
                    .exists([])?;
                if !has_flags {
                    conn.execute_batch("ALTER TABLE chats ADD COLUMN app_state_flags INTEGER NOT NULL DEFAULT 0;")?;
                }
            }
            if version > 0 && version < 29 {
                let has_timer_timestamp = conn.prepare("SELECT 1 FROM pragma_table_info('chats') WHERE name = 'ephemeral_at'")?.exists([])?;
                if !has_timer_timestamp {
                    conn.execute_batch("ALTER TABLE chats ADD COLUMN ephemeral_at INTEGER NOT NULL DEFAULT 0;")?;
                }
                scrub_legacy_messages(&conn)?;
            }
            if version > 0 && version < 30
                && !conn.prepare("SELECT 1 FROM pragma_table_info('actions') WHERE name = 'retry_at'")?.exists([])? {
                conn.execute_batch("ALTER TABLE actions ADD COLUMN retry_at INTEGER NOT NULL DEFAULT 0;")?;
            }
            if version > 0 && version < 31
                && !conn.prepare("SELECT 1 FROM pragma_table_info('actions') WHERE name = 'stanza_id'")?.exists([])? {
                conn.execute_batch("ALTER TABLE actions ADD COLUMN stanza_id TEXT;")?;
            }
            if version > 0 && version < 32 {
                for field in ["first_name", "about"] {
                    if !conn.prepare("SELECT 1 FROM pragma_table_info('contacts') WHERE name = ?1")?.exists([field])? {
                        conn.execute_batch(&format!("ALTER TABLE contacts ADD COLUMN {field} TEXT;"))?;
                    }
                }
            }
            if version > 0 && version < 33
                && !conn.prepare("SELECT 1 FROM pragma_table_info('messages') WHERE name = 'kept_expiry'")?.exists([])? {
                conn.execute_batch("ALTER TABLE messages ADD COLUMN kept_expiry INTEGER;")?;
            }
            if version > 0 && version < 33
                && !conn.prepare("SELECT 1 FROM pragma_table_info('deleted') WHERE name = 'expired'")?.exists([])? {
                conn.execute_batch("ALTER TABLE deleted ADD COLUMN expired INTEGER NOT NULL DEFAULT 0;")?;
            }
            if version > 0 && version < 34 {
                for (field, sql) in [
                    ("attempts", "ALTER TABLE sync_inbox ADD COLUMN attempts INTEGER NOT NULL DEFAULT 0;"),
                    ("dead", "ALTER TABLE sync_inbox ADD COLUMN dead INTEGER NOT NULL DEFAULT 0;"),
                ] {
                    if !conn.prepare("SELECT 1 FROM pragma_table_info('sync_inbox') WHERE name = ?1")?.exists([field])? {
                        conn.execute_batch(sql)?;
                    }
                }
                // Favorites given up on before their keys were read correctly
                // get another try.
                conn.execute_batch("DELETE FROM unavailable_stickers;
                                    DELETE FROM meta WHERE key = 'favorite_stickers_replayed';")?;
            }
            // The phone's predefined lists (Unread, Groups, Communities...) are
            // told apart from custom ones by their type. Idempotent, no bump.
            if !conn.prepare("SELECT 1 FROM pragma_table_info('labels') WHERE name = 'kind'")?.exists([])? {
                conn.execute_batch("ALTER TABLE labels ADD COLUMN kind INTEGER NOT NULL DEFAULT 0;")?;
            }
            // v37 (PRIV-02): chats locked on the phone stay out of sight here.
            if !conn.prepare("SELECT 1 FROM pragma_table_info('chats') WHERE name = 'locked'")?.exists([])? {
                conn.execute_batch("ALTER TABLE chats ADD COLUMN locked INTEGER NOT NULL DEFAULT 0;")?;
            }
            if !conn.prepare("SELECT 1 FROM pragma_table_info('sync_inbox') WHERE name = 'session_id'")?.exists([])? {
                conn.execute_batch("ALTER TABLE sync_inbox ADD COLUMN session_id TEXT;")?;
            }
            // v42 (SY S7): a parent can be stored before its subgroups are
            // known. Every older row was stored with its list.
            if version > 0 && version < 42
                && !conn.prepare("SELECT 1 FROM pragma_table_info('communities') WHERE name = 'subgroups_known'")?.exists([])? {
                conn.execute_batch("ALTER TABLE communities ADD COLUMN subgroups_known INTEGER NOT NULL DEFAULT 0;
                                    UPDATE communities SET subgroups_known = 1;")?;
            }
            // v43 (ZF10): community details and per-group link facts,
            // backfilled from the subgroup lists already stored.
            if version > 0 && version < 43 {
                for (table, field, sql) in [
                    ("communities", "description", "ALTER TABLE communities ADD COLUMN description TEXT;"),
                    ("communities", "members", "ALTER TABLE communities ADD COLUMN members INTEGER;"),
                    ("group_info", "parent", "ALTER TABLE group_info ADD COLUMN parent TEXT;"),
                    ("group_info", "is_parent", "ALTER TABLE group_info ADD COLUMN is_parent INTEGER NOT NULL DEFAULT 0;"),
                    ("group_info", "is_announcements", "ALTER TABLE group_info ADD COLUMN is_announcements INTEGER NOT NULL DEFAULT 0;"),
                ] {
                    if !conn.prepare(&format!("SELECT 1 FROM pragma_table_info('{table}') WHERE name = ?1"))?.exists([field])? {
                        conn.execute_batch(sql)?;
                    }
                }
                conn.execute_batch(
                    "UPDATE group_info SET
                         parent = (SELECT g.parent FROM community_groups g WHERE g.child = group_info.jid LIMIT 1),
                         is_announcements = coalesce((SELECT g.flags & 1 FROM community_groups g WHERE g.child = group_info.jid LIMIT 1), 0)
                     WHERE parent IS NULL;
                     UPDATE group_info SET is_parent = 1 WHERE jid IN (SELECT jid FROM communities);",
                )?;
            }
            conn.execute_batch("CREATE INDEX IF NOT EXISTS group_info_parent ON group_info(parent) WHERE parent IS NOT NULL;")?;
            // An album's photos, first to last (`ALBUM_LEAD`). No schema
            // bump: older builds still open the archive.
            conn.execute_batch("CREATE INDEX IF NOT EXISTS messages_album ON messages(chat, album, ts, seq) WHERE album IS NOT NULL;")?;
            // v40: seed the inbox totals from one scan (the triggers keep them
            // from here). The same transaction created the triggers, so no
            // insert can slip between the scan and the seed.
            conn.execute_batch("INSERT OR IGNORE INTO sync_inbox_usage (id, records, bytes)
                                SELECT 0, count(*), coalesce(sum(length(payload)), 0) FROM sync_inbox;")?;
            conn.execute_batch(&format!("PRAGMA user_version = {SCHEMA_VERSION};"))?;
            // Incoming call entries were once stored as read (status is only
            // for our own messages). Idempotent, no schema bump, so older
            // builds still open the archive.
            conn.execute(
                "UPDATE messages SET status = 0 WHERE kind = ?1 AND from_me = 0 AND status <> 0",
                [crate::content::kind::CALL],
            )?;
            // Operations whose target never arrived (e.g. receipts for
            // messages outside the synced history) are not kept forever.
            conn.execute("DELETE FROM pending_ops WHERE created < ?1", [now_secs() - PENDING_OP_TTL_SECS])?;
            conn.execute("DELETE FROM sync_inbox WHERE dead = 1 AND inserted < ?1", [now_secs() - 7 * 86_400])?;
            conn.execute("DELETE FROM deferred_own_reads WHERE observed < ?1", [now_secs() - PENDING_OP_TTL_SECS])?;
            conn.execute("DELETE FROM deferred_own_played WHERE observed < ?1", [now_secs() - PENDING_OP_TTL_SECS])?;
            Ok(())
        })();
        match migrated {
            Ok(()) => conn.execute_batch("COMMIT;")?,
            Err(e) => {
                let _ = conn.execute_batch("ROLLBACK;");
                return Err(e.context("migrate archive"));
            }
        }
        if version > 0 && version < 29 {
            conn.execute_batch("PRAGMA wal_checkpoint(TRUNCATE);")?;
        }
        #[cfg(any(test, feature = "bench"))]
        let stats = counters::install(&conn);
        let mut store = Self {
            conn,
            outer: false,
            #[cfg(any(test, feature = "bench"))]
            stats,
        };
        store.backfill_albums()?;
        Ok(store)
    }

    /// Once: albums of photos and videos stored before albums were tracked
    /// (the association is in each message's protobuf).
    fn backfill_albums(&mut self) -> Result<()> {
        const KEY: &str = "albums_backfilled";
        if self.meta(KEY)?.is_some() {
            return Ok(());
        }
        let found: Vec<(String, String, String)> = {
            let mut stmt = self.conn.prepare(
                "SELECT chat, id, raw FROM messages WHERE kind IN (?1, ?2) AND raw IS NOT NULL AND album IS NULL",
            )?;
            let rows = stmt.query_map(params![content::kind::IMAGE, content::kind::VIDEO], |r| {
                Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?))
            })?;
            let mut found = Vec::new();
            for row in rows {
                let (chat, id, raw) = row?;
                if let Some(album) = content::album_parent_raw(&raw) {
                    found.push((chat, id, album));
                }
            }
            found
        };
        self.batch(|b| {
            for (chat, id, album) in &found {
                b.set_album(chat, id, album)?;
            }
            b.set_meta(KEY, "1")
        })?;
        if !found.is_empty() {
            log::info!("albums: {} stored photos and videos grouped", found.len());
        }
        Ok(())
    }

    /// Runs `f` in one transaction: history sync chunks and bursts of live
    /// events must commit once, not per row.
    ///
    /// Inside an outer transaction (`begin_outer`) it runs in a savepoint:
    /// an error undoes only this batch, and its writes commit with the outer
    /// transaction.
    pub fn batch<T>(&mut self, f: impl FnOnce(&Batch<'_>) -> Result<T>) -> Result<T> {
        if self.outer {
            self.savepoint()?;
            let out = f(&Batch { tx: &self.conn });
            self.release_savepoint(out.is_ok())?;
            return out;
        }
        let tx = self.conn.transaction()?;
        let out = f(&Batch { tx: &tx })?;
        tx.commit()?;
        #[cfg(any(test, feature = "bench"))]
        self.stats.commits.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        Ok(out)
    }

    /// Opens one write transaction that later `batch` calls nest in, so a
    /// burst of records or events commits once. `IMMEDIATE`: it takes the
    /// write lock now (waiting up to `busy_timeout`) instead of failing on a
    /// stale read snapshot when it first writes. Keep it short: the inbox
    /// writer waits for it. See internal/zapfast-parity/BATCHING.md.
    pub(crate) fn begin_outer(&mut self) -> Result<()> {
        anyhow::ensure!(!self.outer, "outer transaction already open");
        self.conn.execute_batch("BEGIN IMMEDIATE")?;
        self.outer = true;
        Ok(())
    }

    /// Ends the outer transaction: commits, or rolls back everything since
    /// `begin_outer`. Errs if SQLite had already rolled it back itself (an
    /// I/O or full-disk error inside it): nothing since `begin_outer` stuck.
    pub(crate) fn end_outer(&mut self, commit: bool) -> Result<()> {
        anyhow::ensure!(self.outer, "no outer transaction");
        self.outer = false;
        anyhow::ensure!(!self.conn.is_autocommit(), "outer transaction was rolled back by SQLite");
        if commit {
            if let Err(e) = self.conn.execute_batch("COMMIT") {
                let _ = self.conn.execute_batch("ROLLBACK");
                return Err(e.into());
            }
            #[cfg(any(test, feature = "bench"))]
            self.stats.commits.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        } else {
            self.conn.execute_batch("ROLLBACK")?;
        }
        Ok(())
    }

    /// The outer transaction is open and still alive.
    pub(crate) fn outer_alive(&self) -> bool {
        self.outer && !self.conn.is_autocommit()
    }

    /// A savepoint inside the outer transaction (savepoints stack).
    pub(crate) fn savepoint(&mut self) -> Result<()> {
        self.conn.execute_batch("SAVEPOINT b")?;
        Ok(())
    }

    /// Ends the innermost savepoint, keeping (`keep`) or undoing its writes.
    pub(crate) fn release_savepoint(&mut self, keep: bool) -> Result<()> {
        if !keep {
            self.conn.execute_batch("ROLLBACK TO b")?;
        }
        self.conn.execute_batch("RELEASE b")?;
        Ok(())
    }

    /// Stored message rows (tests and benches only).
    #[cfg(any(test, feature = "bench"))]
    pub fn message_rows(&self) -> Result<i64> {
        Ok(self.conn.query_row("SELECT count(*) FROM messages", [], |r| r.get(0))?)
    }

    /// Commits and statements so far on this writer (tests and benches only).
    #[cfg(any(test, feature = "bench"))]
    pub fn counters(&self) -> counters::Snapshot {
        self.stats.snapshot()
    }

    /// The writer connection, for tests that compare against raw SQL.
    #[cfg(test)]
    pub(crate) fn test_conn(&self) -> &Connection {
        &self.conn
    }

    /// Every row of every table, sorted, with wall-clock columns masked: two
    /// archives that filed the same data the same way dump the same.
    #[cfg(test)]
    pub(crate) fn test_dump(&self) -> Result<Vec<String>> {
        const CLOCK: [&str; 6] = ["inserted", "observed", "created", "at", "updated_at", "changed_at"];
        let tables: Vec<String> = self.conn.prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name")?
            .query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?;
        let mut out = Vec::new();
        for table in tables {
            let mut stmt = self.conn.prepare(&format!("SELECT * FROM \"{table}\""))?;
            let names: Vec<String> = stmt.column_names().map(|n| n.to_string()).collect();
            let mut rows: Vec<String> = stmt.query_map([], |r| {
                let mut row = format!("{table}:");
                for (i, name) in names.iter().enumerate() {
                    let value = if CLOCK.contains(&name.as_str()) { "~".to_owned() } else { format!("{:?}", r.get_ref(i)?) };
                    row.push_str(&format!(" {name}={value}"));
                }
                Ok(row)
            })?.collect::<rusqlite::Result<_>>()?;
            rows.sort();
            out.extend(rows);
        }
        Ok(out)
    }

    /// The Favorites list in the phone's order.
    pub fn favorites(&self) -> Result<Vec<String>> {
        favorites_of(&self.conn)
    }

    pub fn meta(&self, key: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row("SELECT value FROM meta WHERE key = ?1", [key], |r| r.get(0))
            .optional()?)
    }

    /// One chat's privacy overrides (`chat_privacy::*` bits, 0 = none).
    pub fn chat_privacy(&self, chat: &str) -> Result<i64> {
        chat_privacy_of(&self.conn, chat)
    }

    /// Chats still keyed by a LID (no phone number known to merge them into),
    /// for the sync counters.
    pub fn unresolved_lid_chats(&self) -> Result<i64> {
        Ok(self.conn.query_row("SELECT COUNT(*) FROM chats WHERE id LIKE '%@lid'", [], |r| r.get(0))?)
    }

    /// LID user → PN user mappings, loaded once at startup.
    pub fn lid_map(&self) -> Result<HashMap<String, String>> {
        let mut stmt = self.conn.prepare("SELECT lid, pn FROM lids")?;
        let map = stmt
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        Ok(map)
    }

    /// A chat's newest message, for app-state message ranges:
    /// (id, sender, from_me, ts).
    pub fn newest_message(&self, chat: &str) -> Result<Option<(String, String, bool, i64)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT id, sender, from_me, ts FROM messages WHERE chat = ?1 ORDER BY ts DESC, seq DESC LIMIT 1",
                [chat],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)),
            )
            .optional()?)
    }

    /// A group's subject as stored (None if unnamed or unknown).
    pub fn group_subject(&self, chat: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row("SELECT name FROM chats WHERE id = ?1", [chat], |r| r.get::<_, Option<String>>(0))
            .optional()?
            .flatten())
    }

    /// Messages to send with a report: the chat's newest incoming ones
    /// (or just `only`), as (id, sender, ts), newest first.
    pub fn report_targets(&self, chat: &str, only: &str, limit: i64) -> Result<Vec<(String, String, i64)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT id, sender, ts FROM messages
             WHERE chat = ?1 AND from_me = 0 AND kind != 15 AND (?2 = '' OR id = ?2)
             ORDER BY ts DESC, seq DESC LIMIT ?3",
        )?;
        let rows = stmt.query_map(params![chat, only, limit], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Whether the user marked the chat unread.
    pub fn marked_unread(&self, chat: &str) -> Result<bool> {
        Ok(self
            .conn
            .query_row("SELECT marked_unread FROM chats WHERE id = ?1", [chat], |r| r.get(0))
            .optional()?
            .unwrap_or(false))
    }

    /// A chat's list state: (pinned_at, muted_until, archived).
    pub fn chat_state(&self, chat: &str) -> Result<Option<(i64, i64, bool)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT pinned, muted_until, archived FROM chats WHERE id = ?1",
                [chat],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    pub fn chat_mutes(&self, chat: &str) -> Result<ChatMutes> {
        read_chat_mutes(&self.conn, chat)
    }

    /// A contact's address-book or push name.
    pub fn contact_name(&self, jid: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row(
                concat!("SELECT ", display_name!("c", "c.jid"), " FROM contacts c WHERE c.jid = ?1"),
                [jid],
                |r| r.get(0),
            )
            .optional()?
            .flatten())
    }

    /// A group's details as last fetched.
    pub fn group_info(&self, jid: &str) -> Result<Option<GroupInfo>> {
        let Some((description, settings, my_role)) = self
            .conn
            .query_row(
                "SELECT description, settings, my_role FROM group_info WHERE jid = ?1",
                [jid],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?
        else {
            return Ok(None);
        };
        let mut stmt = self.conn.prepare_cached("SELECT member, role FROM group_members WHERE jid = ?1")?;
        let members = stmt.query_map([jid], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?;
        Ok(Some(GroupInfo { description, settings, my_role, members }))
    }

    /// (pic_id, cache_name, checked) of a jid's profile picture.
    pub fn is_community(&self, jid: &str) -> Result<bool> {
        Ok(self.conn.query_row(
            "SELECT 1 FROM communities WHERE jid = ?1 LIMIT 1",
            [jid],
            |_| Ok(true),
        ).optional()?.unwrap_or(false))
    }

    pub fn community_of(&self, group: &str) -> Result<Option<(String, String)>> {
        community_of_row(&self.conn, group)
    }

    pub fn community_summary(&self, jid: &str) -> Result<Option<CommunitySummary>> {
        community_summary_row(&self.conn, jid)
    }

    pub fn community_badges(&self) -> Result<Vec<(String, String, bool)>> {
        community_badge_rows(&self.conn)
    }

    pub fn picture(&self, jid: &str) -> Result<Option<(String, String, i64)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT pic_id, cache_name, checked FROM pictures WHERE jid = ?1",
                [jid],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    /// (pic_id, cache_name, checked) of a jid's full-size profile picture.
    pub fn full_picture(&self, jid: &str) -> Result<Option<(String, String, i64)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT pic_id, cache_name, checked FROM full_pictures WHERE jid = ?1",
                [jid],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    /// ZF6: media marked unavailable before `cutoff` (unix seconds), with
    /// the message's raw protobuf, for the one-time availability recheck.
    pub fn media_unavailable_marked_before(&self, cutoff: i64) -> Result<Vec<UnavailableMedia>> {
        let mut stmt = self.conn.prepare(
            "SELECT u.chat, u.id, m.raw FROM media_unavailable u
             LEFT JOIN messages m ON m.chat = u.chat AND m.id = u.id
             WHERE u.at < ?1",
        )?;
        let rows = stmt
            .query_map([cutoff], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        Ok(rows)
    }

    /// What commands need about a stored message (to quote, edit, react…).
    pub fn message_info(&self, chat: &str, id: &str) -> Result<Option<MessageInfo>> {
        Ok(self
            .conn
            .query_row(
                "SELECT sender, from_me, ts, kind, text, raw, revoked, expires_at FROM messages
                 WHERE chat = ?1 AND id = ?2 AND (expires_at IS NULL OR expires_at > unixepoch())",
                params![chat, id],
                |r| {
                    Ok(MessageInfo {
                        sender: r.get(0)?,
                        from_me: r.get(1)?,
                        ts: r.get(2)?,
                        kind: r.get(3)?,
                        text: r.get(4)?,
                        raw: r.get(5)?,
                        revoked: r.get(6)?,
                        expires_at: r.get(7)?,
                    })
                },
            )
            .optional()?)
    }

    pub fn is_unsent_media(&self, chat: &str, id: &str) -> Result<bool> {
        let status: Option<i64> = self
            .conn
            .query_row(
                "SELECT status FROM messages WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND kind IN (?3, ?4, ?5, ?6, ?7, ?8)",
                params![
                    chat,
                    id,
                    content::kind::IMAGE,
                    content::kind::VIDEO,
                    content::kind::VOICE,
                    content::kind::AUDIO,
                    content::kind::DOCUMENT,
                    content::kind::STICKER,
                ],
                |r| r.get(0),
            )
            .optional()?;
        Ok(matches!(status, Some(status::PENDING | status::FAILED)))
    }

    /// The oldest stored message of a chat, to ask the phone for what precedes it.
    pub fn oldest_message(&self, chat: &str) -> Result<Option<(String, bool, i64)>> {
        Ok(self
            .conn
            .query_row(
                // The phone looks the anchor up by its key: skip rows only we
                // have (unsent sends, edit stubs, call entries, live notices).
                "SELECT id, from_me, ts FROM messages
                 WHERE chat = ?1 AND stub = 0 AND kind != ?2
                   AND NOT (from_me = 1 AND status IN (?3, ?4))
                   AND NOT (kind = ?5 AND (id LIKE 'SECURITY-%' OR id LIKE 'NOTICE-%'))
                 ORDER BY ts ASC, seq ASC LIMIT 1",
                params![chat, content::kind::CALL, status::PENDING, status::FAILED, content::kind::NOTICE],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    /// Our messages not acked by the server yet, oldest first.
    pub fn media_to_keep(&self) -> Result<std::collections::HashSet<String>> {
        media_to_keep(&self.conn)
    }

    pub fn media_cache_categories(
        &self,
    ) -> Result<std::collections::HashMap<String, crate::media::StorageCategory>> {
        media_cache_categories(&self.conn)
    }

    pub fn send_ttl(&self, chat: &str, id: &str) -> Result<Option<i64>> {
        Ok(self.conn.query_row("SELECT send_ttl FROM messages WHERE chat = ?1 AND id = ?2",
            params![chat, id], |r| r.get(0)).optional()?.flatten())
    }

    pub fn album_header_pending(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self.conn.query_row(
            "SELECT EXISTS(SELECT 1 FROM messages m JOIN album_headers h ON h.id = m.album
             WHERE m.chat = ?1 AND m.id = ?2 AND h.state != 1)",
            params![chat, id], |r| r.get(0),
        )?)
    }

    pub fn saved_contact_jids(&self) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached("SELECT jid FROM contacts WHERE coalesce(nullif(full_name, ''), first_name) IS NOT NULL")?;
        Ok(stmt.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?)
    }

    pub fn status_audience(&self, id: &str, now: i64) -> Result<Option<String>> {
        Ok(self.conn.query_row(
            "SELECT audience FROM status_audiences WHERE id = ?1 AND expires_at > ?2",
            params![id, now], |r| r.get(0),
        ).optional()?)
    }

    /// The oldest queued user action.
    pub fn next_action(&self) -> Result<Option<ActionRow>> {
        Ok(self
            .conn
            .query_row(
                "SELECT seq, chat, target, payload, attempts, stanza_id FROM actions WHERE retry_at <= unixepoch() ORDER BY seq LIMIT 1",
                [],
                |r| Ok(ActionRow { seq: r.get(0)?, chat: r.get(1)?, target: r.get(2)?, payload: r.get(3)?, attempts: r.get(4)?, stanza_id: r.get(5)? }),
            )
            .optional()?)
    }

    /// One aggregate receipt. A group stanza can name only one participant.
    pub(crate) fn read_receipt_page(&self, action: i64, group: bool) -> Result<Vec<(i64, String, String)>> {
        let mut query = self.conn.prepare_cached(
            "SELECT position, id, sender FROM read_receipt_items WHERE action = ?1
             AND (?2 = 0 OR sender = (SELECT sender FROM read_receipt_items WHERE action = ?1 ORDER BY position LIMIT 1))
             ORDER BY position LIMIT 128")?;
        Ok(query.query_map(params![action, group], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?
            .collect::<rusqlite::Result<_>>()?)
    }

    /// `sender`'s current reaction to a message ("" if none).
    pub fn reaction_of(&self, chat: &str, id: &str, sender: &str) -> Result<String> {
        Ok(self
            .conn
            .query_row(
                "SELECT emoji FROM reactions WHERE chat = ?1 AND msg_id = ?2 AND sender = ?3",
                params![chat, id, sender],
                |r| r.get(0),
            )
            .optional()?
            .unwrap_or_default())
    }

    /// The album a message belongs to (its header's id).
    pub fn album_of(&self, chat: &str, id: &str) -> Result<Option<String>> {
        album_of(&self.conn, chat, id)
    }

    /// The messages something done to `target` is about: an album's photos
    /// when it names the album's header.
    pub fn named_messages(&self, chat: &str, target: &str) -> Result<Vec<String>> {
        named_messages(&self.conn, chat, target)
    }

    /// Whether the phone starred `id`, as last synced.
    pub fn synced_star(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self
            .conn
            .prepare_cached("SELECT 1 FROM synced_stars WHERE chat = ?1 AND id = ?2 AND starred = 1")?
            .exists(params![chat, id])?)
    }

    /// A voter's current choice in a poll (option hashes).
    pub fn poll_vote(&self, chat: &str, poll_id: &str, voter: &str) -> Result<Vec<Vec<u8>>> {
        let blob: Option<Vec<u8>> = self
            .conn
            .query_row(
                "SELECT options FROM poll_votes WHERE chat = ?1 AND poll_id = ?2 AND voter = ?3",
                params![chat, poll_id, voter],
                |r| r.get(0),
            )
            .optional()?;
        Ok(blob.unwrap_or_default().chunks_exact(32).map(<[u8]>::to_vec).collect())
    }

    /// A message's pin: (pinned_at, expires_at), if pinned.
    pub fn pin(&self, chat: &str, id: &str) -> Result<Option<(i64, i64)>> {
        Ok(self
            .conn
            .query_row("SELECT pinned_at, expires_at FROM pins WHERE chat = ?1 AND id = ?2", params![chat, id], |r| {
                Ok((r.get(0)?, r.get(1)?))
            })
            .optional()?)
    }

    pub fn chat_ephemeral(&self, chat: &str) -> Result<i64> {
        Ok(self
            .conn
            .query_row("SELECT ephemeral FROM chats WHERE id = ?1", [chat], |r| r.get(0))
            .optional()?
            .unwrap_or(0))
    }

    pub fn outbox(&self) -> Result<Vec<OutboxRow>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, text, raw FROM messages WHERE from_me = 1 AND status = 1 AND kind != 12
             AND (expires_at IS NULL OR expires_at > unixepoch()) ORDER BY ts, seq",
        )?;
        let rows = stmt
            .query_map([], |r| Ok(OutboxRow { chat: r.get(0)?, id: r.get(1)?, text: r.get(2)?, raw: r.get(3)? }))?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// Incoming messages after our last read point that still need a read
    /// receipt: (id, sender). Bounded to the newest `limit`.
    pub fn unread_incoming(&self, chat: &str, limit: i64) -> Result<Vec<(String, String)>> {
        let unread: i64 = self
            .conn
            .query_row("SELECT unread FROM chats WHERE id = ?1", [chat], |r| r.get(0))
            .optional()?
            .unwrap_or(0);
        if unread <= 0 {
            return Ok(Vec::new());
        }
        let mut stmt = self.conn.prepare_cached(
            "SELECT id, sender FROM messages WHERE chat = ?1 AND from_me = 0 AND kind != 15
             ORDER BY ts DESC, seq DESC LIMIT ?2",
        )?;
        let rows = stmt
            .query_map(params![chat, unread.min(limit)], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }
}

pub struct Batch<'a> {
    tx: &'a Connection,
}

impl Batch<'_> {
    /// Tests outside this module run a raw statement here.
    #[cfg(test)]
    pub(crate) fn tx_exec_test(&self, sql: &str) -> Result<()> {
        self.tx.execute_batch(sql)?;
        Ok(())
    }

    /// The connection, for tests that write raw SQL inside a batch.
    #[cfg(test)]
    pub(crate) fn conn(&self) -> &Connection {
        self.tx
    }

    pub(crate) fn accept_app_state(&self, chat: &str, field: &str, target: &str, at: i64) -> Result<bool> {
        Ok(self.tx.execute("INSERT INTO app_state_versions VALUES (?1, ?2, ?3, ?4)
            ON CONFLICT(chat, field, target) DO UPDATE SET timestamp = excluded.timestamp
            WHERE excluded.timestamp > app_state_versions.timestamp
               OR (excluded.timestamp = 0 AND app_state_versions.timestamp = 0)", params![chat, field, target, at])? > 0)
    }

    /// Freeze recipient IDs and clear the badge in the same durable transaction.
    pub(crate) fn mark_dialog_read(&self, chat: &str, action: Option<&crate::actions::Action>, now: i64) -> Result<bool> {
        let Some((unread, marked)): Option<(i64, bool)> = self.tx.query_row(
            "SELECT unread, marked_unread FROM chats WHERE id = ?1", [chat], |r| Ok((r.get(0)?, r.get(1)?))).optional()?
            else { return Ok(false) };
        if unread <= 0 && !marked { return Ok(false); }
        if let Some(action) = action {
            if marked && let crate::actions::Action::ReadReceipts { newest, app_state_only: false } = action {
                let clear = crate::actions::Action::ReadReceipts { newest: newest.clone(), app_state_only: true };
                self.enqueue_action(chat, "", &clear.encode(), now)?;
            }
            let seq = self.enqueue_action(chat, "", &action.encode(), now)?;
            if matches!(action, crate::actions::Action::ReadReceipts { app_state_only: false, .. }) {
                let rows = self.tx.execute("INSERT INTO read_receipt_items
                    SELECT ?1, seq, id, sender FROM messages WHERE chat = ?2 AND from_me = 0 AND kind != 15
                        AND revoked = 0 AND (expires_at IS NULL OR expires_at > ?3)
                    ORDER BY ts DESC, seq DESC LIMIT ?4", params![seq, chat, now, unread])?;
                if rows == 0 { self.finish_action(seq)?; }
            }
        }
        let point = self.tx.query_row("SELECT ts, seq FROM messages WHERE chat = ?1 ORDER BY ts DESC, seq DESC LIMIT 1",
            [chat], |r| Ok((r.get(0)?, r.get(1)?))).optional()?;
        if let Some((ts, seq)) = point { self.advance_read(chat, ts, seq)?; }
        let changed = self.tx.execute("UPDATE chats SET unread = 0, marked_unread = 0, app_state_flags = app_state_flags | 8
            WHERE id = ?1 AND (unread != 0 OR marked_unread != 0)", [chat])?;
        Ok(changed > 0 || unread > 0)
    }

    pub(crate) fn advance_read(&self, chat: &str, ts: i64, position: i64) -> Result<bool> {
        let advanced = self.tx.execute("INSERT INTO read_watermarks VALUES (?1, ?2, ?3)
            ON CONFLICT(chat) DO UPDATE SET timestamp = excluded.timestamp, position = excluded.position
            WHERE (excluded.timestamp, excluded.position) > (read_watermarks.timestamp, read_watermarks.position)",
            params![chat, ts, position])?;
        if advanced == 0 { return Ok(false); }
        self.mark_app_state(chat, app_state_flag::READ)?;
        let changed = self.tx.execute("UPDATE chats SET unread = min(unread, (
            SELECT count(*) FROM messages WHERE chat = ?1 AND from_me = 0 AND kind != 15 AND (ts, seq) > (?2, ?3))),
            app_state_flags = app_state_flags | 8 WHERE id = ?1 AND unread > 0", params![chat, ts, position])?;
        Ok(changed > 0)
    }

    pub(crate) fn own_read_receipt(&self, chat: &str, id: &str, now: i64) -> Result<bool> {
        let point = self.tx.query_row("SELECT ts, seq FROM messages WHERE chat = ?1 AND id = ?2", params![chat, id],
            |r| Ok((r.get(0)?, r.get(1)?))).optional()?;
        if let Some((ts, seq)) = point { return self.advance_read(chat, ts, seq); }
        self.tx.execute("INSERT INTO deferred_own_reads VALUES (?1, ?2, ?3) ON CONFLICT DO NOTHING", params![chat, id, now])?;
        Ok(false)
    }

    /// A played receipt from our own device. Returns true when it changed a
    /// stored message; for a message not filed yet it is kept until it lands
    /// (ZapFast's early events, played only).
    pub(crate) fn own_played_receipt(&self, chat: &str, id: &str, now: i64) -> Result<bool> {
        if self.set_played(chat, id, true)? { return Ok(true); }
        let filed = self.tx.prepare_cached("SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2")?
            .exists(params![chat, id])?;
        if !filed {
            self.tx.prepare_cached("INSERT INTO deferred_own_played VALUES (?1, ?2, ?3) ON CONFLICT DO NOTHING")?
                .execute(params![chat, id, now])?;
        }
        Ok(false)
    }

    pub(crate) fn register_unread(&self, chat: &str, id: &str, ts: i64, seq: i64) -> Result<bool> {
        let deferred = self.tx.execute("DELETE FROM deferred_own_reads WHERE chat = ?1 AND id = ?2", params![chat, id])?;
        if deferred != 0 {
            self.advance_read(chat, ts, seq)?;
            return Ok(false);
        }
        Ok(self.tx.execute("UPDATE chats SET unread = unread + 1 WHERE id = ?1 AND NOT EXISTS (
            SELECT 1 FROM read_watermarks WHERE chat = ?1 AND timestamp > ?2)", params![chat, ts])? != 0)
    }

    pub(crate) fn finish_read_page(&self, action: i64, sender: Option<&str>, through: i64) -> Result<()> {
        self.tx.execute("DELETE FROM read_receipt_items WHERE action = ?1 AND position <= ?3
            AND (?2 IS NULL OR sender = ?2)", params![action, sender, through])?;
        self.tx.execute("UPDATE actions SET attempts = 0, retry_at = 0 WHERE seq = ?1", [action])?;
        Ok(())
    }

    pub(crate) fn defer_read_action(&self, seq: i64, now: i64) -> Result<()> {
        let attempts = self.retry_action(seq)?;
        self.tx.execute("UPDATE actions SET retry_at = ?2 WHERE seq = ?1",
            params![seq, now + crate::actions::backoff_secs(attempts) as i64])?;
        Ok(())
    }

    pub(crate) fn advance_history(&self, seq: i64, applied: i64) -> Result<()> {
        self.tx.execute("UPDATE sync_inbox SET applied = ?2 WHERE kind = 1 AND seq = ?1 AND applied < ?2", params![seq, applied])?;
        Ok(())
    }

    pub(crate) fn finish_cache_cleanup(&self, name: &str) -> Result<()> {
        self.tx.execute("DELETE FROM protected_cache_cleanup WHERE name = ?1", [name])?;
        Ok(())
    }

    /// Tries a record again later, waiting longer each time (1 min, doubling,
    /// at most an hour). A history notification the phone still can't replay
    /// after 6 tries and a day is set aside, so "recovery complete" can be
    /// reached; it stays for a week for diagnostics.
    pub(crate) fn defer_inbox(&self, seq: i64) -> Result<()> {
        self.tx.execute(
            "UPDATE sync_inbox SET attempts = attempts + 1,
                retry_after = unixepoch() + min(60 << min(attempts, 6), 3600),
                dead = (kind = 2 AND attempts + 1 >= ?2 AND inserted <= unixepoch() - ?3)
             WHERE seq = ?1",
            params![seq, INBOX_MAX_ATTEMPTS, INBOX_GIVE_UP_SECS],
        )?;
        if self.tx.query_row("SELECT dead FROM sync_inbox WHERE seq = ?1", [seq], |r| r.get::<_, bool>(0)).optional()? == Some(true) {
            log::warn!("a history notification could not be replayed after {INBOX_MAX_ATTEMPTS} tries; set aside");
        }
        Ok(())
    }

    /// Drops a history notification that turned out to carry nothing.
    pub(crate) fn drop_notification(&self, seq: i64) -> Result<()> {
        self.tx.execute("DELETE FROM sync_inbox WHERE kind = 2 AND seq = ?1", [seq])?;
        Ok(())
    }

    pub(crate) fn finish_inbound(&self, seq: i64) -> Result<()> {
        self.tx.execute("DELETE FROM sync_inbox WHERE kind = 0 AND seq = ?1", [seq])?;
        Ok(())
    }

    pub(crate) fn finish_history(&self, seq: i64) -> Result<()> {
        self.tx.execute("INSERT OR IGNORE INTO sync_history_done(chat, sender, id, digest)
                         SELECT chat, sender, id, digest FROM sync_inbox WHERE kind = 1 AND seq = ?1", [seq])?;
        self.tx.execute("DELETE FROM sync_inbox WHERE kind = 1 AND seq = ?1", [seq])?;
        self.tx.execute("DELETE FROM sync_history_done WHERE inserted < unixepoch() - 604800", [])?;
        Ok(())
    }

    pub fn delete_meta(&self, key: &str) -> Result<()> {
        self.tx.prepare_cached("DELETE FROM meta WHERE key = ?1")?.execute([key])?;
        Ok(())
    }

    pub fn set_meta(&self, key: &str, value: &str) -> Result<()> {
        self.tx
            .prepare_cached("INSERT INTO meta (key, value) VALUES (?1, ?2) ON CONFLICT(key) DO UPDATE SET value = excluded.value")?
            .execute(params![key, value])?;
        Ok(())
    }

    pub fn upsert_chat(&self, chat: &ChatRow) -> Result<()> {
        self.upsert_chat_with_mute(chat, Some(chat.muted_until))
    }

    /// History can omit the mute field even when app state has a current value.
    pub fn upsert_chat_with_mute(&self, chat: &ChatRow, synced_until: Option<i64>) -> Result<()> {
        self.upsert_chat_from_history(
            chat,
            Some(chat.pinned),
            synced_until,
            Some(chat.archived),
            Some(chat.unread),
        )
    }

    /// Upsert chat metadata from a HistorySync chunk without clobbering fields
    /// already set by authoritative AppState updates or omitted in this chunk.
    pub fn upsert_chat_from_history(
        &self,
        chat: &ChatRow,
        pinned: Option<i64>,
        synced_until: Option<i64>,
        archived: Option<bool>,
        unread: Option<i64>,
    ) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO chats (id, name, kind, last_ts, unread, pinned, muted_until, archived)
                 VALUES (?1, ?2, ?3, ?4, coalesce(?5, 0), coalesce(?6, 0), coalesce(?7, 0), coalesce(?8, 0))
                 ON CONFLICT(id) DO UPDATE SET
                    name = coalesce(excluded.name, chats.name),
                    kind = excluded.kind,
                    last_ts = max(chats.last_ts, excluded.last_ts),
                    unread = CASE WHEN (chats.app_state_flags & 8) != 0 THEN chats.unread ELSE coalesce(?5, chats.unread) END,
                    pinned = CASE WHEN (chats.app_state_flags & 1) != 0 THEN chats.pinned ELSE coalesce(?6, chats.pinned) END,
                    muted_until = CASE WHEN (chats.app_state_flags & 4) != 0 THEN chats.muted_until ELSE coalesce(?7, chats.muted_until) END,
                    archived = CASE WHEN (chats.app_state_flags & 2) != 0 THEN chats.archived ELSE coalesce(?8, chats.archived) END",
            )?
            .execute(params![
                chat.id,
                chat.name,
                chat.kind,
                chat.last_ts,
                unread,
                pinned,
                synced_until,
                archived
            ])?;
        Ok(())
    }

    /// Records that `flag` (from `app_state_flag::*`) was set by an
    /// authoritative AppState update so subsequent HistorySync chunks won't
    /// overwrite it.
    pub fn mark_app_state(&self, id: &str, flag: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET app_state_flags = app_state_flags | ?2 WHERE id = ?1")?
            .execute(params![id, flag])?;
        Ok(())
    }

    /// Creates the chat if it does not exist yet (a message from a new contact).
    pub fn set_chat_history_state(&self, chat: &str, state: RemoteHistoryState, now: i64) -> Result<()> {
        if state == RemoteHistoryState::Unknown {
            return Ok(());
        }
        self.tx.execute(
            "INSERT INTO chat_history_state (chat, remote_state, updated_at) VALUES (?1, ?2, ?3)
             ON CONFLICT(chat) DO UPDATE SET remote_state = excluded.remote_state, updated_at = excluded.updated_at",
            params![chat, state as i64, now],
        )?;
        Ok(())
    }

    pub fn ensure_chat(&self, id: &str, kind: i64) -> Result<()> {
        self.tx
            .prepare_cached("INSERT INTO chats (id, kind) VALUES (?1, ?2) ON CONFLICT(id) DO NOTHING")?
            .execute(params![id, kind])?;
        Ok(())
    }

    /// A label edited on the phone; `None` deletes it with its chats.
    pub(crate) fn set_label(&self, id: &str, label: Option<(&str, i64, i64, i64)>) -> Result<()> {
        match label {
            Some((name, color, ord, kind)) => {
                self.tx.prepare_cached(
                    "INSERT INTO labels (id, name, color, ord, kind) VALUES (?1, ?2, ?3, ?4, ?5)
                     ON CONFLICT(id) DO UPDATE SET name = excluded.name, color = excluded.color,
                        ord = excluded.ord, kind = excluded.kind",
                )?.execute(params![id, name, color, ord, kind])?;
            }
            None => {
                self.tx.prepare_cached("DELETE FROM labels WHERE id = ?1")?.execute([id])?;
                self.tx.prepare_cached("DELETE FROM chat_labels WHERE label = ?1")?.execute([id])?;
            }
        }
        Ok(())
    }

    pub(crate) fn set_chat_locked(&self, chat: &str, locked: bool) -> Result<()> {
        self.tx.prepare_cached("UPDATE chats SET locked = ?2 WHERE id = ?1")?.execute(params![chat, locked])?;
        Ok(())
    }

    /// Replaces the Favorites list (the phone always sends all of it).
    pub(crate) fn set_favorites(&self, chats: &[String]) -> Result<()> {
        self.tx.execute("DELETE FROM favorites", [])?;
        let mut stmt = self.tx.prepare_cached("INSERT OR IGNORE INTO favorites (chat, ord) VALUES (?1, ?2)")?;
        for (i, chat) in chats.iter().enumerate() {
            stmt.execute(params![chat, i as i64])?;
        }
        Ok(())
    }

    pub(crate) fn set_chat_label(&self, label: &str, chat: &str, on: bool) -> Result<()> {
        let sql = if on {
            "INSERT OR IGNORE INTO chat_labels (label, chat) VALUES (?1, ?2)"
        } else {
            "DELETE FROM chat_labels WHERE label = ?1 AND chat = ?2"
        };
        self.tx.prepare_cached(sql)?.execute([label, chat])?;
        Ok(())
    }

    /// Replaces the communities we belong to; a community missing from
    /// `keep` was left (or deleted) and loses its links.
    pub(crate) fn retain_communities(&self, keep: &[String]) -> Result<()> {
        let mut stmt = self.tx.prepare_cached("SELECT jid FROM communities")?;
        let known: Vec<String> = stmt.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?;
        for jid in known.iter().filter(|j| !keep.contains(j)) {
            self.remove_community(jid)?;
        }
        Ok(())
    }

    /// ZF10: a community we left, or one deleted: it goes with its links.
    pub(crate) fn remove_community(&self, jid: &str) -> Result<bool> {
        self.tx.prepare_cached("DELETE FROM community_groups WHERE parent = ?1")?.execute([jid])?;
        self.tx.prepare_cached("UPDATE group_info SET parent = NULL, is_announcements = 0 WHERE parent = ?1")?.execute([jid])?;
        self.tx.prepare_cached("UPDATE group_info SET is_parent = 0 WHERE jid = ?1")?.execute([jid])?;
        Ok(self.tx.prepare_cached("DELETE FROM communities WHERE jid = ?1")?.execute([jid])? > 0)
    }

    /// ZF10: the community's description and member count from its metadata.
    pub fn set_community_details(&self, jid: &str, description: Option<&str>, members: Option<i64>) -> Result<()> {
        self.tx.prepare_cached(
            "UPDATE communities SET description = coalesce(?2, description), members = coalesce(?3, members) WHERE jid = ?1",
        )?.execute(params![jid, description, members])?;
        Ok(())
    }

    /// ZF10: a group's own link, as its metadata or a live notification
    /// states it. Authoritative for that group's parent: a link to another
    /// community is dropped. Returns (changed, parent_was_unknown).
    pub(crate) fn set_group_link(&self, link: &GroupLink) -> Result<(bool, bool)> {
        let group = link.group.as_str();
        let mut changed = self.tx.prepare_cached(
            "UPDATE group_info SET parent = ?2, is_parent = ?3, is_announcements = ?4
             WHERE jid = ?1 AND (parent IS NOT ?2 OR is_parent != ?3 OR is_announcements != ?4)",
        )?.execute(params![group, link.parent, link.is_parent, link.announcements])? > 0;
        changed |= self.tx.prepare_cached("DELETE FROM community_groups WHERE child = ?1 AND parent IS NOT ?2")?
            .execute(params![group, link.parent])? > 0;
        let mut unknown = false;
        if let Some(parent) = link.parent.as_deref() {
            unknown = self.tx.prepare_cached("INSERT OR IGNORE INTO communities (jid) VALUES (?1)")?.execute([parent])? > 0;
            changed |= self.tx.prepare_cached(
                "INSERT INTO community_groups (parent, child, subject, flags) VALUES (?1, ?2, coalesce(?3, ''), ?4)
                 ON CONFLICT(parent, child) DO UPDATE SET
                     subject = coalesce(?3, subject), flags = (flags & ~1) | ?4
                 WHERE subject IS NOT coalesce(?3, subject) OR flags != ((flags & ~1) | ?4)",
            )?.execute(params![parent, group, link.subject, i64::from(link.announcements)])? > 0;
        }
        if link.is_parent {
            let new = self.tx.prepare_cached("INSERT OR IGNORE INTO communities (jid, name) VALUES (?1, coalesce(?2, ''))")?
                .execute(params![group, link.subject])? > 0;
            changed |= new;
            unknown |= new;
        }
        Ok((changed, unknown))
    }

    /// ZF10: whether a group is its community's announcements group, as
    /// last known (a live link notice does not say).
    pub(crate) fn group_link_announcements(&self, group: &str) -> Result<bool> {
        Ok(self.tx.prepare_cached(
            "SELECT coalesce((SELECT is_announcements FROM group_info WHERE jid = ?1), 0)
                 OR coalesce((SELECT flags & 1 FROM community_groups WHERE child = ?1 LIMIT 1), 0)",
        )?.query_row([group], |r| r.get(0))?)
    }

    /// ZF10: a live unlink. True if a link was there.
    pub(crate) fn unlink_group(&self, parent: &str, child: &str) -> Result<bool> {
        let gone = self.tx.prepare_cached("DELETE FROM community_groups WHERE parent = ?1 AND child = ?2")?
            .execute([parent, child])? > 0;
        let cleared = self.tx.prepare_cached(
            "UPDATE group_info SET parent = NULL, is_announcements = 0 WHERE jid = ?2 AND parent = ?1",
        )?.execute([parent, child])? > 0;
        Ok(gone || cleared)
    }

    /// A community whose subgroup list could not be fetched (SY S7): the
    /// parent is stored (or renamed) and its known links stay as they are.
    pub(crate) fn set_community_parent(&self, jid: &str, name: &str) -> Result<()> {
        self.tx.prepare_cached(
            "INSERT INTO communities (jid, name, fetched) VALUES (?1, ?2, unixepoch())
             ON CONFLICT(jid) DO UPDATE SET name = excluded.name",
        )?.execute(params![jid, name])?;
        Ok(())
    }

    /// One community's name and its full list of visible linked groups.
    pub fn set_community(&self, jid: &str, name: &str, groups: &[(String, String, i64, Option<i64>)]) -> Result<()> {
        self.tx.prepare_cached(
            "INSERT INTO communities (jid, name, fetched, subgroups_known) VALUES (?1, ?2, unixepoch(), 1)
             ON CONFLICT(jid) DO UPDATE SET name = excluded.name, fetched = excluded.fetched, subgroups_known = 1",
        )?.execute(params![jid, name])?;
        self.tx.prepare_cached("DELETE FROM community_groups WHERE parent = ?1")?.execute([jid])?;
        // ZF10: a fresh list is authoritative for this community's children.
        self.tx.prepare_cached("UPDATE group_info SET is_parent = 1 WHERE jid = ?1")?.execute([jid])?;
        self.tx.prepare_cached("UPDATE group_info SET parent = NULL, is_announcements = 0 WHERE parent = ?1")?.execute([jid])?;
        for (child, subject, flags, members) in groups {
            self.tx.prepare_cached(
                "INSERT OR REPLACE INTO community_groups (parent, child, subject, flags, members) VALUES (?1, ?2, ?3, ?4, ?5)",
            )?.execute(params![jid, child, subject, flags, members])?;
            self.tx.prepare_cached("UPDATE group_info SET parent = ?1, is_announcements = ?3 & 1 WHERE jid = ?2")?
                .execute(params![jid, child, flags])?;
            // A group has one community: the later list wins.
            self.tx.prepare_cached("DELETE FROM community_groups WHERE child = ?2 AND parent != ?1")?
                .execute(params![jid, child])?;
        }
        Ok(())
    }

    pub fn set_chat_name(&self, id: &str, name: &str) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET name = ?2 WHERE id = ?1")?
            .execute(params![id, name])?;
        Ok(())
    }

    pub(crate) fn update_chat_name(&self, id: &str, name: &str) -> Result<bool> {
        Ok(self.tx.prepare_cached("UPDATE chats SET name = ?2 WHERE id = ?1 AND name IS NOT ?2")?
            .execute(params![id, name])? > 0)
    }

    /// Replaces a call row's title line (its outcome became known later).
    pub(crate) fn set_call_text(&self, chat: &str, id: &str, text: &str) -> Result<bool> {
        Ok(self.tx
            .prepare_cached("UPDATE messages SET text = ?3 WHERE chat = ?1 AND id = ?2 AND kind = ?4 AND text IS NOT ?3")?
            .execute(params![chat, id, text, crate::content::kind::CALL])? > 0)
    }

    pub fn add_unread(&self, id: &str, n: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET unread = unread + ?2 WHERE id = ?1")?
            .execute(params![id, n])?;
        Ok(())
    }

    /// Our own view-once photo or video once sent: its row is kept as
    /// received ones are, a placeholder without its content.
    pub fn make_view_once(&self, chat: &str, id: &str, text: &str) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET kind = 12, raw = NULL, text = ?3 WHERE chat = ?1 AND id = ?2 AND from_me = 1")?
            .execute(params![chat, id, text])?;
        // Listed as a photo while it was being sent.
        sync_shared_media_row(self.tx, chat, id)
    }

    /// Lets the media viewer still open our own view-once photo or video
    /// (`Reader::own_view_once`), until its message is gone.
    pub fn keep_own_view_once(&self, chat: &str, id: &str, raw: &[u8], cache_name: &str) -> Result<()> {
        self.tx
            .prepare_cached("INSERT OR REPLACE INTO own_view_once (chat, id, raw, cache_name)
                             SELECT chat, id, ?3, ?4 FROM messages
                             WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND kind = 12 AND revoked = 0")?
            .execute(params![chat, id, raw, cache_name])?;
        Ok(())
    }

    /// Replaces a message's protobuf (e.g. a refreshed media path).
    pub fn set_raw(&self, chat: &str, id: &str, raw: &[u8]) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET raw = ?3 WHERE chat = ?1 AND id = ?2 AND revoked = 0 AND kind != 12
                             AND (expires_at IS NULL OR expires_at > unixepoch())")?
            .execute(params![chat, id, raw])?;
        Ok(())
    }

    pub fn set_picture(&self, jid: &str, pic_id: &str, cache_name: &str, checked: i64) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO pictures (jid, pic_id, cache_name, checked) VALUES (?1, ?2, ?3, ?4)
                 ON CONFLICT(jid) DO UPDATE SET pic_id = excluded.pic_id,
                    cache_name = excluded.cache_name, checked = excluded.checked",
            )?
            .execute(params![jid, pic_id, cache_name, checked])?;
        Ok(())
    }

    pub fn set_full_picture(&self, jid: &str, pic_id: &str, cache_name: &str, checked: i64) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO full_pictures (jid, pic_id, cache_name, checked) VALUES (?1, ?2, ?3, ?4)
                 ON CONFLICT(jid) DO UPDATE SET pic_id = excluded.pic_id,
                    cache_name = excluded.cache_name, checked = excluded.checked",
            )?
            .execute(params![jid, pic_id, cache_name, checked])?;
        Ok(())
    }

    /// Marks a picture stale (the contact changed it).
    pub fn expire_picture(&self, jid: &str) -> Result<()> {
        self.tx.prepare_cached("UPDATE pictures SET checked = 0 WHERE jid = ?1")?.execute([jid])?;
        self.tx.prepare_cached("UPDATE full_pictures SET checked = 0 WHERE jid = ?1")?.execute([jid])?;
        Ok(())
    }

    /// Fill in the business identity fields actually reported by the server.
    pub fn set_business_name(&self, jid: &str, name: Option<&str>, verified: Option<bool>) -> Result<bool> {
        let n = self.tx.execute(
            "INSERT INTO business_names (jid, name, verified, ts) VALUES (?1, coalesce(?2, ''), coalesce(?3, 0), ?4)
             ON CONFLICT(jid) DO UPDATE SET
                name = coalesce(?2, business_names.name),
                verified = coalesce(?3, business_names.verified),
                ts = ?4
             WHERE business_names.name IS NOT coalesce(?2, business_names.name)
                OR business_names.verified IS NOT coalesce(?3, business_names.verified)
                OR business_names.ts < ?4 - 86400",
            params![jid, name, verified, now_secs()],
        )?;
        Ok(n > 0)
    }

    pub fn set_business_checked(&self, jid: &str) -> Result<()> {
        self.tx.prepare_cached(
            "INSERT INTO business_checks (jid, checked_at) VALUES (?1, ?2)
             ON CONFLICT(jid) DO UPDATE SET checked_at = excluded.checked_at",
        )?.execute(params![jid, now_secs()])?;
        self.tx.prepare_cached("DELETE FROM business_misses WHERE jid = ?1")?.execute([jid])?;
        Ok(())
    }

    /// A lookup was answered without this address: it waits an hour, then a
    /// day, then a week, before it is asked again.
    pub fn set_business_missed(&self, jid: &str) -> Result<()> {
        let misses: i64 = self.tx.prepare_cached(
            "INSERT INTO business_misses (jid, misses) VALUES (?1, 1)
             ON CONFLICT(jid) DO UPDATE SET misses = misses + 1 RETURNING misses",
        )?.query_row([jid], |r| r.get(0))?;
        let waits = crate::sync_policy::BUSINESS_MISSED_BACKOFF_SECS;
        self.set_business_retry(jid, waits[(misses.max(1) as usize - 1).min(waits.len() - 1)])
    }

    /// Asks about a business again in `after` seconds rather than in a week
    /// (the lookup list takes chats checked more than 7 days ago).
    pub fn set_business_retry(&self, jid: &str, after: i64) -> Result<()> {
        self.tx.prepare_cached(
            "INSERT INTO business_checks (jid, checked_at) VALUES (?1, ?2)
             ON CONFLICT(jid) DO UPDATE SET checked_at = excluded.checked_at",
        )?.execute(params![jid, now_secs() - 7 * 86400 + after])?;
        Ok(())
    }

    /// Re-queues chats that have not yet resolved to a verified business badge.
    pub fn reset_unverified_business_checks(&self) -> Result<()> {
        self.tx.execute(
            "DELETE FROM business_checks
             WHERE jid NOT IN (SELECT jid FROM business_names WHERE verified = 1)",
            [],
        )?;
        Ok(())
    }

    /// One chat's privacy overrides (`chat_privacy::*` bits); 0 drops them.
    pub fn set_chat_privacy(&self, chat: &str, flags: i64) -> Result<()> {
        if flags == 0 {
            self.tx.execute("DELETE FROM chat_privacy WHERE chat = ?1", [chat])?;
        } else {
            self.tx.execute(
                "INSERT INTO chat_privacy (chat, flags) VALUES (?1, ?2) ON CONFLICT(chat) DO UPDATE SET flags = ?2",
                params![chat, flags],
            )?;
        }
        Ok(())
    }

    /// Pin (or unpin) a chat on this computer only.
    pub fn set_local_pin(&self, chat: &str, pinned: bool) -> Result<()> {
        if pinned {
            self.tx.execute(
                "INSERT INTO local_pins (chat, ts) VALUES (?1, ?2) ON CONFLICT(chat) DO UPDATE SET ts = ?2",
                params![chat, now_secs()],
            )?;
        } else {
            self.tx.execute("DELETE FROM local_pins WHERE chat = ?1", [chat])?;
        }
        Ok(())
    }

    pub fn set_pinned(&self, id: &str, pinned_at: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET pinned = ?2 WHERE id = ?1 AND pinned <> ?2")?
            .execute(params![id, pinned_at])?;
        Ok(n > 0)
    }

    /// `until`: unix seconds, -1 = always, 0 = not muted.
    pub fn set_muted(&self, id: &str, until: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET muted_until = ?2 WHERE id = ?1 AND muted_until <> ?2")?
            .execute(params![id, until])?;
        Ok(n > 0)
    }

    pub fn set_local_muted(&self, id: &str, until: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET local_muted_until = ?2 WHERE id = ?1 AND local_muted_until <> ?2")?
            .execute(params![id, until])?;
        Ok(n > 0)
    }

    pub fn set_archived(&self, id: &str, archived: bool) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET archived = ?2 WHERE id = ?1 AND archived <> ?2")?
            .execute(params![id, archived])?;
        Ok(n > 0)
    }

    /// Deletes a chat and its messages on this device (the phone deleted it).
    /// Messages are marked deleted, so a later history sync does not
    /// restore them; new messages start the chat again.
    pub fn delete_chat(&self, id: &str) -> Result<bool> {
        self.tx
            .prepare_cached("INSERT OR IGNORE INTO deleted (chat, id) SELECT chat, id FROM messages WHERE chat = ?1")?
            .execute([id])?;
        for sql in [
            "DELETE FROM shared_media_index WHERE chat = ?1",
            "DELETE FROM messages WHERE chat = ?1",
            "DELETE FROM reactions WHERE chat = ?1",
            "DELETE FROM pending_ops WHERE chat = ?1",
        ] {
            self.tx.prepare_cached(sql)?.execute([id])?;
        }
        let n = self.tx.prepare_cached("DELETE FROM chats WHERE id = ?1")?.execute([id])?;
        Ok(n > 0)
    }

    /// Marks a chat unread (or clears the mark). True if it changed.
    pub fn set_favorite_sticker(&self, hash: &str, raw: &[u8], ts: i64) -> Result<()> {
        self.tx.execute(
            "INSERT INTO favorite_stickers (hash, raw, ts) VALUES (?1, ?2, ?3)
             ON CONFLICT(hash) DO UPDATE SET raw = ?2, ts = ?3",
            params![hash, raw, ts],
        )?;
        Ok(())
    }

    /// Messages stored as unsupported that this build can show: classified
    /// again from their protobuf. Returns how many changed.
    pub fn reclassify_unsupported(&self) -> Result<usize> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let rows: Vec<(i64, Vec<u8>)> = {
            let mut stmt = self
                .tx
                .prepare_cached("SELECT seq, raw FROM messages WHERE kind = ?1 AND raw IS NOT NULL AND revoked = 0")?;
            let rows = stmt.query_map([content::kind::UNSUPPORTED], |r| Ok((r.get(0)?, r.get(1)?)))?;
            rows.collect::<rusqlite::Result<_>>()?
        };
        let mut changed = 0;
        for (seq, raw) in rows {
            let Ok(message) = whatsapp_rust::waproto::whatsapp::Message::decode_from_slice(&raw) else { continue };
            if let content::Classified::Show { kind, text } = content::classify(&message) {
                if kind != content::kind::UNSUPPORTED {
                    self.tx
                        .prepare_cached("UPDATE messages SET kind = ?2, text = ?3 WHERE seq = ?1")?
                        .execute(params![seq, kind, text])?;
                    changed += 1;
                }
            }
        }
        Ok(changed)
    }

    /// Business messages stored by builds that wrote their buttons into the
    /// text: classified again, so the text keeps only what is not a button.
    pub fn reclassify_business(&self) -> Result<usize> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
        let rows: Vec<(i64, Option<String>, Vec<u8>)> = {
            let mut stmt = self
                .tx
                .prepare_cached("SELECT seq, text, raw FROM messages WHERE kind = ?1 AND raw IS NOT NULL AND revoked = 0 AND edited = 0")?;
            let rows = stmt.query_map([content::kind::TEXT], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?;
            rows.collect::<rusqlite::Result<_>>()?
        };
        let mut changed = 0;
        for (seq, text, raw) in rows {
            let Ok(message) = whatsapp_rust::waproto::whatsapp::Message::decode_from_slice(&raw) else { continue };
            if !content::is_business(message.get_base_message()) {
                continue;
            }
            if let content::Classified::Show { kind, text: new } = content::classify(&message) {
                if kind == content::kind::TEXT && new != text {
                    self.tx.prepare_cached("UPDATE messages SET text = ?2 WHERE seq = ?1")?.execute(params![seq, new])?;
                    changed += 1;
                }
            }
        }
        Ok(changed)
    }

    /// Queues a message to send at `at` (unix seconds); returns its id.
    pub fn add_scheduled(&self, entry: &Scheduled) -> Result<i64> {
        let files: Vec<&ScheduledFile> = entry.files.iter().map(|(meta, _, _)| meta).collect();
        self.tx
            .prepare_cached(
                "INSERT INTO scheduled (chat, at, text, reply_to, mentions, files)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6)",
            )?
            .execute(params![
                entry.chat,
                entry.at,
                entry.text,
                entry.reply_to,
                serde_json::to_string(&entry.mentions)?,
                serde_json::to_string(&files)?,
            ])?;
        let sid = self.tx.last_insert_rowid();
        for (idx, (_, bytes, thumbnail)) in entry.files.iter().enumerate() {
            self.tx
                .prepare_cached("INSERT INTO scheduled_files (sid, idx, bytes, thumbnail) VALUES (?1, ?2, ?3, ?4)")?
                .execute(params![sid, idx as i64, bytes, thumbnail])?;
        }
        Ok(sid)
    }

    /// Takes a queued message out (to send it, or cancelled).
    pub fn take_scheduled(&self, sid: i64) -> Result<Option<Scheduled>> {
        let row = self
            .tx
            .prepare_cached("SELECT chat, at, text, reply_to, mentions, files FROM scheduled WHERE sid = ?1")?
            .query_row([sid], |r| {
                Ok((
                    r.get::<_, String>(0)?,
                    r.get::<_, i64>(1)?,
                    r.get::<_, String>(2)?,
                    r.get::<_, Option<String>>(3)?,
                    r.get::<_, String>(4)?,
                    r.get::<_, String>(5)?,
                ))
            })
            .optional()?;
        let Some((chat, at, text, reply_to, mentions, files)) = row else { return Ok(None) };
        let metas: Vec<ScheduledFile> = serde_json::from_str(&files).unwrap_or_default();
        let mut entry = Scheduled {
            sid,
            chat,
            at,
            text,
            reply_to,
            mentions: serde_json::from_str(&mentions).unwrap_or_default(),
            files: Vec::new(),
        };
        for (idx, meta) in metas.into_iter().enumerate() {
            let data: Option<(Vec<u8>, Option<Vec<u8>>)> = self
                .tx
                .prepare_cached("SELECT bytes, thumbnail FROM scheduled_files WHERE sid = ?1 AND idx = ?2")?
                .query_row(params![sid, idx as i64], |r| Ok((r.get(0)?, r.get(1)?)))
                .optional()?;
            if let Some((bytes, thumbnail)) = data {
                entry.files.push((meta, bytes, thumbnail.unwrap_or_default()));
            }
        }
        self.tx.execute("DELETE FROM scheduled WHERE sid = ?1", [sid])?;
        self.tx.execute("DELETE FROM scheduled_files WHERE sid = ?1", [sid])?;
        Ok(Some(entry))
    }

    /// Queued messages whose time has come.
    pub fn due_scheduled(&self, now: i64) -> Result<Vec<i64>> {
        let mut stmt = self.tx.prepare_cached("SELECT sid FROM scheduled WHERE at <= ?1 ORDER BY at, sid")?;
        let rows = stmt.query_map([now], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn set_sticker_unavailable(&self, hash: &str) -> Result<()> {
        self.tx.execute("INSERT OR IGNORE INTO unavailable_stickers (hash) VALUES (?1)", [hash])?;
        Ok(())
    }

    pub fn remove_favorite_sticker(&self, hash: &str) -> Result<()> {
        self.tx.execute("DELETE FROM favorite_stickers WHERE hash = ?1", [hash])?;
        Ok(())
    }

    /// Recent stickers sent up to `until` (unix seconds; 0 = any) leave the
    /// recent list.
    pub fn remove_recent_sticker(&self, hash: &str, until: i64) -> Result<()> {
        self.tx.execute(
            "INSERT INTO removed_recent_stickers (hash, ts) VALUES (?1, ?2)
             ON CONFLICT(hash) DO UPDATE SET ts = max(ts, ?2)",
            params![hash, if until > 0 { until } else { i64::MAX }],
        )?;
        Ok(())
    }

    /// Replaces the blocklist.
    pub fn set_blocklist(&self, jids: &[String]) -> Result<()> {
        self.tx.execute("DELETE FROM blocked", [])?;
        let mut insert = self.tx.prepare_cached("INSERT OR IGNORE INTO blocked (jid) VALUES (?1)")?;
        for jid in jids {
            insert.execute([jid])?;
        }
        Ok(())
    }

    pub(crate) fn update_blocklist(&self, jids: &[String]) -> Result<bool> {
        let mut statement = self.tx.prepare_cached("SELECT jid FROM blocked ORDER BY jid")?;
        let current = statement.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<Vec<String>>>()?;
        if current == jids { return Ok(false); }
        self.set_blocklist(jids)?;
        Ok(true)
    }

    pub fn set_blocked(&self, jid: &str, blocked: bool) -> Result<()> {
        if blocked {
            self.tx.execute("INSERT OR IGNORE INTO blocked (jid) VALUES (?1)", [jid])?;
        } else {
            self.tx.execute("DELETE FROM blocked WHERE jid = ?1", [jid])?;
        }
        Ok(())
    }

    /// We are out of a group (removed, or left): it takes no messages from
    /// us until a refresh says otherwise.
    pub fn set_group_left(&self, jid: &str) -> Result<()> {
        self.tx.execute(
            "INSERT INTO group_info (jid, description, settings, my_role, fetched) VALUES (?1, '', 0, -1, ?2)
             ON CONFLICT(jid) DO UPDATE SET my_role = -1",
            params![jid, now_secs()],
        )?;
        Ok(())
    }

    /// Replaces a group's cached details and members.
    pub fn set_group_info(&self, jid: &str, info: &GroupInfo) -> Result<()> {
        self.tx.execute(
            "INSERT INTO group_info (jid, description, settings, my_role, fetched) VALUES (?1, ?2, ?3, ?4, ?5)
             ON CONFLICT(jid) DO UPDATE SET description = ?2, settings = ?3, my_role = ?4, fetched = ?5",
            params![jid, info.description, info.settings, info.my_role, now_secs()],
        )?;
        self.tx.execute("DELETE FROM group_members WHERE jid = ?1", [jid])?;
        let mut insert = self.tx.prepare_cached("INSERT OR REPLACE INTO group_members (jid, member, role) VALUES (?1, ?2, ?3)")?;
        for (member, role) in &info.members {
            insert.execute(params![jid, member, role])?;
        }
        Ok(())
    }

    pub fn set_marked_unread(&self, id: &str, marked: bool) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET marked_unread = ?2 WHERE id = ?1 AND marked_unread != ?2")?
            .execute(params![id, marked])?;
        Ok(n > 0)
    }

    /// Clears a chat's history on this device, keeping the chat (and
    /// starred messages unless `starred` too). Cleared messages are marked
    /// deleted so a history sync does not bring them back.
    pub fn clear_chat(&self, id: &str, starred: bool) -> Result<bool> {
        let keep = if starred { "" } else { " AND starred = 0" };
        self.tx
            .prepare(&format!(
                "INSERT OR IGNORE INTO deleted (chat, id) SELECT chat, id FROM messages WHERE chat = ?1{keep}"
            ))?
            .execute([id])?;
        let n = self.tx.prepare(&format!("DELETE FROM messages WHERE chat = ?1{keep}"))?.execute([id])?;
        for sql in [
            "DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id NOT IN (SELECT id FROM messages WHERE chat = ?1)",
            "DELETE FROM reactions WHERE chat = ?1 AND msg_id NOT IN (SELECT id FROM messages WHERE chat = ?1)
                 AND msg_id NOT IN (SELECT album FROM messages WHERE chat = ?1 AND album IS NOT NULL)",
            "DELETE FROM pins WHERE chat = ?1",
            "UPDATE chats SET unread = 0, marked_unread = 0 WHERE id = ?1",
        ] {
            self.tx.prepare_cached(sql)?.execute([id])?;
        }
        Ok(n > 0)
    }

    pub fn set_unread(&self, id: &str, n: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET unread = ?2 WHERE id = ?1")?
            .execute(params![id, n])?;
        Ok(())
    }

    pub fn set_push_name(&self, jid: &str, name: &str) -> Result<()> {
        let name = name.trim();
        if name.is_empty() {
            return Ok(());
        }
        self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, push_name) VALUES (?1, ?2)
                 ON CONFLICT(jid) DO UPDATE SET push_name = excluded.push_name",
            )?
            .execute(params![jid, name])?;
        Ok(())
    }

    pub fn set_push_name_if_empty(&self, jid: &str, name: &str) -> Result<bool> {
        let name = name.trim();
        if name.is_empty() {
            return Ok(false);
        }
        let changed = self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, push_name) VALUES (?1, ?2)
                 ON CONFLICT(jid) DO UPDATE SET push_name = excluded.push_name
                 WHERE nullif(contacts.push_name, '') IS NULL",
            )?
            .execute(params![jid, name])? > 0;
        Ok(changed)
    }

    pub fn set_full_name(&self, jid: &str, name: &str) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, full_name) VALUES (?1, ?2)
                 ON CONFLICT(jid) DO UPDATE SET full_name = excluded.full_name",
            )?
            .execute(params![jid, name])?;
        Ok(())
    }

    pub fn set_lid(&self, lid_user: &str, pn_user: &str) -> Result<bool> {
        Ok(self.link_lid(lid_user, pn_user)? == LidLink::New)
    }

    /// Records a LID↔PN pair, first wins (SY S3). A pair that disagrees
    /// with a stored one is not applied and reported as a conflict.
    pub fn link_lid(&self, lid_user: &str, pn_user: &str) -> Result<LidLink> {
        let inserted = self.tx.prepare_cached("INSERT OR IGNORE INTO lids (lid, pn) SELECT ?1, ?2
            WHERE NOT EXISTS (SELECT 1 FROM lids WHERE pn = ?2 AND lid != ?1)")?.execute(params![lid_user, pn_user])? > 0;
        if inserted {
            return Ok(LidLink::New);
        }
        let known = self.tx.prepare_cached("SELECT 1 FROM lids WHERE lid = ?1 AND pn = ?2")?
            .query_row(params![lid_user, pn_user], |_| Ok(()))
            .optional()?
            .is_some();
        Ok(if known { LidLink::Known } else { LidLink::Conflict })
    }

    /// A number change the server announced with old and new values: the
    /// LID now belongs to `pn_user` (SY S3). True when the mapping moved.
    pub fn relink_lid(&self, lid_user: &str, pn_user: &str) -> Result<bool> {
        self.tx.prepare_cached("DELETE FROM lids WHERE pn = ?2 AND lid != ?1")?.execute(params![lid_user, pn_user])?;
        Ok(self.tx.prepare_cached("INSERT INTO lids (lid, pn) VALUES (?1, ?2)
            ON CONFLICT(lid) DO UPDATE SET pn = excluded.pn WHERE lids.pn != excluded.pn")?
            .execute(params![lid_user, pn_user])? > 0)
    }

    pub(crate) fn contact_names(&self, jid: &str, full: Option<&str>, first: Option<&str>, at: i64) -> Result<bool> {
        let mut changed = false;
        for (field, value) in [("full_name", full), ("first_name", first)] {
            let Some(value) = value else { continue };
            if self.accept_app_state(jid, field, "", at)? {
                let value = Some(value.trim()).filter(|value| !value.is_empty());
                changed |= self.tx.prepare_cached(&format!("INSERT INTO contacts (jid, {field}) VALUES (?1, ?2)
                    ON CONFLICT(jid) DO UPDATE SET {field} = excluded.{field}
                    WHERE contacts.{field} IS NOT excluded.{field}"))?.execute(params![jid, value])? > 0;
            }
        }
        Ok(changed)
    }

    pub(crate) fn contact_about(&self, jid: &str, text: &str, at: i64) -> Result<bool> {
        if !self.accept_app_state(jid, "about", "", at)? { return Ok(false); }
        let value = Some(text).filter(|text| !text.trim().is_empty());
        Ok(self.tx.prepare_cached("INSERT INTO contacts (jid, about) VALUES (?1, ?2)
            ON CONFLICT(jid) DO UPDATE SET about = excluded.about WHERE contacts.about IS NOT excluded.about")?
            .execute(params![jid, value])? > 0)
    }

    /// Inserts a message, or updates it in place if `(chat, id)` exists
    /// (history sync and live delivery can both deliver the same message).
    /// A re-delivered original keeps an applied edit or revoke. Operations
    /// that arrived before the message are applied on insert.
    /// A message deleted for me is not stored again (returns `(0, false)`).
    /// Returns `(seq, inserted)`.
    pub fn upsert_message(&self, m: &NewMessage<'_>) -> Result<(i64, bool)> {
        if self.is_deleted(m.chat, m.id)? {
            return Ok((0, false));
        }
        let existing: Option<i64> = self
            .tx
            .prepare_cached("SELECT seq FROM messages WHERE chat = ?1 AND id = ?2")?
            .query_row(params![m.chat, m.id], |r| r.get(0))
            .optional()?;
        let seq = self
            .tx
            .prepare_cached(
                "INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, status, raw,
                                       reply_id, reply_sender, reply_kind, reply_text, forwarded)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)
                 ON CONFLICT(chat, id) DO UPDATE SET
                    reply_id = coalesce(messages.reply_id, excluded.reply_id),
                    reply_sender = coalesce(messages.reply_sender, excluded.reply_sender),
                    reply_kind = CASE WHEN messages.reply_id IS NULL THEN excluded.reply_kind ELSE messages.reply_kind END,
                    reply_text = coalesce(messages.reply_text, excluded.reply_text),
                    forwarded = max(messages.forwarded, excluded.forwarded),
                    -- A stub whose author is not the real sender was a forged
                    -- edit: the original replaces it entirely.
                    text = CASE WHEN messages.kind = 12 OR excluded.kind = 12 THEN NULL
                                WHEN messages.stub AND messages.sender <> excluded.sender THEN excluded.text
                                WHEN messages.revoked OR messages.edited THEN messages.text
                                ELSE coalesce(excluded.text, messages.text) END,
                    edited = CASE WHEN messages.stub AND messages.sender <> excluded.sender THEN 0
                                  ELSE messages.edited END,
                    sender = CASE WHEN messages.stub THEN excluded.sender ELSE messages.sender END,
                    from_me = CASE WHEN messages.stub THEN excluded.from_me ELSE messages.from_me END,
                    status = max(messages.status, excluded.status),
                    raw = CASE WHEN messages.revoked OR messages.kind = 12 OR excluded.kind = 12 THEN NULL
                               ELSE coalesce(excluded.raw, messages.raw) END,
                    -- A stub (built from an edit) takes the original's kind and time.
                    kind = CASE WHEN (excluded.kind = 12 OR messages.kind = 14) AND NOT messages.revoked THEN excluded.kind
                                WHEN messages.stub AND NOT messages.revoked THEN excluded.kind ELSE messages.kind END,
                    ts = CASE WHEN messages.stub THEN excluded.ts ELSE messages.ts END,
                    stub = 0
                 RETURNING seq",
            )?
            .query_row(
                params![
                    m.chat,
                    m.id,
                    m.sender,
                    m.from_me,
                    m.ts,
                    m.kind,
                    m.text,
                    m.status,
                    m.raw,
                    m.reply_id,
                    m.reply_sender,
                    m.reply_kind,
                    m.reply_text,
                    m.forwarded
                ],
                |r| r.get(0),
            )?;
        self.tx
            .prepare_cached("UPDATE chats SET last_ts = max(last_ts, ?2) WHERE id = ?1")?
            .execute(params![m.chat, m.ts])?;
        if existing.is_none() {
            self.apply_pending(m.chat, m.id)?;
            self.tx.prepare_cached("UPDATE messages SET starred = 1 WHERE chat = ?1 AND id = ?2 AND EXISTS(
                SELECT 1 FROM synced_stars WHERE chat = ?1 AND id = ?2 AND starred = 1)")?.execute(params![m.chat, m.id])?;
        }
        if m.kind == content::kind::VIEW_ONCE {
            clear_protected_message(self.tx, m.chat, m.id)?;
        }
        if m.reply_text.is_some() {
            // A reply arriving after its original disappeared keeps no copy
            // of the quoted text.
            self.tx.prepare_cached(
                "UPDATE messages SET reply_text = NULL WHERE chat = ?1 AND id = ?2 AND reply_text IS NOT NULL
                 AND EXISTS(SELECT 1 FROM deleted d WHERE d.chat = ?1 AND d.id = messages.reply_id AND d.expired = 1)",
            )?.execute(params![m.chat, m.id])?;
        }
        sync_shared_media_row(self.tx, m.chat, m.id)?;
        Ok((seq, existing.is_none()))
    }

    /// Stores a system note (`content::kind::NOTICE`). Unlike a message it
    /// doesn't move the chat up the list. True if it is new.
    pub fn insert_notice(&self, chat: &str, id: &str, sender: &str, ts: i64, text: &str) -> Result<bool> {
        if self.is_deleted(chat, id)? {
            return Ok(false);
        }
        let added = self.tx.prepare_cached(
            "INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, status)
             VALUES (?1, ?2, ?3, 0, ?4, ?5, ?6, ?7) ON CONFLICT(chat, id) DO NOTHING",
        )?.execute(params![chat, id, sender, ts, content::kind::NOTICE, text, status::NONE])?;
        Ok(added > 0)
    }

    fn apply_pending(&self, chat: &str, id: &str) -> Result<()> {
        let ops: Vec<(i64, String, Option<String>, i64, i64)> = self
            .tx
            .prepare_cached(
                "DELETE FROM pending_ops WHERE chat = ?1 AND target = ?2 RETURNING op, author, text, ts, status",
            )?
            .query_map(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))?
            .collect::<rusqlite::Result<_>>()?;
        for (op, author, text, ts, st) in &ops {
            match *op {
                pending_op::EDIT => {
                    if let Some(text) = text {
                        self.edit_message(chat, id, author, text, *ts)?;
                    }
                }
                pending_op::STATUS => {
                    if chat.ends_with("@g.us") {
                        self.recompute_group_status(chat, id)?;
                    } else {
                        self.advance_status(chat, id, *st)?;
                    }
                }
                _ => {}
            }
        }
        // Revoke last: it wins over any edit. `ts` carries the any-author flag.
        for (op, author, _, any_author, _) in &ops {
            if *op == pending_op::REVOKE {
                self.revoke_message(chat, id, author, *any_author != 0)?;
            }
        }
        Ok(())
    }

    /// Applies an edit found in history sync. History sync can carry an
    /// edited message only as its edit, with no separate original; then the
    /// edit becomes the message (a `stub`: edited text, the editor as
    /// sender). If the original arrives later it supplies its kind, time and
    /// protobuf and keeps the edited text. Returns whether anything changed.
    #[allow(clippy::too_many_arguments)]
    pub fn edit_or_stub(
        &self,
        chat: &str,
        id: &str,
        author: &str,
        from_me: bool,
        text: &str,
        edit_ts: i64,
        status: i64,
    ) -> Result<bool> {
        if self.message_exists(chat, id)? {
            return self.edit_message(chat, id, author, text, edit_ts);
        } else if self.is_deleted(chat, id)? {
            return Ok(false);
        }
        self.tx
            .prepare_cached(
                "INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, status, edited, edit_ts, stub)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, 1, ?5, 1)",
            )?
            .execute(params![chat, id, author, from_me, edit_ts, content::kind::TEXT, text, status])?;
        self.tx
            .prepare_cached("UPDATE chats SET last_ts = max(last_ts, ?2) WHERE id = ?1")?
            .execute(params![chat, edit_ts])?;
        // A newer edit or a revoke may already be waiting for this id.
        self.apply_pending(chat, id)?;
        sync_shared_media_row(self.tx, chat, id)?;
        Ok(true)
    }

    fn is_deleted(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self
            .tx
            .prepare_cached("SELECT 1 FROM deleted WHERE chat = ?1 AND id = ?2")?
            .query_row(params![chat, id], |_| Ok(()))
            .optional()?
            .is_some())
    }

    /// Sets `sender`'s reaction to a message (one per sender; an empty emoji
    /// removes it). An older reaction never replaces a newer one, so
    /// re-delivery in any order converges. Returns whether anything changed.
    pub fn set_reaction(&self, chat: &str, msg_id: &str, sender: &str, emoji: &str, ts_ms: i64) -> Result<bool> {
        let current: Option<(String, i64)> = self
            .tx
            .prepare_cached("SELECT emoji, ts FROM reactions WHERE chat = ?1 AND msg_id = ?2 AND sender = ?3")?
            .query_row(params![chat, msg_id, sender], |r| Ok((r.get(0)?, r.get(1)?)))
            .optional()?;
        if let Some((old, old_ts)) = &current {
            if *old_ts > ts_ms || (*old_ts == ts_ms && old == emoji) {
                return Ok(false);
            }
        }
        // A removal is kept as an empty row, so an older reaction arriving
        // later cannot bring it back.
        self.tx
            .prepare_cached(
                "INSERT INTO reactions (chat, msg_id, sender, emoji, ts) VALUES (?1, ?2, ?3, ?4, ?5)
                 ON CONFLICT(chat, msg_id, sender) DO UPDATE SET emoji = excluded.emoji, ts = excluded.ts",
            )?
            .execute(params![chat, msg_id, sender, emoji, ts_ms])?;
        Ok(current.map_or(!emoji.is_empty(), |(old, _)| old != emoji))
    }

    /// The message whose bubble shows a reaction to `target` (to refresh).
    pub fn bubble_of(&self, chat: &str, target: &str) -> Result<String> {
        bubble_of(self.tx, chat, target)
    }

    /// Whether a stored message is ours.
    pub fn is_ours(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self
            .tx
            .prepare_cached("SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND revoked = 0")?
            .exists(params![chat, id])?)
    }

    /// Deletes a message on this device only. It stays deleted: a later
    /// history sync or re-delivery does not bring it back.
    /// Saves (or, when empty, removes) the chat's unsent text; true if it
    /// changed.
    pub fn set_draft(
        &self,
        chat: &str,
        text: &str,
        reply_to: Option<&str>,
        suppressed_preview: Option<&str>,
        now: i64,
    ) -> Result<bool> {
        let suppressed = suppressed_preview.filter(|s| !s.trim().is_empty());
        if text.trim().is_empty() && reply_to.is_none() {
            let n = self.tx.prepare_cached("DELETE FROM drafts WHERE chat = ?1")?.execute([chat])?;
            return Ok(n > 0);
        }
        let n = self
            .tx
            .prepare_cached(
                "INSERT INTO drafts (chat, text, reply_to, suppressed_preview, updated) VALUES (?1, ?2, ?3, ?4, ?5)
                 ON CONFLICT(chat) DO UPDATE SET text = excluded.text, reply_to = excluded.reply_to,
                    suppressed_preview = excluded.suppressed_preview, updated = excluded.updated
                 WHERE drafts.text IS NOT excluded.text
                    OR drafts.reply_to IS NOT excluded.reply_to
                    OR drafts.suppressed_preview IS NOT excluded.suppressed_preview",
            )?
            .execute(params![chat, text, reply_to, suppressed, now])?;
        Ok(n > 0)
    }

    /// The chat's disappearing-messages timer (seconds, 0 = off).
    pub fn set_ephemeral(&self, chat: &str, secs: i64) -> Result<bool> {
        self.set_ephemeral_at(chat, secs, 0)
    }

    pub fn set_ephemeral_at(&self, chat: &str, secs: i64, at: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET ephemeral = ?2, ephemeral_at = ?3 WHERE id = ?1
                             AND (?3 > ephemeral_at OR (?3 = 0 AND ephemeral_at = 0 AND ephemeral != ?2))")?
            .execute(params![chat, secs, at])?;
        Ok(n > 0)
    }

    pub fn set_contact_ephemeral(&self, jid: &str, duration: i64, at: i64) -> Result<()> {
        self.tx.execute("INSERT INTO contact_ephemeral VALUES (?1, ?2, ?3)
            ON CONFLICT(jid) DO UPDATE SET duration = excluded.duration, changed_at = excluded.changed_at
            WHERE excluded.changed_at > contact_ephemeral.changed_at", params![jid, duration, at])?;
        Ok(())
    }

    pub fn record_send_ttl(&self, chat: &str, id: &str, ttl: i64, now: i64) -> Result<()> {
        self.tx.execute(
            "UPDATE messages SET send_ttl = ?3, expires_at = CASE WHEN ?3 > 0 THEN coalesce(expires_at, ?4 + ?3) END
             WHERE chat = ?1 AND id = ?2 AND send_ttl IS NULL",
            params![chat, id, ttl, now],
        )?;
        Ok(())
    }

    pub fn cancel_failed(&self, chat: &str, id: &str) -> Result<bool> {
        let failed = self.tx.query_row(
            "SELECT EXISTS(SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND status = -1)",
            params![chat, id], |r| r.get::<_, bool>(0),
        )?;
        if failed { self.delete_for_me(chat, id) } else { Ok(false) }
    }

    /// Media the phone no longer has (`gone`), or that downloaded after all.
    pub fn set_media_unavailable(&self, chat: &str, id: &str, gone: bool) -> Result<()> {
        if gone {
            self.tx.prepare_cached("INSERT OR IGNORE INTO media_unavailable (chat, id) VALUES (?1, ?2)")?
                .execute(params![chat, id])?;
        } else {
            self.tx.prepare_cached("DELETE FROM media_unavailable WHERE chat = ?1 AND id = ?2")?
                .execute(params![chat, id])?;
        }
        Ok(())
    }

    /// A disappearing message: deleted locally after `expires_at`.
    pub fn set_expiry(&self, chat: &str, id: &str, expires_at: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET expires_at = min(coalesce(expires_at, ?3), ?3) WHERE chat = ?1 AND id = ?2 AND kept_expiry IS NULL")?
            .execute(params![chat, id, expires_at])?;
        Ok(())
    }

    /// Keep in chat: the message stops disappearing; its deadline is put
    /// aside and comes back if the keep is undone. Returns whether it changed.
    /// `id` may name an album: then all of it. Returns the changed messages.
    pub fn set_kept(&self, chat: &str, id: &str, keep: bool) -> Result<Vec<String>> {
        let sql = if keep {
            "UPDATE messages SET kept_expiry = expires_at, expires_at = NULL
             WHERE chat = ?1 AND id = ?2 AND expires_at IS NOT NULL AND kept_expiry IS NULL"
        } else {
            "UPDATE messages SET expires_at = kept_expiry, kept_expiry = NULL
             WHERE chat = ?1 AND id = ?2 AND kept_expiry IS NOT NULL"
        };
        let mut changed = named_messages(self.tx, chat, id)?;
        let mut stmt = self.tx.prepare_cached(sql)?;
        let mut error = None;
        changed.retain(|id| match stmt.execute(params![chat, id]) {
            Ok(n) => n > 0,
            Err(e) => {
                error = Some(e);
                false
            }
        });
        error.map_or(Ok(changed), |e| Err(e.into()))
    }

    /// Deletes disappearing messages whose time is up (as WhatsApp does on
    /// every device); returns (chat, id) of each.
    pub fn purge_expired(&self, now: i64) -> Result<Vec<(String, String)>> {
        self.tx.execute("DELETE FROM status_audiences WHERE expires_at <= ?1", [now])?;
        let expired: Vec<(String, String)> = self
            .tx
            .prepare_cached("SELECT chat, id FROM messages WHERE expires_at IS NOT NULL AND expires_at <= ?1")?
            .query_map([now], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        for (chat, id) in &expired {
            self.expire_message(chat, id)?;
        }
        Ok(expired)
    }

    pub fn expire_message(&self, chat: &str, id: &str) -> Result<bool> {
        let raw: Option<Vec<u8>> = self.tx.query_row("SELECT raw FROM messages WHERE chat = ?1 AND id = ?2",
            params![chat, id], |r| r.get(0)).optional()?.flatten();
        if let Some(meta) = raw.as_deref().and_then(|raw| crate::media::meta(raw, chat, id)) {
            self.tx.execute("INSERT OR IGNORE INTO protected_cache_cleanup VALUES (?1)", [meta.cache_name])?;
        }
        self.tx.prepare_cached("UPDATE messages SET reply_text = NULL WHERE chat = ?1 AND reply_id = ?2 AND reply_text IS NOT NULL")?
            .execute(params![chat, id])?;
        let deleted = self.delete_for_me(chat, id)?;
        self.tx.prepare_cached("UPDATE deleted SET expired = 1 WHERE chat = ?1 AND id = ?2")?.execute(params![chat, id])?;
        Ok(deleted)
    }

    pub fn delete_for_me(&self, chat: &str, id: &str) -> Result<bool> {
        self.tx
            .prepare_cached("INSERT INTO deleted (chat, id) VALUES (?1, ?2) ON CONFLICT DO NOTHING")?
            .execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id = ?2")?.execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM pending_ops WHERE chat = ?1 AND target = ?2")?.execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM reactions WHERE chat = ?1 AND msg_id = ?2")?.execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM media_unavailable WHERE chat = ?1 AND id = ?2")?.execute(params![chat, id])?;
        // Its earlier versions go with it (not shown once the row is gone).
        self.tx.prepare_cached("DELETE FROM edit_history WHERE chat = ?1 AND id = ?2")?.execute(params![chat, id])?;
        let album = album_of(self.tx, chat, id)?;
        let n = self
            .tx
            .prepare_cached("DELETE FROM messages WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id])?;
        if let Some(album) = album {
            // Reactions to the whole album go with the last of it.
            self.tx
                .prepare_cached(
                    "DELETE FROM reactions WHERE chat = ?1 AND msg_id = ?2
                     AND NOT EXISTS (SELECT 1 FROM messages WHERE chat = ?1 AND album = ?2)",
                )?
                .execute(params![chat, album])?;
        }
        Ok(n > 0)
    }

    /// Whether an operation on `id` should wait for it to arrive: not stored
    /// yet, and not one already deleted or expired here (that one never
    /// returns, so its receipts and edits would wait until the 14-day sweep).
    fn awaits_message(&self, chat: &str, id: &str) -> Result<bool> {
        if self.message_exists(chat, id)? {
            return Ok(false);
        }
        Ok(self
            .tx
            .prepare_cached("SELECT 1 FROM deleted WHERE chat = ?1 AND id = ?2")?
            .query_row(params![chat, id], |_| Ok(()))
            .optional()?
            .is_none())
    }

    /// Whether `member` may delete other members' messages in group `chat`:
    /// an admin or owner in the stored roster. A group whose roster has not
    /// been fetched yet is not second-guessed. The revoke itself is inside
    /// the encrypted message, so the server does not check this for us.
    pub fn may_revoke_others(&self, chat: &str, member: &str) -> Result<bool> {
        let (known, admin): (bool, bool) = self
            .tx
            .prepare_cached(
                "SELECT EXISTS (SELECT 1 FROM group_members WHERE jid = ?1),
                        EXISTS (SELECT 1 FROM group_members WHERE jid = ?1 AND member = ?2 AND role > 0)",
            )?
            .query_row(params![chat, member], |r| Ok((r.get(0)?, r.get(1)?)))?;
        Ok(!known || admin)
    }

    pub fn message_exists(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self
            .tx
            .prepare_cached("SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2")?
            .query_row(params![chat, id], |_| Ok(()))
            .optional()?
            .is_some())
    }

    /// Parks an operation until its target message is stored, keeping the
    /// newest edit and the furthest status.
    #[allow(clippy::too_many_arguments)]
    fn defer(&self, chat: &str, target: &str, op: i64, author: &str, text: Option<&str>, ts: i64, st: i64) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO pending_ops (chat, target, op, author, text, ts, status, created)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
                 ON CONFLICT(chat, target, op, author) DO UPDATE SET
                    text = CASE WHEN excluded.ts >= pending_ops.ts THEN excluded.text ELSE pending_ops.text END,
                    ts = max(pending_ops.ts, excluded.ts),
                    status = max(pending_ops.status, excluded.status)",
            )?
            .execute(params![chat, target, op, author, text, ts, st, now_secs()])?;
        Ok(())
    }

    /// Moves a message's delivery status forward (never backward). Returns
    /// whether a row changed. A receipt for a message not stored yet (e.g.
    /// one sent from the phone, still in flight to us) waits for it.
    /// A recipient's receipt for one of our messages (the first time of
    /// each kind is kept; a read implies delivered).
    /// The message an edit of ours edits, when `id` is that edit's id.
    pub fn edit_target(&self, chat: &str, id: &str) -> Result<Option<String>> {
        Ok(self
            .tx
            .prepare_cached("SELECT target FROM edit_ids WHERE chat = ?1 AND edit_id = ?2")?
            .query_row(params![chat, id], |r| r.get(0))
            .optional()?)
    }

    /// Remembers that `edit_id` edits `target`, and counts receipts that
    /// came for the edit before this was known toward the message. Returns
    /// whether the message's status moved.
    pub fn map_edit(&self, chat: &str, edit_id: &str, target: &str) -> Result<bool> {
        if edit_id == target {
            return Ok(false);
        }
        self.tx
            .prepare_cached("INSERT OR IGNORE INTO edit_ids (chat, edit_id, target) VALUES (?1, ?2, ?3)")?
            .execute(params![chat, edit_id, target])?;
        let early: Vec<(String, i64, i64, i64)> = {
            let mut stmt = self
                .tx
                .prepare_cached("SELECT participant, delivered, read, played FROM receipts WHERE chat = ?1 AND id = ?2")?;
            let rows = stmt.query_map(params![chat, edit_id], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)))?;
            rows.collect::<rusqlite::Result<_>>()?
        };
        let mut best = 0;
        for (participant, delivered, read, played) in early {
            let (kind, ts) = if played > 0 {
                (status::READ + 1, played)
            } else if read > 0 {
                (status::READ, read)
            } else {
                (status::DELIVERED, delivered)
            };
            self.set_receipt(chat, target, &participant, kind, ts)?;
            best = best.max(kind.min(status::READ));
        }
        self.tx
            .prepare_cached("DELETE FROM receipts WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, edit_id])?;
        if best > 0 {
            if chat.ends_with("@g.us") {
                return self.recompute_group_status(chat, target);
            }
            return self.advance_status(chat, target, best);
        }
        Ok(false)
    }

    pub fn set_receipt(&self, chat: &str, id: &str, participant: &str, kind: i64, ts: i64) -> Result<()> {
        let (delivered, read, played) = match kind {
            status::DELIVERED => (ts, 0, 0),
            status::READ => (ts, ts, 0),
            _ => (ts, ts, ts), // played
        };
        self.tx
            .prepare_cached(
                "INSERT INTO receipts (chat, id, participant, delivered, read, played) VALUES (?1, ?2, ?3, ?4, ?5, ?6)
                 ON CONFLICT(chat, id, participant) DO UPDATE SET
                    delivered = CASE WHEN receipts.delivered = 0 THEN excluded.delivered ELSE receipts.delivered END,
                    read = CASE WHEN receipts.read = 0 THEN excluded.read ELSE receipts.read END,
                    played = CASE WHEN receipts.played = 0 THEN excluded.played ELSE receipts.played END",
            )?
            .execute(params![chat, id, participant, delivered, read, played])?;
        Ok(())
    }

    /// A voter's choice in a poll (empty: retracted); an older vote never
    /// replaces a newer one.
    pub fn set_poll_vote(&self, chat: &str, poll_id: &str, voter: &str, options: &[Vec<u8>], ts_ms: i64) -> Result<bool> {
        let blob: Vec<u8> = options.iter().flatten().copied().collect();
        let n = self
            .tx
            .prepare_cached(
                "INSERT INTO poll_votes (chat, poll_id, voter, options, ts) VALUES (?1, ?2, ?3, ?4, ?5)
                 ON CONFLICT(chat, poll_id, voter) DO UPDATE SET options = excluded.options, ts = excluded.ts
                 WHERE excluded.ts >= poll_votes.ts",
            )?
            .execute(params![chat, poll_id, voter, blob, ts_ms])?;
        Ok(n > 0)
    }

    /// Pins a message until `expires_at` (keeping the newest 3 per chat,
    /// as WhatsApp) or, with `pinned` false, unpins it.
    pub fn set_pin(&self, chat: &str, id: &str, pinned: bool, at: i64, expires_at: i64) -> Result<()> {
        if !pinned {
            self.tx.prepare_cached("DELETE FROM pins WHERE chat = ?1 AND id = ?2")?.execute(params![chat, id])?;
            return Ok(());
        }
        self.tx
            .prepare_cached(
                "INSERT INTO pins (chat, id, pinned_at, expires_at) VALUES (?1, ?2, ?3, ?4)
                 ON CONFLICT(chat, id) DO UPDATE SET pinned_at = excluded.pinned_at, expires_at = excluded.expires_at",
            )?
            .execute(params![chat, id, at, expires_at])?;
        self.tx
            .prepare_cached(
                "DELETE FROM pins WHERE chat = ?1 AND id NOT IN
                    (SELECT id FROM pins WHERE chat = ?1 ORDER BY pinned_at DESC LIMIT 3)",
            )?
            .execute([chat])?;
        Ok(())
    }

    /// Stars or unstars a message; true if it changed.
    pub fn set_starred(&self, chat: &str, id: &str, starred: bool) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET starred = ?3 WHERE chat = ?1 AND id = ?2 AND starred != ?3")?
            .execute(params![chat, id, starred])?;
        Ok(n > 0)
    }

    /// Ours, to a star the phone set: what it said no longer holds.
    pub fn note_star(&self, chat: &str, id: &str, starred: bool) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE synced_stars SET starred = ?3 WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, starred])?;
        Ok(())
    }

    /// `id` may name an album: then all of it. Returns the changed messages.
    pub(crate) fn apply_remote_star(&self, chat: &str, id: &str, starred: bool, at: i64) -> Result<Vec<String>> {
        if !self.accept_app_state(chat, "star", id, at)? { return Ok(Vec::new()); }
        self.tx.prepare_cached("INSERT INTO synced_stars VALUES (?1, ?2, ?3)
            ON CONFLICT(chat, id) DO UPDATE SET starred = excluded.starred")?.execute(params![chat, id, starred])?;
        let mut changed = Vec::new();
        for id in named_messages(self.tx, chat, id)? {
            if self.set_starred(chat, &id, starred)? {
                changed.push(id);
            }
        }
        Ok(changed)
    }

    pub(crate) fn star_from_history(&self, chat: &str, id: &str) -> Result<()> {
        self.tx.prepare_cached("UPDATE messages SET starred = 1 WHERE chat = ?1 AND id = ?2 AND kind != 12
            AND NOT EXISTS (SELECT 1 FROM synced_stars WHERE chat = ?1 AND id = ?2)")?.execute(params![chat, id])?;
        Ok(())
    }

    /// An album starred as one message, in history: its photos, filed or yet
    /// to be (see `set_album`), unless a newer sync said otherwise.
    pub(crate) fn star_album_from_history(&self, chat: &str, header: &str) -> Result<()> {
        let new = self
            .tx
            .prepare_cached("INSERT OR IGNORE INTO synced_stars VALUES (?1, ?2, 1)")?
            .execute(params![chat, header])?;
        if new > 0 {
            self.tx
                .prepare_cached("UPDATE messages SET starred = 1 WHERE chat = ?1 AND album = ?2")?
                .execute(params![chat, header])?;
        }
        Ok(())
    }

    /// Records the album a photo or video belongs to.
    pub fn set_album(&self, chat: &str, id: &str, album: &str) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET album = ?3 WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, album])?;
        // The album was starred on the phone before this photo was filed.
        self.tx
            .prepare_cached(
                "UPDATE messages SET starred = 1 WHERE chat = ?1 AND id = ?2 AND starred = 0
                 AND EXISTS (SELECT 1 FROM synced_stars WHERE chat = ?1 AND id = ?3 AND starred = 1)",
            )?
            .execute(params![chat, id, album])?;
        Ok(())
    }

    /// Marks a voice note as listened to (or, for a new one, not yet). A new
    /// note our own other device already played (see `own_played_receipt`)
    /// is filed as played instead.
    pub fn set_played(&self, chat: &str, id: &str, played: bool) -> Result<bool> {
        let played = played || self
            .tx
            .prepare_cached("DELETE FROM deferred_own_played WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id])? != 0;
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET played = ?3 WHERE chat = ?1 AND id = ?2 AND played != ?3")?
            .execute(params![chat, id, played])?;
        Ok(n > 0)
    }

    pub fn enqueue_album_header(&self, chat: &str, id: &str, payload: &str, now: i64) -> Result<()> {
        self.tx.execute("INSERT INTO album_headers(chat, id, payload) VALUES (?1, ?2, ?3)", params![chat, id, payload])?;
        self.enqueue_action(chat, id, payload, now)?;
        Ok(())
    }

    pub fn finish_album_header(&self, chat: &str, id: &str, accepted: bool) -> Result<Vec<String>> {
        if accepted {
            self.tx.execute("DELETE FROM album_headers WHERE chat = ?1 AND id = ?2", params![chat, id])?;
            return Ok(Vec::new());
        }
        self.tx.execute("UPDATE album_headers SET state = -1 WHERE chat = ?1 AND id = ?2", params![chat, id])?;
        let mut stmt = self.tx.prepare(
            "UPDATE messages SET status = -1 WHERE album = ?1 AND from_me = 1 AND status = 1 RETURNING id",
        )?;
        let ids = stmt.query_map([id], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?;
        Ok(ids)
    }

    pub fn retry_album_header(&self, chat: &str, member: &str, now: i64) -> Result<()> {
        let header: Option<(String, String, String)> = self.tx.query_row(
            "SELECT h.chat, h.id, h.payload FROM messages m JOIN album_headers h ON h.id = m.album
             WHERE m.chat = ?1 AND m.id = ?2 AND h.state = -1",
            params![chat, member], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
        ).optional()?;
        if let Some((chat, id, payload)) = header {
            self.tx.execute("UPDATE album_headers SET state = 0 WHERE chat = ?1 AND id = ?2", params![chat, id])?;
            self.enqueue_action(&chat, &id, &payload, now)?;
        }
        Ok(())
    }

    pub fn set_status_mute(&self, jid: &str, muted: bool) -> Result<()> {
        self.tx.execute(
            "INSERT INTO status_mutes(jid, muted) VALUES (?1, ?2) ON CONFLICT(jid) DO UPDATE SET muted = excluded.muted",
            params![jid, muted],
        )?;
        Ok(())
    }

    pub fn set_status_audience(&self, id: &str, audience: &str, expires_at: i64) -> Result<()> {
        self.tx.execute("INSERT OR REPLACE INTO status_audiences VALUES (?1, ?2, ?3)", params![id, audience, expires_at])?;
        Ok(())
    }

    /// Queues a user action for the server; returns its sequence number.
    pub fn enqueue_action(&self, chat: &str, target: &str, payload: &str, now: i64) -> Result<i64> {
        self.tx
            .prepare_cached("INSERT INTO actions (chat, target, payload, created) VALUES (?1, ?2, ?3, ?4)")?
            .execute(params![chat, target, payload, now])?;
        Ok(self.tx.last_insert_rowid())
    }

    pub(crate) fn set_edit_stanza_id(&self, seq: i64, chat: &str, target: &str, id: &str) -> Result<()> {
        self.tx.prepare_cached("UPDATE actions SET stanza_id = ?2 WHERE seq = ?1 AND stanza_id IS NULL")?
            .execute(params![seq, id])?;
        self.map_edit(chat, id, target)?;
        Ok(())
    }

    /// The action is done (accepted, or given up).
    pub fn finish_action(&self, seq: i64) -> Result<()> {
        self.tx.prepare_cached("DELETE FROM read_receipt_items WHERE action = ?1")?.execute([seq])?;
        self.tx.prepare_cached("DELETE FROM actions WHERE seq = ?1")?.execute([seq])?;
        Ok(())
    }

    /// Counts a failed attempt; returns the attempts so far.
    pub fn retry_action(&self, seq: i64) -> Result<i64> {
        self.tx.prepare_cached("UPDATE actions SET attempts = attempts + 1 WHERE seq = ?1")?.execute([seq])?;
        Ok(self
            .tx
            .prepare_cached("SELECT attempts FROM actions WHERE seq = ?1")?
            .query_row([seq], |r| r.get(0))
            .optional()?
            .unwrap_or(0))
    }

    /// Puts a failed message of ours back in the outbox.
    pub fn requeue_failed(&self, chat: &str, id: &str) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET status = ?3 WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND status = ?4")?
            .execute(params![chat, id, status::PENDING, status::FAILED])?;
        Ok(n > 0)
    }

    pub fn advance_status(&self, chat: &str, id: &str, new_status: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET status = ?3
                 WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND (status < ?3 OR ?3 = -1 AND status = 1)",
            )?
            .execute(params![chat, id, new_status])?;
        if n == 0 && new_status > status::SENT && self.awaits_message(chat, id)? {
            self.defer(chat, id, pending_op::STATUS, "", None, 0, new_status)?;
        }
        Ok(n > 0)
    }

    /// Recomputes `messages.status` for an outgoing group message from `receipts` and `group_members`.
    /// Never promotes to `DELIVERED` or `READ` unless all applicable group members have reached that state.
    pub fn recompute_group_status(&self, chat: &str, id: &str) -> Result<bool> {
        let summary = compute_receipt_summary(self.tx, chat, id)?;
        if summary.aggregate_status < status::SENT {
            return Ok(false);
        }
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET status = ?3
                 WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND status >= ?4 AND status != ?3",
            )?
            .execute(params![chat, id, summary.aggregate_status, status::SENT])?;
        Ok(n > 0)
    }

    /// Replaces a message's text with an edit `author` made at `edit_ts`.
    /// Only the original sender can edit; an older edit never overwrites a
    /// newer one; a revoked message stays revoked. Returns whether the stored
    /// message changed.
    pub fn edit_message(&self, chat: &str, id: &str, author: &str, text: &str, edit_ts: i64) -> Result<bool> {
        // The text being replaced, for the edit history.
        self.tx
            .prepare_cached(
                "INSERT INTO edit_history (chat, id, ts, text)
                 SELECT chat, id, ?5, text FROM messages
                 WHERE chat = ?1 AND id = ?2 AND sender = ?3 AND revoked = 0 AND edit_ts <= ?5 AND kind != 12
                   AND text IS NOT NULL AND text <> ?4",
            )?
            .execute(params![chat, id, author, text, edit_ts])?;
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET text = ?4, edited = 1, edit_ts = ?5
                 WHERE chat = ?1 AND id = ?2 AND sender = ?3 AND revoked = 0 AND edit_ts <= ?5 AND kind != 12",
            )?
            .execute(params![chat, id, author, text, edit_ts])?;
        if n == 0 && self.awaits_message(chat, id)? {
            self.defer(chat, id, pending_op::EDIT, author, Some(text), edit_ts, 0)?;
        }
        if n > 0 {
            sync_shared_media_row(self.tx, chat, id)?;
        }
        Ok(n > 0)
    }

    /// Deletes a message's content for everyone, on behalf of `author`. Only
    /// the sender can revoke, unless `any_author` (a group, where admins may
    /// delete others' messages; the server enforces who is an admin).
    /// Returns whether the stored message changed.
    pub fn revoke_message(&self, chat: &str, id: &str, author: &str, any_author: bool) -> Result<bool> {
        // zapfastX: what others delete for everyone may stay, marked deleted
        // (revoked = 2) with its content; ours always goes. Modes: 1 marked,
        // 2 covered until pointed at, 3 folded to one line (zapfastX 0023).
        let keep: bool = self
            .tx
            .prepare_cached("SELECT value IN ('1', '2', '3') FROM meta WHERE key = 'keep_revoked'")?
            .query_row([], |r| r.get(0))
            .optional()?
            .unwrap_or(false)
            // Statuses have their own switch (zapfast-plus "anti-delete status").
            || (chat == STATUS_CHAT
                && self
                    .tx
                    .prepare_cached("SELECT value = '1' FROM meta WHERE key = 'keep_revoked_status'")?
                    .query_row([], |r| r.get(0))
                    .optional()?
                    .unwrap_or(false));
        if keep {
            let kept = self
                .tx
                .prepare_cached(
                    "UPDATE messages SET revoked = 2, revoked_by = ?3
                     WHERE chat = ?1 AND id = ?2 AND (?4 OR sender = ?3) AND revoked = 0 AND from_me = 0
                         AND ?3 NOT IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))",
                )?
                .execute(params![chat, id, author, any_author])?;
            if kept > 0 {
                self.tx
                    .prepare_cached("DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id = ?2")?
                    .execute(params![chat, id])?;
                return Ok(true);
            }
        }
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET text = NULL, kind = ?5, raw = NULL, revoked = 1
                 WHERE chat = ?1 AND id = ?2 AND (?4 OR sender = ?3) AND revoked = 0",
            )?
            .execute(params![chat, id, author, any_author, content::kind::REVOKED])?;
        if n == 0 && self.awaits_message(chat, id)? {
            self.defer(chat, id, pending_op::REVOKE, author, None, any_author as i64, 0)?;
        }
        if n > 0 {
            self.tx
                .prepare_cached("DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id = ?2")?
                .execute(params![chat, id])?;
        }
        Ok(n > 0)
    }

    /// Moves chat `from` and everything keyed by it (messages, reactions,
    /// pins, drafts, shared media...) into chat `to`, which is created if
    /// missing; where both have a value the usual merge rules decide.
    fn merge_chat_rows(&self, from: &str, to: &str) -> Result<()> {
        self.tx
            .prepare_cached(
                "INSERT INTO chats (id, name, kind, last_ts, unread, pinned, muted_until, archived, local_muted_until, app_state_flags)
                 SELECT ?2, name, kind, last_ts, unread, pinned, muted_until, archived, local_muted_until, app_state_flags FROM chats WHERE id = ?1
                 ON CONFLICT(id) DO UPDATE SET
                    name = coalesce(chats.name, excluded.name),
                    last_ts = max(chats.last_ts, excluded.last_ts),
                    unread = max(chats.unread, excluded.unread),
                    pinned = CASE WHEN (chats.app_state_flags & 1) != 0 THEN chats.pinned
                                  WHEN (excluded.app_state_flags & 1) != 0 THEN excluded.pinned
                                  ELSE max(chats.pinned, excluded.pinned) END,
                    archived = CASE WHEN (chats.app_state_flags & 2) != 0 THEN chats.archived
                                    WHEN (excluded.app_state_flags & 2) != 0 THEN excluded.archived
                                    ELSE max(chats.archived, excluded.archived) END,
                    muted_until = CASE WHEN chats.muted_until < 0 OR excluded.muted_until < 0 THEN -1
                                       ELSE max(chats.muted_until, excluded.muted_until) END,
                    local_muted_until = CASE WHEN chats.local_muted_until < 0 OR excluded.local_muted_until < 0 THEN -1
                                             ELSE max(chats.local_muted_until, excluded.local_muted_until) END,
                    app_state_flags = chats.app_state_flags | excluded.app_state_flags",
            )?
            .execute(params![from, to])?;
        self.tx.prepare_cached("UPDATE chats SET (ephemeral, ephemeral_at) = (
            SELECT ephemeral, ephemeral_at FROM chats WHERE id = ?1)
            WHERE id = ?2 AND ephemeral_at < (SELECT ephemeral_at FROM chats WHERE id = ?1)")?
            .execute(params![from, to])?;
        self.tx
            .prepare_cached("UPDATE OR IGNORE local_pins SET chat = ?2 WHERE chat = ?1")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM local_pins WHERE chat = ?1")?.execute([&from])?;
        // Per-chat privacy follows the chat; overrides set on both join.
        self.tx
            .prepare_cached("INSERT INTO chat_privacy (chat, flags) SELECT ?2, flags FROM chat_privacy WHERE chat = ?1
                             ON CONFLICT(chat) DO UPDATE SET flags = chat_privacy.flags | excluded.flags")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM chat_privacy WHERE chat = ?1")?.execute([&from])?;
        self.tx
            .prepare_cached("UPDATE OR IGNORE messages SET chat = ?2 WHERE chat = ?1")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM messages WHERE chat = ?1")?.execute([&from])?;
        self.tx.prepare_cached("DELETE FROM chats WHERE id = ?1")?.execute([&from])?;
        self.tx.prepare_cached(
            "INSERT INTO chat_history_state (chat, remote_state, updated_at)
             SELECT ?2, remote_state, updated_at FROM chat_history_state WHERE chat = ?1
             ON CONFLICT(chat) DO UPDATE SET
                remote_state = CASE WHEN chat_history_state.remote_state = 0 THEN excluded.remote_state ELSE chat_history_state.remote_state END,
                updated_at = max(chat_history_state.updated_at, excluded.updated_at)",
        )?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM chat_history_state WHERE chat = ?1")?.execute([&from])?;
        for table in ["reactions", "deleted"] {
            self.tx
                .prepare_cached(&format!("UPDATE OR IGNORE {table} SET chat = ?2 WHERE chat = ?1"))?
                .execute(params![from, to])?;
            self.tx.prepare_cached(&format!("DELETE FROM {table} WHERE chat = ?1"))?.execute([&from])?;
        }
        for table in ["drafts", "edit_ids", "deferred_own_reads", "deferred_own_played", "synced_stars"] {
            self.tx.prepare_cached(&format!("UPDATE OR IGNORE {table} SET chat = ?2 WHERE chat = ?1"))?
                .execute(params![from, to])?;
            self.tx.prepare_cached(&format!("DELETE FROM {table} WHERE chat = ?1"))?.execute([&from])?;
        }
        for table in ["actions", "scheduled", "edit_history"] {
            self.tx.prepare_cached(&format!("UPDATE {table} SET chat = ?2 WHERE chat = ?1"))?.execute(params![from, to])?;
        }
        self.tx.prepare_cached("INSERT INTO read_watermarks SELECT ?2, timestamp, position FROM read_watermarks WHERE chat = ?1
            ON CONFLICT(chat) DO UPDATE SET timestamp = excluded.timestamp, position = excluded.position
            WHERE (excluded.timestamp, excluded.position) > (read_watermarks.timestamp, read_watermarks.position)")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM read_watermarks WHERE chat = ?1")?.execute([&from])?;
        // Only bring over index entries for messages that survived the merge.
        // A conflicting id already has the destination row's own category entries.
        self.tx.prepare_cached(
            "INSERT INTO shared_media_index (chat, category, ts, seq, msg_id)
             SELECT ?2, s.category, s.ts, s.seq, s.msg_id
             FROM shared_media_index s JOIN messages m ON m.seq = s.seq AND m.chat = ?2
             WHERE s.chat = ?1",
        )?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM shared_media_index WHERE chat = ?1")?.execute([&from])?;
        self.tx.prepare_cached("UPDATE OR IGNORE poll_votes SET chat = ?2 WHERE chat = ?1")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM poll_votes WHERE chat = ?1")?.execute([&from])?;
        // SY S3: per-message and per-chat marks follow the chat.
        for table in ["media_unavailable", "pins", "chat_labels"] {
            self.tx.prepare_cached(&format!("UPDATE OR IGNORE {table} SET chat = ?2 WHERE chat = ?1"))?
                .execute(params![from, to])?;
            self.tx.prepare_cached(&format!("DELETE FROM {table} WHERE chat = ?1"))?.execute([&from])?;
        }
        // The triggers moved the counts with the index; recount the
        // target from the index anyway, so a merge never leaves it off.
        self.tx.prepare_cached("DELETE FROM shared_media_counts WHERE chat IN (?1, ?2)")?.execute(params![from, to])?;
        self.tx.prepare_cached(
            "INSERT INTO shared_media_counts (chat, category, count)
             SELECT chat, category, count(*) FROM shared_media_index WHERE chat = ?1 GROUP BY category",
        )?.execute([&to])?;
        Ok(())
    }

    /// A message someone sent through a broadcast list used to be filed
    /// under the list's id (`<id>@broadcast`), a chat titled with digits.
    /// WhatsApp shows it in the 1:1 chat with its sender, so such chats,
    /// when everything in them came from one other person, move there.
    /// Returns how many chats moved.
    pub fn rehome_received_broadcasts(&self) -> Result<usize> {
        let found: Vec<(String, String)> = self
            .tx
            .prepare_cached(
                "SELECT c.id, min(m.sender) FROM chats c JOIN messages m ON m.chat = c.id
                 WHERE c.kind = ?1 AND c.id LIKE '%@broadcast' AND c.id != ?2
                 GROUP BY c.id
                 HAVING sum(m.from_me) = 0 AND count(DISTINCT m.sender) = 1
                    AND (min(m.sender) LIKE '%@s.whatsapp.net' OR min(m.sender) LIKE '%@lid')",
            )?
            .query_map(params![chat_kind::BROADCAST, STATUS_CHAT], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        for (list, sender) in &found {
            self.merge_chat_rows(list, sender)?;
            // A chat the move created copied the list's kind.
            self.tx
                .prepare_cached("UPDATE chats SET kind = ?2 WHERE id = ?1 AND kind = ?3")?
                .execute(params![sender, chat_kind::USER, chat_kind::BROADCAST])?;
        }
        Ok(found.len())
    }

    /// Moves everything stored under the privacy id `<lid>@lid` to the
    /// phone-number JID `<pn>@s.whatsapp.net` once that mapping is known: the
    /// 1:1 chat, its messages (dropping copies already stored under the PN
    /// chat), group-message senders, the contact and waiting operations.
    /// Returns whether a chat was merged (the chat list changed).
    pub fn merge_lid(&self, lid_user: &str, pn_user: &str) -> Result<bool> {
        let from = format!("{lid_user}@lid");
        let to = format!("{pn_user}@s.whatsapp.net");
        let had_chat = self
            .tx
            .prepare_cached("SELECT 1 FROM chats WHERE id = ?1")?
            .query_row([&from], |_| Ok(()))
            .optional()?
            .is_some();
        if had_chat {
            self.merge_chat_rows(&from, &to)?;
        }
        self.tx.prepare_cached("UPDATE OR IGNORE pending_ops SET chat = ?2 WHERE chat = ?1")?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM pending_ops WHERE chat = ?1")?.execute([&from])?;
        // `LIKE '%@lid'` matches the partial indexes, so these stay cheap
        // when history sync delivers thousands of mappings.
        self.tx
            .prepare_cached("UPDATE OR IGNORE group_members SET member = ?2 WHERE member = ?1 AND member LIKE '%@lid'")?
            .execute(params![from, to])?;
        self.tx
            .prepare_cached("DELETE FROM group_members WHERE member = ?1 AND member LIKE '%@lid'")?
            .execute([&from])?;
        self.tx.prepare_cached("INSERT INTO receipts (chat, id, participant, delivered, read, played)
            SELECT CASE WHEN chat = ?1 THEN ?2 ELSE chat END, id,
                   CASE WHEN participant = ?1 THEN ?2 ELSE participant END, delivered, read, played
            FROM receipts WHERE chat = ?1 OR participant = ?1
            ON CONFLICT(chat, id, participant) DO UPDATE SET
              delivered = coalesce(min(nullif(receipts.delivered, 0), nullif(excluded.delivered, 0)), max(receipts.delivered, excluded.delivered)),
              read = coalesce(min(nullif(receipts.read, 0), nullif(excluded.read, 0)), max(receipts.read, excluded.read)),
              played = coalesce(min(nullif(receipts.played, 0), nullif(excluded.played, 0)), max(receipts.played, excluded.played))")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM receipts WHERE chat = ?1 OR participant = ?1")?.execute([&from])?;
        self.tx
            .prepare_cached("UPDATE OR IGNORE poll_votes SET voter = ?2 WHERE voter = ?1")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM poll_votes WHERE voter = ?1")?.execute([&from])?;
        self.tx
            .prepare_cached("UPDATE OR IGNORE reactions SET sender = ?2 WHERE sender = ?1 AND sender LIKE '%@lid'")?
            .execute(params![from, to])?;
        self.tx
            .prepare_cached(
                "UPDATE messages SET reply_sender = ?2 WHERE reply_sender = ?1 AND reply_sender LIKE '%@lid'",
            )?
            .execute(params![from, to])?;
        self.tx
            .prepare_cached("UPDATE messages SET sender = ?2 WHERE sender = ?1 AND sender LIKE '%@lid'")?
            .execute(params![from, to])?;
        self.tx
            .prepare_cached("UPDATE OR IGNORE pending_ops SET author = ?2 WHERE author = ?1")?
            .execute(params![from, to])?;
        // SY S3: pictures follow the person: a cached file beats none, then
        // the newer check wins.
        for table in ["pictures", "full_pictures"] {
            self.tx.prepare_cached(&format!(
                "INSERT INTO {table} (jid, pic_id, cache_name, checked)
                 SELECT ?2, pic_id, cache_name, checked FROM {table} WHERE jid = ?1
                 ON CONFLICT(jid) DO UPDATE SET
                    pic_id = CASE WHEN (excluded.cache_name != '') > ({table}.cache_name != '')
                                    OR ((excluded.cache_name != '') = ({table}.cache_name != '') AND excluded.checked > {table}.checked)
                                  THEN excluded.pic_id ELSE {table}.pic_id END,
                    cache_name = CASE WHEN (excluded.cache_name != '') > ({table}.cache_name != '')
                                    OR ((excluded.cache_name != '') = ({table}.cache_name != '') AND excluded.checked > {table}.checked)
                                  THEN excluded.cache_name ELSE {table}.cache_name END,
                    checked = max({table}.checked, excluded.checked)"))?
                .execute(params![from, to])?;
            self.tx.prepare_cached(&format!("DELETE FROM {table} WHERE jid = ?1"))?.execute([&from])?;
        }
        self.tx.prepare_cached(
            "INSERT INTO contact_ephemeral (jid, duration, changed_at)
             SELECT ?2, duration, changed_at FROM contact_ephemeral WHERE jid = ?1
             ON CONFLICT(jid) DO UPDATE SET duration = excluded.duration, changed_at = excluded.changed_at
             WHERE excluded.changed_at > contact_ephemeral.changed_at",
        )?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM contact_ephemeral WHERE jid = ?1")?.execute([&from])?;
        self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, push_name, full_name, first_name, about)
                 SELECT ?2, push_name, full_name, first_name, about FROM contacts WHERE jid = ?1
                 ON CONFLICT(jid) DO UPDATE SET
                    push_name = coalesce(nullif(contacts.push_name, ''), nullif(excluded.push_name, '')),
                    full_name = coalesce(nullif(contacts.full_name, ''), nullif(excluded.full_name, '')),
                    first_name = coalesce(nullif(contacts.first_name, ''), nullif(excluded.first_name, '')),
                    about = coalesce(nullif(contacts.about, ''), nullif(excluded.about, ''))",
            )?
            .execute(params![from, to])?;
        for field in ["full_name", "first_name", "about"] {
            self.tx.prepare_cached(&format!("UPDATE contacts SET {field} = (SELECT {field} FROM contacts WHERE jid = ?1)
                WHERE jid = ?2 AND coalesce((SELECT timestamp FROM app_state_versions WHERE chat = ?1 AND field = ?3 AND target = ''), -1)
                    > coalesce((SELECT timestamp FROM app_state_versions WHERE chat = ?2 AND field = ?3 AND target = ''), -1)"))?
                .execute(params![from, to, field])?;
        }
        self.tx.prepare_cached("DELETE FROM contacts WHERE jid = ?1")?.execute([&from])?;
        self.tx.prepare_cached("INSERT INTO app_state_versions SELECT ?2, field, target, timestamp FROM app_state_versions WHERE chat = ?1
            ON CONFLICT(chat, field, target) DO UPDATE SET timestamp = max(app_state_versions.timestamp, excluded.timestamp)")?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM app_state_versions WHERE chat = ?1")?.execute([&from])?;
        self.tx.prepare_cached("UPDATE read_receipt_items SET sender = ?2 WHERE sender = ?1")?.execute(params![from, to])?;
        self.tx.prepare_cached("UPDATE OR IGNORE blocked SET jid = ?2 WHERE jid = ?1")?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM blocked WHERE jid = ?1")?.execute([&from])?;
        self.tx.prepare_cached("UPDATE OR IGNORE status_mutes SET jid = ?2 WHERE jid = ?1")?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM status_mutes WHERE jid = ?1")?.execute([&from])?;
        self.tx.prepare_cached(
            "INSERT INTO business_names (jid, name, verified, ts)
             SELECT ?2, name, verified, ts FROM business_names WHERE jid = ?1
             ON CONFLICT(jid) DO UPDATE SET
                name = coalesce(nullif(business_names.name, ''), excluded.name),
                -- SY S3: the newer lookup decides, so a revoked badge stays revoked.
                verified = CASE WHEN excluded.ts > business_names.ts THEN excluded.verified ELSE business_names.verified END,
                ts = max(business_names.ts, excluded.ts)",
        )?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM business_names WHERE jid = ?1")?.execute([&from])?;
        self.tx.execute(
            "INSERT INTO business_checks (jid, checked_at)
             SELECT ?2, checked_at FROM business_checks WHERE jid = ?1
             ON CONFLICT(jid) DO UPDATE SET checked_at = max(business_checks.checked_at, excluded.checked_at)",
            params![&from, &to],
        )?;
        self.tx.prepare_cached("DELETE FROM business_checks WHERE jid = ?1")?.execute([&from])?;
        self.tx.prepare_cached("DELETE FROM business_misses WHERE jid IN (?1, ?2)")?.execute(params![&from, &to])?;
        // A lookup made under the privacy id may not have reached the
        // business behind it: unless the badge is already known, the merged
        // chat is looked up again.
        self.tx.execute(
            "DELETE FROM business_checks WHERE jid = ?1
               AND ?1 NOT IN (SELECT jid FROM business_names WHERE verified = 1)",
            [&to],
        )?;
        Ok(had_chat)
    }
}

/// A file of a scheduled message (its bytes are stored apart).
#[derive(Debug, Clone, Default, serde::Serialize, serde::Deserialize)]
pub struct ScheduledFile {
    pub kind: i64,
    pub file_name: String,
    pub mime: String,
    pub width: u32,
    pub height: u32,
    pub duration_secs: u32,
    pub caption: String,
}

/// A message to send later.
#[derive(Debug, Clone, Default)]
pub struct Scheduled {
    pub sid: i64,
    pub chat: String,
    pub at: i64,
    pub text: String,
    pub reply_to: Option<String>,
    /// (text as typed, JID)
    pub mentions: Vec<(String, String)>,
    /// (details, bytes, thumbnail)
    pub files: Vec<(ScheduledFile, Vec<u8>, Vec<u8>)>,
}

/// A queued message as listed: (id, when, text, first file's kind or -1,
/// number of files).
pub type ScheduledRow = (i64, i64, String, i64, i64);

/// Read-only view for the UI. Cheap to open; open several.
pub struct Reader {
    conn: Connection,
}

/// One person's reaction; `message` is the one (of those asked) showing it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Reactor {
    pub sender: String,
    pub emoji: String,
    pub me: bool,
    pub message: String,
}

/// The message that shows what was given to an album as a whole: its first
/// photo or video still there.
const ALBUM_LEAD: &str = "SELECT id FROM messages WHERE chat = ?1 AND album = ?2 AND revoked != 1 \
     AND (expires_at IS NULL OR expires_at > unixepoch()) ORDER BY ts, seq LIMIT 1";

/// The messages something done to `target` is about: itself, or, when it
/// names an album's header (which has no bubble or row), the album's photos
/// and videos, first to last.
fn named_messages(conn: &Connection, chat: &str, target: &str) -> Result<Vec<String>> {
    let stored = conn
        .prepare_cached("SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2")?
        .exists(params![chat, target])?;
    if !stored {
        let members: Vec<String> = conn
            .prepare_cached("SELECT id FROM messages WHERE chat = ?1 AND album = ?2 AND revoked != 1 ORDER BY ts, seq")?
            .query_map(params![chat, target], |r| r.get(0))?
            .collect::<rusqlite::Result<_>>()?;
        if !members.is_empty() {
            return Ok(members);
        }
    }
    Ok(vec![target.to_owned()])
}

/// The message whose bubble shows what was given to `target` as a whole.
fn bubble_of(conn: &Connection, chat: &str, target: &str) -> Result<String> {
    Ok(named_messages(conn, chat, target)?.swap_remove(0))
}

/// Whether `id` shows reactions given to its album as a whole.
fn album_reacted_on(conn: &Connection, chat: &str, id: &str, album: &str) -> Result<bool> {
    // Few albums have any: the album's first photo is looked up only then.
    if !conn
        .prepare_cached("SELECT 1 FROM reactions WHERE chat = ?1 AND msg_id = ?2 AND emoji <> '' LIMIT 1")?
        .exists(params![chat, album])?
    {
        return Ok(false);
    }
    let lead: Option<String> =
        conn.prepare_cached(ALBUM_LEAD)?.query_row(params![chat, album], |r| r.get(0)).optional()?;
    Ok(lead.as_deref() == Some(id))
}

/// The album a message belongs to (its header's id).
fn album_of(conn: &Connection, chat: &str, id: &str) -> Result<Option<String>> {
    Ok(conn
        .prepare_cached("SELECT album FROM messages WHERE chat = ?1 AND id = ?2")?
        .query_row(params![chat, id], |r| r.get(0))
        .optional()?
        .flatten())
}

const MESSAGE_COLUMNS: &str = concat!("m.seq, m.chat, m.id, m.sender, ", display_name!("c", "m.sender"), ", \
     m.from_me, m.ts, m.kind, m.text, m.status, m.edited, m.forwarded, m.reply_id, \
     coalesce(q.sender, m.reply_sender), ", display_name!("rc", "coalesce(q.sender, m.reply_sender)"), ", \
     coalesce(q.from_me, coalesce(m.reply_sender, '') IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))), \
     coalesce(q.kind, m.reply_kind), CASE WHEN q.expires_at <= unixepoch() OR q.kind = 12 THEN NULL \
                                        WHEN q.seq IS NULL THEN m.reply_text ELSE q.text END, \
     CASE WHEN m.kind IN (0, 1, 2, 3, 4, 5, 6, 7, 8, 9) THEN m.raw END, m.played, m.album, m.starred, m.revoked = 2, \
     CASE WHEN m.revoked = 2 THEN coalesce(", display_name!("rv", "m.revoked_by"), ", m.revoked_by) END, m.expires_at,      EXISTS(SELECT 1 FROM media_unavailable mu WHERE mu.chat = m.chat AND mu.id = m.id), \
     coalesce(nullif(c.full_name, ''), nullif(c.first_name, '')) IS NOT NULL, m.kept_expiry IS NOT NULL, \
     CASE WHEN m.kind = 12 THEN (SELECT v.cache_name FROM own_view_once v WHERE v.chat = m.chat AND v.id = m.id) END");

/// The quoted original (`q`) when stored, so a quote shows its edits and
/// deletion; else the reply's snapshot.
const MESSAGE_FROM: &str = "FROM messages m LEFT JOIN contacts c ON c.jid = m.sender \
     LEFT JOIN messages q ON q.chat = m.chat AND q.id = m.reply_id \
     LEFT JOIN contacts rc ON rc.jid = coalesce(q.sender, m.reply_sender) \
     LEFT JOIN contacts rv ON rv.jid = m.revoked_by";

fn message_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<MessageRow> {
    let reply_id: Option<String> = r.get(12)?;
    let (preview, buttons) = {
        let kind: i64 = r.get(7)?;
        let raw: Option<Vec<u8>> = r.get(18)?;
        match raw.filter(|_| kind == content::kind::TEXT) {
            Some(raw) => content::text_extras(&raw),
            None => (None, Vec::new()),
        }
    };
    Ok(MessageRow {
        seq: r.get(0)?,
        chat: r.get(1)?,
        id: r.get(2)?,
        sender: r.get(3)?,
        sender_name: r.get(4)?,
        sender_saved: r.get(26)?,
        from_me: r.get(5)?,
        ts: r.get(6)?,
        expires_at: r.get(24)?,
        kept: r.get(27)?,
        kind: r.get(7)?,
        text: r.get(8)?,
        status: r.get(9)?,
        edited: r.get(10)?,
        forwarded: r.get(11)?,
        forward: {
            let forwarded: bool = r.get(11)?;
            let raw: Option<Vec<u8>> = if forwarded { r.get(18)? } else { None };
            raw.map(|raw| content::forward_info(&raw)).unwrap_or_default()
        },
        reply: match reply_id {
            Some(id) => Some(ReplyPreview {
                id,
                sender: r.get(13)?,
                sender_name: r.get(14)?,
                from_me: r.get(15)?,
                kind: r.get(16)?,
                text: r.get(17)?,
            }),
            None => None,
        },
        reactions: Vec::new(),
        media: {
            let raw: Option<Vec<u8>> = r.get(18)?;
            let (chat, id): (String, String) = (r.get(1)?, r.get(2)?);
            raw.and_then(|raw| crate::media::meta(&raw, &chat, &id))
        },
        card: {
            let kind: i64 = r.get(7)?;
            let raw: Option<Vec<u8>> = r.get(18)?;
            raw.filter(|_| kind == content::kind::LOCATION || kind == content::kind::CONTACT)
                .and_then(|raw| content::card(&raw))
        },
        preview,
        buttons,
        sound: {
            let kind: i64 = r.get(7)?;
            let raw: Option<Vec<u8>> = r.get(18)?;
            let (chat, id): (String, String) = (r.get(1)?, r.get(2)?);
            raw.filter(|_| kind == content::kind::STICKER)
                .and_then(|raw| content::sticker_audio_raw(&raw))
                .and_then(|audio| crate::media::meta(&audio, &chat, &format!("{id}#audio")))
        },
        poll: {
            let kind: i64 = r.get(7)?;
            let raw: Option<Vec<u8>> = r.get(18)?;
            raw.filter(|_| kind == content::kind::POLL).and_then(|raw| content::poll(&raw))
        },
        played: r.get(19)?,
        album: r.get(20)?,
        starred: r.get(21)?,
        deleted: r.get(22)?,
        revoked_by: r.get(23)?,
        media_unavailable: r.get(25)?,
        own_view_once: r.get(28)?,
        status_text_style: if r.get::<_, String>(1)? == STATUS_CHAT && r.get::<_, i64>(7)? == content::kind::TEXT {
            r.get::<_, Option<Vec<u8>>>(18)?.as_deref().map(content::status_text_style).unwrap_or_default()
        } else {
            (0, 0, 0)
        },
    })
}

fn message_shared_categories(kind: i64, text: Option<&str>, raw: Option<&[u8]>) -> Vec<i64> {
    let mut cats = Vec::with_capacity(2);
    match kind {
        content::kind::IMAGE if raw.is_some() => cats.push(shared_category::PHOTOS),
        content::kind::VIDEO if raw.is_some() => {
            let is_gif = raw
                .and_then(|bytes| crate::media::meta(bytes, "", ""))
                .is_some_and(|m| m.gif);
            cats.push(if is_gif { shared_category::GIFS } else { shared_category::VIDEOS });
        }
        content::kind::DOCUMENT => cats.push(shared_category::FILES),
        content::kind::AUDIO => cats.push(shared_category::AUDIO),
        content::kind::VOICE => cats.push(shared_category::VOICE),
        content::kind::POLL => cats.push(shared_category::POLLS),
        _ => {}
    }
    if content::contains_link(text) {
        cats.push(shared_category::LINKS);
    }
    cats
}

fn sync_shared_media_row(conn: &Connection, chat: &str, msg_id: &str) -> Result<()> {
    conn.prepare_cached("DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id = ?2")?
        .execute(params![chat, msg_id])?;
    let row: Option<(i64, i64, i64, Option<String>, Option<Vec<u8>>, i64)> = conn
        .prepare_cached(
            "SELECT seq, ts, kind, text, raw, revoked FROM messages WHERE chat = ?1 AND id = ?2 AND stub = 0",
        )?
        .query_row(params![chat, msg_id], |r| {
            Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?, r.get(5)?))
        })
        .optional()?;
    if let Some((seq, ts, kind, text, raw, revoked)) = row
        && revoked == 0
    {
        let mut ins = conn.prepare_cached(
            "INSERT INTO shared_media_index (chat, category, ts, seq, msg_id)
             VALUES (?1, ?2, ?3, ?4, ?5)",
        )?;
        for category in message_shared_categories(kind, text.as_deref(), raw.as_deref()) {
            ins.execute(params![chat, category, ts, seq, msg_id])?;
        }
    }
    Ok(())
}

fn rebuild_shared_media_index(conn: &Connection) -> Result<()> {
    conn.execute_batch("DELETE FROM shared_media_index; DELETE FROM shared_media_counts;")?;
    let mut stmt = conn.prepare(
        "SELECT chat, id, seq, ts, kind, text, raw FROM messages WHERE revoked = 0 AND stub = 0",
    )?;
    let mut ins = conn.prepare(
        "INSERT INTO shared_media_index (chat, category, ts, seq, msg_id)
         VALUES (?1, ?2, ?3, ?4, ?5)",
    )?;
    let rows = stmt.query_map([], |r| {
        Ok((
            r.get::<_, String>(0)?,
            r.get::<_, String>(1)?,
            r.get::<_, i64>(2)?,
            r.get::<_, i64>(3)?,
            r.get::<_, i64>(4)?,
            r.get::<_, Option<String>>(5)?,
            r.get::<_, Option<Vec<u8>>>(6)?,
        ))
    })?;
    for row in rows {
        let (chat, id, seq, ts, kind, text, raw) = row?;
        for category in message_shared_categories(kind, text.as_deref(), raw.as_deref()) {
            ins.execute(params![chat, category, ts, seq, id])?;
        }
    }
    Ok(())
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SharedMediaMonth {
    pub year: i32,
    pub month: u32,
    pub count: i64,
    pub anchor_ts: i64,
    pub anchor_seq: i64,
}

fn media_to_keep(conn: &Connection) -> Result<std::collections::HashSet<String>> {
    let mut keep = std::collections::HashSet::new();
    let mut stmt = conn.prepare_cached(
        "SELECT chat, id, raw FROM messages WHERE (revoked = 2 OR status IN (?1, ?2)) AND raw IS NOT NULL",
    )?;
    let rows = stmt.query_map(params![status::PENDING, status::FAILED], |r| {
        Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?))
    })?;
    for row in rows {
        let (chat, id, raw) = row?;
        if let Some(meta) = crate::media::meta(&raw, &chat, &id) {
            keep.insert(meta.cache_name);
        }
    }
    // Favorites, and our view-once files: the only copy there is.
    let mut stmt = conn.prepare_cached("SELECT hash FROM favorite_stickers UNION SELECT cache_name FROM own_view_once")?;
    for hash in stmt.query_map([], |r| r.get::<_, String>(0))? {
        keep.insert(hash?);
    }
    Ok(keep)
}

fn media_cache_categories(
    conn: &Connection,
) -> Result<std::collections::HashMap<String, crate::media::StorageCategory>> {
    let mut map = std::collections::HashMap::new();
    let mut stmt = conn.prepare_cached(
        "SELECT chat, id, kind, raw FROM messages WHERE kind IN (?1, ?2, ?3, ?4, ?5, ?6) AND raw IS NOT NULL",
    )?;
    let rows = stmt.query_map(
        params![
            content::kind::IMAGE,
            content::kind::VIDEO,
            content::kind::VOICE,
            content::kind::AUDIO,
            content::kind::DOCUMENT,
            content::kind::STICKER,
        ],
        |r| {
            Ok((
                r.get::<_, String>(0)?,
                r.get::<_, String>(1)?,
                r.get::<_, i64>(2)?,
                r.get::<_, Vec<u8>>(3)?,
            ))
        },
    )?;
    for row in rows {
        let (chat, id, kind, raw) = row?;
        if let Some(cat) = crate::media::StorageCategory::from_content_kind(kind) {
            if let Some(meta) = crate::media::meta(&raw, &chat, &id) {
                map.entry(meta.cache_name).or_insert(cat);
            }
        }
    }
    let mut stmt = conn.prepare_cached("SELECT chat, id, raw FROM own_view_once")?;
    let rows = stmt.query_map([], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?)))?;
    for row in rows {
        let (chat, id, raw) = row?;
        if let Some(meta) = crate::media::meta(&raw, &chat, &id)
            && let Some(cat) = crate::media::StorageCategory::from_content_kind(meta.kind)
        {
            map.entry(meta.cache_name).or_insert(cat);
        }
    }
    Ok(map)
}

fn clear_protected_message(conn: &Connection, chat: &str, id: &str) -> Result<()> {
    conn.execute("UPDATE messages SET kind = ?3, text = NULL, raw = NULL, reply_text = NULL,
                      reply_id = NULL, reply_sender = NULL, reply_kind = 0, album = NULL, starred = 0
                  WHERE chat = ?1 AND id = ?2", params![chat, id, content::kind::VIEW_ONCE])?;
    conn.execute("UPDATE messages SET reply_text = NULL, reply_kind = ?3
                  WHERE chat = ?1 AND reply_id = ?2", params![chat, id, content::kind::VIEW_ONCE])?;
    conn.execute("DELETE FROM edit_history WHERE chat = ?1 AND id = ?2", params![chat, id])?;
    conn.execute("DELETE FROM shared_media_index WHERE chat = ?1 AND msg_id = ?2", params![chat, id])?;
    Ok(())
}

fn scrub_legacy_messages(conn: &Connection) -> Result<()> {
    use whatsapp_rust::waproto::{protobuf::Message as _, whatsapp as wa};
    use std::borrow::Cow;

    let mut after = i64::MIN;
    let mut stmt = conn.prepare("SELECT seq, chat, id, kind, raw FROM messages
                                WHERE seq > ?1 AND (raw IS NOT NULL OR kind = ?2) ORDER BY seq LIMIT 128")?;
    loop {
        let rows = stmt.query_map(params![after, content::kind::VIEW_ONCE], |r| {
            Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?, r.get::<_, String>(2)?,
                r.get::<_, i64>(3)?, r.get::<_, Option<Vec<u8>>>(4)?))
        })?.collect::<rusqlite::Result<Vec<_>>>()?;
        if rows.is_empty() { return Ok(()); }
        for (seq, chat, id, kind, raw) in rows {
            after = seq;
            let message = raw.as_deref().and_then(|raw| wa::Message::decode_from_slice(raw).ok());
            if kind == content::kind::VIEW_ONCE || message.as_ref().is_some_and(crate::privacy::phone_only) {
                if let Some(meta) = message.as_ref().and_then(|m| crate::media::meta_for_message(m, &chat, &id)) {
                    conn.execute("INSERT OR IGNORE INTO protected_cache_cleanup VALUES (?1)", [meta.cache_name])?;
                }
                clear_protected_message(conn, &chat, &id)?;
            } else if let Some(message) = &message
                && let Cow::Owned(safe) = crate::privacy::scrub_quote(message) {
                conn.execute("UPDATE messages SET raw = ?2, reply_text = NULL WHERE seq = ?1",
                    params![seq, safe.encode_to_vec()])?;
            }
        }
    }
}

impl Reader {
    pub fn can_export(&self, chat: &str, id: &str) -> Result<bool> {
        Ok(self.conn.query_row("SELECT EXISTS(SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2
            AND kind != 12 AND expires_at IS NULL AND revoked = 0)", params![chat, id], |r| r.get(0))?)
    }

    pub fn media_to_keep(&self) -> Result<std::collections::HashSet<String>> {
        media_to_keep(&self.conn)
    }

    pub fn media_cache_categories(
        &self,
    ) -> Result<std::collections::HashMap<String, crate::media::StorageCategory>> {
        media_cache_categories(&self.conn)
    }

    /// A chat's queued messages, soonest first.
    pub fn scheduled(&self, chat: &str) -> Result<Vec<ScheduledRow>> {
        let mut stmt = self
            .conn
            .prepare_cached("SELECT sid, at, text, files FROM scheduled WHERE chat = ?1 ORDER BY at, sid")?;
        let rows = stmt.query_map([chat], |r| {
            let files: String = r.get(3)?;
            let metas: Vec<ScheduledFile> = serde_json::from_str(&files).unwrap_or_default();
            Ok((
                r.get(0)?,
                r.get(1)?,
                r.get(2)?,
                metas.first().map_or(-1, |m| m.kind),
                metas.len() as i64,
            ))
        })?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// A message's earlier texts, oldest first: (when replaced, text).
    /// A stored message's protobuf.
    pub fn message_raw(&self, chat: &str, id: &str) -> Result<Option<Vec<u8>>> {
        Ok(self
            .conn
            .query_row("SELECT raw FROM messages WHERE chat = ?1 AND id = ?2 AND kind != ?3
                        AND (expires_at IS NULL OR expires_at > unixepoch())", params![chat, id, content::kind::VIEW_ONCE], |r| r.get(0))
            .optional()?
            .flatten())
    }

    pub fn edit_history(&self, chat: &str, id: &str) -> Result<Vec<(i64, String)>> {
        let mut stmt = self
            .conn
            .prepare_cached("SELECT e.ts, e.text FROM edit_history e JOIN messages m ON m.chat = e.chat AND m.id = e.id
                WHERE e.chat = ?1 AND e.id = ?2 AND m.kind != 12 AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
                ORDER BY e.ts, e.rowid")?;
        let rows = stmt.query_map(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// The message @mentions us or replies to one of ours (a mention
    /// sound plays for it).
    pub fn mentions_me(&self, chat: &str, id: &str) -> Result<bool> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let replied: bool = self
            .conn
            .prepare_cached(
                "SELECT coalesce(q.from_me, 0) FROM messages m
                 JOIN messages q ON q.chat = m.chat AND q.id = m.reply_id
                 WHERE m.chat = ?1 AND m.id = ?2",
            )?
            .query_row(params![chat, id], |r| r.get(0))
            .optional()?
            .unwrap_or(false);
        if replied {
            return Ok(true);
        }
        let raw: Option<Vec<u8>> = self
            .conn
            .prepare_cached("SELECT raw FROM messages WHERE chat = ?1 AND id = ?2")?
            .query_row(params![chat, id], |r| r.get(0))
            .optional()?
            .flatten();
        let Some(message) = raw.and_then(|raw| whatsapp_rust::waproto::whatsapp::Message::decode_from_slice(&raw).ok()) else {
            return Ok(false);
        };
        let mentioned = content::mentioned(&message);
        if mentioned.is_empty() {
            return Ok(false);
        }
        // Our phone number and our LID, by their user part.
        let user = |jid: &str| jid.split(['@', ':']).next().unwrap_or_default().to_owned();
        let mut stmt = self.conn.prepare_cached("SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid')")?;
        let me: Vec<String> = stmt
            .query_map([], |r| r.get::<_, String>(0))?
            .collect::<rusqlite::Result<Vec<_>>>()?
            .iter()
            .map(|jid| user(jid))
            .filter(|u| !u.is_empty())
            .collect();
        Ok(mentioned.iter().any(|jid| me.contains(&user(jid))))
    }

    /// Favorite stickers, newest first: (hash, message protobuf, whether
    /// its file is known to be gone from the server).
    pub fn favorite_stickers(&self) -> Result<Vec<(String, Vec<u8>, bool)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT f.hash, f.raw, u.hash IS NOT NULL FROM favorite_stickers f
             LEFT JOIN unavailable_stickers u ON u.hash = f.hash
             ORDER BY f.ts DESC",
        )?;
        let rows = stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn favorite_sticker(&self, hash: &str) -> Result<Option<Vec<u8>>> {
        Ok(self
            .conn
            .query_row("SELECT raw FROM favorite_stickers WHERE hash = ?1", [hash], |r| r.get(0))
            .optional()?)
    }

    /// Shared category counts:
    /// `[photos, videos, gifs, files, links, audio, voice, polls]`.
    pub fn shared_category_counts(&self, chat: &str) -> Result<[i64; shared_category::COUNT]> {
        let mut out = [0i64; shared_category::COUNT];
        let mut stmt = self.conn.prepare_cached(
            "SELECT category, count FROM shared_media_counts WHERE chat = ?1
             UNION ALL
             SELECT s.category, -count(*)
               FROM messages m INDEXED BY messages_expiry
               CROSS JOIN shared_media_index s ON s.chat = m.chat AND s.msg_id = m.id
               WHERE m.expires_at <= unixepoch() AND m.chat = ?1 GROUP BY s.category",
        )?;
        let rows = stmt.query_map([chat], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, i64>(1)?)))?;
        for row in rows {
            let (cat, count) = row?;
            if let Ok(idx) = usize::try_from(cat)
                && idx < shared_category::COUNT
            {
                out[idx] += count;
            }
        }
        Ok(out)
    }

    /// Legacy 4-bucket shared counts: `[photos+videos+gifs, files+audio, links, voice]`.
    pub fn shared_counts(&self, chat: &str) -> Result<[i64; 4]> {
        let c = self.shared_category_counts(chat)?;
        Ok([
            c[shared_category::PHOTOS as usize]
                + c[shared_category::VIDEOS as usize]
                + c[shared_category::GIFS as usize],
            c[shared_category::FILES as usize] + c[shared_category::AUDIO as usize],
            c[shared_category::LINKS as usize],
            c[shared_category::VOICE as usize],
        ])
    }

    /// Keyset-cursor paged items of a shared category or a combined view.
    /// When `newest_first` is true, returns `(ts, seq) < cursor` ordered newest-first;
    /// when false, returns `(ts, seq) > cursor` ordered oldest-first.
    pub fn shared_media_page(
        &self,
        chat: &str,
        category: i64,
        cursor: Option<Anchor>,
        limit: i64,
        newest_first: bool,
        query: Option<&str>,
    ) -> Result<SharedMediaPage> {
        let limit = limit.clamp(1, 500);
        let buckets = shared_category::buckets(category);
        if buckets.len() > 1 {
            let mut rows = Vec::new();
            let mut has_more = false;
            for bucket in buckets {
                let page = self.shared_media_page(chat, bucket, cursor, limit, newest_first, query)?;
                has_more |= page.has_more;
                rows.extend(page.items);
            }
            rows.sort_unstable_by_key(|entry| (entry.ts, entry.seq));
            if newest_first {
                rows.reverse();
            }
            has_more |= rows.len() > limit as usize;
            rows.truncate(limit as usize);
            let (next_ts, next_seq) = rows.last().map(|e| (e.ts, e.seq)).unwrap_or_default();
            return Ok(SharedMediaPage { items: rows, has_more, next_ts, next_seq });
        }
        let q = query.map(str::trim).filter(|s| !s.is_empty());
        let like = q.map(|s| format!("%{}%", s.replace('\\', "\\\\").replace('%', "\\%").replace('_', "\\_")));
        let mut items = Vec::new();
        let (cmp, order) = if newest_first {
            ("(s.ts, s.seq) < (?3, ?4)", "DESC")
        } else {
            ("(s.ts, s.seq) > (?3, ?4)", "ASC")
        };
        let eligible = "s.seq NOT IN (SELECT seq FROM messages WHERE expires_at <= unixepoch())";
        let search = if matches!(category, shared_category::FILES | shared_category::AUDIO) {
            "coalesce(m.text, '') LIKE {param} ESCAPE '\\'
             OR shared_filename(m.raw) LIKE {param} ESCAPE '\\'"
        } else {
            "coalesce(m.text, '') LIKE {param} ESCAPE '\\'"
        };
        let query_sql = match (&like, cursor) {
            (Some(_), Some(_)) => format!(
                "SELECT s.msg_id, s.category, s.ts, s.seq
                 FROM shared_media_index s
                 JOIN messages m ON m.chat = s.chat AND m.id = s.msg_id
                 WHERE s.chat = ?1 AND s.category = ?2 AND {cmp}
                   AND {eligible} AND ({})
                 ORDER BY s.ts {order}, s.seq {order} LIMIT ?5",
                search.replace("{param}", "?6")
            ),
            (Some(_), None) => format!(
                "SELECT s.msg_id, s.category, s.ts, s.seq
                 FROM shared_media_index s
                 JOIN messages m ON m.chat = s.chat AND m.id = s.msg_id
                 WHERE s.chat = ?1 AND s.category = ?2
                   AND {eligible} AND ({})
                 ORDER BY s.ts {order}, s.seq {order} LIMIT ?3",
                search.replace("{param}", "?4")
            ),
            (None, Some(_)) => format!(
                "SELECT s.msg_id, s.category, s.ts, s.seq
                 FROM shared_media_index s
                 WHERE s.chat = ?1 AND s.category = ?2 AND {cmp} AND {eligible}
                 ORDER BY s.ts {order}, s.seq {order} LIMIT ?5"
            ),
            (None, None) => format!(
                "SELECT s.msg_id, s.category, s.ts, s.seq
                 FROM shared_media_index s
                 WHERE s.chat = ?1 AND s.category = ?2 AND {eligible}
                 ORDER BY s.ts {order}, s.seq {order} LIMIT ?3"
            ),
        };
        let mut stmt = self.conn.prepare_cached(&query_sql)?;
        let map_row = |r: &rusqlite::Row<'_>| {
            Ok(SharedMediaEntry {
                id: r.get(0)?,
                category: r.get(1)?,
                ts: r.get(2)?,
                seq: r.get(3)?,
            })
        };
        let rows: Vec<SharedMediaEntry> = match (&like, cursor) {
            (Some(pattern), Some(a)) => stmt
                .query_map(params![chat, category, a.ts, a.seq, limit + 1, pattern], map_row)?
                .collect::<rusqlite::Result<_>>()?,
            (Some(pattern), None) => stmt
                .query_map(params![chat, category, limit + 1, pattern], map_row)?
                .collect::<rusqlite::Result<_>>()?,
            (None, Some(a)) => stmt
                .query_map(params![chat, category, a.ts, a.seq, limit + 1], map_row)?
                .collect::<rusqlite::Result<_>>()?,
            (None, None) => stmt
                .query_map(params![chat, category, limit + 1], map_row)?
                .collect::<rusqlite::Result<_>>()?,
        };
        let has_more = rows.len() as i64 > limit;
        for row in rows.into_iter().take(limit as usize) {
            items.push(row);
        }
        let (next_ts, next_seq) = items.last().map(|e| (e.ts, e.seq)).unwrap_or((0, 0));
        Ok(SharedMediaPage { items, has_more, next_ts, next_seq })
    }

    /// Fetch gallery data without loading replies, reactions, votes or cards.
    pub fn shared_media_rows(&self, chat: &str, category: i64, ids: &[String]) -> Result<Vec<SharedMediaRow>> {
        let buckets = shared_category::buckets(category);
        let a = buckets[0];
        let b = *buckets.get(1).unwrap_or(&a);
        let c = *buckets.get(2).unwrap_or(&a);
        let mut stmt = self.conn.prepare_cached(
            concat!("SELECT m.id, m.ts, m.seq, m.kind, m.from_me, m.sender,
                    ", display_name!("c", "m.sender"), ", m.text, m.raw,
                    (m.kind != ?6 AND m.expires_at IS NULL AND m.revoked = 0),
                    EXISTS(SELECT 1 FROM media_unavailable u WHERE u.chat = m.chat AND u.id = m.id)
             FROM messages m LEFT JOIN contacts c ON c.jid = m.sender
             WHERE m.chat = ?1 AND m.id = ?2
               AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
               AND EXISTS (SELECT 1 FROM shared_media_index s
                           WHERE s.chat = m.chat AND s.msg_id = m.id AND s.category IN (?3, ?4, ?5))"),
        )?;
        let mut rows = Vec::with_capacity(ids.len());
        for id in ids {
            if let Some(row) = stmt.query_row(params![chat, id, a, b, c, content::kind::VIEW_ONCE], |r| {
                Ok(SharedMediaRow {
                    id: r.get(0)?,
                    anchor: Anchor { ts: r.get(1)?, seq: r.get(2)? },
                    kind: r.get(3)?,
                    from_me: r.get(4)?,
                    sender: r.get(5)?,
                    sender_name: r.get(6)?,
                    text: r.get(7)?,
                    raw: r.get(8)?,
                    can_export: r.get(9)?,
                    media_unavailable: r.get(10)?,
                })
            }).optional()? {
                rows.push(row);
            }
        }
        Ok(rows)
    }

    /// Tests indexed media membership for UTC intervals supplied by the UI.
    /// Local days may be 23 or 25 hours and are kept separate from SQL's month summaries.
    pub fn shared_media_days(&self, chat: &str, category: i64, bounds: &[i64], query: &str) -> Result<Vec<u8>> {
        bounds.chunks_exact(2).map(|day| {
            let (start, end) = (day[0], day[1]);
            if start >= end {
                return Ok(0);
            }
            let page = self.shared_media_page(
                chat, category, Some(Anchor { ts: end, seq: 0 }), 1, true, Some(query),
            )?;
            Ok(u8::from(page.items.first().is_some_and(|item| item.ts >= start)))
        }).collect()
    }

    /// Chronological Year/Month summary buckets for jump-to-date in `category` (newest month first).
    pub fn shared_media_months(&self, chat: &str, category: i64) -> Result<Vec<SharedMediaMonth>> {
        let buckets = shared_category::buckets(category);
        let first = buckets[0];
        let mut stmt = self.conn.prepare_cached(
            "WITH dated AS (
                SELECT cast(strftime('%Y', ts, 'unixepoch') AS INTEGER) AS year,
                       cast(strftime('%m', ts, 'unixepoch') AS INTEGER) AS month, ts, seq
                FROM shared_media_index WHERE chat = ?1 AND category IN (?2, ?3, ?4)
                  AND seq NOT IN (SELECT seq FROM messages WHERE expires_at <= unixepoch())
             ), ranked AS (
                SELECT year, month, ts, seq,
                       count(*) OVER (PARTITION BY year, month) AS total,
                       row_number() OVER (PARTITION BY year, month ORDER BY ts DESC, seq DESC) AS rank
                FROM dated WHERE year IS NOT NULL AND month IS NOT NULL
             )
             SELECT year, month, total, ts, seq FROM ranked WHERE rank = 1
             ORDER BY year DESC, month DESC",
        )?;
        let rows = stmt.query_map(params![chat, first, *buckets.get(1).unwrap_or(&first), *buckets.get(2).unwrap_or(&first)], |r| {
            Ok(SharedMediaMonth {
                year: r.get(0)?,
                month: r.get::<_, i64>(1)?.max(1) as u32,
                count: r.get(2)?,
                anchor_ts: r.get(3)?,
                anchor_seq: r.get(4)?,
            })
        })?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Windowed media message IDs around `center` (oldest first), scoped by `category_mask`
    /// bitmask over `shared_category` bits (0 = default Photos+Videos+GIFs).
    pub fn chat_media_window(
        &self,
        chat: &str,
        category_mask: u32,
        center: Option<Anchor>,
        before: i64,
        after: i64,
    ) -> Result<Vec<String>> {
        let category = if category_mask == 0 {
            Some(shared_category::MEDIA)
        } else if category_mask.is_power_of_two() {
            Some(i64::from(category_mask.trailing_zeros()))
                .filter(|&category| category < shared_category::COUNT as i64)
        } else {
            None
        };
        if let Some(category) = category {
            let page = |cursor, limit, newest_first| {
                self.shared_media_page(chat, category, cursor, limit, newest_first, None)
            };
            let (cut, limit) = match center {
                Some(a) => (Some(Anchor { ts: a.ts, seq: a.seq.saturating_add(1) }), before.clamp(0, 499) + 1),
                None => (None, before.saturating_add(after).saturating_add(1)),
            };
            let mut ids: Vec<String> = page(cut, limit, true)?.items.into_iter().rev().map(|row| row.id).collect();
            if center.is_some() && after > 0 {
                ids.extend(page(center, after, false)?.items.into_iter().map(|row| row.id));
            }
            return Ok(ids);
        }
        let mask = if category_mask == 0 {
            (1u32 << shared_category::PHOTOS)
                | (1u32 << shared_category::VIDEOS)
                | (1u32 << shared_category::GIFS)
        } else {
            category_mask
        };
        let mut cats = Vec::new();
        for bit in 0..shared_category::COUNT {
            if (mask & (1u32 << bit)) != 0 {
                cats.push(bit as i64);
            }
        }
        if cats.is_empty() {
            return Ok(Vec::new());
        }
        let placeholders = cats.iter().map(|c| c.to_string()).collect::<Vec<_>>().join(",");
        match center {
            None => {
                let total = (before + after + 1).clamp(1, 1000);
                let mut stmt = self.conn.prepare(&format!(
                    "SELECT DISTINCT msg_id FROM shared_media_index
                     WHERE chat = ?1 AND category IN ({placeholders})
                       AND seq NOT IN (SELECT seq FROM messages WHERE expires_at <= unixepoch())
                     ORDER BY ts DESC, seq DESC LIMIT ?2"
                ))?;
                let mut rows: Vec<String> = stmt
                    .query_map(params![chat, total], |r| r.get(0))?
                    .collect::<rusqlite::Result<_>>()?;
                rows.reverse();
                Ok(rows)
            }
            Some(a) => {
                let before = before.clamp(0, 500);
                let after = after.clamp(0, 500);
                let mut prev: Vec<String> = self
                    .conn
                    .prepare(&format!(
                        "SELECT DISTINCT msg_id FROM shared_media_index
                         WHERE chat = ?1 AND category IN ({placeholders})
                           AND (ts, seq) <= (?2, ?3)
                           AND seq NOT IN (SELECT seq FROM messages WHERE expires_at <= unixepoch())
                         ORDER BY ts DESC, seq DESC LIMIT ?4"
                    ))?
                    .query_map(params![chat, a.ts, a.seq, before + 1], |r| r.get(0))?
                    .collect::<rusqlite::Result<_>>()?;
                prev.reverse();
                let next: Vec<String> = self
                    .conn
                    .prepare(&format!(
                        "SELECT DISTINCT msg_id FROM shared_media_index
                         WHERE chat = ?1 AND category IN ({placeholders})
                           AND (ts, seq) > (?2, ?3)
                           AND seq NOT IN (SELECT seq FROM messages WHERE expires_at <= unixepoch())
                         ORDER BY ts ASC, seq ASC LIMIT ?4"
                    ))?
                    .query_map(params![chat, a.ts, a.seq, after], |r| r.get(0))?
                    .collect::<rusqlite::Result<_>>()?;
                prev.extend(next);
                Ok(prev)
            }
        }
    }

    /// Groups we are in that `jid` is in too (as last fetched).
    /// Communities and their linked groups (see `communities_rows`).
    pub fn communities(&self) -> Result<Vec<CommunityRow>> {
        communities_rows(&self.conn)
    }

    pub fn meta(&self, key: &str) -> Result<Option<String>> {
        Ok(self.conn.query_row("SELECT value FROM meta WHERE key = ?1", [key], |r| r.get(0)).optional()?)
    }

    /// One chat's privacy overrides (`chat_privacy::*` bits, 0 = none).
    pub fn chat_privacy(&self, chat: &str) -> Result<i64> {
        chat_privacy_of(&self.conn, chat)
    }

    /// The phone's lists in its order: (id, name, color, chats labeled,
    /// list type).
    pub fn labels(&self) -> Result<Vec<(String, String, i64, i64, i64)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT l.id, l.name, l.color, (SELECT count(*) FROM chat_labels c WHERE c.label = l.id), l.kind
             FROM labels l WHERE l.name != '' ORDER BY l.ord, l.id",
        )?;
        let rows = stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// The Favorites list in the phone's order.
    pub fn favorites(&self) -> Result<Vec<String>> {
        favorites_of(&self.conn)
    }

    pub fn label_chats(&self, label: &str) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached("SELECT chat FROM chat_labels WHERE label = ?1")?;
        let rows = stmt.query_map([label], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// The community a group belongs to: (community, its name).
    pub fn community_of(&self, group: &str) -> Result<Option<(String, String)>> {
        community_of_row(&self.conn, group)
    }

    pub fn community_summary(&self, jid: &str) -> Result<Option<CommunitySummary>> {
        community_summary_row(&self.conn, jid)
    }

    pub fn community_badges(&self) -> Result<Vec<(String, String, bool)>> {
        community_badge_rows(&self.conn)
    }

    pub fn common_groups(&self, jid: &str) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT m.jid FROM group_members m JOIN group_info g ON g.jid = m.jid
             LEFT JOIN chats c ON c.id = m.jid
             WHERE m.member = ?1 AND g.my_role >= 0
             ORDER BY coalesce(c.last_ts, 0) DESC",
        )?;
        let rows = stmt.query_map([jid], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Contacts we blocked.
    pub fn blocklist(&self) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached("SELECT jid FROM blocked ORDER BY jid")?;
        let rows = stmt.query_map([], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// A group's settings and our role there, as last fetched.
    pub fn group_state(&self, jid: &str) -> Result<Option<(i64, i64)>> {
        Ok(self
            .conn
            .query_row("SELECT settings, my_role FROM group_info WHERE jid = ?1", [jid], |r| {
                Ok((r.get(0)?, r.get(1)?))
            })
            .optional()?)
    }

    pub fn open(path: &Path, key: &StoreKey) -> Result<Self> {
        let flags = OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = open_keyed(path, key, flags)?;
        conn.create_scalar_function(
            "shared_filename",
            1,
            rusqlite::functions::FunctionFlags::SQLITE_DETERMINISTIC,
            |context| {
                let raw = match context.get_raw(0) {
                    rusqlite::types::ValueRef::Blob(bytes) => bytes,
                    _ => return Ok(String::new()),
                };
                Ok(crate::media::meta(raw, "", "").map_or_else(String::new, |m| m.file_name))
            },
        )?;
        Ok(Self { conn })
    }

    /// Chat list order: pinned first, then most recent; with last-message preview.
    /// Recently seen stickers, newest first, one per distinct file:
    /// (chat, id, cache name). Scans at most `scan` sticker messages.
    /// WhatsApp's recent stickers: the ones we sent (from any of our
    /// devices), newest first, one per file, minus those taken off the list.
    pub fn recent_stickers(&self, limit: usize, scan: i64) -> Result<Vec<(String, String, String)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, raw, ts FROM messages
             WHERE kind = ?1 AND from_me = 1 AND revoked = 0 AND raw IS NOT NULL AND expires_at IS NULL
             ORDER BY ts DESC, seq DESC LIMIT ?2",
        )?;
        let rows = stmt.query_map(params![content::kind::STICKER, scan], |r| {
            Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?, r.get::<_, i64>(3)?))
        })?;
        let removed: std::collections::HashMap<String, i64> = {
            let mut stmt = self.conn.prepare_cached("SELECT hash, ts FROM removed_recent_stickers")?;
            stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?
        };
        let mut seen = std::collections::HashSet::new();
        let mut out = Vec::new();
        for row in rows {
            let (chat, id, raw, ts) = row?;
            let Some(meta) = crate::media::meta(&raw, &chat, &id) else { continue };
            if removed.get(&meta.cache_name).is_some_and(|until| ts <= *until) {
                continue;
            }
            if seen.insert(meta.cache_name.clone()) {
                out.push((chat, id, meta.cache_name));
                if out.len() >= limit {
                    break;
                }
            }
        }
        Ok(out)
    }

    /// The archive folder row: (archived chats, of them with unread messages).
    pub fn archive_summary(&self) -> Result<(i64, i64)> {
        Ok(self.conn.query_row(
            &format!("SELECT count(*), coalesce(sum(ch.unread > 0), 0) FROM chats ch WHERE ch.archived = 1 AND {CHAT_LIST_VISIBLE}"),
            [],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )?)
    }

    /// The "Locked chats" folder row: (locked chats, of them with unread
    /// messages).
    pub fn locked_summary(&self) -> Result<(i64, i64)> {
        Ok(self.conn.query_row(
            &format!("SELECT count(*), coalesce(sum(ch.unread > 0 OR ch.marked_unread), 0) FROM chats ch
                      WHERE ch.locked = 1 AND {CHAT_LIST_LOCKED}"),
            [],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )?)
    }

    /// Chats locked on the phone (archived or not), for the folder shown
    /// once the user has authenticated.
    pub fn locked_chat_list(&self, offset: i64, limit: i64) -> Result<Vec<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "{CHAT_LIST_SELECT}
             WHERE ch.locked = 1 AND {CHAT_LIST_LOCKED}
             ORDER BY ch.pinned DESC, coalesce(lp.ts, 0) DESC, max(ch.last_ts, coalesce(d.updated, 0)) DESC LIMIT ?2 OFFSET ?1"
        ))?;
        let rows = stmt.query_map(params![offset, limit], chat_list_row)?.collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// A locked chat as the locked folder shows it (None if not locked).
    pub fn locked_chat_row(&self, chat: &str) -> Result<Option<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "{CHAT_LIST_SELECT}
             WHERE ch.id = ?1 AND ch.locked = 1 AND {CHAT_LIST_LOCKED}"
        ))?;
        Ok(stmt.query_row(params![chat], chat_list_row).optional()?)
    }

    pub fn chat_list(&self, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "{CHAT_LIST_SELECT}
             WHERE ch.archived = ?1 AND {CHAT_LIST_VISIBLE}
             -- A fresh draft lifts its chat, as in Telegram.
             ORDER BY ch.pinned DESC, coalesce(lp.ts, 0) DESC, max(ch.last_ts, coalesce(d.updated, 0)) DESC LIMIT ?3 OFFSET ?2"
        ))?;
        let rows = stmt
            .query_map(params![archived, offset, limit], chat_list_row)?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// One chat as the chat list shows it (None if it is not listed there:
    /// locked, status, or unknown), without loading the list.
    pub fn chat_row(&self, chat: &str) -> Result<Option<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "{CHAT_LIST_SELECT}
             WHERE ch.id = ?1 AND {CHAT_LIST_VISIBLE}"
        ))?;
        Ok(stmt.query_row(params![chat], chat_list_row).optional()?)
    }

    /// Chats in the list with unread messages: (unread, synced mute,
    /// local mute), for badge totals without loading the list.
    pub fn unread_chats(&self) -> Result<Vec<(i64, ChatMutes)>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT ch.unread, ch.muted_until, ch.local_muted_until FROM chats ch
             WHERE ch.unread > 0 AND {CHAT_LIST_VISIBLE}"
        ))?;
        let rows = stmt
            .query_map([], |r| {
                Ok((r.get(0)?, ChatMutes { synced_until: r.get(1)?, local_until: r.get(2)? }))
            })?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    pub fn chat_mutes(&self, chat: &str) -> Result<ChatMutes> {
        read_chat_mutes(&self.conn, chat)
    }

    pub fn next_mute_expiry(&self, now: i64) -> Result<Option<i64>> {
        Ok(self.conn.prepare_cached(
            "SELECT min(expiry) FROM (
                 SELECT min(muted_until) AS expiry FROM chats WHERE muted_until > 0 AND muted_until > ?1
                 UNION ALL
                 SELECT min(local_muted_until) FROM chats WHERE local_muted_until > 0 AND local_muted_until > ?1
             )",
        )?.query_row([now], |r| r.get(0))?)
    }

    /// Message info: (recipient, delivered, read, played) per recipient.
    pub fn receipts(&self, chat: &str, id: &str) -> Result<Vec<(String, i64, i64, i64)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT participant, delivered, read, played FROM receipts WHERE chat = ?1 AND id = ?2
             ORDER BY read = 0, read, delivered",
        )?;
        let rows = stmt.query_map(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Authoritative receipt summary for a message.
    pub fn receipt_summary(&self, chat: &str, id: &str) -> Result<MessageReceiptSummary> {
        compute_receipt_summary(&self.conn, chat, id)
    }

    /// Who reacted to `ids` (one message, or an album's), newest first: once
    /// per photo, as the count under the album has it. An album's first photo
    /// brings those who reacted to the album as a whole.
    pub fn reactors(&self, chat: &str, ids: &[String]) -> Result<Vec<Reactor>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT sender, emoji, sender IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid')), ts
             FROM reactions WHERE chat = ?1 AND msg_id IN (?2, ?3) AND emoji != ''",
        )?;
        let mut found: Vec<(i64, Reactor)> = Vec::new();
        for id in ids {
            let album = match album_of(&self.conn, chat, id)? {
                Some(album) if album_reacted_on(&self.conn, chat, id, &album)? => album,
                _ => id.clone(),
            };
            for row in stmt.query_map(params![chat, id, album], |r| {
                Ok((r.get(3)?, Reactor { sender: r.get(0)?, emoji: r.get(1)?, me: r.get(2)?, message: id.clone() }))
            })? {
                found.push(row?);
            }
        }
        found.sort_by_key(|(ts, _)| std::cmp::Reverse(*ts));
        let mut out: Vec<Reactor> = Vec::with_capacity(found.len());
        for (_, reactor) in found {
            // The same to the album and to its first photo counts once.
            if !out.contains(&reactor) {
                out.push(reactor);
            }
        }
        Ok(out)
    }

    /// The message whose bubble stands for `target`: an album's first photo
    /// when it names the album (e.g. a reply to it).
    pub fn bubble_of(&self, chat: &str, target: &str) -> Result<String> {
        bubble_of(&self.conn, chat, target)
    }

    /// The chat's unsent text, the message it answers, and any suppressed link preview URL.
    pub fn draft(&self, chat: &str) -> Result<Option<(String, Option<String>, Option<String>)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT text, reply_to, suppressed_preview FROM drafts WHERE chat = ?1",
                [chat],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    /// A contact's saved full and first name (empty: not saved).
    pub fn contact_saved_names(&self, jid: &str) -> Result<(String, String)> {
        Ok(self
            .conn
            .query_row(
                "SELECT coalesce(full_name, ''), coalesce(first_name, '') FROM contacts WHERE jid = ?1",
                [jid],
                |r| Ok((r.get(0)?, r.get(1)?)),
            )
            .optional()?
            .unwrap_or_default())
    }

    /// Whether `jid` is a saved contact: a full or first name of its own,
    /// as messages' `sender_saved` (a push or business name doesn't count).
    /// A privacy id (LID) is looked up by its phone number.
    pub fn contact_saved(&self, jid: &str) -> Result<bool> {
        if let Some(lid) = jid.strip_suffix("@lid") {
            let pn: Option<String> = self
                .conn
                .query_row("SELECT pn FROM lids WHERE lid = ?1", [lid], |r| r.get(0))
                .optional()?;
            if let Some(pn) = pn {
                return self.contact_saved(&format!("{pn}@s.whatsapp.net"));
            }
        }
        Ok(self
            .conn
            .query_row(
                "SELECT coalesce(nullif(full_name, ''), nullif(first_name, '')) IS NOT NULL
                 FROM contacts WHERE jid = ?1",
                [jid],
                |r| r.get(0),
            )
            .optional()?
            .unwrap_or(false))
    }

    pub fn chat_title(&self, chat: &str) -> Result<Option<String>> {
        // A privacy id (LID) names the same person as their phone number.
        if let Some(lid) = chat.strip_suffix("@lid") {
            let pn: Option<String> = self
                .conn
                .prepare_cached("SELECT pn FROM lids WHERE lid = ?1")?
                .query_row([lid], |r| r.get(0))
                .optional()?;
            if let Some(pn) = pn {
                return self.chat_title(&format!("{pn}@s.whatsapp.net"));
            }
        }
        Ok(self
            .conn
            .prepare_cached(
                // A contact without a chat (yet) still has a name.
                concat!("SELECT coalesce(nullif(ch.name, ''), ", display_name!("c", "k.jid"), ")
                 FROM (SELECT ?1 AS jid) k
                 LEFT JOIN chats ch ON ch.id = k.jid
                 LEFT JOIN contacts c ON c.jid = k.jid"),
            )?
            .query_row([chat], |r| r.get(0))
            .optional()?
            .flatten())
    }

    /// `text` with names where WhatsApp puts "@" and a phone number or
    /// privacy id: for previews and notifications, which show a message as
    /// plain text. `me` is our own name. Someone we have no name for stays a
    /// number. `notice`: a group's note reads "Ada added Grace", without "@".
    pub fn with_names(&self, text: &str, me: &str, notice: bool) -> Result<String> {
        let mut result = String::with_capacity(text.len());
        let mut copied = 0;
        for (place, user, person) in self.people_in(text)? {
            let name = person.map(|(_, name)| name.unwrap_or(if me.is_empty() { "You" } else { me }.to_owned()));
            result.push_str(&text[copied..place.start]);
            match (name, notice) {
                (Some(name), true) => result.push_str(&name),
                (None, true) => result.extend(["+", user]),
                (name, false) => result.extend(["@", name.as_deref().unwrap_or(user)]),
            }
            copied = place.end;
        }
        result.push_str(&text[copied..]);
        Ok(result)
    }

    /// `text` for the message field: named like `with_names`, and who each
    /// name is, as sending wants it: ("@Ada", her JID). Someone we have no
    /// name for stays a number and is not listed.
    pub fn for_editing(&self, text: &str, me: &str) -> Result<(String, Vec<(String, String)>)> {
        let mut mentions = Vec::new();
        for (_, _, person) in self.people_in(text)? {
            if let Some((jid, name)) = person {
                let name = name.unwrap_or(if me.is_empty() { "You" } else { me }.to_owned());
                mentions.push((format!("@{name}"), jid));
            }
        }
        Ok((self.with_names(text, me, false)?, mentions))
    }

    /// The "@numbers" of a message: where, the number, and the person's JID
    /// and name (no name: us). No person: nobody we know.
    #[allow(clippy::type_complexity)]
    fn people_in<'a>(&self, text: &'a str) -> Result<Vec<(std::ops::Range<usize>, &'a str, Option<(String, Option<String>)>)>> {
        let word = |c: char| c.is_alphanumeric() || c == '_';
        let mut result = Vec::new();
        for (at, _) in text.match_indices('@') {
            let from = at + 1;
            let till = from + text[from..].bytes().take_while(u8::is_ascii_digit).count();
            if !(5..=20).contains(&(till - from))
                || text[..at].ends_with(|c| word(c) || c == '@')
                || text[till..].starts_with(word)
            {
                continue;
            }
            let user = &text[from..till];
            let mut person = None;
            for server in ["s.whatsapp.net", "lid"] {
                let jid = format!("{user}@{server}");
                if person.is_none() && let Some(name) = self.chat_title(&jid)?.filter(|n| !n.is_empty()) {
                    person = Some((self.phone_jid(jid)?, Some(name)));
                }
            }
            if person.is_none() && self.is_me(user)? {
                let mine = self.my_jid()?.unwrap_or_default();
                let (mine, server) = mine.split_once('@').unwrap_or_default();
                let mine = mine.split(':').next().unwrap_or_default();
                person = Some((format!("{mine}@{server}"), None));
            }
            result.push((at..till, user, person));
        }
        Ok(result)
    }

    /// A privacy id's phone number, if we know it.
    fn phone_jid(&self, jid: String) -> Result<String> {
        let Some(lid) = jid.strip_suffix("@lid") else { return Ok(jid) };
        let pn: Option<String> = self.conn
            .prepare_cached("SELECT pn FROM lids WHERE lid = ?1")?
            .query_row([lid], |r| r.get(0))
            .optional()?;
        Ok(pn.map_or(jid, |pn| format!("{pn}@s.whatsapp.net")))
    }

    /// People to start a chat with: address-book names first, then names
    /// they chose; phone-number accounts only. Sorted by name.
    /// People to start a chat with: our saved contacts (the phone's
    /// address book), by name. Only before the phone synced them: everyone
    /// we know a name for.
    pub fn contacts(&self) -> Result<Vec<(String, String)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT jid, coalesce(nullif(full_name, ''), nullif(first_name, '')) AS saved_name FROM contacts
             WHERE jid LIKE '%@s.whatsapp.net' AND saved_name IS NOT NULL
             ORDER BY saved_name COLLATE NOCASE",
        )?;
        let saved: Vec<(String, String)> =
            stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?;
        if !saved.is_empty() {
            return Ok(saved);
        }
        let mut stmt = self.conn.prepare_cached(
            "SELECT jid, coalesce(nullif(full_name, ''), nullif(first_name, ''), push_name) AS name FROM contacts
             WHERE jid LIKE '%@s.whatsapp.net' AND name IS NOT NULL AND name != ''
             ORDER BY name COLLATE NOCASE",
        )?;
        let rows = stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn contact_name(&self, jid: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row(
                concat!("SELECT ", display_name!("c", "c.jid"), " FROM contacts c WHERE c.jid = ?1"),
                [jid],
                |r| r.get(0),
            )
            .optional()?
            .flatten())
    }

    pub fn active_statuses(&self, now: i64) -> Result<Vec<MessageRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND m.expires_at > ?2
             AND (m.revoked = 0 OR (m.revoked = 2
                  AND (SELECT value FROM meta WHERE key = 'keep_revoked_status') = '1'))
             AND m.kind BETWEEN 0 AND 4 ORDER BY m.ts, m.seq"
        ))?;
        let mut rows = stmt.query_map(params![STATUS_CHAT, now], message_row)?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        self.fill_reactions(&mut rows)?;
        Ok(rows)
    }

    pub fn status_muted(&self) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached("SELECT jid FROM status_mutes WHERE muted = 1")?;
        Ok(stmt.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?)
    }

    /// Whether `user` (digits, no server) is our own phone number or
    /// privacy id: a group may mention us by either.
    pub fn is_me(&self, user: &str) -> Result<bool> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid')")?;
        let mine: Vec<String> = stmt.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?;
        Ok(!user.is_empty() && mine.iter().any(|jid| jid.split(['@', ':']).next() == Some(user)))
    }

    pub fn my_jid(&self) -> Result<Option<String>> {
        Ok(self.conn.query_row(
            "SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid') AND value != '' ORDER BY key DESC LIMIT 1",
            [], |r| r.get(0),
        ).optional()?)
    }

    pub fn status_privacy(&self) -> Result<Option<String>> {
        Ok(self.conn.query_row("SELECT value FROM meta WHERE key = 'status_privacy'", [], |r| r.get(0)).optional()?)
    }

    /// Up to `limit` messages strictly older than `anchor` (or the newest if
    /// `None`), returned oldest-first.
    pub fn messages_before(&self, chat: &str, anchor: Option<Anchor>, limit: i64) -> Result<Vec<MessageRow>> {
        let (ts, seq) = anchor.map_or((i64::MAX, i64::MAX), |a| (a.ts, a.seq));
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND (m.ts, m.seq) < (?2, ?3) AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?4"
        ))?;
        let mut rows: Vec<MessageRow> = stmt
            .query_map(params![chat, ts, seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
        rows.reverse();
        self.fill_group_status(chat, &mut rows)?;
        self.fill_reactions(&mut rows)?;
        Ok(rows)
    }

    /// Up to `limit` messages strictly newer than `anchor`, oldest-first.
    pub fn messages_after(&self, chat: &str, anchor: Anchor, limit: i64) -> Result<Vec<MessageRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND (m.ts, m.seq) > (?2, ?3) AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
             ORDER BY m.ts ASC, m.seq ASC LIMIT ?4"
        ))?;
        let mut rows: Vec<MessageRow> = stmt
            .query_map(params![chat, anchor.ts, anchor.seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
        self.fill_group_status(chat, &mut rows)?;
        self.fill_reactions(&mut rows)?;
        Ok(rows)
    }

    /// The page shown when jumping into a chat at `anchor` (e.g. first unread):
    /// `before` older messages, the anchor itself, and `after` newer ones.
    pub fn messages_around(&self, chat: &str, anchor: Anchor, before: i64, after: i64) -> Result<Vec<MessageRow>> {
        let mut rows = self.messages_before(chat, Some(Anchor { ts: anchor.ts, seq: anchor.seq + 1 }), before + 1)?;
        rows.extend(self.messages_after(chat, anchor, after)?);
        Ok(rows)
    }

    /// Messages by id (for refreshing rows the UI already shows).
    pub fn messages_by_id(&self, chat: &str, ids: &[String]) -> Result<Vec<MessageRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND m.id = ?2 AND (m.expires_at IS NULL OR m.expires_at > unixepoch())"
        ))?;
        let mut out = Vec::with_capacity(ids.len());
        for id in ids {
            if let Some(row) = stmt.query_row(params![chat, id], message_row).optional()? {
                out.push(row);
            }
        }
        self.fill_group_status(chat, &mut out)?;
        self.fill_reactions(&mut out)?;
        Ok(out)
    }

    /// Our own view-once photo or video with its media and caption, for the
    /// media viewer. None for a received one: those are never kept.
    pub fn own_view_once(&self, chat: &str, id: &str) -> Result<Option<MessageRow>> {
        let Some(mut row) = self.messages_by_id(chat, &[id.to_owned()])?.pop() else { return Ok(None) };
        if !row.from_me || row.own_view_once.is_none() {
            return Ok(None);
        }
        let raw: Vec<u8> = self
            .conn
            .prepare_cached("SELECT raw FROM own_view_once WHERE chat = ?1 AND id = ?2")?
            .query_row(params![chat, id], |r| r.get(0))?;
        use whatsapp_rust::waproto::protobuf::Message as _;
        row.media = crate::media::meta(&raw, chat, id);
        row.text = match whatsapp_rust::waproto::whatsapp::Message::decode_from_slice(&raw).map(|m| content::classify(&m)) {
            Ok(content::Classified::Show { text, .. }) => text,
            _ => None,
        };
        Ok(Some(row))
    }

    fn fill_group_status(&self, chat: &str, rows: &mut [MessageRow]) -> Result<()> {
        if !chat.ends_with("@g.us") || rows.is_empty() {
            return Ok(());
        }
        // Reconcile older stored status flags and membership changes as rows are read.
        let recipients = group_recipient_count(&self.conn, chat)?;
        for row in rows.iter_mut().filter(|row| row.from_me && row.status >= status::SENT) {
            row.status = if recipients == 0 {
                status::SENT
            } else {
                let (delivered, read, _) = receipt_counts(&self.conn, chat, &row.id, true)?;
                group_receipt_status(recipients, delivered, read)
            };
        }
        Ok(())
    }

    /// Reactions per message, grouped by emoji (most used first). Those to
    /// an album as a whole count on its first photo.
    fn fill_reactions(&self, rows: &mut [MessageRow]) -> Result<()> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT emoji, count(*),
                    max(sender IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))), min(ts)
             FROM reactions WHERE chat = ?1 AND msg_id IN (?2, ?3) AND emoji <> ''
             GROUP BY emoji ORDER BY count(*) DESC, min(ts) ASC",
        )?;
        // The newest reactors of one emoji (JIDs hold no newlines).
        let mut senders = self.conn.prepare_cached(
            "SELECT sender FROM reactions WHERE chat = ?1 AND msg_id IN (?2, ?3) AND emoji = ?4
             GROUP BY sender ORDER BY max(ts) DESC, sender LIMIT ?5",
        )?;
        for row in rows.iter_mut() {
            let also = match &row.album {
                Some(album) if album_reacted_on(&self.conn, &row.chat, &row.id, album)? => album,
                _ => &row.id,
            };
            let mut list: Vec<ReactionCount> = stmt
                .query_map(params![row.chat, row.id, also], |r| {
                    Ok(ReactionCount { emoji: r.get(0)?, count: r.get(1)?, mine: r.get(2)?, senders: Vec::new() })
                })?
                .collect::<rusqlite::Result<_>>()?;
            for reaction in &mut list {
                reaction.senders = senders
                    .query_map(
                        params![row.chat, row.id, also, reaction.emoji, REACTION_SENDERS_MAX as i64],
                        |r| r.get(0),
                    )?
                    .collect::<rusqlite::Result<_>>()?;
            }
            row.reactions = list;
        }
        self.fill_polls(rows)
    }

    /// Poll tallies: each voter's latest choice, matched to options by hash.
    fn fill_polls(&self, rows: &mut [MessageRow]) -> Result<()> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT options, voter IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))
             FROM poll_votes WHERE chat = ?1 AND poll_id = ?2",
        )?;
        for row in rows.iter_mut() {
            let Some(poll) = row.poll.as_mut() else { continue };
            let hashes: Vec<Vec<u8>> = poll.options.iter().map(|o| content::option_hash(o)).collect();
            let votes: Vec<(Vec<u8>, bool)> = stmt
                .query_map(params![row.chat, row.id], |r| Ok((r.get(0)?, r.get(1)?)))?
                .collect::<rusqlite::Result<_>>()?;
            for (blob, me) in votes {
                if blob.is_empty() {
                    continue; // retracted
                }
                poll.voters += 1;
                for chosen in blob.chunks_exact(32) {
                    if let Some(i) = hashes.iter().position(|h| h.as_slice() == chosen) {
                        poll.counts[i] += 1;
                        poll.mine[i] |= me;
                    }
                }
            }
        }
        Ok(())
    }

    /// The cache name of a jid's picture, if one is stored.
    pub fn picture_name(&self, jid: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row("SELECT cache_name FROM pictures WHERE jid = ?1 AND cache_name <> ''", [jid], |r| r.get(0))
            .optional()?)
    }

    /// Messages whose text matches `query`, newest first.
    pub fn search_messages(&self, query: &str, limit: i64) -> Result<Vec<SearchHit>> {
        self.search(query, "", limit)
    }

    /// Messages in one chat whose text matches `query`, newest first.
    pub fn search_in_chat(&self, chat: &str, query: &str, limit: i64) -> Result<Vec<SearchHit>> {
        self.search(query, chat, limit)
    }

    fn search(&self, query: &str, chat: &str, limit: i64) -> Result<Vec<SearchHit>> {
        let Some(fts) = fts_query(query) else { return Ok(Vec::new()) };
        let mut stmt = self.conn.prepare_cached(
            concat!("SELECT m.chat, coalesce(nullif(ch.name, ''), ", display_name!("cc", "m.chat"), "), m.id, m.seq, m.ts,
                    m.from_me, m.sender, ", display_name!("c", "m.sender"), ", m.text
             FROM messages_fts f
             JOIN messages m ON m.seq = f.rowid
             LEFT JOIN contacts c ON c.jid = m.sender
             LEFT JOIN chats ch ON ch.id = m.chat
             LEFT JOIN contacts cc ON cc.jid = m.chat
             WHERE messages_fts MATCH ?1 AND m.revoked = 0 AND (?3 = '' OR m.chat = ?3)
               -- Locked chats stay out of global search; searching inside
               -- one (the user unlocked it) works.
               AND (?3 != '' OR NOT EXISTS (SELECT 1 FROM chats lc WHERE lc.id = m.chat AND lc.locked = 1))
                    AND m.chat != 'status@broadcast' AND m.kind != 12
                    AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?2"),
        )?;
        let rows = stmt
            .query_map(params![fts, limit, chat], |r| {
                Ok(SearchHit {
                    chat: r.get(0)?,
                    chat_title: r.get(1)?,
                    id: r.get(2)?,
                    seq: r.get(3)?,
                    ts: r.get(4)?,
                    from_me: r.get(5)?,
                    sender: r.get(6)?,
                    sender_name: r.get(7)?,
                    text: r.get(8)?,
                })
            })?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// The chat's pinned messages still in force, newest pin first. A pinned
    /// album is its first photo.
    pub fn pins(&self, chat: &str, now: i64) -> Result<Vec<String>> {
        let pinned: Vec<String> = self
            .conn
            .prepare_cached("SELECT id FROM pins WHERE chat = ?1 AND expires_at > ?2 ORDER BY pinned_at DESC")?
            .query_map(params![chat, now], |r| r.get(0))?
            .collect::<rusqlite::Result<_>>()?;
        let mut live = self.conn.prepare_cached("SELECT 1 FROM messages WHERE chat = ?1 AND id = ?2 AND revoked = 0")?;
        let mut out = Vec::with_capacity(pinned.len());
        for id in pinned {
            let shown = bubble_of(&self.conn, chat, &id)?;
            if !out.contains(&shown) && live.exists(params![chat, shown])? {
                out.push(shown);
            }
        }
        Ok(out)
    }

    /// Starred messages across chats, newest first (shaped like search hits).
    pub fn starred_messages(&self, limit: i64) -> Result<Vec<SearchHit>> {
        let mut stmt = self.conn.prepare_cached(
            concat!("SELECT m.chat, coalesce(nullif(ch.name, ''), ", display_name!("cc", "m.chat"), "), m.id, m.seq, m.ts,
                    m.from_me, m.sender, ", display_name!("c", "m.sender"), ", coalesce(m.text, '')
             FROM messages m
             LEFT JOIN contacts c ON c.jid = m.sender
             LEFT JOIN chats ch ON ch.id = m.chat
             LEFT JOIN contacts cc ON cc.jid = m.chat
             WHERE m.starred = 1 AND m.revoked = 0 AND m.kind != 12 AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
               AND coalesce(ch.locked, 0) = 0
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?1"),
        )?;
        let rows = stmt.query_map(params![limit], listed_hit)?.collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// Calls across chats, newest first (shaped like search hits; the text is
    /// the call's title, a tab and its seconds). `missed`: only the ones that
    /// came in and were not taken.
    pub fn call_messages(&self, missed: bool, limit: i64) -> Result<Vec<SearchHit>> {
        let mut stmt = self.conn.prepare_cached(
            concat!("SELECT m.chat, coalesce(nullif(ch.name, ''), ", display_name!("cc", "m.chat"), "), m.id, m.seq, m.ts,
                    m.from_me, m.sender, ", display_name!("c", "m.sender"), ", coalesce(m.text, '')
             FROM messages m
             LEFT JOIN contacts c ON c.jid = m.sender
             LEFT JOIN chats ch ON ch.id = m.chat
             LEFT JOIN contacts cc ON cc.jid = m.chat
             WHERE m.kind = 13 AND m.revoked = 0 AND coalesce(ch.locked, 0) = 0
               AND (m.expires_at IS NULL OR m.expires_at > unixepoch())
               AND (NOT ?2 OR (m.from_me = 0 AND (m.text LIKE 'Missed%' OR m.text LIKE 'Declined%')))
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?1"),
        )?;
        let rows = stmt.query_map(params![limit, missed], listed_hit)?.collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// Checks the archive's invariants. Counts only, so it is safe to log.
    /// Full scans: run it off the UI thread.
    /// Diagnostics: every photo/video/sticker row's (chat, id, kind, raw,
    /// expires, unavailable). Counted by tz-cli; nothing is printed.
    pub fn media_rows(&self) -> Result<Vec<(String, String, i64, Option<Vec<u8>>, bool, bool, i64)>> {
        let mut stmt = self.conn.prepare(
            "SELECT m.chat, m.id, m.kind, m.raw, m.expires_at IS NOT NULL,
                    EXISTS(SELECT 1 FROM media_unavailable u WHERE u.chat = m.chat AND u.id = m.id), m.ts
             FROM messages m WHERE m.kind IN (?1, ?2) AND m.revoked = 0",
        )?;
        let rows = stmt.query_map(params![content::kind::IMAGE, content::kind::VIDEO], |r| {
            Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?, r.get(5)?, r.get(6)?))
        })?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn integrity(&self) -> Result<Integrity> {
        let count = |sql: &str| -> Result<i64> { Ok(self.conn.query_row(sql, [], |r| r.get(0))?) };
        Ok(Integrity {
            messages: count("SELECT count(*) FROM messages")?,
            chats: count("SELECT count(*) FROM chats")?,
            outbox: count("SELECT count(*) FROM messages WHERE from_me = 1 AND status = 1")?,
            pending_ops: count("SELECT count(*) FROM pending_ops")?,
            pending_edits: count("SELECT count(*) FROM pending_ops WHERE op = 1")?,
            pending_revokes: count("SELECT count(*) FROM pending_ops WHERE op = 2")?,
            pending_receipts: count("SELECT count(*) FROM pending_ops WHERE op = 3")?,
            revoked_with_content: count(
                "SELECT count(*) FROM messages WHERE revoked = 1 AND (text IS NOT NULL OR raw IS NOT NULL)",
            )?,
            // `IN (SELECT lid …)` probes the lids primary key per row.
            mapped_lid_chats: count(
                "SELECT count(*) FROM chats WHERE id LIKE '%@lid'
                 AND substr(id, 1, length(id) - 4) IN (SELECT lid FROM lids)",
            )?,
            mapped_lid_senders: count(
                "SELECT count(*) FROM messages WHERE sender LIKE '%@lid'
                 AND substr(sender, 1, length(sender) - 4) IN (SELECT lid FROM lids)",
            )?,
            stale_pending_ops: count(
                "SELECT count(*) FROM pending_ops p
                 JOIN messages m ON m.chat = p.chat AND m.id = p.target",
            )?,
            orphan_messages: count(
                "SELECT count(*) FROM (SELECT DISTINCT chat FROM messages) m
                 WHERE NOT EXISTS (SELECT 1 FROM chats WHERE id = m.chat)",
            )?,
            // 15: a system note doesn't move its chat (`insert_notice`).
            chat_ts_behind: count(
                "SELECT count(*) FROM chats c
                 WHERE c.last_ts < (SELECT max(ts) FROM messages WHERE chat = c.id AND kind != 15)",
            )?,
            bad_status: count(
                "SELECT count(*) FROM messages
                 WHERE status NOT BETWEEN -1 AND 4 OR (from_me = 0 AND status <> 0)",
            )?,
            negative_unread: count("SELECT count(*) FROM chats WHERE unread < 0")?,
        })
    }

    /// Counts-only breakdown of waiting edits, to tell "target older than
    /// the synced history" (expected) from a matching bug.
    /// The outbox by message kind, chat type and age (no ids or content).
    pub fn diagnose_outbox(&self) -> Result<Vec<(i64, String, i64, i64)>> {
        let mut st = self.conn.prepare(
            "SELECT kind,
                    CASE WHEN chat LIKE '%@g.us' THEN 'group' WHEN chat LIKE '%@newsletter' THEN 'channel'
                         WHEN chat = 'status@broadcast' THEN 'status' ELSE 'person' END,
                    count(*), max(?1 - ts)
             FROM messages WHERE from_me = 1 AND status = 1 GROUP BY 1, 2 ORDER BY 1, 2",
        )?;
        let rows = st.query_map([now_secs()], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn diagnose_pending_edits(&self) -> Result<Vec<(&'static str, i64)>> {
        let q = |sql: &str| -> Result<i64> { Ok(self.conn.query_row(sql, [], |r| r.get(0))?) };
        Ok(vec![
            ("waiting edits", q("SELECT count(*) FROM pending_ops WHERE op = 1")?),
            ("  in distinct chats", q("SELECT count(DISTINCT chat) FROM pending_ops WHERE op = 1")?),
            ("  distinct targets", q("SELECT count(DISTINCT chat || target) FROM pending_ops WHERE op = 1")?),
            (
                "  target stored in ANOTHER chat",
                q("SELECT count(*) FROM pending_ops p WHERE op = 1
                   AND EXISTS (SELECT 1 FROM messages m WHERE m.id = p.target)")?,
            ),
            (
                "  target id equals a stored message id with the same author",
                q("SELECT count(*) FROM pending_ops p WHERE op = 1
                   AND EXISTS (SELECT 1 FROM messages m WHERE m.id = p.target AND m.sender = p.author)")?,
            ),
            (
                "  authored by me",
                q("SELECT count(*) FROM pending_ops WHERE op = 1
                   AND author IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))")?,
            ),
            ("  author is a privacy id (@lid)", q("SELECT count(*) FROM pending_ops WHERE op = 1 AND author LIKE '%@lid'")?),
            (
                "  edit within 1 day of its chat's oldest stored message",
                q("SELECT count(*) FROM pending_ops p WHERE op = 1
                   AND p.ts - (SELECT min(ts) FROM messages WHERE chat = p.chat) < 86400")?,
            ),
            (
                "  edit newer than 7 days",
                q("SELECT count(*) FROM pending_ops WHERE op = 1 AND ts > strftime('%s','now') - 7 * 86400")?,
            ),
            ("  edit ts = 0", q("SELECT count(*) FROM pending_ops WHERE op = 1 AND ts = 0")?),
        ])
    }

    pub fn chat_history_state(&self, chat: &str) -> Result<RemoteHistoryState> {
        Ok(self.conn.query_row(
            "SELECT remote_state FROM chat_history_state WHERE chat = ?1",
            [chat],
            |r| Ok(RemoteHistoryState::from_i64(r.get(0)?)),
        ).optional()?.unwrap_or(RemoteHistoryState::Unknown))
    }

    pub fn recent_prefetch_chats(&self, limit: i64) -> Result<Vec<(String, RemoteHistoryState)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT c.id, coalesce(h.remote_state, 0)
             FROM chats c
             LEFT JOIN chat_history_state h ON h.chat = c.id
             WHERE c.archived = 0 AND c.locked = 0 AND c.id <> ?1 AND c.id NOT LIKE '%@newsletter'
             ORDER BY c.last_ts DESC
             LIMIT ?2",
        )?;
        let rows = stmt
            .query_map(params![STATUS_CHAT, limit], |r| {
                Ok((r.get::<_, String>(0)?, RemoteHistoryState::from_i64(r.get(1)?)))
            })?
            .collect::<std::result::Result<Vec<_>, _>>()?;
        Ok(rows)
    }

    pub fn message_count(&self, chat: &str) -> Result<i64> {
        Ok(self
            .conn
            .query_row("SELECT count(*) FROM messages WHERE chat = ?1", [chat], |r| r.get(0))?)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn key(b: u8) -> StoreKey {
        StoreKey::from_bytes([b; 32])
    }

    fn msg<'a>(chat: &'a str, id: &'a str, ts: i64, text: &'a str) -> NewMessage<'a> {
        NewMessage { chat, id, sender: "s@s.whatsapp.net", from_me: false, ts, kind: 0, text: Some(text), status: 0, raw: None, ..Default::default() }
    }

    #[test]
    fn folded_deletions_are_kept_and_hidden_in_the_chat_list() {
        let (_dir, path, mut store) = open_tmp(15);
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.set_meta("keep_revoked", "3")?;
            b.upsert_message(&msg("c", "m", 10, "secret words"))?;
            assert!(b.revoke_message("c", "m", "s@s.whatsapp.net", false)?);
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(15)).unwrap();
        let rows = reader.messages_by_id("c", &["m".into()]).unwrap();
        assert!(rows[0].deleted, "mode 3 keeps the message");
        assert_eq!(rows[0].text.as_deref(), Some("secret words"));
        let row = reader.chat_row("c").unwrap().unwrap();
        assert_eq!(row.last_text, None, "the chat list hides a folded deletion");
    }

    #[test]
    fn kept_revokes_resolve_the_admin_name_even_when_the_revoke_arrives_first() {
        let (_dir, path, mut store) = open_tmp(14);
        store.batch(|b| {
            b.ensure_chat("group", chat_kind::GROUP)?;
            b.set_meta("keep_revoked", "2")?;
            b.set_push_name("admin", "An Admin")?;
            b.revoke_message("group", "m", "admin", true)?;
            b.upsert_message(&msg("group", "m", 10, "content"))?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(14)).unwrap();
        let rows = reader.messages_by_id("group", &["m".into()]).unwrap();
        assert!(rows[0].deleted);
        assert_eq!(rows[0].revoked_by.as_deref(), Some("An Admin"));
        assert_eq!(rows[0].text.as_deref(), Some("content"));
    }

    #[test]
    fn read_receipts_keep_the_original_range_across_restart_and_retry() -> Result<()> {
        use crate::actions::Action;

        let (_dir, path, mut store) = open_tmp(75);
        let now = now_secs();
        store.batch(|b| {
            b.ensure_chat("group", chat_kind::GROUP)?;
            for index in 0..321 {
                let id = index.to_string();
                let sender = if index < 240 { "first" } else { "second" };
                b.upsert_message(&NewMessage { sender, ..msg("group", &id, now, "backlog") })?;
            }
            b.add_unread("group", 321)?;
            assert!(b.mark_dialog_read("group", Some(&Action::ReadReceipts { newest: None, app_state_only: false }), now)?);
            let (seq, _) = b.upsert_message(&msg("group", "later", now, "late arrival"))?;
            assert!(b.register_unread("group", "later", now, seq)?);
            Ok(())
        })?;
        let seq = store.next_action()?.unwrap().seq;
        let page = store.read_receipt_page(seq, true)?;
        assert_eq!(page.len(), 128);
        assert!(page.iter().all(|(_, _, sender)| sender == "first"));
        store.batch(|b| b.defer_read_action(seq, now))?;
        assert!(store.next_action()?.is_none());
        drop(store);
        let mut store = Store::open(&path, &key(75))?;
        assert_eq!(store.read_receipt_page(seq, true)?, page);
        let mut received = 0;
        loop {
            let page = store.read_receipt_page(seq, true)?;
            let Some((through, _, sender)) = page.last() else { break };
            assert!(page.iter().all(|(_, id, author)| id != "later" && author == sender));
            store.batch(|b| b.finish_read_page(seq, Some(sender), *through))?;
            received += page.len();
        }
        assert_eq!(received, 321);
        let view = Reader::open(&path, &key(75))?;
        assert_eq!(view.chat_list(false, 0, 10)?[0].chat.unread, 1);
        Ok(())
    }

    #[test]
    fn read_watermarks_and_app_state_ignore_stale_updates() -> Result<()> {
        let (_dir, path, mut store) = open_tmp(76);
        store.batch(|b| {
            b.ensure_chat("chat", chat_kind::USER)?;
            b.own_read_receipt("chat", "before-message", 30)?;
            let (seq, _) = b.upsert_message(&msg("chat", "before-message", 10, "older"))?;
            assert!(!b.register_unread("chat", "before-message", 10, seq)?);
            let (seq, _) = b.upsert_message(&msg("chat", "newer", 15, "newer"))?;
            assert!(b.register_unread("chat", "newer", 15, seq)?);
            assert!(!b.own_read_receipt("chat", "before-message", 45)?);
            assert!(b.accept_app_state("chat", "mute", "", 20_000)?);
            assert!(!b.accept_app_state("chat", "mute", "", 19_999)?);
            assert!(!b.accept_app_state("chat", "mute", "", 0)?);
            assert!(b.apply_remote_star("chat", "future-star", true, 200)?.is_empty());
            b.upsert_message(&msg("chat", "future-star", 16, "starred"))?;
            assert!(b.apply_remote_star("chat", "future-star", false, 199)?.is_empty());
            Ok(())
        })?;
        let view = Reader::open(&path, &key(76))?;
        assert_eq!(view.chat_list(false, 0, 5)?[0].chat.unread, 1);
        assert!(view.messages_by_id("chat", &["future-star".to_owned()])?[0].starred);
        Ok(())
    }

    #[test]
    fn failed_send_retry_keeps_identity_and_original_timer() {
        let (_dir, _, mut store) = open_tmp(15);
        let now = now_secs();
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                from_me: true, status: status::PENDING, ..msg("c", "same-id", 10, "outgoing")
            })?;
            b.record_send_ttl("c", "same-id", 60, now)?;
            b.advance_status("c", "same-id", status::FAILED)?;
            assert!(b.requeue_failed("c", "same-id")?);
            b.record_send_ttl("c", "same-id", 600, now + 10)?;
            assert!(!b.cancel_failed("c", "same-id")?);
            Ok(())
        }).unwrap();
        assert_eq!(store.send_ttl("c", "same-id").unwrap(), Some(60));
        assert_eq!(store.outbox().unwrap()[0].id, "same-id");
        store.batch(|b| {
            assert!(b.purge_expired(now + 59)?.is_empty());
            assert_eq!(b.purge_expired(now + 60)?, vec![("c".into(), "same-id".into())]);
            Ok(())
        }).unwrap();
    }

    #[test]
    fn album_waits_for_the_same_header_across_restart_and_retry() {
        let (_dir, path, mut store) = open_tmp(12);
        let payload = crate::actions::Action::SendAlbumHeader { images: 2, videos: 0 }.encode();
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.enqueue_album_header("c", "parent", &payload, 1)?;
            for id in ["one", "two"] {
                b.upsert_message(&NewMessage {
                    from_me: true, status: status::PENDING, kind: content::kind::IMAGE, ..msg("c", id, 1, "")
                })?;
                b.set_album("c", id, "parent")?;
            }
            Ok(())
        }).unwrap();
        drop(store);
        let mut store = Store::open(&path, &key(12)).unwrap();
        assert!(store.album_header_pending("c", "one").unwrap());
        let header = store.next_action().unwrap().unwrap();
        assert_eq!(header.target, "parent");
        store.batch(|b| {
            assert_eq!(b.finish_album_header("c", "parent", false)?.len(), 2);
            b.finish_action(header.seq)?;
            assert!(b.requeue_failed("c", "one")?);
            assert!(b.requeue_failed("c", "two")?);
            b.retry_album_header("c", "one", 2)?;
            b.retry_album_header("c", "two", 2)
        }).unwrap();
        let retry = store.next_action().unwrap().unwrap();
        assert_eq!((retry.target.as_str(), retry.payload.as_str()), ("parent", payload.as_str()));
        assert!(store.album_header_pending("c", "two").unwrap());
        store.batch(|b| {
            b.finish_album_header("c", "parent", true)?;
            b.finish_action(retry.seq)
        }).unwrap();
        assert!(store.next_action().unwrap().is_none());
        assert_eq!(store.outbox().unwrap().len(), 2);
        assert!(!store.album_header_pending("c", "one").unwrap());
    }

    #[test]
    fn active_statuses_are_uncapped_and_hide_expired_and_kept_deleted() {
        let (_dir, path, mut store) = open_tmp(13);
        store.batch(|b| {
            b.ensure_chat(STATUS_CHAT, chat_kind::STATUS)?;
            b.ensure_chat("c", chat_kind::USER)?;
            for i in 0..1002 {
                let id = format!("status-{i}");
                b.upsert_message(&msg(STATUS_CHAT, &id, i, "status"))?;
                b.set_expiry(STATUS_CHAT, &id, i + 86_400)?;
            }
            b.set_meta("keep_revoked", "2")?;
            b.revoke_message(STATUS_CHAT, "status-1", "s@s.whatsapp.net", false)?;
            b.upsert_message(&msg("c", "ordinary", 2, "chat"))?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(13)).unwrap();
        assert_eq!(reader.active_statuses(86_399).unwrap().len(), 1001);
        let active = reader.active_statuses(86_400).unwrap();
        assert_eq!(active.len(), 1000);
        assert_eq!(active.first().unwrap().id, "status-2");
        assert_eq!(active.first().unwrap().expires_at, Some(86_402));
        assert_eq!(active.last().unwrap().id, "status-1001");
        assert!(reader.active_statuses(87_401).unwrap().is_empty());
    }

    #[test]
    fn deleted_statuses_stay_when_their_switch_is_on() {
        let (_dir, path, mut store) = open_tmp(16);
        store.batch(|b| {
            b.ensure_chat(STATUS_CHAT, chat_kind::STATUS)?;
            for id in ["kept", "plain"] {
                b.upsert_message(&msg(STATUS_CHAT, id, 10, "status"))?;
                b.set_expiry(STATUS_CHAT, id, 10 + 86_400)?;
            }
            b.set_meta("keep_revoked", "0")?;
            b.set_meta("keep_revoked_status", "1")?;
            assert!(b.revoke_message(STATUS_CHAT, "kept", "s@s.whatsapp.net", false)?);
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(16)).unwrap();
        let active = reader.active_statuses(100).unwrap();
        assert_eq!(active.len(), 2);
        let kept = active.iter().find(|row| row.id == "kept").unwrap();
        assert!(kept.deleted);
        assert_eq!(kept.text.as_deref(), Some("status"));
        assert!(reader.active_statuses(10 + 86_400).unwrap().is_empty(), "a kept status still expires");

        // Switched off: kept rows hide again, and new deletions are removed.
        store.batch(|b| {
            b.set_meta("keep_revoked_status", "0")?;
            assert!(b.revoke_message(STATUS_CHAT, "plain", "s@s.whatsapp.net", false)?);
            Ok(())
        }).unwrap();
        let active = reader.active_statuses(100).unwrap();
        assert!(active.is_empty());
    }

    #[test]
    fn deleted_messages_in_chats_ignore_the_status_switch() {
        let (_dir, path, mut store) = open_tmp(17);
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.set_meta("keep_revoked_status", "1")?;
            b.upsert_message(&msg("c", "m", 10, "gone"))?;
            b.revoke_message("c", "m", "s@s.whatsapp.net", false)?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(17)).unwrap();
        let rows = reader.messages_by_id("c", &["m".into()]).unwrap();
        assert!(!rows[0].deleted);
        assert_eq!(rows[0].text, None);
    }

    #[test]
    fn business_badge_survives_partial_lookup_and_lid_merge() {
        let dir = tempfile::tempdir().unwrap();
        let mut store = Store::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let lid = "123@lid";
        let pn = "456@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            b.ensure_chat(pn, chat_kind::USER)?;
            b.set_full_name(pn, "Saved business")?;
            Ok(())
        }).unwrap();
        let due = store.business_lookup_chats(10).unwrap();
        assert!(due.contains(&lid.to_owned()) && due.contains(&pn.to_owned()));
        store.batch(|b| {
            b.set_business_name(lid, None, Some(true))?;
            b.set_business_name(lid, Some("Business name"), None)?;
            Ok(())
        }).unwrap();
        assert!(store.business_lookup_chats(10).unwrap().contains(&lid.to_owned()));
        store.batch(|b| {
            b.set_business_checked(lid)?;
            b.merge_lid("123", "456")?;
            Ok(())
        }).unwrap();
        assert!(store.business_lookup_chats(10).unwrap().is_empty());
        let reader = Reader::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let chats = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(chats.len(), 1);
        assert_eq!(chats[0].chat.id, pn);
        assert!(chats[0].verified);
    }

    #[test]
    fn unverified_business_is_asked_again_soon_and_after_a_lid_merge() {
        let dir = tempfile::tempdir().unwrap();
        let mut store = Store::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let lid = "321@lid";
        let pn = "654@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            b.ensure_chat(OFFICIAL_WHATSAPP_JID, chat_kind::USER)?;
            b.set_business_name(OFFICIAL_WHATSAPP_JID, Some("WhatsApp"), Some(true))?;
            // A business whose level didn't come back: due again in 10 min.
            b.set_business_retry(lid, 600)
        }).unwrap();
        // The official account is never looked up; the retry isn't due yet.
        assert!(store.business_lookup_chats(10).unwrap().is_empty());
        store.batch(|b| {
            b.set_business_retry(lid, -1)?;
            Ok(())
        }).unwrap();
        assert_eq!(store.business_lookup_chats(10).unwrap(), vec![lid.to_owned()]);
        // Checked under its privacy id, then merged: asked again as the number.
        store.batch(|b| {
            b.set_business_checked(lid)?;
            b.merge_lid("321", "654")?;
            Ok(())
        }).unwrap();
        assert_eq!(store.business_lookup_chats(10).unwrap(), vec![pn.to_owned()]);
        let reader = Reader::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        assert_eq!(reader.chat_title(OFFICIAL_WHATSAPP_JID).unwrap().as_deref(), Some("WhatsApp"));
    }

    #[test]
    fn encrypted_and_rejects_wrong_key() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(1)).unwrap();
        store.batch(|b| b.upsert_message(&msg("c", "1", 10, "hello")).map(|_| ())).unwrap();
        drop(store);
        let bytes = std::fs::read(&path).unwrap();
        assert!(!bytes.windows(5).any(|w| w == b"hello"), "plaintext found in archive");
        assert!(!bytes.starts_with(b"SQLite format 3"), "archive header is plaintext");
        assert!(Reader::open(&path, &key(2)).is_err());
        assert!(Reader::open(&path, &key(1)).is_ok());
    }

    #[test]
    fn keyset_paging_is_ordered_and_complete() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(7)).unwrap();
        let ids: Vec<String> = (0..1000).map(|i| i.to_string()).collect();
        store
            .batch(|b| {
                for (i, id) in ids.iter().enumerate() {
                    // Equal timestamps in runs of 3 exercise the seq tiebreak.
                    b.upsert_message(&msg("chat", id, (i / 3) as i64, "x"))?;
                }
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(7)).unwrap();
        let mut seen = Vec::new();
        let mut anchor = None;
        loop {
            let page = reader.messages_before("chat", anchor, 64).unwrap();
            if page.is_empty() {
                break;
            }
            anchor = Some(page[0].anchor());
            for m in page.into_iter().rev() {
                seen.push(m.id);
            }
        }
        let expected: Vec<String> = ids.iter().rev().cloned().collect();
        assert_eq!(seen, expected);

        let around = reader.messages_around("chat", Anchor { ts: 100, seq: 301 }, 2, 2).unwrap();
        let got: Vec<&str> = around.iter().map(|m| m.id.as_str()).collect();
        assert_eq!(got, ["298", "299", "300", "301", "302"]);
    }

    #[test]
    fn upsert_is_idempotent_and_status_only_advances() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(3)).unwrap();
        let mine = NewMessage { from_me: true, status: status::PENDING, ..msg("c", "a", 1, "t") };
        let (s1, inserted1) = store.batch(|b| b.upsert_message(&mine)).unwrap();
        let (s2, inserted2) = store.batch(|b| b.upsert_message(&mine)).unwrap();
        assert_eq!(s1, s2);
        assert!(inserted1 && !inserted2);
        store.batch(|b| b.advance_status("c", "a", status::READ)).unwrap();
        assert!(!store.batch(|b| b.advance_status("c", "a", status::DELIVERED)).unwrap());
        let reader = Reader::open(&path, &key(3)).unwrap();
        let rows = reader.messages_before("c", None, 10).unwrap();
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].status, status::READ);
    }

    fn open_tmp(b: u8) -> (tempfile::TempDir, std::path::PathBuf, Store) {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let store = Store::open(&path, &key(b)).unwrap();
        (dir, path, store)
    }

    fn row(path: &Path, b: u8, chat: &str, id: &str) -> MessageRow {
        let reader = Reader::open(path, &key(b)).unwrap();
        reader.messages_by_id(chat, &[id.to_owned()]).unwrap().pop().expect("message stored")
    }

    const ALICE: &str = "s@s.whatsapp.net";

    #[test]
    fn operations_before_their_message_wait_for_it() {
        let (_d, path, mut store) = open_tmp(10);
        store
            .batch(|b| {
                assert!(!b.edit_message("c", "m", ALICE, "edited", 5)?);
                assert!(!b.edit_message("c", "r", ALICE, "edited", 5)?);
                assert!(!b.revoke_message("c", "r", ALICE, false)?);
                b.upsert_message(&msg("c", "m", 1, "original"))?;
                b.upsert_message(&msg("c", "r", 1, "secret"))?;
                Ok(())
            })
            .unwrap();
        let m = row(&path, 10, "c", "m");
        assert_eq!((m.text.as_deref(), m.edited), (Some("edited"), true));
        let r = row(&path, 10, "c", "r");
        assert_eq!((r.text, r.kind), (None, content::kind::REVOKED));
        let left: i64 = store.conn.query_row("SELECT count(*) FROM pending_ops", [], |r| r.get(0)).unwrap();
        assert_eq!(left, 0);
    }

    #[test]
    fn redelivered_original_keeps_edit_and_revoke() {
        let (_d, path, mut store) = open_tmp(11);
        store
            .batch(|b| {
                b.upsert_message(&msg("c", "m", 1, "original"))?;
                b.upsert_message(&msg("c", "r", 1, "secret"))?;
                assert!(b.edit_message("c", "m", ALICE, "new", 5)?);
                assert!(!b.edit_message("c", "m", ALICE, "older edit", 3)?);
                assert!(b.revoke_message("c", "r", ALICE, false)?);
                // History sync re-delivers both originals.
                b.upsert_message(&msg("c", "m", 1, "original"))?;
                b.upsert_message(&NewMessage { raw: Some(b"proto"), ..msg("c", "r", 1, "secret") })?;
                assert!(!b.edit_message("c", "r", ALICE, "revived", 9)?);
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 11, "c", "m").text.as_deref(), Some("new"));
        let r = row(&path, 11, "c", "r");
        assert_eq!((r.text, r.kind), (None, content::kind::REVOKED));
        let raw: Option<Vec<u8>> = store
            .conn
            .query_row("SELECT raw FROM messages WHERE id = 'r'", [], |r| r.get(0))
            .unwrap();
        assert_eq!(raw, None, "revoked content must not come back");
    }

    #[test]
    fn a_received_broadcast_moves_to_its_senders_chat() {
        let (_d, path, mut store) = open_tmp(12);
        let sender = "5541999990000@s.whatsapp.net";
        let list = "1720204483@broadcast";
        store
            .batch(|b| {
                b.ensure_chat(list, chat_kind::BROADCAST)?;
                b.upsert_message(&NewMessage { chat: list, id: "b1", sender, ts: 50, text: Some("promo"), ..Default::default() })?;
                // Our own list, with what we sent to it, stays a list.
                b.ensure_chat("99@broadcast", chat_kind::BROADCAST)?;
                b.upsert_message(&NewMessage { chat: "99@broadcast", id: "o1", sender: "me@s.whatsapp.net", from_me: true, ts: 60, text: Some("mine"), ..Default::default() })?;
                assert_eq!(b.rehome_received_broadcasts()?, 1);
                assert_eq!(b.rehome_received_broadcasts()?, 0, "nothing left to move");
                assert!(b.message_exists(sender, "b1")?);
                assert!(!b.message_exists(list, "b1")?);
                assert!(b.message_exists("99@broadcast", "o1")?);
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 12, sender, "b1").text.as_deref(), Some("promo"));
        let reader = Reader::open(&path, &key(12)).unwrap();
        let kinds: Vec<(String, i64)> = reader.conn.prepare("SELECT id, kind FROM chats ORDER BY id").unwrap()
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?))).unwrap().collect::<rusqlite::Result<_>>().unwrap();
        assert_eq!(kinds, vec![(sender.to_owned(), chat_kind::USER), ("99@broadcast".to_owned(), chat_kind::BROADCAST)]);
    }

    #[test]
    fn only_group_admins_revoke_for_others_once_the_roster_is_known() {
        let (_d, _path, mut store) = open_tmp(12);
        store
            .batch(|b| {
                // Roster not fetched yet: not second-guessed.
                assert!(b.may_revoke_others("g@g.us", "m@s.whatsapp.net")?);
                b.set_group_info("g@g.us", &GroupInfo {
                    members: vec![
                        ("admin@s.whatsapp.net".into(), 1),
                        ("owner@s.whatsapp.net".into(), 2),
                        ("m@s.whatsapp.net".into(), 0),
                    ],
                    ..Default::default()
                })?;
                assert!(b.may_revoke_others("g@g.us", "admin@s.whatsapp.net")?);
                assert!(b.may_revoke_others("g@g.us", "owner@s.whatsapp.net")?);
                assert!(!b.may_revoke_others("g@g.us", "m@s.whatsapp.net")?);
                assert!(!b.may_revoke_others("g@g.us", "stranger@s.whatsapp.net")?);
                Ok(())
            })
            .unwrap();
    }

    #[test]
    fn only_the_sender_edits_or_revokes_except_group_revoke() {
        let (_d, path, mut store) = open_tmp(12);
        let mallory = "m@s.whatsapp.net";
        store
            .batch(|b| {
                b.upsert_message(&msg("c", "1", 1, "hi"))?;
                assert!(!b.edit_message("c", "1", mallory, "forged", 5)?);
                assert!(!b.revoke_message("c", "1", mallory, false)?);
                // A forged edit queued before the message must not apply either.
                b.edit_message("c", "2", mallory, "forged", 5)?;
                b.upsert_message(&msg("c", "2", 1, "real"))?;
                b.upsert_message(&msg("g@g.us", "3", 1, "spam"))?;
                assert!(b.revoke_message("g@g.us", "3", "admin@s.whatsapp.net", true)?);
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 12, "c", "1").text.as_deref(), Some("hi"));
        assert_eq!(row(&path, 12, "c", "2").text.as_deref(), Some("real"));
        assert_eq!(row(&path, 12, "g@g.us", "3").kind, content::kind::REVOKED);
    }

    #[test]
    fn favorites_are_replaced_in_the_phones_order() {
        let (_d, path, mut store) = open_tmp(13);
        let list = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        store.batch(|b| b.set_favorites(&list(&["b", "a", "c"]))).unwrap();
        store.batch(|b| b.set_favorites(&list(&["c", "b"]))).unwrap();
        let reader = Reader::open(&path, &key(13)).unwrap();
        assert_eq!(reader.favorites().unwrap(), ["c", "b"]);
    }

    #[test]
    fn every_uploaded_kind_is_sent_after_its_upload() {
        // An uploaded file is only dispatched while is_unsent_media says so;
        // a kind missing there stays pending forever (stickers once did).
        use content::kind;
        let (_d, _path, mut store) = open_tmp(13);
        let kinds = [kind::IMAGE, kind::VIDEO, kind::VOICE, kind::AUDIO, kind::DOCUMENT, kind::STICKER];
        store
            .batch(|b| {
                for (i, k) in kinds.iter().enumerate() {
                    let id = format!("m{i}");
                    b.upsert_message(&NewMessage { from_me: true, status: status::PENDING, kind: *k, ..msg("c", &id, 1, "") })?;
                }
                Ok(())
            })
            .unwrap();
        for i in 0..kinds.len() {
            assert!(store.is_unsent_media("c", &format!("m{i}")).unwrap(), "kind {} is not sent after upload", kinds[i]);
        }
    }

    #[test]
    fn receipt_before_message_and_outbox() {
        let (_d, path, mut store) = open_tmp(13);
        let mine = |id| NewMessage { from_me: true, status: status::PENDING, ..msg("c", id, 1, "t") };
        store
            .batch(|b| {
                // Read receipt for a message sent from the phone, before its echo.
                assert!(!b.advance_status("c", "p", status::READ)?);
                b.upsert_message(&NewMessage { status: status::SENT, ..mine("p") })?;
                b.upsert_message(&mine("q"))?;
                b.upsert_message(&mine("r"))?;
                b.advance_status("c", "r", status::SENT)?;
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 13, "c", "p").status, status::READ);
        let outbox: Vec<String> = store.outbox().unwrap().into_iter().map(|o| o.id).collect();
        assert_eq!(outbox, ["q"]);
    }

    #[test]
    fn display_name_precedence_is_one_rule_everywhere() {
        let (_d, path, mut store) = open_tmp(14);
        let saved = "100@s.whatsapp.net";
        let empty_full = "200@s.whatsapp.net";
        let business = "300@s.whatsapp.net";
        let lid = "400@lid";
        let bare_lid = "500@lid";
        store
            .batch(|b| {
                for (jid, text) in [(saved, "a"), (empty_full, "b"), (business, "c"), (lid, "d"), (bare_lid, "e")] {
                    b.ensure_chat(jid, chat_kind::USER)?;
                    b.upsert_message(&NewMessage { sender: jid, ..msg(jid, text, 1, "hi") })?;
                }
                // A push name never outranks a saved name.
                b.set_push_name(saved, "Pushy")?;
                b.contact_names(saved, Some("Saved Full"), Some("Saved"), 1)?;
                // An empty full name falls through to the first name.
                b.contact_names(empty_full, Some(""), Some("First"), 1)?;
                b.set_push_name(empty_full, "Pushy")?;
                // A business name beats the push name.
                b.set_push_name(business, "Pushy")?;
                b.set_business_name(business, Some("Shop"), None)?;
                b.set_push_name(lid, "Lid Push")?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(14)).unwrap();
        let titles: HashMap<String, Option<String>> = reader.chat_list(false, 0, 10).unwrap().into_iter()
            .map(|r| (r.chat.id, r.title)).collect();
        assert_eq!(titles[saved].as_deref(), Some("Saved Full"));
        assert_eq!(titles[empty_full].as_deref(), Some("First"));
        assert_eq!(titles[business].as_deref(), Some("Shop"));
        assert_eq!(titles[lid].as_deref(), Some("~Lid Push"));
        assert_eq!(titles[bare_lid], None, "the UI shows Unknown contact");
        // Senders follow the same rule.
        assert_eq!(row(&path, 14, empty_full, "b").sender_name.as_deref(), Some("First"));
        assert_eq!(row(&path, 14, business, "c").sender_name.as_deref(), Some("Shop"));
        assert_eq!(row(&path, 14, lid, "d").sender_name.as_deref(), Some("~Lid Push"));
        assert_eq!(store.contact_name(saved).unwrap().as_deref(), Some("Saved Full"));
        assert_eq!(reader.chat_title(empty_full).unwrap().as_deref(), Some("First"));
        assert_eq!(reader.chat_title(lid).unwrap().as_deref(), Some("~Lid Push"));
        // Saved: a name of its own; a push or business name isn't one, and
        // the senders' flag says the same.
        assert!(reader.contact_saved(saved).unwrap());
        assert!(reader.contact_saved(empty_full).unwrap());
        assert!(!reader.contact_saved(business).unwrap());
        assert!(!reader.contact_saved(lid).unwrap());
        assert!(!reader.contact_saved(bare_lid).unwrap());
        assert!(!reader.contact_saved("999@s.whatsapp.net").unwrap(), "no contact row at all");
        assert!(row(&path, 14, empty_full, "b").sender_saved);
        assert!(!row(&path, 14, business, "c").sender_saved);
    }

    fn count(store: &mut Store, sql: &str) -> i64 {
        store.batch(|b| Ok(b.tx.query_row(sql, [], |r| r.get::<_, i64>(0))?)).unwrap()
    }

    #[test]
    fn merge_lid_moves_pictures_marks_labels_pins_counts_and_timers() {
        let (_d, _path, mut store) = open_tmp(14);
        let lid = "900@lid";
        let pn = "955@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            b.upsert_message(&NewMessage { sender: lid, kind: content::kind::IMAGE, ..msg(lid, "img", 1, "") })?;
            b.upsert_message(&NewMessage { sender: lid, ..msg(lid, "txt", 2, "hi") })?;
            b.set_media_unavailable(lid, "img", true)?;
            b.set_pin(lid, "txt", true, 10, 0)?;
            b.tx.execute("INSERT INTO chat_labels (label, chat) VALUES ('7', ?1)", [lid])?;
            b.tx.execute("INSERT OR IGNORE INTO shared_media_index (chat, category, ts, seq, msg_id)
                SELECT chat, 1, ts, seq, id FROM messages WHERE chat = ?1 AND id = 'img'", [lid])?;
            // The LID has the newer picture with a file; the PN an older, empty one.
            b.set_picture(lid, "p-new", "cache-new", 200)?;
            b.set_picture(pn, "p-old", "", 100)?;
            b.set_full_picture(lid, "f1", "full-1", 50)?;
            b.set_contact_ephemeral(lid, 86_400, 30)?;
            b.set_contact_ephemeral(pn, 604_800, 20)?;
            // An outgoing op still pending under the LID.
            b.tx.execute("INSERT INTO pending_ops (chat, target, op, author, created) VALUES (?1, 'txt', 1, ?1, 1)", [lid])?;
            assert!(b.set_lid("900", "955")?);
            b.merge_lid("900", "955")
        }).unwrap();
        let snapshot = |store: &mut Store| -> Vec<i64> {
            vec![
                count(store, "SELECT count(*) FROM media_unavailable WHERE chat = '955@s.whatsapp.net' AND id = 'img'"),
                count(store, "SELECT count(*) FROM pins WHERE chat = '955@s.whatsapp.net'"),
                count(store, "SELECT count(*) FROM chat_labels WHERE chat = '955@s.whatsapp.net' AND label = '7'"),
                count(store, "SELECT coalesce(sum(count), 0) FROM shared_media_counts WHERE chat = '955@s.whatsapp.net'"),
                count(store, "SELECT count(*) FROM pictures WHERE jid = '955@s.whatsapp.net' AND cache_name = 'cache-new' AND checked = 200"),
                count(store, "SELECT count(*) FROM full_pictures WHERE jid = '955@s.whatsapp.net' AND cache_name = 'full-1'"),
                count(store, "SELECT count(*) FROM contact_ephemeral WHERE jid = '955@s.whatsapp.net' AND duration = 86400"),
                count(store, "SELECT count(*) FROM pending_ops WHERE chat = '955@s.whatsapp.net' AND author = '955@s.whatsapp.net'"),
                // No orphans left under the LID.
                count(store, "SELECT (SELECT count(*) FROM media_unavailable WHERE chat = '900@lid')
                    + (SELECT count(*) FROM pins WHERE chat = '900@lid') + (SELECT count(*) FROM chat_labels WHERE chat = '900@lid')
                    + (SELECT count(*) FROM shared_media_counts WHERE chat = '900@lid') + (SELECT count(*) FROM pictures WHERE jid = '900@lid')
                    + (SELECT count(*) FROM full_pictures WHERE jid = '900@lid') + (SELECT count(*) FROM contact_ephemeral WHERE jid = '900@lid')
                    + (SELECT count(*) FROM pending_ops WHERE chat = '900@lid')"),
            ]
        };
        let first = snapshot(&mut store);
        assert_eq!(first, vec![1, 1, 1, 1, 1, 1, 1, 1, 0]);
        // Merging twice changes nothing.
        assert!(!store.batch(|b| b.merge_lid("900", "955")).unwrap());
        assert_eq!(snapshot(&mut store), first);
        assert_eq!(store.batch(|b| b.link_lid("900", "955")).unwrap(), LidLink::Known);
    }

    #[test]
    fn a_conflicting_lid_mapping_does_not_merge() {
        let (_d, _path, mut store) = open_tmp(14);
        store.batch(|b| {
            b.ensure_chat("911@lid", chat_kind::USER)?;
            b.upsert_message(&NewMessage { sender: "911@lid", ..msg("911@lid", "a", 1, "x") })?;
            assert_eq!(b.link_lid("910", "1555")?, LidLink::New);
            // The number is taken by another LID, and the LID by another number.
            assert_eq!(b.link_lid("911", "1555")?, LidLink::Conflict);
            assert_eq!(b.link_lid("910", "1666")?, LidLink::Conflict);
            Ok(())
        }).unwrap();
        assert_eq!(count(&mut store, "SELECT count(*) FROM chats WHERE id = '911@lid'"), 1);
        assert_eq!(count(&mut store, "SELECT count(*) FROM lids"), 1);
        // An announced number change moves the LID explicitly.
        assert!(store.batch(|b| b.relink_lid("910", "1666")).unwrap());
        assert_eq!(count(&mut store, "SELECT count(*) FROM lids WHERE lid = '910' AND pn = '1666'"), 1);
    }

    #[test]
    fn merged_business_badge_follows_the_newer_lookup() {
        let (_d, _path, mut store) = open_tmp(14);
        store.batch(|b| {
            b.tx.execute("INSERT INTO business_names (jid, name, verified, ts) VALUES ('920@lid', 'Shop', 1, 10)", [])?;
            b.tx.execute("INSERT INTO business_names (jid, name, verified, ts) VALUES ('1920@s.whatsapp.net', 'Shop', 0, 20)", [])?;
            b.merge_lid("920", "1920")
        }).unwrap();
        assert_eq!(count(&mut store, "SELECT verified FROM business_names WHERE jid = '1920@s.whatsapp.net'"), 0,
            "a newer lookup that revoked the badge wins over an older verified one");
    }

    #[test]
    fn contacts_chats_and_mappings_converge_in_any_order() {
        type Step = fn(&Batch) -> Result<()>;
        let contact: Step = |b| b.contact_names("777@s.whatsapp.net", Some("Saved"), Some("Sa"), 5).map(|_| ());
        let chat: Step = |b| {
            b.ensure_chat("770@lid", chat_kind::USER)?;
            b.set_push_name("770@lid", "Push")?;
            b.upsert_message(&NewMessage { sender: "770@lid", ..msg("770@lid", "m", 1, "hi") }).map(|_| ())
        };
        let mapping: Step = |b| { if b.set_lid("770", "777")? { b.merge_lid("770", "777")?; } Ok(()) };
        let mut results = Vec::new();
        for order in [[contact, chat, mapping], [chat, contact, mapping], [mapping, contact, chat], [mapping, chat, contact]] {
            let (_d, path, mut store) = open_tmp(14);
            store.batch(|b| {
                for step in order { step(b)?; }
                // In the app canonical() keys a chat arriving after its
                // mapping by number; a second merge stands in for that here.
                b.merge_lid("770", "777").map(|_| ())
            }).unwrap();
            let reader = Reader::open(&path, &key(14)).unwrap();
            let list: Vec<(String, Option<String>)> = reader.chat_list(false, 0, 10).unwrap().into_iter()
                .map(|r| (r.chat.id, r.title)).collect();
            results.push(list);
        }
        assert_eq!(results[0], vec![("777@s.whatsapp.net".to_string(), Some("Saved".to_string()))]);
        assert!(results.iter().all(|r| *r == results[0]), "{results:?}");
    }

    #[test]
    fn a_removed_contact_keeps_a_later_push_name_only_as_a_push_name() {
        let (_d, path, mut store) = open_tmp(14);
        let jid = "780@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(jid, chat_kind::USER)?;
            b.upsert_message(&NewMessage { sender: jid, ..msg(jid, "m", 1, "hi") })?;
            b.contact_names(jid, Some("Saved"), Some("Sa"), 10)?;
            // Removed on the phone, then a stale history push name.
            b.contact_names(jid, Some(""), Some(""), 20)?;
            b.contact_names(jid, Some("Saved"), Some("Sa"), 15)?; // older app-state value: ignored
            b.set_push_name(jid, "Push")
        }).unwrap();
        let reader = Reader::open(&path, &key(14)).unwrap();
        assert_eq!(reader.chat_list(false, 0, 10).unwrap()[0].title.as_deref(), Some("Push"));
        assert_eq!(count(&mut store, "SELECT count(*) FROM contacts WHERE jid = '780@s.whatsapp.net' AND full_name IS NULL AND first_name IS NULL"), 1);
    }

    #[test]
    fn lid_chat_merges_into_phone_number_chat() {
        let (_d, path, mut store) = open_tmp(14);
        let lid = "999@lid";
        let pn = "555@s.whatsapp.net";
        store
            .batch(|b| {
                b.ensure_chat(lid, chat_kind::USER)?;
                b.set_push_name(lid, "Bob")?;
                b.upsert_message(&NewMessage { sender: lid, ..msg(lid, "a", 1, "via lid") })?;
                b.upsert_message(&NewMessage { sender: lid, ..msg(lid, "dup", 2, "both") })?;
                b.add_unread(lid, 2)?;
                b.ensure_chat(pn, chat_kind::USER)?;
                b.upsert_message(&NewMessage { sender: pn, ..msg(pn, "dup", 2, "both") })?;
                b.ensure_chat("g@g.us", chat_kind::GROUP)?;
                b.upsert_message(&NewMessage { sender: lid, ..msg("g@g.us", "g1", 3, "in group") })?;
                assert!(b.merge_lid("999", "555")?);
                assert!(!b.merge_lid("999", "555")?);
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(14)).unwrap();
        let list = reader.chat_list(false, 0, 10).unwrap();
        let ids: Vec<&str> = list.iter().map(|c| c.chat.id.as_str()).collect();
        assert_eq!(ids, ["g@g.us", pn]);
        assert_eq!(reader.message_count(pn).unwrap(), 2);
        assert_eq!(list[1].title.as_deref(), Some("Bob"));
        assert_eq!(list[1].chat.unread, 2);
        let g = row(&path, 14, "g@g.us", "g1");
        assert_eq!((g.sender.as_str(), g.sender_name.as_deref()), (pn, Some("Bob")));
    }

    #[test]
    fn empty_push_name_is_ignored_and_merge_lid_recovers_from_empty_row() {
        let (_d, path, mut store) = open_tmp(16);
        let lid = "888@lid";
        let pn = "554199186001@s.whatsapp.net";
        store
            .batch(|b| {
                b.ensure_chat("g@g.us", chat_kind::GROUP)?;
                b.set_push_name(pn, "Maria")?;
                b.set_push_name(pn, "")?;
                b.set_push_name(pn, "   ")?;
                b.upsert_message(&NewMessage { sender: pn, ..msg("g@g.us", "m1", 1, "oi") })?;

                b.set_push_name(lid, "Joao")?;
                // Simulate a pre-existing empty push_name on another PN row.
                let pn2 = "554199687027@s.whatsapp.net";
                b.tx.execute("INSERT INTO contacts (jid, push_name) VALUES (?1, '')", [pn2])?;
                b.upsert_message(&NewMessage { sender: pn2, ..msg("g@g.us", "m2", 2, "bom dia") })?;
                b.merge_lid("888", "554199687027")?;
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 16, "g@g.us", "m1").sender_name.as_deref(), Some("Maria"));
        assert_eq!(row(&path, 16, "g@g.us", "m2").sender_name.as_deref(), Some("Joao"));
    }

    #[test]
    fn migrates_v1_archive() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        {
            let flags = OpenFlags::SQLITE_OPEN_READ_WRITE | OpenFlags::SQLITE_OPEN_CREATE;
            let conn = open_keyed(&path, &key(15), flags).unwrap();
            conn.execute_batch(
                "CREATE TABLE chats (id TEXT PRIMARY KEY, name TEXT, kind INTEGER NOT NULL DEFAULT 0,
                    last_ts INTEGER NOT NULL DEFAULT 0, unread INTEGER NOT NULL DEFAULT 0,
                    pinned INTEGER NOT NULL DEFAULT 0, muted_until INTEGER NOT NULL DEFAULT 0,
                    archived INTEGER NOT NULL DEFAULT 0);
                 CREATE TABLE messages (seq INTEGER PRIMARY KEY, chat TEXT NOT NULL, id TEXT NOT NULL,
                    sender TEXT NOT NULL, from_me INTEGER NOT NULL, ts INTEGER NOT NULL, kind INTEGER NOT NULL,
                    text TEXT, status INTEGER NOT NULL DEFAULT 0, edited INTEGER NOT NULL DEFAULT 0, raw BLOB,
                    UNIQUE (chat, id));
                 INSERT INTO messages (chat, id, sender, from_me, ts, kind) VALUES ('c', 'gone', 's', 0, 1, 10);
                 INSERT INTO chats (id, muted_until) VALUES ('c', -1);
                 PRAGMA user_version = 1;",
            )
            .unwrap();
        }
        let mut store = Store::open(&path, &key(15)).unwrap();
        store
            .batch(|b| {
                b.upsert_message(&msg("c", "gone", 1, "resurrected?"))?;
                Ok(())
            })
            .unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        assert_eq!(store.chat_mutes("c").unwrap(), ChatMutes { synced_until: -1, local_until: 0 });
        assert_eq!(row(&path, 15, "c", "gone").text, None);
    }

    /// Delivery order must not matter: every permutation of the same events
    /// (with duplicates, as sync and live delivery overlap) ends in one state.
    #[test]
    fn final_state_is_independent_of_delivery_order() {
        #[derive(Clone, Copy, Debug)]
        enum Ev {
            Original(&'static str),
            Edit(&'static str, &'static str, i64),
            Revoke(&'static str),
            Status(&'static str, i64),
        }
        // Message "e": two edits by the sender and a forged one. Message "x":
        // revoked, with an edit racing the revoke. Message "s": ours, receipts.
        let events = [
            Ev::Original("e"),
            Ev::Original("e"),
            Ev::Edit("e", ALICE, 2),
            Ev::Edit("e", ALICE, 3),
            Ev::Edit("e", "m@s.whatsapp.net", 9),
            Ev::Original("x"),
            Ev::Edit("x", ALICE, 4),
            Ev::Revoke("x"),
            Ev::Original("x"),
            Ev::Original("s"),
            Ev::Status("s", status::DELIVERED),
            Ev::Status("s", status::READ),
            Ev::Status("s", status::SENT),
            Ev::Original("s"),
        ];
        let mut state = 0x9e37_79b9_7f4a_7c15u64;
        let mut next = move || {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            state
        };
        let (_d, path, mut store) = open_tmp(16);
        for round in 0..200 {
            let mut order = events.to_vec();
            for i in (1..order.len()).rev() {
                order.swap(i, (next() % (i as u64 + 1)) as usize);
            }
            let chat = format!("c{round}");
            store
                .batch(|b| {
                    b.ensure_chat(&chat, chat_kind::USER)?;
                    for ev in &order {
                        match *ev {
                            Ev::Original("s") => {
                                b.upsert_message(&NewMessage {
                                    from_me: true,
                                    status: status::PENDING,
                                    ..msg(&chat, "s", 1, "mine")
                                })?;
                            }
                            Ev::Original(id) => {
                                b.upsert_message(&msg(&chat, id, 1, "orig"))?;
                            }
                            Ev::Edit(id, author, ts) => {
                                b.edit_message(&chat, id, author, &format!("edit{ts}"), ts)?;
                            }
                            Ev::Revoke(id) => {
                                b.revoke_message(&chat, id, ALICE, false)?;
                            }
                            Ev::Status(id, st) => {
                                b.advance_status(&chat, id, st)?;
                            }
                        }
                    }
                    Ok(())
                })
                .unwrap();
            let e = row(&path, 16, &chat, "e");
            assert_eq!((e.text.as_deref(), e.edited), (Some("edit3"), true), "order {order:?}");
            let x = row(&path, 16, &chat, "x");
            assert_eq!((x.text.as_deref(), x.kind), (None, content::kind::REVOKED), "order {order:?}");
            assert_eq!(row(&path, 16, &chat, "s").status, status::READ, "order {order:?}");
            let reader = Reader::open(&path, &key(16)).unwrap();
            assert_eq!(reader.message_count(&chat).unwrap(), 3);
        }
        let left: i64 = store.conn.query_row("SELECT count(*) FROM pending_ops", [], |r| r.get(0)).unwrap();
        // Every parked operation, forged ones included, is consumed when its
        // target arrives.
        assert_eq!(left, 0);
        let integrity = Reader::open(&path, &key(16)).unwrap().integrity().unwrap();
        assert_eq!(integrity.violations(), 0, "{integrity:?}");
    }

    #[test]
    fn history_edit_without_original_becomes_the_message() {
        let (_d, path, mut store) = open_tmp(18);
        let mallory = "m@s.whatsapp.net";
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                // Only the edit is in history: it becomes the message.
                assert!(b.edit_or_stub("c", "e", ALICE, false, "fixed typo", 50, 0)?);
                // A forged edit for another id makes a stub under its own author.
                b.edit_or_stub("c", "f", mallory, false, "forged", 60, 0)?;
                Ok(())
            })
            .unwrap();
        let e = row(&path, 18, "c", "e");
        assert_eq!((e.text.as_deref(), e.edited, e.ts, e.sender.as_str()), (Some("fixed typo"), true, 50, ALICE));
        store
            .batch(|b| {
                // The originals turn up later (e.g. "load older").
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, ..msg("c", "e", 10, "fixd typo") })?;
                b.upsert_message(&msg("c", "f", 20, "real text"))?;
                // A later edit still applies over the stub's text.
                assert!(b.edit_or_stub("c", "e", ALICE, false, "final", 70, 0)?);
                Ok(())
            })
            .unwrap();
        let e = row(&path, 18, "c", "e");
        assert_eq!((e.text.as_deref(), e.kind, e.ts, e.edited), (Some("final"), content::kind::IMAGE, 10, true));
        let f = row(&path, 18, "c", "f");
        assert_eq!((f.text.as_deref(), f.sender.as_str(), f.edited), (Some("real text"), ALICE, false));
        let i = Reader::open(&path, &key(18)).unwrap().integrity().unwrap();
        assert_eq!(i.violations(), 0, "{i:?}");
    }

    #[test]
    fn chat_media_lists_photos_and_videos_in_order() {
        let (_d, path, mut store) = open_tmp(28);
        store
            .batch(|b| {
                b.upsert_message(&NewMessage { kind: content::kind::VIDEO, raw: Some(b"v"), ..msg("c", "late", 30, "") })?;
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(b"i"), ..msg("c", "early", 10, "") })?;
                b.upsert_message(&msg("c", "text", 20, "not media"))?;
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(b"i"), ..msg("d", "other", 15, "") })?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(28)).unwrap();
        assert_eq!(reader.chat_media_window("c", 0, None, 10, 0).unwrap(), ["early", "late"]);
    }

    #[test]
    fn shared_media_and_common_groups() {
        let (_dir, path, mut store) = open_tmp(33);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&NewMessage { kind: content::kind::DOCUMENT, ..msg("c", "f", 1, "a.pdf") })?;
                b.upsert_message(&msg("c", "l", 2, "see https://example.com"))?;
                b.upsert_message(&msg("c", "t", 3, "plain"))?;
                b.upsert_message(&NewMessage { kind: content::kind::VOICE, ..msg("c", "v", 4, "") })?;
                b.set_group_info(
                    "g@g.us",
                    &GroupInfo { my_role: 0, members: vec![("c".into(), 0)], ..Default::default() },
                )?;
                b.set_group_info(
                    "left@g.us",
                    &GroupInfo { my_role: -1, members: vec![("c".into(), 0)], ..Default::default() },
                )
            })
            .unwrap();
        let reader = Reader::open(&path, &key(33)).unwrap();
        assert_eq!(reader.shared_counts("c").unwrap(), [0, 1, 1, 1]);
        let links = reader.shared_media_page("c", shared_category::LINKS, None, 10, true, None).unwrap();
        assert_eq!(links.items.iter().map(|row| row.id.as_str()).collect::<Vec<_>>(), ["l"]);
        assert_eq!(reader.common_groups("c").unwrap(), vec!["g@g.us".to_string()]);
    }

    #[test]
    fn recent_stickers_are_ours_minus_removed() {
        let (_dir, path, mut store) = open_tmp(34);
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::waproto::whatsapp as wa;
        let sticker = |sha: u8| {
            let mut m = wa::Message::default();
            let mut s = wa::message::StickerMessage::default();
            s.file_sha256 = Some(vec![sha; 32]);
            m.sticker_message = s.into();
            m.encode_to_vec()
        };
        let (a, b, c) = (sticker(1), sticker(2), sticker(3));
        store
            .batch(|bt| {
                bt.ensure_chat("c", chat_kind::USER)?;
                for (id, ts, from_me, raw) in [("1", 10, true, &a), ("2", 20, false, &b), ("3", 30, true, &c), ("4", 5, true, &c)] {
                    bt.upsert_message(&NewMessage {
                        from_me,
                        kind: content::kind::STICKER,
                        raw: Some(raw),
                        ..msg("c", id, ts, "")
                    })?;
                }
                bt.remove_recent_sticker(&"03".repeat(32), 30)?;
                bt.set_favorite_sticker("ff", &a, 99)
            })
            .unwrap();
        let reader = Reader::open(&path, &key(34)).unwrap();
        let recent: Vec<String> = reader.recent_stickers(10, 100).unwrap().into_iter().map(|(_, id, _)| id).collect();
        assert_eq!(recent, vec!["1".to_string()]);
        assert_eq!(reader.favorite_stickers().unwrap().len(), 1);
        assert!(!reader.favorite_stickers().unwrap()[0].2);
    }

    #[test]
    fn blocklist_replaces_and_toggles() {
        let (_dir, path, mut store) = open_tmp(32);
        store.batch(|b| b.set_blocklist(&["a".into(), "b".into()])).unwrap();
        store.batch(|b| b.set_blocked("c", true)).unwrap();
        store.batch(|b| b.set_blocked("a", false)).unwrap();
        let reader = Reader::open(&path, &key(32)).unwrap();
        assert_eq!(reader.blocklist().unwrap(), vec!["b".to_string(), "c".to_string()]);
    }

    #[test]
    fn locked_chats_stay_out_of_the_list() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("l.db");
        let mut store = Store::open(&path, &key(37)).unwrap();
        store.batch(|b| {
            b.ensure_chat("a@s.whatsapp.net", 0)?;
            b.ensure_chat("b@s.whatsapp.net", 0)?;
            b.set_chat_locked("b@s.whatsapp.net", true)
        }).unwrap();
        let reader = Reader::open(&path, &key(37)).unwrap();
        let ids: Vec<String> = reader.chat_list(false, 0, 10).unwrap().into_iter().map(|c| c.chat.id).collect();
        assert_eq!(ids, ["a@s.whatsapp.net"]);
        assert!(store.chat_locked("b@s.whatsapp.net"));
        // The locked folder shows it, and only it.
        let locked: Vec<String> = reader.locked_chat_list(0, 10).unwrap().into_iter().map(|c| c.chat.id).collect();
        assert_eq!(locked, ["b@s.whatsapp.net"]);
        assert_eq!(reader.locked_summary().unwrap(), (1, 0));
        assert!(reader.locked_chat_row("b@s.whatsapp.net").unwrap().is_some());
        assert!(reader.locked_chat_row("a@s.whatsapp.net").unwrap().is_none());
        store.batch(|b| b.set_chat_locked("b@s.whatsapp.net", false)).unwrap();
        assert_eq!(reader.chat_list(false, 0, 10).unwrap().len(), 2);
        assert_eq!(reader.locked_summary().unwrap(), (0, 0));
    }

    #[test]
    fn reports_take_the_newest_incoming_messages() {
        let (_d, _path, mut store) = open_tmp(43);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                for i in 0..8 {
                    b.upsert_message(&msg("c", &format!("in{i}"), 10 + i, "x"))?;
                }
                b.upsert_message(&NewMessage { from_me: true, ..msg("c", "mine", 100, "y") })
            })
            .unwrap();
        let ids: Vec<String> = store.report_targets("c", "", 5).unwrap().into_iter().map(|t| t.0).collect();
        assert_eq!(ids, ["in7", "in6", "in5", "in4", "in3"], "our own messages are never reported");
        let one = store.report_targets("c", "in2", 1).unwrap();
        assert_eq!((one[0].0.as_str(), one[0].2), ("in2", 12));
        assert!(store.report_targets("c", "mine", 1).unwrap().is_empty());
    }

    #[test]
    fn locked_chats_stay_out_of_search_and_starred() {
        let (_d, path, mut store) = open_tmp(41);
        store
            .batch(|b| {
                b.ensure_chat("open", chat_kind::USER)?;
                b.ensure_chat("secret", chat_kind::USER)?;
                b.upsert_message(&msg("open", "1", 5, "banana bread"))?;
                b.upsert_message(&msg("secret", "2", 6, "banana split"))?;
                b.set_chat_locked("secret", true)
            })
            .unwrap();
        store.conn.execute_batch("UPDATE messages SET starred = 1;").unwrap();
        let reader = Reader::open(&path, &key(41)).unwrap();
        let global: Vec<String> = reader.search_messages("banana", 10).unwrap().into_iter().map(|h| h.chat).collect();
        assert_eq!(global, ["open"], "global search skips locked chats");
        assert_eq!(reader.search_in_chat("secret", "banana", 10).unwrap().len(), 1, "inside the unlocked chat it works");
        let starred: Vec<String> = reader.starred_messages(10).unwrap().into_iter().map(|h| h.chat).collect();
        assert_eq!(starred, ["open"], "starred messages skip locked chats");
    }

    #[test]
    fn the_calls_of_every_chat_are_listed_newest_first() {
        assert_eq!(content::kind::CALL, 13, "the index and the query name it");
        let (_d, path, mut store) = open_tmp(42);
        store
            .batch(|b| {
                for chat in ["a", "b", "secret"] {
                    b.ensure_chat(chat, chat_kind::USER)?;
                }
                let call = |chat, id, ts, text| NewMessage { kind: content::kind::CALL, ..msg(chat, id, ts, text) };
                b.upsert_message(&call("a", "1", 5, "Incoming voice call\t61"))?;
                b.upsert_message(&call("b", "2", 9, "Missed video call\t0"))?;
                b.upsert_message(&call("secret", "3", 10, "Missed voice call\t0"))?;
                b.upsert_message(&msg("a", "4", 11, "not a call"))?;
                b.set_chat_locked("secret", true)
            })
            .unwrap();
        let reader = Reader::open(&path, &key(42)).unwrap();
        let calls: Vec<(String, String)> =
            reader.call_messages(false, 10).unwrap().into_iter().map(|h| (h.chat, h.text)).collect();
        assert_eq!(calls, [
            ("b".to_owned(), "Missed video call\t0".to_owned()),
            ("a".to_owned(), "Incoming voice call\t61".to_owned()),
        ]);
        assert_eq!(reader.call_messages(false, 1).unwrap().len(), 1);
        let missed: Vec<String> = reader.call_messages(true, 10).unwrap().into_iter().map(|h| h.id).collect();
        assert_eq!(missed, ["2"], "not the one taken, nor the locked chat's");
        let plan: String = reader
            .conn
            .query_row("EXPLAIN QUERY PLAN SELECT id FROM messages m WHERE m.kind = 13 ORDER BY m.ts DESC, m.seq DESC", [], |r| r.get(3))
            .unwrap();
        assert!(plan.contains("messages_calls"), "{plan}");
    }

    #[test]
    fn keyed_chat_and_unread_queries_match_the_list() {
        let (_d, path, mut store) = open_tmp(39);
        store
            .batch(|b| {
                for id in ["a", "b", "c", "d"] {
                    b.ensure_chat(id, chat_kind::USER)?;
                }
                b.upsert_message(&msg("a", "1", 5, "hi"))?;
                b.set_archived("c", true)?;
                b.set_muted("b", i64::MAX)?;
                b.set_chat_locked("d", true)
            })
            .unwrap();
        store
            .conn
            .execute_batch("UPDATE chats SET unread = 3 WHERE id = 'a'; UPDATE chats SET unread = 2 WHERE id IN ('b', 'c', 'd');")
            .unwrap();
        let reader = Reader::open(&path, &key(39)).unwrap();
        let listed: Vec<ChatListRow> = [false, true]
            .into_iter()
            .flat_map(|archived| reader.chat_list(archived, 0, 100).unwrap())
            .collect();
        for row in &listed {
            let one = reader.chat_row(&row.chat.id).unwrap().expect("listed chat found by id");
            assert_eq!(&one, row);
        }
        assert!(reader.chat_row("d").unwrap().is_none(), "locked chats stay hidden");
        assert!(reader.chat_row("missing").unwrap().is_none());
        assert_eq!(reader.chat_row("a").unwrap().unwrap().last_text.as_deref(), Some("hi"));
        let now = 1_000;
        let mut unread: Vec<(i64, bool)> =
            reader.unread_chats().unwrap().into_iter().map(|(n, m)| (n, m.is_muted(now))).collect();
        unread.sort();
        // a (3), b muted (2), c archived (2); d locked is not counted.
        assert_eq!(unread, [(2, false), (2, true), (3, false)]);
    }

    #[test]
    fn communities_list_visible_groups_and_forget_left_ones() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("c.db");
        let mut store = Store::open(&path, &key(35)).unwrap();
        store.batch(|b| {
            b.set_community("c@g.us", "Club", &[
                ("a@g.us".into(), "Announcements".into(), 1, Some(9)),
                ("h@g.us".into(), "Hidden".into(), 4, None),
                ("o@g.us".into(), "Open".into(), 0, Some(3)),
            ])
        }).unwrap();
        let rows = store.communities().unwrap();
        // The hidden group is not listed while we are not in it.
        assert_eq!(rows.iter().map(|r| r.group.as_str()).collect::<Vec<_>>(), ["a@g.us", "o@g.us"]);
        assert!(rows.iter().all(|r| !r.joined && r.subgroups_known));
        let reader = Reader::open(&path, &key(35)).unwrap();
        assert_eq!(reader.community_of("o@g.us").unwrap(), Some(("c@g.us".into(), "Club".into())));
        store.batch(|b| b.retain_communities(&[])).unwrap();
        assert!(store.communities().unwrap().is_empty());
    }

    #[test]
    fn group_info_replaces_members() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("a.db");
        let mut store = Store::open(&path, &key(31)).unwrap();
        let info = |members: &[(&str, i64)]| GroupInfo {
            description: "d".into(),
            settings: 3,
            my_role: 1,
            members: members.iter().map(|(m, r)| (m.to_string(), *r)).collect(),
        };
        store.batch(|b| b.set_group_info("g@g.us", &info(&[("a", 2), ("b", 0)]))).unwrap();
        store.batch(|b| b.set_group_info("g@g.us", &info(&[("a", 2), ("c", 1)]))).unwrap();
        let mut got = store.group_info("g@g.us").unwrap().unwrap();
        got.members.sort();
        assert_eq!(got, info(&[("a", 2), ("c", 1)]));
        assert_eq!(store.group_info("x@g.us").unwrap(), None);
    }

    #[test]
    fn clear_chat_keeps_starred_and_chat() {
        let (_d, path, mut store) = open_tmp(33);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "a", 1, "one"))?;
                b.upsert_message(&msg("c", "b", 2, "two"))?;
                b.set_starred("c", "b", true)?;
                b.set_marked_unread("c", true)?;
                assert!(b.clear_chat("c", false)?);
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(33)).unwrap();
        let list = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!((list.len(), list[0].marked_unread, list[0].chat.unread), (1, false, 0));
        assert_eq!(reader.messages_by_id("c", &["a".to_owned(), "b".to_owned()]).unwrap().len(), 1);
    }

    #[test]
    fn receipts_keep_first_times() {
        let (_d, path, mut store) = open_tmp(32);
        store
            .batch(|b| {
                b.set_receipt("g", "m", "a", status::DELIVERED, 10)?;
                b.set_receipt("g", "m", "a", status::READ, 20)?;
                b.set_receipt("g", "m", "a", status::DELIVERED, 30)?; // late duplicate
                b.set_receipt("g", "m", "b", status::DELIVERED, 15)?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(32)).unwrap();
        assert_eq!(
            reader.receipts("g", "m").unwrap(),
            vec![("a".to_owned(), 10, 20, 0), ("b".to_owned(), 15, 0, 0)]
        );
    }

    #[test]
    fn poll_votes_tally_latest_per_voter() {
        use whatsapp_rust::waproto::whatsapp as wa;
        let (_d, path, mut store) = open_tmp(31);
        let mut creation = wa::message::PollCreationMessage::default();
        creation.name = Some("Lunch?".into());
        for name in ["Pizza", "Sushi"] {
            let mut option = wa::message::poll_creation_message::Option::default();
            option.option_name = Some(name.into());
            creation.options.push(option);
        }
        let mut m = wa::Message::default();
        m.poll_creation_message_v3 = creation.into();
        use whatsapp_rust::waproto::protobuf::Message as _;
        let raw = m.encode_to_vec();
        let pizza = content::option_hash("Pizza");
        let sushi = content::option_hash("Sushi");
        store
            .batch(|b| {
                b.set_meta("me_pn", "me@s.whatsapp.net")?;
                b.upsert_message(&NewMessage { kind: content::kind::POLL, raw: Some(&raw), ..msg("c", "p", 1, "Lunch?") })?;
                b.set_poll_vote("c", "p", "a@s.whatsapp.net", &[pizza.clone()], 10)?;
                b.set_poll_vote("c", "p", "a@s.whatsapp.net", &[sushi.clone()], 20)?; // changed mind
                b.set_poll_vote("c", "p", "a@s.whatsapp.net", &[pizza.clone()], 15)?; // late, older
                b.set_poll_vote("c", "p", "me@s.whatsapp.net", &[pizza.clone()], 30)?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(31)).unwrap();
        let poll = reader.messages_by_id("c", &["p".to_owned()]).unwrap().remove(0).poll.unwrap();
        assert_eq!((poll.counts.clone(), poll.mine.clone(), poll.voters), (vec![1, 1], vec![true, false], 2));
    }

    #[test]
    fn pins_keep_three_and_expire() {
        let (_d, path, mut store) = open_tmp(30);
        store
            .batch(|b| {
                for (n, id) in ["a", "b", "c", "d"].into_iter().enumerate() {
                    b.upsert_message(&msg("c", id, n as i64, "x"))?;
                    b.set_pin("c", id, true, 100 + n as i64, 1_000)?;
                }
                b.set_pin("c", "c", true, 200, 150)?; // re-pinned, but already over at 160
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(30)).unwrap();
        assert_eq!(reader.pins("c", 160).unwrap(), vec!["d".to_owned(), "b".to_owned()]);
        store.batch(|b| b.set_pin("c", "d", false, 0, 0)).unwrap();
        assert_eq!(reader.pins("c", 160).unwrap(), vec!["b".to_owned()]);
    }

    #[test]
    fn stars_set_and_list_across_chats() {
        let (_d, path, mut store) = open_tmp(29);
        store
            .batch(|b| {
                b.upsert_message(&msg("a", "1", 10, "first"))?;
                b.upsert_message(&msg("b", "2", 20, "second"))?;
                b.upsert_message(&msg("b", "3", 30, "not starred"))?;
                assert!(b.set_starred("a", "1", true)?);
                assert!(b.set_starred("b", "2", true)?);
                assert!(!b.set_starred("b", "2", true)?);
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(29)).unwrap();
        let ids: Vec<String> = reader.starred_messages(10).unwrap().into_iter().map(|h| h.id).collect();
        assert_eq!(ids, vec!["2".to_owned(), "1".to_owned()]);
        assert!(row(&path, 29, "a", "1").starred);
    }

    #[test]
    fn voice_notes_track_played() {
        let (_d, path, mut store) = open_tmp(27);
        store
            .batch(|b| {
                b.upsert_message(&NewMessage { kind: content::kind::VOICE, ..msg("c", "v", 1, "") })?;
                assert!(b.set_played("c", "v", false)?);
                Ok(())
            })
            .unwrap();
        assert!(!row(&path, 27, "c", "v").played);
        store.batch(|b| b.set_played("c", "v", true).map(|_| ())).unwrap();
        assert!(row(&path, 27, "c", "v").played);
    }

    #[test]
    fn actions_replay_in_order_and_count_attempts() {
        let (_d, path, mut store) = open_tmp(26);
        let (first, second) = store
            .batch(|b| Ok((b.enqueue_action("c", "m1", "{a}", 1)?, b.enqueue_action("c", "", "{b}", 2)?)))
            .unwrap();
        assert!(first < second);
        assert_eq!(store.next_action().unwrap().unwrap().payload, "{a}");
        assert_eq!(store.batch(|b| b.retry_action(first)).unwrap(), 1);
        assert_eq!(store.batch(|b| b.retry_action(first)).unwrap(), 2);
        drop(store);
        // Survives a restart.
        let mut store = Store::open(&path, &key(26)).unwrap();
        let next = store.next_action().unwrap().unwrap();
        assert_eq!((next.seq, next.attempts, next.target.as_str()), (first, 2, "m1"));
        store.batch(|b| b.finish_action(first)).unwrap();
        assert_eq!(store.next_action().unwrap().unwrap().seq, second);
        store.batch(|b| b.finish_action(second)).unwrap();
        assert_eq!(store.next_action().unwrap(), None);
    }

    #[test]
    fn failed_messages_can_be_requeued() {
        let (_d, path, mut store) = open_tmp(25);
        let mine = NewMessage { from_me: true, status: status::PENDING, ..msg("c", "m", 1, "hi") };
        store
            .batch(|b| {
                b.upsert_message(&mine)?;
                assert!(b.advance_status("c", "m", status::FAILED)?);
                assert!(b.requeue_failed("c", "m")?);
                assert!(!b.requeue_failed("c", "m")?, "only failed messages are requeued");
                Ok(())
            })
            .unwrap();
        assert_eq!(row(&path, 25, "c", "m").status, status::PENDING);
        assert_eq!(store.outbox().unwrap().len(), 1);
    }

    #[test]
    fn drafts_save_clear_and_lift_their_chat() {
        let (_d, path, mut store) = open_tmp(24);
        store
            .batch(|b| {
                b.ensure_chat("a", chat_kind::USER)?;
                b.ensure_chat("b", chat_kind::USER)?;
                b.upsert_message(&msg("a", "1", 100, "older chat"))?;
                b.upsert_message(&msg("b", "2", 200, "newer chat"))?;
                assert!(b.set_draft("a", "half typed", Some("1"), Some("https://example.com"), 300)?);
                assert!(!b.set_draft("a", "half typed", Some("1"), Some("https://example.com"), 301)?, "same draft is not a change");
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(24)).unwrap();
        assert_eq!(
            reader.draft("a").unwrap(),
            Some(("half typed".to_owned(), Some("1".to_owned()), Some("https://example.com".to_owned()))),
        );
        let list = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(list[0].chat.id, "a", "a draft newer than the last message lifts the chat");
        assert_eq!(list[0].draft.as_deref(), Some("half typed"));
        store.batch(|b| b.set_draft("a", "  ", None, None, 400).map(|_| ())).unwrap();
        assert_eq!(reader.draft("a").unwrap(), None);
        assert_eq!(reader.chat_list(false, 0, 10).unwrap()[0].chat.id, "b");
    }

    #[test]
    fn migrates_v24_drafts_to_v25() {
        let (_d, path, store) = open_tmp(25);
        store
            .conn
            .execute_batch(
                "DROP TABLE drafts;
                 CREATE TABLE drafts (
                     chat TEXT PRIMARY KEY,
                     text TEXT NOT NULL,
                     reply_to TEXT,
                     updated INTEGER NOT NULL
                 );
                 INSERT INTO drafts (chat, text, reply_to, updated) VALUES ('a', 'check https://example.com', NULL, 100);
                 PRAGMA user_version = 24;",
            )
            .unwrap();
        drop(store);
        let store = Store::open(&path, &key(25)).unwrap();
        let reader = Reader::open(&path, &key(25)).unwrap();
        assert_eq!(
            reader.draft("a").unwrap(),
            Some(("check https://example.com".to_owned(), None, None)),
        );
        drop(reader);
        drop(store);
    }

    #[test]
    fn older_history_anchor_skips_rows_only_we_have() {
        let (_d, _path, mut store) = open_tmp(27);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&NewMessage { from_me: true, status: status::PENDING, ..msg("c", "unsent", 1, "a") })?;
                b.upsert_message(&NewMessage { kind: content::kind::CALL, ..msg("c", "call", 2, "") })?;
                b.upsert_message(&msg("c", "real", 3, "b"))?;
                Ok(())
            })
            .unwrap();
        assert_eq!(store.oldest_message("c").unwrap().map(|(id, _, ts)| (id, ts)), Some(("real".to_owned(), 3)));
    }

    #[test]
    fn chat_history_state_persists_and_reconciles_on_lid_merge() {
        let (_d, path, mut store) = open_tmp(28);
        let lid = "999@lid";
        let pn = "15551234567@s.whatsapp.net";
        store
            .batch(|b| {
                b.ensure_chat(lid, chat_kind::USER)?;
                b.set_chat_history_state(lid, RemoteHistoryState::NoMore, 1_700_000_000)?;
                b.merge_lid("999", "15551234567")?;
                Ok(())
            })
            .unwrap();
        drop(store);
        let reader = Reader::open(&path, &key(28)).unwrap();
        assert_eq!(reader.chat_history_state(pn).unwrap(), RemoteHistoryState::NoMore);
        assert_eq!(reader.chat_history_state(lid).unwrap(), RemoteHistoryState::Unknown);
    }

    #[test]
    fn unavailable_media_round_trips_and_inbox_dead_letters_notifications() {
        let (_d, path, mut store) = open_tmp(26);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "m", 1, "x"))?;
                b.set_media_unavailable("c", "m", true)?;
                Ok(())
            })
            .unwrap();
        assert!(row(&path, 26, "c", "m").media_unavailable);
        store.batch(|b| b.set_media_unavailable("c", "m", false)).unwrap();
        assert!(!row(&path, 26, "c", "m").media_unavailable);

        // A history notification (kind 2) a day old that keeps failing is set
        // aside after the 6th try; a message record (kind 0) never is.
        store.conn.execute_batch(
            "INSERT INTO sync_inbox (kind, chat, sender, id, digest, payload, inserted)
               VALUES (2, 'c', 's', 'n1', x'00', x'00', unixepoch() - 90000),
                      (0, 'c', 's', 'm1', x'01', x'00', unixepoch() - 90000);",
        ).unwrap();
        let seqs: Vec<i64> = store.conn.prepare("SELECT seq FROM sync_inbox ORDER BY kind DESC").unwrap()
            .query_map([], |r| r.get(0)).unwrap().map(Result::unwrap).collect();
        for _ in 0..INBOX_MAX_ATTEMPTS {
            store.batch(|b| { b.defer_inbox(seqs[0])?; b.defer_inbox(seqs[1]) }).unwrap();
        }
        let dead: Vec<(i64, i64)> = store.conn.prepare("SELECT kind, dead FROM sync_inbox ORDER BY kind").unwrap()
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?))).unwrap().map(Result::unwrap).collect();
        assert_eq!(dead, vec![(0, 0), (2, 1)]);
        let retry_wait: i64 = store.conn.query_row(
            "SELECT retry_after - unixepoch() FROM sync_inbox WHERE kind = 0", [], |r| r.get(0)).unwrap();
        assert!((1800..=3600).contains(&retry_wait), "backoff grows, capped at an hour: {retry_wait}");
        // Only the live record keeps recovery pending.
        assert!(store.inbox_pending().unwrap());
        store.batch(|b| b.finish_inbound(seqs[1])).unwrap();
        assert!(!store.inbox_pending().unwrap());
    }

    #[test]
    fn kept_messages_survive_the_purge_until_unkept() {
        let (_d, path, mut store) = open_tmp(24);
        let now = now_secs();
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "kept", 10, "keep me"))?;
                b.upsert_message(&msg("c", "plain", 11, "never disappears"))?;
                b.set_expiry("c", "kept", now - 1)?;
                assert_eq!(b.set_kept("c", "kept", true)?, ["kept"]);
                assert!(b.set_kept("c", "kept", true)?.is_empty(), "keeping twice is not a change");
                assert!(b.set_kept("c", "plain", true)?.is_empty(), "nothing to keep without a timer");
                // A later timer update must not re-arm a kept message.
                b.set_expiry("c", "kept", now - 5)?;
                Ok(())
            })
            .unwrap();
        assert!(store.batch(|b| b.purge_expired(now)).unwrap().is_empty());
        let reader = Reader::open(&path, &key(24)).unwrap();
        assert_eq!(reader.messages_by_id("c", &["kept".into()]).unwrap().len(), 1);
        // Undo: the original deadline (already past) applies again.
        assert_eq!(store.batch(|b| b.set_kept("c", "kept", false)).unwrap(), ["kept"]);
        let expired = store.batch(|b| b.purge_expired(now)).unwrap();
        assert_eq!(expired, vec![("c".to_owned(), "kept".to_owned())]);
    }

    #[test]
    fn disappearing_messages_expire() {
        let (_d, path, mut store) = open_tmp(23);
        let now = now_secs();
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                assert!(b.set_ephemeral("c", 86_400)?);
                assert!(!b.set_ephemeral("c", 86_400)?, "unchanged timer is not a change");
                b.upsert_message(&msg("c", "old", 10, "gone soon"))?;
                b.upsert_message(&msg("c", "new", 20, "stays"))?;
                b.upsert_message(&msg("c", "plain", 5, "not disappearing"))?;
                b.set_expiry("c", "old", now - 1)?;
                b.set_expiry("c", "new", now + 200)?;
                Ok(())
            })
            .unwrap();
        assert_eq!(store.chat_ephemeral("c").unwrap(), 86_400);
        let before_purge = Reader::open(&path, &key(23)).unwrap();
        assert!(before_purge.search_in_chat("c", "gone", 10).unwrap().is_empty());
        assert!(before_purge.messages_by_id("c", &["old".into()]).unwrap().is_empty());
        assert!(!before_purge.can_export("c", "new").unwrap());
        let expired = store.batch(|b| b.purge_expired(now)).unwrap();
        assert_eq!(expired, vec![("c".to_owned(), "old".to_owned())]);
        let reader = Reader::open(&path, &key(23)).unwrap();
        let ids: Vec<String> = reader.messages_before("c", None, 10).unwrap().into_iter().map(|m| m.id).collect();
        assert_eq!(ids, vec!["plain".to_owned(), "new".to_owned()]);
        // A history re-sync of the expired message must not bring it back.
        store.batch(|b| b.upsert_message(&msg("c", "old", 10, "gone soon")).map(|_| ())).unwrap();
        let ids: Vec<String> = reader.messages_before("c", None, 10).unwrap().into_iter().map(|m| m.id).collect();
        assert!(!ids.contains(&"old".to_owned()));
    }

    #[test]
    fn v2_parked_edits_become_messages() {
        let (_d, path, mut store) = open_tmp(19);
        store
            .batch(|b| {
                b.set_meta("me_pn", "me@s.whatsapp.net")?;
                b.ensure_chat("c", chat_kind::USER)?;
                b.edit_message("c", "mine", "me@s.whatsapp.net", "my edit", 30)?;
                b.edit_message("c", "theirs", ALICE, "their edit", 40)?;
                b.edit_message("gone", "x", ALICE, "chat unknown", 40)?;
                Ok(())
            })
            .unwrap();
        // Roll the file back to a v2 layout.
        store
            .conn
            .execute_batch(
                "DROP TRIGGER messages_fts_insert;
                 DROP TRIGGER messages_fts_delete;
                 DROP TRIGGER messages_fts_update;
                 DROP TABLE messages_fts;
                 DROP INDEX messages_lid_reply;
                 DROP INDEX reactions_lid_sender;
                 DROP TABLE reactions;
                 DROP TABLE deleted;
                 ALTER TABLE messages DROP COLUMN reply_id;
                 ALTER TABLE messages DROP COLUMN reply_sender;
                 ALTER TABLE messages DROP COLUMN reply_kind;
                 ALTER TABLE messages DROP COLUMN reply_text;
                 ALTER TABLE messages DROP COLUMN forwarded;
                 ALTER TABLE messages DROP COLUMN stub;
                 DROP INDEX messages_expiry;
                 ALTER TABLE messages DROP COLUMN expires_at;
                 ALTER TABLE messages DROP COLUMN revoked_by;
                 ALTER TABLE messages DROP COLUMN send_ttl;
                 ALTER TABLE messages DROP COLUMN played;
                 DROP INDEX messages_album;
                 ALTER TABLE messages DROP COLUMN album;
                 ALTER TABLE messages DROP COLUMN starred;
                 ALTER TABLE chats DROP COLUMN ephemeral;
                 ALTER TABLE chats DROP COLUMN marked_unread;
                 DROP INDEX chats_mute_expiry;
                 DROP INDEX chats_local_mute_expiry;
                 ALTER TABLE chats DROP COLUMN local_muted_until;
                 PRAGMA user_version = 2;",
            )
            .unwrap();
        drop(store);
        let store = Store::open(&path, &key(19)).unwrap();
        let mine = row(&path, 19, "c", "mine");
        assert_eq!((mine.text.as_deref(), mine.from_me, mine.status, mine.edited), (Some("my edit"), true, status::SENT, true));
        let theirs = row(&path, 19, "c", "theirs");
        assert_eq!((theirs.from_me, theirs.ts), (false, 40));
        let left: i64 = store.conn.query_row("SELECT count(*) FROM pending_ops", [], |r| r.get(0)).unwrap();
        assert_eq!(left, 1, "the edit for an unknown chat keeps waiting");
        let reader = Reader::open(&path, &key(19)).unwrap();
        assert_eq!(reader.chat_list(false, 0, 10).unwrap()[0].chat.last_ts, 40);
        assert_eq!(reader.integrity().unwrap().violations(), 0);
    }

    #[test]
    fn reaction_senders_are_newest_first_and_capped() {
        // The pill's userpics: who reacted, newest first, at most three.
        let (_d, path, mut store) = open_tmp(21);
        let people = ["a@s.whatsapp.net", "b@s.whatsapp.net", "c@s.whatsapp.net", "d@s.whatsapp.net"];
        store
            .batch(|b| {
                b.ensure_chat("g@g.us", chat_kind::GROUP)?;
                b.upsert_message(&msg("g@g.us", "m", 1, "hi"))?;
                for (i, who) in people.iter().enumerate() {
                    b.set_reaction("g@g.us", "m", who, "👍", 10 + i as i64)?;
                }
                b.set_reaction("g@g.us", "m", ALICE, "❤️", 5)?;
                Ok(())
            })
            .unwrap();
        let m = row(&path, 21, "g@g.us", "m");
        assert_eq!(m.reactions.len(), 2);
        assert_eq!(m.reactions[0].emoji, "👍");
        assert_eq!(m.reactions[0].count, 4);
        assert_eq!(m.reactions[0].senders, vec![people[3], people[2], people[1]]);
        assert_eq!(m.reactions[1].senders, vec![ALICE]);
        assert!(m.reactions.iter().all(|r| r.senders.len() <= REACTION_SENDERS_MAX));
    }

    /// An album of `ids` (sent by us) under the header `album`.
    fn put_album(b: &Batch<'_>, chat: &str, album: &str, ids: &[&str]) -> Result<()> {
        for (n, id) in ids.iter().enumerate() {
            b.upsert_message(&NewMessage {
                from_me: true, kind: content::kind::IMAGE, text: None, status: status::SENT,
                ..msg(chat, id, 10 + n as i64, "")
            })?;
            b.set_album(chat, id, album)?;
        }
        Ok(())
    }

    #[test]
    fn a_reaction_to_a_whole_album_shows_on_its_first_photo() {
        // WhatsApp addresses it to the album's header, which has no row.
        let (_d, path, mut store) = open_tmp(24);
        let bob = "b@s.whatsapp.net";
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.set_reaction("c", "album", ALICE, "❤️", 50)?; // before the photos
                put_album(b, "c", "album", &["one", "two", "three"])?;
                put_album(b, "c", "other", &["four", "five"])?;
                b.set_reaction("c", "one", bob, "❤️", 60)?;
                b.set_reaction("c", "two", ALICE, "👍", 70)
            })
            .unwrap();
        let shown = |id: &str| -> Vec<(String, i64, Vec<String>)> {
            row(&path, 24, "c", id).reactions.into_iter().map(|r| (r.emoji, r.count, r.senders)).collect()
        };
        assert_eq!(shown("one"), [("❤️".to_owned(), 2, vec![bob.to_owned(), ALICE.to_owned()])]);
        assert_eq!(shown("two"), [("👍".to_owned(), 1, vec![ALICE.to_owned()])], "counted once, not on every photo");
        assert!(shown("three").is_empty() && shown("four").is_empty() && shown("five").is_empty());
        let reader = Reader::open(&path, &key(24)).unwrap();
        let who = |ids: &[&str]| -> Vec<(String, String, String)> {
            let ids: Vec<String> = ids.iter().map(|id| id.to_string()).collect();
            reader.reactors("c", &ids).unwrap().into_iter().map(|r| (r.sender, r.emoji, r.message)).collect()
        };
        let one = |who: &str, emoji: &str, on: &str| (who.to_owned(), emoji.to_owned(), on.to_owned());
        assert_eq!(who(&["one"]), [one(bob, "❤️", "one"), one(ALICE, "❤️", "one")]);
        assert_eq!(who(&["three"]), []);
        // The whole group: everyone, newest first, whichever photo it was on.
        assert_eq!(who(&["one", "two", "three"]), [one(ALICE, "👍", "two"), one(bob, "❤️", "one"), one(ALICE, "❤️", "one")]);

        // The first photo goes: the next one shows it. All of them: it goes too.
        store.batch(|b| b.revoke_message("c", "one", ALICE, false)).unwrap();
        assert_eq!(shown("two").len(), 2);
        let left = |store: &Store| -> i64 {
            store.conn.query_row("SELECT count(*) FROM reactions WHERE msg_id = 'album'", [], |r| r.get(0)).unwrap()
        };
        store.batch(|b| b.delete_for_me("c", "one").and(b.delete_for_me("c", "two"))).unwrap();
        assert_eq!((shown("three").len(), left(&store)), (1, 1));
        store.batch(|b| b.set_starred("c", "three", true)).unwrap();
        store.batch(|b| b.clear_chat("c", false)).unwrap();
        assert_eq!((shown("three").len(), left(&store)), (1, 1), "a starred photo keeps it");
        store.batch(|b| b.delete_for_me("c", "three")).unwrap();
        assert_eq!(left(&store), 0);
    }

    #[test]
    fn pins_stars_and_keeps_of_a_whole_album_reach_its_photos() {
        let (_d, path, mut store) = open_tmp(26);
        let shown = |id: &str| row(&path, 26, "c", id);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                put_album(b, "c", "album", &["one", "two"])?;
                b.upsert_message(&msg("c", "plain", 5, "hi"))?;
                b.set_pin("c", "album", true, 100, i64::MAX)?;
                b.set_pin("c", "plain", true, 90, i64::MAX)?;
                assert_eq!(b.apply_remote_star("c", "album", true, 1)?, ["one", "two"]);
                b.set_expiry("c", "one", i64::MAX)?;
                b.set_expiry("c", "two", i64::MAX)?;
                assert_eq!(b.set_kept("c", "album", true)?, ["one", "two"]);
                assert!(b.set_kept("c", "album", true)?.is_empty());
                // Filed after the album was starred.
                b.upsert_message(&NewMessage { from_me: true, kind: content::kind::IMAGE, ..msg("c", "late", 12, "") })?;
                b.set_album("c", "late", "album")
            })
            .unwrap();
        let reader = Reader::open(&path, &key(26)).unwrap();
        assert_eq!(reader.pins("c", 100).unwrap(), ["one", "plain"]);
        assert_eq!(reader.bubble_of("c", "album").unwrap(), "one");
        assert_eq!(reader.bubble_of("c", "plain").unwrap(), "plain");
        assert_eq!(reader.bubble_of("c", "unknown").unwrap(), "unknown");
        assert!(shown("one").starred && shown("two").starred && shown("late").starred && !shown("plain").starred);
        assert!(shown("one").kept && shown("two").kept);
        // Its first photo goes: the pin moves to the next, nothing else does.
        store.batch(|b| b.revoke_message("c", "one", ALICE, false)).unwrap();
        assert_eq!(reader.pins("c", 100).unwrap(), ["two", "plain"]);
        // A delete naming the album takes no photo with it.
        store.batch(|b| b.delete_for_me("c", "album").and(b.revoke_message("c", "album", ALICE, false))).unwrap();
        assert_eq!(reader.message_count("c").unwrap(), 4);
        assert_eq!(shown("two").kind, content::kind::IMAGE);
    }

    #[test]
    fn the_chat_list_tells_a_reaction_to_ours_until_a_newer_message() {
        let (_d, path, mut store) = open_tmp(27);
        let me = "me@s.whatsapp.net";
        store
            .batch(|b| {
                b.set_meta("me_pn", me)?;
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "theirs", 5, "hello"))?;
                put_album(b, "c", "album", &["one", "two"]) // at 10 and 11 s
            })
            .unwrap();
        let reader = Reader::open(&path, &key(27)).unwrap();
        let shown = || reader.chat_list(false, 0, 10).unwrap().remove(0).reaction.map(|r| (r.emoji, r.kind));
        let react = |store: &mut Store, id: &str, who: &str, emoji: &str, ms: i64| {
            store.batch(|b| b.set_reaction("c", id, who, emoji, ms)).unwrap();
        };
        assert_eq!(shown(), None);
        react(&mut store, "album", ALICE, "❤️", 12_000);
        assert_eq!(shown(), Some(("❤️".to_owned(), content::kind::IMAGE)));
        react(&mut store, "theirs", ALICE, "👍", 13_000);
        assert_eq!(shown(), None, "to a message of theirs");
        react(&mut store, "theirs", ALICE, "", 14_000);
        assert_eq!(shown().map(|r| r.0).as_deref(), Some("❤️"), "taken back: the one before");
        react(&mut store, "two", me, "👍", 15_000);
        assert_eq!(shown(), None, "our own");
        react(&mut store, "one", ALICE, "😂", 16_000);
        assert_eq!(shown().map(|r| r.0).as_deref(), Some("😂"));
        store.batch(|b| b.upsert_message(&msg("c", "newer", 17, "later"))).unwrap();
        assert_eq!(shown(), None);
    }

    #[test]
    fn finding_an_albums_first_photo_uses_an_index() {
        let (_d, _path, store) = open_tmp(25);
        let plan: String = store.conn
            .query_row(&format!("EXPLAIN QUERY PLAN {ALBUM_LEAD}"), ["c", "album"], |r| r.get(3))
            .unwrap();
        assert!(plan.contains("messages_album"), "{plan}");
        let newest = "SELECT rowid FROM reactions WHERE chat = 'c' AND emoji <> '' ORDER BY ts DESC LIMIT 1";
        let plan: String = store.conn.query_row(&format!("EXPLAIN QUERY PLAN {newest}"), [], |r| r.get(3)).unwrap();
        assert!(plan.contains("reactions_newest"), "{plan}");
    }

    #[test]
    fn reactions_converge_in_any_order() {
        let (_d, path, mut store) = open_tmp(20);
        let bob = "b@s.whatsapp.net";
        // (sender, emoji, ts): Alice ends on 😂 (newest), Bob removed his.
        let events = [(ALICE, "👍", 10), (ALICE, "😂", 30), (ALICE, "", 20), (bob, "👍", 5), (bob, "", 6)];
        for (round, order) in [[0, 1, 2, 3, 4], [4, 3, 2, 1, 0], [1, 4, 0, 2, 3]].iter().enumerate() {
            let chat = format!("c{round}");
            store
                .batch(|b| {
                    b.ensure_chat(&chat, chat_kind::USER)?;
                    for &i in order {
                        let (sender, emoji, ts) = events[i];
                        b.set_reaction(&chat, "m", sender, emoji, ts)?;
                    }
                    // The message may arrive after its reactions.
                    b.upsert_message(&msg(&chat, "m", 1, "hi"))?;
                    Ok(())
                })
                .unwrap();
            let m = row(&path, 20, &chat, "m");
            assert_eq!(
                m.reactions,
                vec![ReactionCount {
                    emoji: "😂".into(),
                    count: 1,
                    mine: false,
                    senders: vec![ALICE.to_string()],
                }],
                "order {order:?}"
            );
        }
    }

    #[test]
    fn deleted_for_me_stays_deleted() {
        let (_d, path, mut store) = open_tmp(21);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "m", 1, "secret"))?;
                b.set_reaction("c", "m", ALICE, "👍", 5)?;
                assert!(b.delete_for_me("c", "m")?);
                // History sync and edits bring nothing back.
                assert_eq!(b.upsert_message(&msg("c", "m", 1, "secret"))?, (0, false));
                assert!(!b.edit_or_stub("c", "m", ALICE, false, "edited", 9, 0)?);
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(21)).unwrap();
        assert_eq!(reader.message_count("c").unwrap(), 0);
        assert_eq!(reader.integrity().unwrap().violations(), 0);
    }

    #[test]
    fn quotes_of_disappeared_messages_keep_no_text_and_shared_files_stay() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::waproto::whatsapp as wa;
        let image = {
            let mut img = wa::message::ImageMessage::default();
            img.file_sha256 = Some(vec![7; 32]);
            let mut m = wa::Message::default();
            m.image_message = img.into();
            m.encode_to_vec()
        };
        let now = now_secs();
        let (_d, path, mut store) = open_tmp(25);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.ensure_chat("d", chat_kind::USER)?;
                b.upsert_message(&msg("c", "gone", 1, "secret"))?;
                b.set_expiry("c", "gone", now - 1)?;
                b.upsert_message(&msg("c", "mine", 2, "deleted for me"))?;
                // The same photo in a disappearing message and an ordinary one.
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&image), ..msg("c", "pic", 3, "") })?;
                b.set_expiry("c", "pic", now - 1)?;
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&image), ..msg("d", "pic2", 3, "") })?;
                Ok(())
            })
            .unwrap();
        store.batch(|b| b.purge_expired(now)).unwrap();
        store.batch(|b| b.delete_for_me("c", "mine").map(|_| ())).unwrap();
        store
            .batch(|b| {
                b.upsert_message(&NewMessage { reply_id: Some("gone"), reply_text: Some("secret"), ..msg("c", "r1", 4, "late reply") })?;
                b.upsert_message(&NewMessage { reply_id: Some("mine"), reply_text: Some("kept quote"), ..msg("c", "r2", 5, "reply") })?;
                Ok(())
            })
            .unwrap();
        assert!(row(&path, 25, "c", "r1").reply.and_then(|q| q.text).is_none());
        assert_eq!(row(&path, 25, "c", "r2").reply.and_then(|q| q.text).as_deref(), Some("kept quote"));
        let queued: std::collections::HashSet<String> = store.protected_cache_cleanup().unwrap().into_iter().collect();
        assert_eq!(queued.len(), 1);
        assert_eq!(store.cache_names_in_use(&queued).unwrap(), queued, "the ordinary copy still uses the file");
    }

    #[test]
    fn our_view_once_follows_a_merged_chat_and_leaves_with_a_cleared_one() {
        let (_d, path, mut store) = open_tmp(29);
        store
            .batch(|b| {
                b.ensure_chat("lid", chat_kind::USER)?;
                for (id, name) in [("v1", "f1"), ("v2", "f2")] {
                    b.upsert_message(&NewMessage { from_me: true, kind: content::kind::IMAGE, ..msg("lid", id, 1, "") })?;
                    b.make_view_once("lid", id, "Photo")?;
                    b.keep_own_view_once("lid", id, b"raw", name)?;
                }
                // Already in the other chat: the copy left behind goes.
                b.upsert_message(&NewMessage { from_me: true, kind: content::kind::VIEW_ONCE, ..msg("c", "v2", 1, "") })?;
                b.merge_chat_rows("lid", "c")
            })
            .unwrap();
        assert_eq!(row(&path, 29, "c", "v1").own_view_once.as_deref(), Some("f1"));
        assert_eq!(row(&path, 29, "c", "v2").own_view_once, None);
        assert_eq!(store.protected_cache_cleanup().unwrap(), ["f2"]);
        store.batch(|b| b.clear_chat("c", true).map(|_| ())).unwrap();
        let mut files = store.protected_cache_cleanup().unwrap();
        files.sort();
        assert_eq!(files, ["f1", "f2"]);
        let left: i64 = store.conn.query_row("SELECT count(*) FROM own_view_once", [], |r| r.get(0)).unwrap();
        assert_eq!(left, 0);
    }

    #[test]
    fn reply_preview_prefers_the_stored_original() {
        let (_d, path, mut store) = open_tmp(22);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.set_meta("me_pn", "me@s.whatsapp.net")?;
                b.set_push_name(ALICE, "Alice")?;
                b.upsert_message(&msg("c", "orig", 1, "original"))?;
                // A reply quoting a stored message, and one quoting an unknown one
                // (snapshot only), from us.
                b.upsert_message(&NewMessage {
                    reply_id: Some("orig"),
                    reply_sender: Some(ALICE),
                    reply_text: Some("snapshot"),
                    ..msg("c", "r1", 2, "reply")
                })?;
                b.upsert_message(&NewMessage {
                    reply_id: Some("gone"),
                    reply_sender: Some("me@s.whatsapp.net"),
                    reply_kind: content::kind::IMAGE,
                    reply_text: Some("old photo"),
                    forwarded: true,
                    ..msg("c", "r2", 3, "reply")
                })?;
                b.edit_message("c", "orig", ALICE, "edited original", 4)?;
                Ok(())
            })
            .unwrap();
        let r1 = row(&path, 22, "c", "r1").reply.unwrap();
        assert_eq!(
            (r1.text.as_deref(), r1.sender_name.as_deref(), r1.from_me),
            (Some("edited original"), Some("Alice"), false)
        );
        let r2 = row(&path, 22, "c", "r2");
        let q = r2.reply.unwrap();
        assert_eq!((q.text.as_deref(), q.kind, q.from_me, r2.forwarded), (Some("old photo"), content::kind::IMAGE, true, true));
        assert!(row(&path, 22, "c", "orig").reply.is_none());
    }

    #[test]
    fn local_mute_survives_history_merge_and_restart() -> Result<()> {
        let (_dir, path, mut store) = open_tmp(23);
        let lid = "999@lid";
        let pn = "555@s.whatsapp.net";
        let expiry = now_secs() + 300;
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            b.ensure_chat(pn, chat_kind::USER)?;
            b.set_muted(pn, -1)?;
            b.set_local_muted(lid, expiry)?;
            b.merge_lid("999", "555")?;
            b.upsert_chat_with_mute(&ChatRow {
                id: pn.into(),
                name: None,
                kind: chat_kind::USER,
                last_ts: 0,
                unread: 0,
                pinned: 0,
                muted_until: 0,
                archived: false,
            }, None)?;
            Ok(())
        })?;
        drop(store);

        let mut store = Store::open(&path, &key(23))?;
        let reader = Reader::open(&path, &key(23))?;
        let mutes = reader.chat_mutes(pn)?;
        assert_eq!(mutes, ChatMutes { synced_until: -1, local_until: expiry });
        assert_eq!(mutes.effective_until(), -1);
        assert_eq!(reader.chat_list(false, 0, 10)?[0].local_muted_until, expiry);
        assert_eq!(reader.next_mute_expiry(expiry - 1)?, Some(expiry));
        assert_eq!(reader.next_mute_expiry(expiry)?, None);

        store.batch(|b| b.set_muted(pn, 0))?;
        let mutes = reader.chat_mutes(pn)?;
        assert!(mutes.is_muted(expiry - 1));
        assert!(!mutes.is_muted(expiry));
        store.batch(|b| b.delete_chat(pn))?;
        assert_eq!(reader.chat_mutes(pn)?, ChatMutes::default());
        Ok(())
    }

    #[test]
    fn chat_state_and_deleted_chats() {
        let (_d, path, mut store) = open_tmp(23);
        store
            .batch(|b| {
                for id in ["a", "b", "c"] {
                    b.ensure_chat(id, chat_kind::USER)?;
                    b.upsert_message(&msg(id, &format!("{id}1"), 1, "x"))?;
                }
                b.add_unread("b", 2)?;
                assert!(b.set_pinned("a", 100)?);
                assert!(!b.set_pinned("a", 100)?, "no-op reports no change");
                assert!(b.set_muted("a", -1)?);
                assert!(b.set_archived("b", true)?);
                assert!(b.set_archived("c", true)?);
                assert!(b.delete_chat("c")?);
                // History sync re-delivers the deleted chat's message: not restored.
                assert_eq!(b.upsert_message(&msg("c", "c1", 1, "x"))?, (0, false));
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(23)).unwrap();
        assert_eq!(reader.archive_summary().unwrap(), (1, 1));
        let main = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(main.len(), 1);
        assert_eq!((main[0].chat.pinned, main[0].chat.muted_until), (100, -1));
        assert_eq!(reader.chat_list(true, 0, 10).unwrap()[0].chat.id, "b");
        // A new message starts the deleted chat again.
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "c2", 5, "new"))?;
                Ok(())
            })
            .unwrap();
        assert_eq!(reader.message_count("c").unwrap(), 1);
        assert_eq!(reader.integrity().unwrap().violations(), 0);
    }

    #[test]
    fn search_finds_words_follows_edits_and_deletions() {
        let (_d, path, mut store) = open_tmp(24);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "1", 1, "Meet me at the café tomorrow"))?;
                b.upsert_message(&msg("c", "2", 2, "Hello world"))?;
                b.upsert_message(&msg("c", "3", 3, "secret plans"))?;
                b.upsert_message(&msg("c", "4", 4, "typo hellp"))?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(24)).unwrap();
        let ids = |q: &str| -> Vec<String> {
            reader.search_messages(q, 10).unwrap().into_iter().map(|h| h.id).collect()
        };
        assert_eq!(ids("cafe"), ["1"], "diacritics ignored");
        assert_eq!(ids("hel"), ["4", "2"], "prefix match, newest first");
        assert_eq!(ids("meet tomorrow"), ["1"], "all words");
        assert!(ids("\"").is_empty() && ids("  ").is_empty());
        store
            .batch(|b| {
                b.edit_message("c", "4", ALICE, "typo fixed", 9)?;
                b.revoke_message("c", "3", ALICE, false)?;
                b.delete_for_me("c", "1")?;
                Ok(())
            })
            .unwrap();
        assert_eq!(ids("hel"), ["2"]);
        assert_eq!(ids("fixed"), ["4"]);
        assert!(ids("secret").is_empty(), "revoked text is not searchable");
        assert!(ids("cafe").is_empty(), "deleted for me");
    }

    #[test]
    fn incoming_call_rows_stored_as_read_are_repaired_on_open() {
        let (_d, path, mut store) = open_tmp(18);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&NewMessage { kind: crate::content::kind::CALL, ..msg("c", "CALL-in", 5, "Voice call	0") })?;
                b.upsert_message(&NewMessage {
                    kind: crate::content::kind::CALL,
                    from_me: true,
                    status: status::READ,
                    ..msg("c", "CALL-out", 6, "Voice call	9")
                })?;
                Ok(())
            })
            .unwrap();
        // What builds before the fix wrote for an incoming call.
        store.conn.execute_batch("UPDATE messages SET status = 4 WHERE id = 'CALL-in';").unwrap();
        assert_eq!(Reader::open(&path, &key(18)).unwrap().integrity().unwrap().bad_status, 1);
        drop(store);
        let store = Store::open(&path, &key(18)).unwrap();
        let repaired = Reader::open(&path, &key(18)).unwrap().integrity().unwrap();
        assert_eq!(repaired.violations(), 0, "{repaired:?}");
        let outgoing: i64 = store
            .conn
            .query_row("SELECT status FROM messages WHERE id = 'CALL-out'", [], |r| r.get(0))
            .unwrap();
        assert_eq!(outgoing, status::READ, "our own call keeps its status");
    }

    #[test]
    fn integrity_check_reports_violations() {
        let (_d, path, mut store) = open_tmp(17);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&msg("c", "1", 5, "hi"))?;
                b.upsert_message(&NewMessage { from_me: true, status: status::PENDING, ..msg("c", "2", 6, "out") })?;
                Ok(())
            })
            .unwrap();
        let clean = Reader::open(&path, &key(17)).unwrap().integrity().unwrap();
        assert_eq!((clean.violations(), clean.messages, clean.outbox), (0, 2, 1), "{clean:?}");

        // Plant one of each violation behind the API's back.
        store
            .conn
            .execute_batch(
                "INSERT INTO lids (lid, pn) VALUES ('42', '7');
                 INSERT INTO chats (id) VALUES ('42@lid');
                 INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, revoked)
                    VALUES ('g', 'x', '42@lid', 0, 99, 10, 'leak', 1);
                 INSERT INTO pending_ops (chat, target, op, created) VALUES ('c', '1', 2, 0);
                 UPDATE messages SET status = 3 WHERE id = '1';
                 UPDATE chats SET unread = -1 WHERE id = 'c';",
            )
            .unwrap();
        let bad = Reader::open(&path, &key(17)).unwrap().integrity().unwrap();
        assert_eq!(
            bad,
            Integrity {
                messages: 3,
                chats: 2,
                outbox: 1,
                pending_ops: 1,
                pending_edits: 0,
                pending_revokes: 1,
                pending_receipts: 0,
                revoked_with_content: 1,
                mapped_lid_chats: 1,
                mapped_lid_senders: 1,
                stale_pending_ops: 1,
                orphan_messages: 1,
                chat_ts_behind: 0,
                bad_status: 1,
                negative_unread: 1,
            }
        );
        // A system note newer than the last message leaves the chat's time alone.
        store.batch(|b| b.insert_notice("c", "NOTICE-1", "7@s.whatsapp.net", 50, "note")).unwrap();
        assert_eq!(Reader::open(&path, &key(17)).unwrap().integrity().unwrap().chat_ts_behind, 0);
        store.conn.execute_batch("UPDATE chats SET last_ts = 0 WHERE id = 'c'").unwrap();
        assert_eq!(Reader::open(&path, &key(17)).unwrap().integrity().unwrap().chat_ts_behind, 1);
    }

    #[test]
    fn chat_list_has_preview_title_and_order() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(4)).unwrap();
        store
            .batch(|b| {
                b.ensure_chat("a@s.whatsapp.net", chat_kind::USER)?;
                b.ensure_chat("g@g.us", chat_kind::GROUP)?;
                b.set_chat_name("g@g.us", "Group")?;
                b.set_push_name("a@s.whatsapp.net", "Alice")?;
                b.upsert_message(&msg("a@s.whatsapp.net", "1", 10, "old"))?;
                b.upsert_message(&msg("g@g.us", "2", 20, "newest"))?;
                b.upsert_message(&msg("a@s.whatsapp.net", "3", 15, "hi"))?;
                b.add_unread("a@s.whatsapp.net", 2)?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(4)).unwrap();
        let list = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(list.len(), 2);
        assert_eq!(list[0].title.as_deref(), Some("Group"));
        assert_eq!(list[0].last_text.as_deref(), Some("newest"));
        assert_eq!(list[1].title.as_deref(), Some("Alice"));
        assert_eq!(list[1].last_text.as_deref(), Some("hi"));
        assert_eq!(list[1].chat.unread, 2);
        let unread = store.unread_incoming("a@s.whatsapp.net", 50).unwrap();
        assert_eq!(unread.len(), 2);
    }

    #[test]
    fn kept_deletions_and_edit_history() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(5)).unwrap();
        let sender = "s@s.whatsapp.net";
        store
            .batch(|b| {
                b.upsert_message(&msg("c", "1", 10, "first"))?;
                b.upsert_message(&msg("c", "2", 11, "gone"))?;
                b.edit_message("c", "1", sender, "second", 20)?;
                b.edit_message("c", "1", sender, "third", 30)?;
                // Off: a deletion wipes the message.
                b.revoke_message("c", "2", sender, false)?;
                b.upsert_message(&msg("c", "3", 12, "kept"))?;
                b.set_meta("keep_revoked", "1")?;
                b.revoke_message("c", "3", sender, false)?;
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(5)).unwrap();
        let history = reader.edit_history("c", "1").unwrap();
        assert_eq!(history, vec![(20, "first".to_owned()), (30, "second".to_owned())]);
        let rows = reader.messages_by_id("c", &["2".to_owned(), "3".to_owned()]).unwrap();
        let wiped = rows.iter().find(|m| m.id == "2").unwrap();
        assert_eq!(wiped.kind, content::kind::REVOKED);
        assert!(wiped.text.is_none() && !wiped.deleted);
        let kept = rows.iter().find(|m| m.id == "3").unwrap();
        assert_eq!(kept.text.as_deref(), Some("kept"));
        assert!(kept.deleted);
    }


    #[test]
    fn scheduled_messages_round_trip() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(6)).unwrap();
        let entry = Scheduled {
            chat: "c".into(),
            at: 100,
            text: "later".into(),
            mentions: vec![("@A".into(), "a@s.whatsapp.net".into())],
            files: vec![(ScheduledFile { kind: 1, caption: "pic".into(), ..Default::default() }, vec![1, 2, 3], vec![9])],
            ..Default::default()
        };
        let sid = store.batch(|b| b.add_scheduled(&entry)).unwrap();
        let reader = Reader::open(&path, &key(6)).unwrap();
        assert_eq!(reader.scheduled("c").unwrap(), vec![(sid, 100, "later".to_owned(), 1, 1)]);
        assert!(store.batch(|b| b.due_scheduled(99)).unwrap().is_empty());
        assert_eq!(store.batch(|b| b.due_scheduled(100)).unwrap(), vec![sid]);
        let taken = store.batch(|b| b.take_scheduled(sid)).unwrap().unwrap();
        assert_eq!(taken.mentions, entry.mentions);
        assert_eq!(taken.files[0].1, vec![1, 2, 3]);
        assert_eq!(taken.files[0].0.caption, "pic");
        assert!(reader.scheduled("c").unwrap().is_empty());
    }


    #[test]
    fn receipts_for_an_edit_count_for_its_message() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(7)).unwrap();
        store
            .batch(|b| {
                let mut m = msg("c", "orig", 10, "hi");
                m.from_me = true;
                m.status = status::SENT;
                b.upsert_message(&m)?;
                // A read receipt for the edit, before the edit is known.
                b.set_receipt("c", "edit", "p@s.whatsapp.net", status::READ, 20)?;
                assert!(b.map_edit("c", "edit", "orig")?);
                assert_eq!(b.edit_target("c", "edit")?.as_deref(), Some("orig"));
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(7)).unwrap();
        let rows = reader.messages_by_id("c", &["orig".to_owned()]).unwrap();
        assert_eq!(rows[0].status, status::READ);
    }

    #[test]
    fn migrates_v25_to_v26_backfills_shared_media_index_with_gifs_and_caption_links() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::waproto::whatsapp as wa;

        let make_video = |gif: bool| {
            let mut v = wa::message::VideoMessage::default();
            v.file_sha256 = Some(vec![if gif { 2 } else { 1 }; 32]);
            v.gif_playback = Some(gif);
            let mut m = wa::Message::default();
            m.video_message = v.into();
            m.encode_to_vec()
        };
        let make_image = || {
            let mut img = wa::message::ImageMessage::default();
            img.file_sha256 = Some(vec![3; 32]);
            let mut m = wa::Message::default();
            m.image_message = img.into();
            m.encode_to_vec()
        };

        let img_raw = make_image();
        let vid_raw = make_video(false);
        let gif_raw = make_video(true);

        let (_d, path, mut store) = open_tmp(41);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                b.upsert_message(&NewMessage {
                    kind: content::kind::IMAGE,
                    raw: Some(&img_raw),
                    ..msg("c", "img1", 10, "look https://example.com/photo")
                })?;
                b.upsert_message(&NewMessage {
                    kind: content::kind::VIDEO,
                    raw: Some(&vid_raw),
                    ..msg("c", "vid1", 11, "")
                })?;
                b.upsert_message(&NewMessage {
                    kind: content::kind::VIDEO,
                    raw: Some(&gif_raw),
                    ..msg("c", "gif1", 12, "")
                })?;
                b.upsert_message(&NewMessage { kind: content::kind::DOCUMENT, ..msg("c", "doc1", 13, "spec.pdf") })?;
                b.upsert_message(&NewMessage { kind: content::kind::AUDIO, ..msg("c", "aud1", 14, "song.mp3") })?;
                b.upsert_message(&NewMessage { kind: content::kind::VOICE, ..msg("c", "voc1", 15, "") })?;
                b.upsert_message(&NewMessage { kind: content::kind::POLL, ..msg("c", "pol1", 16, "Lunch?") })?;
                Ok(())
            })
            .unwrap();
        // Simulate pre-v26 database without shared_media_index populated.
        store
            .conn
            .execute_batch("DROP TABLE shared_media_index; PRAGMA user_version = 25;")
            .unwrap();
        drop(store);

        let store = Store::open(&path, &key(41)).unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        drop(store);

        let reader = Reader::open(&path, &key(41)).unwrap();
        assert_eq!(
            reader.shared_category_counts("c").unwrap(),
            [1, 1, 1, 1, 1, 1, 1, 1]
        );
        // Media-with-caption-link appears in both Photos and Links!
        assert_eq!(
            reader
                .shared_media_page("c", shared_category::PHOTOS, None, 10, true, None)
                .unwrap()
                .items
                .into_iter()
                .map(|e| e.id)
                .collect::<Vec<_>>(),
            vec!["img1".to_string()]
        );
        assert_eq!(
            reader
                .shared_media_page("c", shared_category::LINKS, None, 10, true, None)
                .unwrap()
                .items
                .into_iter()
                .map(|e| e.id)
                .collect::<Vec<_>>(),
            vec!["img1".to_string()]
        );
        assert_eq!(
            reader
                .shared_media_page("c", shared_category::GIFS, None, 10, true, None)
                .unwrap()
                .items
                .into_iter()
                .map(|e| e.id)
                .collect::<Vec<_>>(),
            vec!["gif1".to_string()]
        );
    }

    #[test]
    fn v26_shared_index_drops_stubs_and_queries_hide_expired_rows() {
        let (_d, path, mut store) = open_tmp(44);
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.upsert_message(&msg("c", "stub", 10, "https://example.org/stub"))?;
            b.upsert_message(&msg("c", "expired", 20, "https://example.org/expired"))?;
            b.upsert_message(&msg("c", "live", 30, "https://example.org/live"))?;
            b.set_expiry("c", "expired", 1)?;
            Ok(())
        }).unwrap();
        store.conn.execute_batch(
            "DROP TRIGGER shared_media_count_insert;
             DROP TRIGGER shared_media_count_delete;
             DROP TABLE shared_media_counts;
             UPDATE messages SET stub = 1 WHERE chat = 'c' AND id = 'stub';
             PRAGMA user_version = 26;",
        ).unwrap();
        drop(store);
        let _store = Store::open(&path, &key(44)).unwrap();
        let reader = Reader::open(&path, &key(44)).unwrap();
        assert_eq!(reader.shared_counts("c").unwrap(), [0, 0, 1, 0]);
        let hidden = ["stub".to_owned(), "expired".to_owned()];
        assert!(reader.shared_media_rows("c", shared_category::LINKS, &hidden).unwrap().is_empty());
    }

    #[test]
    fn combined_shared_pages_and_viewer_windows_stay_ordered_across_categories() {
        use shared_category::{FILES_AND_AUDIO, MEDIA, PHOTOS, PHOTO_VIDEO, VIDEOS};
        use whatsapp_rust::waproto::{protobuf::Message as _, whatsapp as wa};

        let (_d, path, mut store) = open_tmp(45);
        let mut file = wa::message::DocumentMessage::default();
        file.file_name = Some("re_port.pdf".into());
        let mut document = wa::Message::default();
        document.document_message = file.into();
        let raw = document.encode_to_vec();
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            for i in 0..=130 {
                b.upsert_message(&NewMessage {
                    kind: if i % 2 == 0 { content::kind::IMAGE } else { content::kind::VIDEO },
                    raw: Some(&[0x0a, 0x00]),
                    ..msg("c", &format!("m{i:03}"), i / 3, "")
                })?;
            }
            b.upsert_message(&NewMessage {
                kind: content::kind::DOCUMENT, raw: Some(&raw),
                ..msg("c", "file", 10, "A caption")
            })?;
            b.upsert_message(&NewMessage {
                kind: content::kind::AUDIO, ..msg("c", "music", 10, "report")
            })?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(45)).unwrap();
        let first = reader.shared_media_page("c", MEDIA, None, 3, true, None).unwrap();
        assert!(first.has_more);
        assert_eq!(first.items.iter().map(|item| item.id.as_str()).collect::<Vec<_>>(), ["m130", "m129", "m128"]);
        let cursor = Anchor { ts: first.next_ts, seq: first.next_seq };
        store.batch(|b| {
            b.delete_for_me("c", "m128")?;
            b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&[0x0a, 0x00]), ..msg("c", "new", 100, "") })?;
            Ok(())
        }).unwrap();
        let second = reader.shared_media_page("c", MEDIA, Some(cursor), 3, true, None).unwrap();
        assert_eq!(second.items.iter().map(|item| item.id.as_str()).collect::<Vec<_>>(), ["m127", "m126", "m125"]);
        let center = Anchor { ts: second.items[1].ts, seq: second.items[1].seq };
        assert_eq!(reader.chat_media_window("c", 0, Some(center), 2, 2).unwrap(), ["m124", "m125", "m126", "m127", "m129"]);
        assert_eq!(reader.chat_media_window("c", 1 << PHOTOS, Some(center), 1, 1).unwrap(), ["m124", "m126", "m130"]);
        let search = reader.shared_media_page("c", FILES_AND_AUDIO, None, 5, true, Some("re_port")).unwrap();
        assert_eq!(search.items.iter().map(|item| item.id.as_str()).collect::<Vec<_>>(), ["file"]);
        let rows = reader.shared_media_rows("c", FILES_AND_AUDIO, &["file".into(), "m125".into()]).unwrap();
        assert_eq!(rows.iter().map(|item| item.id.as_str()).collect::<Vec<_>>(), ["file"]);
        let mut gif = wa::Message::default();
        let mut video = wa::message::VideoMessage::default();
        video.gif_playback = Some(true);
        video.file_sha256 = Some(vec![3; 32]);
        gif.video_message = video.into();
        let raw = gif.encode_to_vec();
        store.batch(|b| b.upsert_message(&NewMessage {
            kind: content::kind::VIDEO, raw: Some(&raw), ..msg("c", "gif", 101, "")
        })).unwrap();
        let photos_and_videos = reader.shared_media_page("c", PHOTO_VIDEO, None, 3, true, None).unwrap();
        assert_eq!(
            photos_and_videos.items.iter().map(|item| item.id.as_str()).collect::<Vec<_>>(),
            ["new", "m130", "m129"],
        );
        assert_eq!(reader.shared_media_page("c", MEDIA, None, 1, true, None).unwrap().items[0].id, "gif");
        assert_eq!(
            reader.chat_media_window("c", (1 << PHOTOS) | (1 << VIDEOS), None, 0, 1).unwrap(),
            ["m130", "new"],
        );
    }

    #[test]
    fn shared_media_index_updates_on_edit_revoke_delete_and_cursor_paging() {
        let (_d, path, mut store) = open_tmp(42);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                for i in 1..=5 {
                    b.upsert_message(&msg("c", &format!("l{i}"), i * 10, &format!("see https://example.com/{i}")))?;
                }
                Ok(())
            })
            .unwrap();

        let reader = Reader::open(&path, &key(42)).unwrap();
        let p1 = reader
            .shared_media_page("c", shared_category::LINKS, None, 2, true, None)
            .unwrap();
        assert!(p1.has_more);
        assert_eq!(p1.items.iter().map(|i| i.id.as_str()).collect::<Vec<_>>(), vec!["l5", "l4"]);

        // Insert a newer item concurrently before loading page 2: keyset cursor avoids duplicates/skips.
        store
            .batch(|b| b.upsert_message(&msg("c", "l6", 60, "https://example.com/6")).map(|_| ()))
            .unwrap();
        let cursor = Anchor { ts: p1.next_ts, seq: p1.next_seq };
        let p2 = reader
            .shared_media_page("c", shared_category::LINKS, Some(cursor), 10, true, None)
            .unwrap();
        assert!(!p2.has_more);
        assert_eq!(p2.items.iter().map(|i| i.id.as_str()).collect::<Vec<_>>(), vec!["l3", "l2", "l1"]);

        // Editing out a link removes it from LINKS index; revoking removes it completely.
        store
            .batch(|b| {
                b.edit_message("c", "l2", "s@s.whatsapp.net", "plain edited text", 25)?;
                b.revoke_message("c", "l3", "s@s.whatsapp.net", false)?;
                b.delete_for_me("c", "l1")?;
                Ok(())
            })
            .unwrap();
        let counts = reader.shared_category_counts("c").unwrap();
        assert_eq!(counts[shared_category::LINKS as usize], 3); // l6, l5, l4

        // Windowed media gallery around middle anchor respects category mask.
        use whatsapp_rust::waproto::protobuf::Message as _;
        use whatsapp_rust::waproto::whatsapp as wa;
        let mut img = wa::Message::default();
        img.image_message = wa::message::ImageMessage::default().into();
        let raw_img = img.encode_to_vec();
        let mut vid = wa::Message::default();
        vid.video_message = wa::message::VideoMessage::default().into();
        let raw_vid = vid.encode_to_vec();
        let mut p2_seq = 0;
        store
            .batch(|b| {
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&raw_img), ..msg("c", "p1", 100, "") })?;
                b.upsert_message(&NewMessage { kind: content::kind::VIDEO, raw: Some(&raw_vid), ..msg("c", "v1", 110, "") })?;
                p2_seq = b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&raw_img), ..msg("c", "p2", 120, "") })?.0;
                b.upsert_message(&NewMessage { kind: content::kind::IMAGE, raw: Some(&raw_img), ..msg("c", "p3", 130, "") })?;
                Ok(())
            })
            .unwrap();
        let photos_only = reader
            .chat_media_window(
                "c",
                1u32 << shared_category::PHOTOS,
                Some(Anchor { ts: 120, seq: p2_seq }),
                1,
                1,
            )
            .unwrap();
        assert_eq!(photos_only, vec!["p1".to_string(), "p2".to_string(), "p3".to_string()]);
    }

    #[test]
    fn shared_media_days_find_sparse_old_dates_in_dense_months() {
        use shared_category::{LINKS, PHOTOS};

        let (_d, path, mut store) = open_tmp(46);
        let day = 86_400;
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                kind: content::kind::IMAGE,
                raw: Some(&[0x0a, 0x00]),
                ..msg("c", "first", 10, "marker https://example.com")
            })?;
            for i in 0..2_100 {
                b.upsert_message(&NewMessage {
                    kind: content::kind::IMAGE,
                    raw: Some(&[0x0a, 0x00]),
                    ..msg("c", &format!("photo{i}"), 2 * day + i, "")
                })?;
            }
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(46)).unwrap();
        let bounds = [0, day, day, 2 * day, 2 * day, 3 * day];
        assert_eq!(reader.shared_media_days("c", PHOTOS, &bounds, "").unwrap(), [1, 0, 1]);
        assert_eq!(reader.shared_media_days("c", LINKS, &bounds, "marker").unwrap(), [1, 0, 0]);
        assert_eq!(reader.shared_media_days("c", LINKS, &bounds, "absent").unwrap(), [0, 0, 0]);
    }

    #[test]
    fn shared_media_rows_keep_indexed_messages_when_source_media_is_unavailable() {
        use shared_category::PHOTOS;

        let (_d, path, mut store) = open_tmp(47);
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            b.upsert_message(&NewMessage {
                kind: content::kind::IMAGE,
                raw: Some(&[0x0a, 0x00]),
                ..msg("c", "missing", 20, "")
            })?;
            b.set_media_unavailable("c", "missing", true)?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key(47)).unwrap();
        let page = reader.shared_media_page("c", PHOTOS, None, 20, true, None).unwrap();
        assert_eq!(page.items.len(), 1);
        assert_eq!(page.items[0].id, "missing");
        let ids = [page.items[0].id.clone()];
        assert!(reader.shared_media_rows("c", PHOTOS, &ids).unwrap()[0].media_unavailable);
        store.batch(|b| b.set_media_unavailable("c", "missing", false)).unwrap();
        assert!(!reader.shared_media_rows("c", PHOTOS, &ids).unwrap()[0].media_unavailable);
    }

    #[test]
    fn merge_lid_reconciles_group_members_receipts_poll_votes_and_shared_index() {
        let (_d, path, mut store) = open_tmp(43);
        store
            .batch(|b| {
                b.ensure_chat("999@lid", chat_kind::USER)?;
                b.ensure_chat("15550001234@s.whatsapp.net", chat_kind::USER)?;
                b.ensure_chat("g@g.us", chat_kind::GROUP)?;
                b.upsert_message(&NewMessage {
                    kind: content::kind::DOCUMENT,
                    ..msg("999@lid", "m_lid", 10, "file.pdf")
                })?;
                b.upsert_message(&msg("999@lid", "duplicate", 11, "stale https://example.org"))?;
                b.upsert_message(&msg("15550001234@s.whatsapp.net", "duplicate", 11, "canonical edit"))?;
                b.set_group_info(
                    "g@g.us",
                    &GroupInfo {
                        my_role: 0,
                        members: vec![("999@lid".into(), 1)],
                        ..Default::default()
                    },
                )?;
                b.set_receipt("g@g.us", "gp1", "999@lid", status::READ, 50)?;
                b.set_poll_vote("g@g.us", "poll1", "999@lid", &[vec![1; 32]], 60)?;
                assert!(b.merge_lid("999", "15550001234")?);
                Ok(())
            })
            .unwrap();

        let reader = Reader::open(&path, &key(43)).unwrap();
        assert_eq!(reader.common_groups("15550001234@s.whatsapp.net").unwrap(), vec!["g@g.us".to_string()]);
        assert_eq!(reader.receipts("g@g.us", "gp1").unwrap()[0].0, "15550001234@s.whatsapp.net");
        assert_eq!(
            reader.shared_category_counts("15550001234@s.whatsapp.net").unwrap()[shared_category::FILES as usize],
            1
        );
        assert_eq!(reader.shared_counts("999@lid").unwrap(), [0; 4]);
        assert_eq!(reader.shared_counts("15550001234@s.whatsapp.net").unwrap(), [0, 1, 0, 0]);
        assert_eq!(reader.integrity().unwrap().violations(), 0);
    }

    #[test]
    fn app_state_pin_archive_survive_late_history_sync_and_preserve_local_pins() {
        let (_d, path, mut store) = open_tmp(44);

        // 1. Authoritative AppState updates arrive BEFORE HistorySync.
        store
            .batch(|b| {
                b.ensure_chat("pinned@s.whatsapp.net", chat_kind::USER)?;
                b.mark_app_state("pinned@s.whatsapp.net", app_state_flag::PIN)?;
                b.set_pinned("pinned@s.whatsapp.net", 1700000100)?;

                b.ensure_chat("archived@s.whatsapp.net", chat_kind::USER)?;
                b.mark_app_state("archived@s.whatsapp.net", app_state_flag::ARCHIVE)?;
                b.set_archived("archived@s.whatsapp.net", true)?;

                // Local pin on a separate chat.
                b.ensure_chat("local@s.whatsapp.net", chat_kind::USER)?;
                b.set_local_pin("local@s.whatsapp.net", true)?;
                Ok(())
            })
            .unwrap();

        // 2. Late HistorySync arrives with stale/default pinned=0, archived=false.
        store
            .batch(|b| {
                b.upsert_chat_from_history(
                    &ChatRow {
                        id: "pinned@s.whatsapp.net".into(),
                        name: Some("Pinned".into()),
                        kind: chat_kind::USER,
                        last_ts: 500,
                        unread: 2,
                        pinned: 0,
                        muted_until: 0,
                        archived: false,
                    },
                    Some(0),
                    None,
                    Some(false),
                    Some(2),
                )?;
                b.upsert_chat_from_history(
                    &ChatRow {
                        id: "archived@s.whatsapp.net".into(),
                        name: Some("Archived".into()),
                        kind: chat_kind::USER,
                        last_ts: 400,
                        unread: 0,
                        pinned: 0,
                        muted_until: 0,
                        archived: false,
                    },
                    Some(0),
                    None,
                    Some(false),
                    Some(0),
                )?;
                b.upsert_chat_from_history(
                    &ChatRow {
                        id: "local@s.whatsapp.net".into(),
                        name: Some("Local".into()),
                        kind: chat_kind::USER,
                        last_ts: 300,
                        unread: 0,
                        pinned: 0,
                        muted_until: 0,
                        archived: false,
                    },
                    None,
                    None,
                    None,
                    None,
                )?;
                Ok(())
            })
            .unwrap();

        let reader = Reader::open(&path, &key(44)).unwrap();
        let main = reader.chat_list(false, 0, 50).unwrap();
        assert_eq!(main.len(), 2);
        // Remote pin comes first, then local pin.
        assert_eq!(main[0].chat.id, "pinned@s.whatsapp.net");
        assert_eq!(main[0].chat.pinned, 1700000100);
        assert_eq!(main[1].chat.id, "local@s.whatsapp.net");
        assert!(main[1].local_pinned);
        assert_eq!(main[1].chat.pinned, 0);

        let arch = reader.chat_list(true, 0, 50).unwrap();
        assert_eq!(arch.len(), 1);
        assert_eq!(arch[0].chat.id, "archived@s.whatsapp.net");
        assert!(arch[0].chat.archived);
    }

    #[test]
    fn explicit_remote_unpin_and_unarchive_override_previous_state() {
        let (_d, path, mut store) = open_tmp(45);
        store
            .batch(|b| {
                b.ensure_chat("c@s.whatsapp.net", chat_kind::USER)?;
                b.mark_app_state("c@s.whatsapp.net", app_state_flag::PIN | app_state_flag::ARCHIVE)?;
                b.set_pinned("c@s.whatsapp.net", 1700000200)?;
                b.set_archived("c@s.whatsapp.net", true)?;
                Ok(())
            })
            .unwrap();

        // Explicit remote unpin and unarchive.
        store
            .batch(|b| {
                b.mark_app_state("c@s.whatsapp.net", app_state_flag::PIN | app_state_flag::ARCHIVE)?;
                assert!(b.set_pinned("c@s.whatsapp.net", 0)?);
                assert!(b.set_archived("c@s.whatsapp.net", false)?);
                Ok(())
            })
            .unwrap();

        // Subsequent stale HistorySync with pinned=1700000200, archived=true must NOT restore them.
        store
            .batch(|b| {
                b.upsert_chat_from_history(
                    &ChatRow {
                        id: "c@s.whatsapp.net".into(),
                        name: Some("C".into()),
                        kind: chat_kind::USER,
                        last_ts: 900,
                        unread: 0,
                        pinned: 1700000200,
                        muted_until: 0,
                        archived: true,
                    },
                    Some(1700000200),
                    None,
                    Some(true),
                    Some(0),
                )
            })
            .unwrap();

        let reader = Reader::open(&path, &key(45)).unwrap();
        let main = reader.chat_list(false, 0, 50).unwrap();
        assert_eq!(main.len(), 1);
        assert_eq!(main[0].chat.pinned, 0);
        assert!(!main[0].chat.archived);
    }

    #[test]
    fn alias_merge_preserves_pending_operations_and_explicit_contact_removals() -> Result<()> {
        let (_dir, path, mut store) = open_tmp(77);
        let lid = "700@lid";
        let pn = "1555001@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            b.ensure_chat(pn, chat_kind::USER)?;
            b.contact_names(pn, Some("Previous name"), None, 10)?;
            b.contact_names(lid, Some(""), Some("Alternate first"), 20)?;
            b.contact_about(lid, "changed on another device", 30)?;
            b.enqueue_action(lid, "queued", "{}", 10)?;
            b.own_read_receipt(lid, "incoming", 20)?;
            assert!(b.set_lid("700", "1555001")?);
            b.merge_lid("700", "1555001")?;
            assert!(!b.set_lid("700", "1555999")?);
            assert!(!b.set_lid("701", "1555001")?);
            let (seq, _) = b.upsert_message(&msg(pn, "incoming", 23, "already read"))?;
            assert!(!b.register_unread(pn, "incoming", 23, seq)?);
            assert!(!b.contact_names(pn, Some("Stale name"), None, 19)?);
            Ok(())
        })?;
        drop(store);
        let store = Store::open(&path, &key(77))?;
        assert_eq!(store.lid_map()?.get("700").map(String::as_str), Some("1555001"));
        assert_eq!(store.next_action()?.unwrap().chat, pn);
        assert_eq!(store.contact_name(pn)?.as_deref(), Some("Alternate first"));
        assert_eq!(store.contact_about_text(pn)?.as_deref(), Some("changed on another device"));
        Ok(())
    }

    #[test]
    fn merge_lid_preserves_archived_and_local_pins() {
        let (_d, path, mut store) = open_tmp(46);
        store
            .batch(|b| {
                b.ensure_chat("777@lid", chat_kind::USER)?;
                b.mark_app_state("777@lid", app_state_flag::ARCHIVE)?;
                b.set_archived("777@lid", true)?;
                b.set_local_pin("777@lid", true)?;
                b.ensure_chat("15551112222@s.whatsapp.net", chat_kind::USER)?;
                assert!(b.merge_lid("777", "15551112222")?);
                Ok(())
            })
            .unwrap();

        let reader = Reader::open(&path, &key(46)).unwrap();
        let arch = reader.chat_list(true, 0, 50).unwrap();
        assert_eq!(arch.len(), 1);
        assert_eq!(arch[0].chat.id, "15551112222@s.whatsapp.net");
        assert!(arch[0].chat.archived);
        assert!(arch[0].local_pinned);
        assert_eq!(reader.integrity().unwrap().violations(), 0);
    }

    #[test]
    fn migrates_v27_to_v28_preserving_pins_archives_and_local_pins() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v27.db");
        {
            let conn = open_keyed(&path, &key(47), OpenFlags::default()).unwrap();
            // Minimal v27 schema without app_state_flags on chats.
            conn.execute_batch(
                "CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
                 CREATE TABLE chats (
                    id TEXT PRIMARY KEY, name TEXT, kind INTEGER NOT NULL DEFAULT 0,
                    last_ts INTEGER NOT NULL DEFAULT 0, unread INTEGER NOT NULL DEFAULT 0,
                    pinned INTEGER NOT NULL DEFAULT 0, muted_until INTEGER NOT NULL DEFAULT 0,
                    local_muted_until INTEGER NOT NULL DEFAULT 0, archived INTEGER NOT NULL DEFAULT 0,
                    ephemeral INTEGER NOT NULL DEFAULT 0, marked_unread INTEGER NOT NULL DEFAULT 0
                 );
                 CREATE TABLE local_pins (chat TEXT PRIMARY KEY, ts INTEGER NOT NULL);
                 INSERT INTO chats (id, name, last_ts, pinned, archived) VALUES
                    ('p@s.whatsapp.net', 'Pinned', 100, 1700000001, 0),
                    ('a@s.whatsapp.net', 'Archived', 90, 0, 1),
                    ('l@s.whatsapp.net', 'Local', 80, 0, 0);
                 INSERT INTO local_pins (chat, ts) VALUES ('l@s.whatsapp.net', 1700000002);
                 PRAGMA user_version = 27;"
            ).unwrap();
        }
        let store = Store::open(&path, &key(47)).unwrap();
        drop(store);
        let reader = Reader::open(&path, &key(47)).unwrap();
        let main = reader.chat_list(false, 0, 50).unwrap();
        assert_eq!(main.len(), 2);
        assert_eq!(main[0].chat.id, "p@s.whatsapp.net");
        assert_eq!(main[0].chat.pinned, 1700000001);
        assert_eq!(main[1].chat.id, "l@s.whatsapp.net");
        assert!(main[1].local_pinned);
        let arch = reader.chat_list(true, 0, 50).unwrap();
        assert_eq!(arch.len(), 1);
        assert_eq!(arch[0].chat.id, "a@s.whatsapp.net");
    }

    /// v39 → v40: the inbox totals table is created and seeded from the rows
    /// already queued, and no row is lost.
    #[test]
    fn migrates_v39_to_v40_seeding_inbox_totals() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v39.db");
        drop(Store::open(&path, &key(48)).unwrap());
        {
            // Back to v39: rows queued, no usage table or triggers yet.
            let conn = open_keyed(&path, &key(48), OpenFlags::default()).unwrap();
            conn.execute_batch(
                "DROP TRIGGER sync_inbox_usage_insert; DROP TRIGGER sync_inbox_usage_delete;
                 DROP TRIGGER sync_inbox_usage_update; DROP TABLE sync_inbox_usage;
                 INSERT INTO sync_inbox (kind, chat, sender, id, digest, payload) VALUES
                    (0, 'c', 's', 'a', X'', X'0102030405'),
                    (0, 'c', 's', 'b', X'', X'0607'),
                    (1, 'c', 's', 'h', X'01', zeroblob(1000));
                 PRAGMA user_version = 39;",
            ).unwrap();
        }
        let mut store = Store::open(&path, &key(48)).unwrap();
        let totals = |store: &Store| -> (i64, i64) {
            store.conn.query_row("SELECT records, bytes FROM sync_inbox_usage", [], |r| Ok((r.get(0)?, r.get(1)?))).unwrap()
        };
        assert_eq!(totals(&store), (3, 1007));
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        let seq: i64 = store.conn.query_row("SELECT seq FROM sync_inbox WHERE id = 'a'", [], |r| r.get(0)).unwrap();
        store.batch(|b| b.finish_inbound(seq)).unwrap();
        assert_eq!(totals(&store), (2, 1002));
        drop(store);
        // Reopening at v40 neither reseeds nor double counts.
        assert_eq!(totals(&Store::open(&path, &key(48)).unwrap()), (2, 1002));
    }

    /// SY S7: a parent with no visible subgroup still shows, and a parent
    /// stored before its list says so; a later list fills it.
    #[test]
    fn communities_show_parents_without_groups() {
        let (_d, _path, mut store) = open_tmp(53);
        store.batch(|b| {
            b.set_community("e@g.us", "Empty", &[])?;
            b.set_community_parent("p@g.us", "Pending")?;
            b.set_community("h@g.us", "Hidden only", &[("x@g.us".into(), "X".into(), 4, None)])
        }).unwrap();
        let rows = store.communities().unwrap();
        let view: Vec<_> = rows.iter().map(|r| (r.community.as_str(), r.group.as_str(), r.subgroups_known)).collect();
        assert_eq!(view, [("e@g.us", "", true), ("h@g.us", "", true), ("p@g.us", "", false)]);
        // A failed list later keeps a known list and its flag.
        store.batch(|b| {
            b.set_community("p@g.us", "Pending", &[("g@g.us".into(), "G".into(), 0, Some(2))])?;
            b.set_community_parent("p@g.us", "Renamed")
        }).unwrap();
        let rows = store.communities().unwrap();
        let p: Vec<_> = rows.iter().filter(|r| r.community == "p@g.us").collect();
        assert_eq!(p.len(), 1);
        assert_eq!((p[0].name.as_str(), p[0].group.as_str(), p[0].subgroups_known), ("Renamed", "g@g.us", true));
    }

    fn joined_group(b: &Batch<'_>, jid: &str) -> Result<()> {
        b.ensure_chat(jid, chat_kind::GROUP)?;
        b.set_group_info(jid, &GroupInfo { description: String::new(), settings: 0, my_role: 0, members: Vec::new() })
    }

    fn link(group: &str, parent: Option<&str>) -> GroupLink {
        GroupLink { group: group.into(), parent: parent.map(Into::into), is_parent: false, announcements: false, subject: None }
    }

    /// ZF10: a group's metadata names its community before any list does.
    #[test]
    fn group_metadata_links_an_unlisted_group() {
        let (_d, path, mut store) = open_tmp(55);
        let (changed, unknown) = store.batch(|b| {
            joined_group(b, "g@g.us")?;
            b.set_group_link(&GroupLink { subject: Some("Garden".into()), ..link("g@g.us", Some("p@g.us")) })
        }).unwrap();
        assert!(changed && unknown, "a community not listed yet asks for a refresh");
        let reader = Reader::open(&path, &key(55)).unwrap();
        assert_eq!(reader.community_of("g@g.us").unwrap().map(|c| c.0), Some("p@g.us".into()));
        let rows = store.communities().unwrap();
        assert_eq!(rows.iter().map(|r| (r.community.as_str(), r.group.as_str(), r.joined)).collect::<Vec<_>>(),
                   [("p@g.us", "g@g.us", true)]);
        // The same facts again change nothing.
        let (changed, unknown) = store.batch(|b| b.set_group_link(&GroupLink { subject: Some("Garden".into()), ..link("g@g.us", Some("p@g.us")) })).unwrap();
        assert!(!changed && !unknown);
    }

    /// ZF10 conflict rule: the later of a community's list and a group's
    /// own metadata wins, both ways.
    #[test]
    fn later_link_source_wins() {
        let (_d, path, mut store) = open_tmp(56);
        store.batch(|b| {
            joined_group(b, "g@g.us")?;
            b.set_community("p1@g.us", "One", &[("g@g.us".into(), "G".into(), 0, None)])?;
            b.set_group_link(&link("g@g.us", Some("p2@g.us"))).map(|_| ())
        }).unwrap();
        let reader = Reader::open(&path, &key(56)).unwrap();
        assert_eq!(reader.community_of("g@g.us").unwrap().map(|c| c.0), Some("p2@g.us".into()));
        assert!(store.communities().unwrap().iter().all(|r| !(r.community == "p1@g.us" && r.group == "g@g.us")));
        store.batch(|b| b.set_community("p1@g.us", "One", &[("g@g.us".into(), "G".into(), 1, None)])).unwrap();
        assert_eq!(reader.community_of("g@g.us").unwrap().map(|c| c.0), Some("p1@g.us".into()));
        let badges = reader.community_badges().unwrap();
        assert_eq!(badges, [("g@g.us".to_string(), "One".to_string(), true)]);
        // Metadata saying "no community" unlinks it.
        store.batch(|b| b.set_group_link(&link("g@g.us", None)).map(|_| ())).unwrap();
        assert_eq!(reader.community_of("g@g.us").unwrap(), None);
        assert!(reader.community_badges().unwrap().is_empty());
    }

    /// ZF10: save_communities semantics. A failed subgroup list keeps the
    /// children and links; a community missing from a good list goes,
    /// links included.
    #[test]
    fn failed_subgroups_keep_children_and_missing_communities_go() {
        let (_d, path, mut store) = open_tmp(57);
        store.batch(|b| {
            joined_group(b, "a@g.us")?;
            joined_group(b, "b@g.us")?;
            b.set_community("p@g.us", "P", &[("a@g.us".into(), "A".into(), 0, None)])?;
            b.set_community("q@g.us", "Q", &[("b@g.us".into(), "B".into(), 0, None)])
        }).unwrap();
        store.batch(|b| {
            b.retain_communities(&["p@g.us".into()])?;
            b.set_community_parent("p@g.us", "P renamed")
        }).unwrap();
        let reader = Reader::open(&path, &key(57)).unwrap();
        assert_eq!(reader.community_of("a@g.us").unwrap(), Some(("p@g.us".into(), "P renamed".into())));
        assert_eq!(reader.community_of("b@g.us").unwrap(), None, "links of a community we left are cleared");
        let parent: Option<String> = store.conn.query_row("SELECT parent FROM group_info WHERE jid = 'b@g.us'", [], |r| r.get(0)).unwrap();
        assert_eq!(parent, None);
    }

    /// ZF10: a community parent never shows as a chat, nor in unread totals.
    #[test]
    fn community_parent_is_hidden_from_the_chat_list() {
        let (_d, path, mut store) = open_tmp(58);
        store.batch(|b| {
            for (id, unread) in [("p@g.us", 3), ("x@g.us", 4), ("g@g.us", 1)] {
                b.ensure_chat(id, chat_kind::GROUP)?;
                b.tx.execute("UPDATE chats SET unread = ?2, last_ts = 10 WHERE id = ?1", params![id, unread])?;
            }
            joined_group(b, "x@g.us")?;
            b.set_community("p@g.us", "P", &[("g@g.us".into(), "G".into(), 0, None)])?;
            // A parent known only from its own metadata is hidden too.
            b.set_group_link(&GroupLink { is_parent: true, ..link("x@g.us", None) }).map(|_| ())
        }).unwrap();
        let reader = Reader::open(&path, &key(58)).unwrap();
        let ids: Vec<String> = reader.chat_list(false, 0, 50).unwrap().into_iter().map(|r| r.chat.id).collect();
        assert_eq!(ids, ["g@g.us"]);
        assert_eq!(reader.unread_chats().unwrap().len(), 1);
        assert!(reader.chat_row("p@g.us").unwrap().is_none());
    }

    /// ZF10: the chat list's badges cost one statement, however many groups.
    #[test]
    fn community_badges_is_one_statement() {
        let (_d, _path, mut store) = open_tmp(59);
        store.batch(|b| {
            let groups: Vec<_> = (0..40).map(|i| (format!("g{i}@g.us"), format!("G{i}"), i64::from(i == 0), None)).collect();
            b.set_community("p@g.us", "P", &groups)
        }).unwrap();
        let before = store.counters().statements;
        let badges = store.community_badges().unwrap();
        assert_eq!(badges.len(), 40);
        assert_eq!(store.counters().statements - before, 1);
    }

    /// ZF10: the summary counts visible groups only (hidden ones we are
    /// not in stay hidden) and names the announcements group.
    #[test]
    fn community_summary_counts_visible_groups() {
        let (_d, _path, mut store) = open_tmp(60);
        store.batch(|b| {
            joined_group(b, "a@g.us")?;
            b.set_community("p@g.us", "P", &[
                ("ann@g.us".into(), "".into(), 1, None),
                ("a@g.us".into(), "A".into(), 0, Some(5)),
                ("h@g.us".into(), "Hidden".into(), 4, None),
            ])?;
            b.set_community_details("p@g.us", Some("About P"), Some(120))
        }).unwrap();
        let summary = store.community_summary("p@g.us").unwrap().unwrap();
        assert_eq!(summary, CommunitySummary {
            name: "P".into(), description: "About P".into(), members: 120,
            groups_joined: 1, groups_total: 2, announcements: "ann@g.us".into(),
        });
        assert!(store.community_summary("nope@g.us").unwrap().is_none());
    }

    /// v43 → v44: the per-chat privacy table appears; nothing else moves.
    #[test]
    fn migrates_v43_to_v44_adding_chat_privacy() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v43.db");
        {
            let mut store = Store::open(&path, &key(62)).unwrap();
            store.batch(|b| {
                b.ensure_chat("c@s.whatsapp.net", chat_kind::USER)?;
                b.upsert_message(&msg("c@s.whatsapp.net", "m", 5, "kept"))
            }).unwrap();
        }
        {
            let conn = open_keyed(&path, &key(62), OpenFlags::default()).unwrap();
            conn.execute_batch("DROP TABLE chat_privacy; PRAGMA user_version = 43;").unwrap();
        }
        let mut store = Store::open(&path, &key(62)).unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        assert_eq!(store.chat_privacy("c@s.whatsapp.net").unwrap(), 0);
        store.batch(|b| b.set_chat_privacy("c@s.whatsapp.net", chat_privacy::NO_TYPING)).unwrap();
        assert_eq!(store.chat_privacy("c@s.whatsapp.net").unwrap(), chat_privacy::NO_TYPING);
        let reader = Reader::open(&path, &key(62)).unwrap();
        assert_eq!(reader.messages_by_id("c@s.whatsapp.net", &["m".into()]).unwrap()[0].text.as_deref(), Some("kept"));
    }

    #[test]
    fn chat_privacy_clears_and_follows_a_lid_merge() {
        let (_dir, _path, mut store) = open_tmp(63);
        store.batch(|b| {
            b.ensure_chat("77@lid", chat_kind::USER)?;
            b.set_chat_privacy("77@lid", chat_privacy::NO_RECEIPTS)?;
            b.set_chat_privacy("88@s.whatsapp.net", chat_privacy::NO_TYPING)?;
            b.merge_lid("77", "88").map(|_| ())
        }).unwrap();
        assert_eq!(store.chat_privacy("77@lid").unwrap(), 0);
        assert_eq!(store.chat_privacy("88@s.whatsapp.net").unwrap(), chat_privacy::ALL);
        store.batch(|b| b.set_chat_privacy("88@s.whatsapp.net", 0)).unwrap();
        assert_eq!(store.chat_privacy("88@s.whatsapp.net").unwrap(), 0);
    }

    /// v42 → v43: link facts are backfilled from the stored lists.
    #[test]
    fn migrates_v42_to_v43_backfilling_group_links() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v42.db");
        drop(Store::open(&path, &key(61)).unwrap());
        {
            let conn = open_keyed(&path, &key(61), OpenFlags::default()).unwrap();
            conn.execute_batch(
                "DROP INDEX IF EXISTS group_info_parent;
                 ALTER TABLE communities DROP COLUMN description;
                 ALTER TABLE communities DROP COLUMN members;
                 ALTER TABLE group_info DROP COLUMN parent;
                 ALTER TABLE group_info DROP COLUMN is_parent;
                 ALTER TABLE group_info DROP COLUMN is_announcements;
                 INSERT INTO communities (jid, name, subgroups_known) VALUES ('p@g.us', 'P', 1);
                 INSERT INTO community_groups (parent, child, subject, flags) VALUES ('p@g.us', 'ann@g.us', '', 1), ('p@g.us', 'a@g.us', 'A', 0);
                 INSERT INTO group_info (jid, my_role) VALUES ('ann@g.us', 0), ('a@g.us', 0), ('p@g.us', 0), ('lone@g.us', 0);
                 PRAGMA user_version = 42;",
            ).unwrap();
        }
        let store = Store::open(&path, &key(61)).unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        let facts: Vec<(String, Option<String>, bool, bool)> = store.conn.prepare(
            "SELECT jid, parent, is_parent, is_announcements FROM group_info ORDER BY jid").unwrap()
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?))).unwrap()
            .collect::<rusqlite::Result<_>>().unwrap();
        assert_eq!(facts, [
            ("a@g.us".into(), Some("p@g.us".into()), false, false),
            ("ann@g.us".into(), Some("p@g.us".into()), false, true),
            ("lone@g.us".into(), None, false, false),
            ("p@g.us".into(), None, true, false),
        ]);
        let rows = store.communities().unwrap();
        assert!(rows.iter().all(|r| r.description.is_empty() && r.community_members == -1));
    }

    /// v41 → v42: stored communities count as having a known list.
    #[test]
    fn migrates_v41_to_v42_marking_known_subgroups() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v41.db");
        drop(Store::open(&path, &key(54)).unwrap());
        {
            let conn = open_keyed(&path, &key(54), OpenFlags::default()).unwrap();
            conn.execute_batch(
                "ALTER TABLE communities DROP COLUMN subgroups_known;
                 INSERT INTO communities (jid, name) VALUES ('c@g.us', 'Club');
                 INSERT INTO community_groups (parent, child, subject) VALUES ('c@g.us', 'a@g.us', 'A');
                 PRAGMA user_version = 41;",
            ).unwrap();
        }
        let store = Store::open(&path, &key(54)).unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        let rows = store.communities().unwrap();
        assert_eq!(rows.len(), 1);
        assert!(rows[0].subgroups_known);
        assert_eq!(rows[0].group, "a@g.us");
    }

    /// v40 → v41: the early played table appears; nothing else is touched.
    #[test]
    fn migrates_v40_to_v41_adding_deferred_played() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("v40.db");
        drop(Store::open(&path, &key(49)).unwrap());
        {
            let conn = open_keyed(&path, &key(49), OpenFlags::default()).unwrap();
            conn.execute_batch(
                "DROP TABLE deferred_own_played;
                 INSERT INTO deferred_own_reads VALUES ('c', 'r', strftime('%s','now'));
                 PRAGMA user_version = 40;",
            ).unwrap();
        }
        let mut store = Store::open(&path, &key(49)).unwrap();
        let version: i64 = store.conn.query_row("PRAGMA user_version", [], |r| r.get(0)).unwrap();
        assert_eq!(version, SCHEMA_VERSION);
        let reads: i64 = store.conn.query_row("SELECT count(*) FROM deferred_own_reads", [], |r| r.get(0)).unwrap();
        assert_eq!(reads, 1);
        store.batch(|b| b.own_played_receipt("c", "v", 1).map(|_| ())).unwrap();
        let played: i64 = store.conn.query_row("SELECT count(*) FROM deferred_own_played", [], |r| r.get(0)).unwrap();
        assert_eq!(played, 1);
    }

    fn voice<'a>(chat: &'a str, id: &'a str) -> NewMessage<'a> {
        NewMessage { kind: content::kind::VOICE, sender: chat, ..msg(chat, id, 10, "") }
    }

    fn played(store: &Store, chat: &str, id: &str) -> bool {
        store.conn.query_row("SELECT played FROM messages WHERE chat = ?1 AND id = ?2", params![chat, id], |r| r.get(0)).unwrap()
    }

    /// A played receipt from our own device that names a voice note not
    /// filed yet is applied when the note lands (live or from history, both
    /// file it and then mark it unplayed).
    #[test]
    fn played_before_filed_applies_when_the_note_lands() {
        let (_d, _path, mut store) = open_tmp(52);
        store.batch(|b| {
            b.ensure_chat("c", chat_kind::USER)?;
            assert!(!b.own_played_receipt("c", "early", 5)?);
            assert!(!b.own_played_receipt("c", "early", 6)?);
            b.upsert_message(&voice("c", "early"))?;
            b.set_played("c", "early", false)?;
            b.upsert_message(&voice("c", "other"))?;
            b.set_played("c", "other", false)?;
            Ok(())
        }).unwrap();
        assert!(played(&store, "c", "early"));
        assert!(!played(&store, "c", "other"));
        let left: i64 = store.conn.query_row("SELECT count(*) FROM deferred_own_played", [], |r| r.get(0)).unwrap();
        assert_eq!(left, 0);
        // A filed note is played directly, and nothing is deferred.
        store.batch(|b| { assert!(b.own_played_receipt("c", "other", 7)?); Ok(()) }).unwrap();
        assert!(played(&store, "c", "other"));
        let left: i64 = store.conn.query_row("SELECT count(*) FROM deferred_own_played", [], |r| r.get(0)).unwrap();
        assert_eq!(left, 0);
    }

    #[test]
    fn played_before_filed_survives_a_lid_merge() {
        let (_d, _path, mut store) = open_tmp(53);
        let lid = "999@lid";
        let pn = "555@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(lid, chat_kind::USER)?;
            assert!(!b.own_played_receipt(lid, "v", 5)?);
            b.ensure_chat(pn, chat_kind::USER)?;
            assert!(b.merge_lid("999", "555")?);
            b.upsert_message(&voice(pn, "v"))?;
            b.set_played(pn, "v", false)?;
            Ok(())
        }).unwrap();
        assert!(played(&store, pn, "v"));
    }

    #[test]
    fn our_own_number_and_privacy_id_are_us() {
        let (_dir, path, mut store) = open_tmp(52);
        assert!(!Reader::open(&path, &key(52)).unwrap().is_me("15550000000").unwrap(), "not linked yet");
        store.batch(|b| {
            b.set_meta("me_pn", "15550000000@s.whatsapp.net")?;
            b.set_meta("me_lid", "223456789012345:7@lid")
        }).unwrap();
        let reader = Reader::open(&path, &key(52)).unwrap();
        assert!(reader.is_me("15550000000").unwrap());
        assert!(reader.is_me("223456789012345").unwrap());
        assert!(!reader.is_me("1555000000").unwrap(), "only the whole number");
        assert!(!reader.is_me("").unwrap());
    }

    #[test]
    fn previews_name_the_people_in_a_message() {
        let (_dir, path, mut store) = open_tmp(53);
        store.batch(|b| {
            b.set_meta("me_pn", "15550000000@s.whatsapp.net")?;
            b.set_meta("me_lid", "223456789012345:7@lid")?;
            b.set_full_name("15550000001@s.whatsapp.net", "Ada")?;
            b.set_lid("99887766554433", "15550000001")?;
            b.set_push_name("88776655443322@lid", "Zo\u{e9}").map(|_| ())
        }).unwrap();
        let reader = Reader::open(&path, &key(53)).unwrap();
        let named = |text: &str| reader.with_names(text, "Lucas", false).unwrap();
        // Us, by privacy id and by number: the numbers used to show.
        assert_eq!(named("@223456789012345 are you coming?"), "@Lucas are you coming?");
        assert_eq!(named("Thanks @15550000000!"), "Thanks @Lucas!");
        assert_eq!(reader.with_names("hi @223456789012345", "", false).unwrap(), "hi @You");
        // Others, several in one text, and between letters of several bytes.
        assert_eq!(named("\u{e9} @15550000001, @99887766554433 \u{2764} @88776655443322"), "\u{e9} @Ada, @Ada \u{2764} @~Zo\u{e9}");
        // Nobody we know, addresses and plain text stay as they are.
        for same in ["@15559999999 hi", "me@15550000001", "@@15550000001", "@15550000001th", "@1555", "@", "", "ada@example.com"] {
            assert_eq!(named(same), same);
        }
        let notice = |text: &str| reader.with_names(text, "Lucas", true).unwrap();
        assert_eq!(notice("@15550000001 added @223456789012345"), "Ada added Lucas");
        assert_eq!(notice("@15559999999 left"), "+15559999999 left");
        // In the message field, with who is who: by phone number if known.
        let mention = |name: &str, jid: &str| (name.to_owned(), jid.to_owned());
        assert_eq!(
            reader.for_editing("@99887766554433, @88776655443322, @223456789012345 and @15559999999", "Lucas").unwrap(),
            ("@Ada, @~Zo\u{e9}, @Lucas and @15559999999".to_owned(), vec![
                mention("@Ada", "15550000001@s.whatsapp.net"),
                mention("@~Zo\u{e9}", "88776655443322@lid"),
                mention("@Lucas", "15550000000@s.whatsapp.net"),
            ]),
        );
    }

    #[test]
    fn group_receipt_aggregation_follows_whatsapp_semantics() {
        let (_dir, path, mut store) = open_tmp(51);
        let group = "12345@g.us";
        let me = "15550000000@s.whatsapp.net";
        let alice = "15550000001@s.whatsapp.net";
        let bob = "15550000002@s.whatsapp.net";

        store.batch(|b| {
            b.set_meta("me_pn", me)?;
            b.ensure_chat(group, chat_kind::GROUP)?;
            b.set_group_info(group, &GroupInfo {
                members: vec![(me.into(), 2), (alice.into(), 0), (bob.into(), 0)],
                ..Default::default()
            })?;
            b.upsert_message(&NewMessage {
                sender: me,
                from_me: true,
                status: status::READ,
                ..msg(group, "m1", 100, "hello group")
            })?;
            Ok(())
        }).unwrap();

        let reader = Reader::open(&path, &key(51)).unwrap();
        let s0 = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s0.applicable_recipients, 2);
        assert!(s0.membership_known);
        assert_eq!(s0.delivered_count, 0);
        assert_eq!(s0.read_count, 0);
        assert_eq!(s0.aggregate_status, status::SENT);
        assert_eq!(reader.messages_before(group, None, 10).unwrap()[0].status, status::SENT);
        assert_eq!(reader.messages_by_id(group, &["m1".into()]).unwrap()[0].status, status::SENT);

        // Partial delivery (only Alice): must stay SENT (single neutral checkmark).
        store.batch(|b| {
            b.set_receipt(group, "m1", alice, status::DELIVERED, 110)?;
            b.recompute_group_status(group, "m1")?;
            Ok(())
        }).unwrap();
        let s1 = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s1.delivered_count, 1);
        assert_eq!(s1.read_count, 0);
        assert_eq!(s1.aggregate_status, status::SENT);

        // Mandatory regression scenario: Alice reads before Bob receives -> still SENT (outstanding delivery!).
        store.batch(|b| {
            b.set_receipt(group, "m1", alice, status::READ, 120)?;
            b.recompute_group_status(group, "m1")?;
            Ok(())
        }).unwrap();
        let s2 = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s2.delivered_count, 1);
        assert_eq!(s2.read_count, 1);
        assert_eq!(s2.aggregate_status, status::SENT);

        // Bob receives, Alice read -> delivered to all, partially read -> DELIVERED (double neutral checkmarks).
        store.batch(|b| {
            b.set_receipt(group, "m1", bob, status::DELIVERED, 130)?;
            b.recompute_group_status(group, "m1")?;
            Ok(())
        }).unwrap();
        let s3 = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s3.delivered_count, 2);
        assert_eq!(s3.read_count, 1);
        assert_eq!(s3.aggregate_status, status::DELIVERED);

        // Duplicate / stale delivery from Alice does not regress timestamps or state.
        store.batch(|b| {
            b.set_receipt(group, "m1", alice, status::DELIVERED, 999)?;
            b.recompute_group_status(group, "m1")?;
            Ok(())
        }).unwrap();
        let s3_dup = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s3_dup.aggregate_status, status::DELIVERED);

        // Bob reads -> all applicable recipients read -> READ (double read-colored checkmarks).
        store.batch(|b| {
            b.set_receipt(group, "m1", bob, status::READ, 140)?;
            b.recompute_group_status(group, "m1")?;
            Ok(())
        }).unwrap();
        let s4 = reader.receipt_summary(group, "m1").unwrap();
        assert_eq!(s4.delivered_count, 2);
        assert_eq!(s4.read_count, 2);
        assert_eq!(s4.aggregate_status, status::READ);
    }

    #[test]
    fn group_receipt_with_unknown_membership_never_marks_all_read() {
        let (_dir, path, mut store) = open_tmp(52);
        let group = "99999@g.us";
        let me = "15550000000@s.whatsapp.net";
        let alice = "15550000001@s.whatsapp.net";

        store.batch(|b| {
            b.set_meta("me_pn", me)?;
            b.ensure_chat(group, chat_kind::GROUP)?;
            b.upsert_message(&NewMessage {
                sender: me,
                from_me: true,
                status: status::SENT,
                ..msg(group, "m2", 200, "unknown members")
            })?;
            b.set_receipt(group, "m2", alice, status::READ, 210)?;
            b.recompute_group_status(group, "m2")?;
            Ok(())
        }).unwrap();

        let reader = Reader::open(&path, &key(52)).unwrap();
        let s = reader.receipt_summary(group, "m2").unwrap();
        assert!(!s.membership_known);
        assert_eq!(s.applicable_recipients, 0);
        assert_eq!(s.read_count, 1);
        assert_eq!(s.aggregate_status, status::SENT);
    }

    #[test]
    fn business_lookups_take_recent_group_authors_and_opened_groups_only() {
        let dir = tempfile::tempdir().unwrap();
        let mut store = Store::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let group = "120363000000000001@g.us";
        let unknown = "554195728936@s.whatsapp.net";
        let known = "554199999999@s.whatsapp.net";
        store.batch(|b| {
            b.ensure_chat(group, chat_kind::GROUP)?;
            b.set_push_name(known, "Known")?;
            b.set_group_info(group, &GroupInfo {
                description: String::new(),
                settings: 0,
                my_role: 0,
                members: vec![(unknown.into(), 0), (known.into(), 0)],
            })?;
            // set_push_name_if_empty sets when missing, never overwrites existing.
            assert!(b.set_push_name_if_empty(unknown, "@gustavo")?);
            assert!(!b.set_push_name_if_empty(known, "@known")?);
            Ok(())
        }).unwrap();
        assert!(store.business_lookup_chats(10).unwrap().is_empty());

        // Without a push_name, the unknown group member is queued for lookup.
        let unknown2 = "554198888888@s.whatsapp.net";
        store.batch(|b| {
            b.set_group_info(group, &GroupInfo {
                description: String::new(),
                settings: 0,
                my_role: 0,
                members: vec![(unknown2.into(), 0), (known.into(), 0)],
            })
        }).unwrap();
        // A silent member is asked about only once the group's info opens.
        assert!(store.business_lookup_chats(10).unwrap().is_empty());
        assert_eq!(store.business_lookup_members(group, 10).unwrap(), vec![unknown2.to_owned()]);
        // One who wrote is asked about right away; one with a name never is.
        store.batch(|b| {
            for (id, sender) in [("M1", unknown2), ("M2", known)] {
                b.upsert_message(&NewMessage { chat: group, id, sender, ts: now_secs(), text: Some("hi"), ..Default::default() })?;
            }
            Ok(())
        }).unwrap();
        assert_eq!(store.business_lookup_chats(10).unwrap(), vec![unknown2.to_owned()]);
    }

    #[test]
    fn unanswered_business_lookups_wait_longer_each_time() {
        let dir = tempfile::tempdir().unwrap();
        let mut store = Store::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let chat = "15550001234@s.whatsapp.net";
        store.batch(|b| b.ensure_chat(chat, chat_kind::USER)).unwrap();
        let wait = |store: &Store| -> i64 {
            store.conn.query_row("SELECT checked_at + 7 * 86400 - unixepoch() FROM business_checks", [], |r| r.get(0)).unwrap()
        };
        for expected in [3600, 86_400, 7 * 86_400, 7 * 86_400] {
            store.batch(|b| b.set_business_missed(chat)).unwrap();
            assert!((wait(&store) - expected).abs() <= 2, "waits {expected} s");
            assert!(store.business_lookup_chats(10).unwrap().is_empty());
            assert!(!store.business_check_due(chat).unwrap());
        }
        // An answer clears the count: the next miss waits an hour again.
        store.batch(|b| { b.set_business_checked(chat)?; b.set_business_missed(chat) }).unwrap();
        assert!((wait(&store) - 3600).abs() <= 2);
    }

}
