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

    fn pragma(&self) -> Zeroizing<String> {
        use std::fmt::Write;
        let mut s = Zeroizing::new(String::with_capacity(80));
        s.push_str("PRAGMA key = \"x'");
        for b in self.0.iter() {
            write!(&mut *s, "{b:02x}").expect("write to String");
        }
        s.push_str("'\";");
        s
    }
}

const SCHEMA_VERSION: i64 = 22;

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
    marked_unread INTEGER NOT NULL DEFAULT 0  -- the user marked it unread
);
CREATE INDEX IF NOT EXISTS chats_order ON chats(archived, pinned DESC, last_ts DESC);
CREATE INDEX IF NOT EXISTS chats_mute_expiry ON chats(muted_until) WHERE muted_until > 0;
CREATE INDEX IF NOT EXISTS chats_local_mute_expiry ON chats(local_muted_until) WHERE local_muted_until > 0;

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
    expires_at   INTEGER,                     -- disappearing message: deleted after (unix s)
    played       INTEGER NOT NULL DEFAULT 1,  -- 0: a voice note we have not listened to (v9)
    album        TEXT,                        -- the album's parent message id (v10)
    starred      INTEGER NOT NULL DEFAULT 0,  -- (v11)
    UNIQUE (chat, id)
);
CREATE INDEX IF NOT EXISTS messages_expiry ON messages(expires_at) WHERE expires_at IS NOT NULL;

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

-- Messages deleted for me: history sync must not bring them back.
CREATE TABLE IF NOT EXISTS deleted (
    chat TEXT NOT NULL,
    id   TEXT NOT NULL,
    PRIMARY KEY (chat, id)
);
CREATE INDEX IF NOT EXISTS messages_page ON messages(chat, ts, seq);
-- Our messages not acked by the server yet (the outbox).
CREATE INDEX IF NOT EXISTS messages_outbox ON messages(ts, seq) WHERE from_me = 1 AND status = 1;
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
    full_name  TEXT
);

-- User actions waiting for the server (edits, reactions, chat state...),
-- replayed in order when connected. See actions.rs.
CREATE TABLE IF NOT EXISTS actions (
    seq      INTEGER PRIMARY KEY,
    chat     TEXT NOT NULL,
    target   TEXT NOT NULL DEFAULT '',        -- message id, or '' for chat actions
    payload  TEXT NOT NULL,                   -- actions::Action as JSON
    attempts INTEGER NOT NULL DEFAULT 0,
    created  INTEGER NOT NULL
);

-- Favorite stickers (v18), synced from the phone: the sticker as a
-- message protobuf (to download and send it), keyed by its file hash (hex,
-- the media cache's name for it).
-- Businesses' verified names (sent with their messages, or asked for):
-- shown when the contact is not saved; `verified` for an official account.
-- An empty name: asked, not a business (not asked again for a week).
CREATE TABLE IF NOT EXISTS business_names (
    jid      TEXT PRIMARY KEY,
    name     TEXT NOT NULL,
    verified INTEGER NOT NULL DEFAULT 0,
    ts       INTEGER NOT NULL DEFAULT 0
);
-- Chats pinned on this computer only (past WhatsApp's 3 pins, not synced):
-- shown after the phone's pins, newest pin first.
CREATE TABLE IF NOT EXISTS local_pins (
    chat TEXT PRIMARY KEY,
    ts   INTEGER NOT NULL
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
    fetched     INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS group_members (
    jid    TEXT NOT NULL,
    member TEXT NOT NULL,
    role   INTEGER NOT NULL DEFAULT 0,        -- 1 admin, 2 owner
    PRIMARY KEY (jid, member)
);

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
    chat     TEXT PRIMARY KEY,
    text     TEXT NOT NULL,
    reply_to TEXT,                            -- id of the message being answered
    updated  INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS lids (
    lid TEXT PRIMARY KEY,                     -- user part of the @lid JID
    pn  TEXT NOT NULL                         -- user part of the phone-number JID
);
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

/// Delivery state of a message we sent. Only ever moves forward.
pub mod status {
    pub const NONE: i64 = 0; // incoming, or unknown
    pub const PENDING: i64 = 1; // queued locally, not acked by the server
    pub const SENT: i64 = 2; // server ack
    pub const DELIVERED: i64 = 3; // recipient device ack
    pub const READ: i64 = 4; // read receipt
    pub const FAILED: i64 = -1;
}

/// A queued user action (see actions.rs).
#[derive(Debug, Clone, PartialEq)]
pub struct ActionRow {
    pub seq: i64,
    pub chat: String,
    pub target: String,
    pub payload: String,
    pub attempts: i64,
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
    pub from_me: bool,
    pub ts: i64,
    pub kind: i64,
    pub text: Option<String>,
    pub status: i64,
    pub edited: bool,
    pub forwarded: bool,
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
}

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
}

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

fn open_keyed(path: &Path, key: &StoreKey, flags: OpenFlags) -> Result<Connection> {
    let conn = Connection::open_with_flags(path, flags)
        .with_context(|| format!("open {}", path.display()))?;
    conn.execute_batch(&key.pragma())?;
    // Fails with "file is not a database" if the key is wrong or the file is plaintext.
    conn.query_row("SELECT count(*) FROM sqlite_master", [], |_| Ok(()))
        .context("archive key rejected")?;
    conn.busy_timeout(std::time::Duration::from_secs(2))?;
    Ok(conn)
}

/// The writer side. Exactly one per account archive.
pub struct Store {
    conn: Connection,
}

impl Store {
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

    /// One-to-one chats due for a business identity lookup, including saved contacts.
    pub fn business_lookup_chats(&self, limit: i64) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT ch.id FROM chats ch
             LEFT JOIN business_names bn ON bn.jid = ch.id
             WHERE ch.kind = 0 AND (ch.id LIKE '%@s.whatsapp.net' OR ch.id LIKE '%@lid')
               AND (bn.ts IS NULL OR bn.ts < ?2)
             ORDER BY ch.last_ts DESC LIMIT ?1",
        )?;
        let rows = stmt.query_map(params![limit, now_secs() - 7 * 86400], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    pub fn open(path: &Path, key: &StoreKey) -> Result<Self> {
        let flags = OpenFlags::SQLITE_OPEN_READ_WRITE
            | OpenFlags::SQLITE_OPEN_CREATE
            | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = open_keyed(path, key, flags)?;
        let cipher: Option<String> = conn
            .query_row("PRAGMA cipher_version", [], |r| r.get(0))
            .optional()?;
        if cipher.is_none() {
            bail!("SQLite was built without SQLCipher; refusing to open an unencrypted archive");
        }
        conn.execute_batch(
            "PRAGMA journal_mode = WAL;
             PRAGMA synchronous = NORMAL;",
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
            conn.execute_batch(SCHEMA)?;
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
            conn.execute_batch(&format!("PRAGMA user_version = {SCHEMA_VERSION};"))?;
            // Operations whose target never arrived (e.g. receipts for
            // messages outside the synced history) are not kept forever.
            conn.execute("DELETE FROM pending_ops WHERE created < ?1", [now_secs() - PENDING_OP_TTL_SECS])?;
            Ok(())
        })();
        match migrated {
            Ok(()) => conn.execute_batch("COMMIT;")?,
            Err(e) => {
                let _ = conn.execute_batch("ROLLBACK;");
                return Err(e.context("migrate archive"));
            }
        }
        let mut store = Self { conn };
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
    pub fn batch<T>(&mut self, f: impl FnOnce(&Batch<'_>) -> Result<T>) -> Result<T> {
        let tx = self.conn.transaction()?;
        let out = f(&Batch { tx: &tx })?;
        tx.commit()?;
        Ok(out)
    }

    pub fn meta(&self, key: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row("SELECT value FROM meta WHERE key = ?1", [key], |r| r.get(0))
            .optional()?)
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
                "SELECT coalesce(full_name, push_name) FROM contacts WHERE jid = ?1",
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

    /// What commands need about a stored message (to quote, edit, react…).
    pub fn message_info(&self, chat: &str, id: &str) -> Result<Option<MessageInfo>> {
        Ok(self
            .conn
            .query_row(
                "SELECT sender, from_me, ts, kind, text, raw, revoked FROM messages WHERE chat = ?1 AND id = ?2",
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
                    })
                },
            )
            .optional()?)
    }

    /// The oldest stored message of a chat, to ask the phone for what precedes it.
    pub fn oldest_message(&self, chat: &str) -> Result<Option<(String, bool, i64)>> {
        Ok(self
            .conn
            .query_row(
                "SELECT id, from_me, ts FROM messages WHERE chat = ?1 ORDER BY ts ASC, seq ASC LIMIT 1",
                [chat],
                |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)),
            )
            .optional()?)
    }

    /// Our messages not acked by the server yet, oldest first.
    /// The oldest queued user action.
    pub fn next_action(&self) -> Result<Option<ActionRow>> {
        Ok(self
            .conn
            .query_row(
                "SELECT seq, chat, target, payload, attempts FROM actions ORDER BY seq LIMIT 1",
                [],
                |r| Ok(ActionRow { seq: r.get(0)?, chat: r.get(1)?, target: r.get(2)?, payload: r.get(3)?, attempts: r.get(4)? }),
            )
            .optional()?)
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
            "SELECT chat, id, text, raw FROM messages WHERE from_me = 1 AND status = 1 ORDER BY ts, seq",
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
            "SELECT id, sender FROM messages WHERE chat = ?1 AND from_me = 0
             ORDER BY ts DESC, seq DESC LIMIT ?2",
        )?;
        let rows = stmt
            .query_map(params![chat, unread.min(limit)], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }
}

pub struct Batch<'a> {
    tx: &'a rusqlite::Transaction<'a>,
}

impl Batch<'_> {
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
        self.tx
            .prepare_cached(
                "INSERT INTO chats (id, name, kind, last_ts, unread, pinned, muted_until, archived)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, coalesce(?7, 0), ?8)
                 ON CONFLICT(id) DO UPDATE SET
                    name = coalesce(excluded.name, chats.name),
                    kind = excluded.kind,
                    last_ts = max(chats.last_ts, excluded.last_ts),
                    unread = excluded.unread,
                    pinned = excluded.pinned,
                    muted_until = coalesce(?7, chats.muted_until),
                    archived = excluded.archived",
            )?
            .execute(params![
                chat.id,
                chat.name,
                chat.kind,
                chat.last_ts,
                chat.unread,
                chat.pinned,
                synced_until,
                chat.archived
            ])?;
        Ok(())
    }

    /// Creates the chat if it does not exist yet (a message from a new contact).
    pub fn ensure_chat(&self, id: &str, kind: i64) -> Result<()> {
        self.tx
            .prepare_cached("INSERT INTO chats (id, kind) VALUES (?1, ?2) ON CONFLICT(id) DO NOTHING")?
            .execute(params![id, kind])?;
        Ok(())
    }

    pub fn set_chat_name(&self, id: &str, name: &str) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET name = ?2 WHERE id = ?1")?
            .execute(params![id, name])?;
        Ok(())
    }

    pub fn add_unread(&self, id: &str, n: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE chats SET unread = unread + ?2 WHERE id = ?1")?
            .execute(params![id, n])?;
        Ok(())
    }

    /// Replaces a message's protobuf (e.g. a refreshed media path).
    pub fn set_raw(&self, chat: &str, id: &str, raw: &[u8]) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET raw = ?3 WHERE chat = ?1 AND id = ?2 AND revoked = 0")?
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

    /// Marks a picture stale (the contact changed it).
    pub fn expire_picture(&self, jid: &str) -> Result<()> {
        self.tx.prepare_cached("UPDATE pictures SET checked = 0 WHERE jid = ?1")?.execute([jid])?;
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
             WHERE business_names.name != ?2 OR business_names.verified != ?3 OR business_names.ts < ?4 - 86400",
            params![jid, name, verified, now_secs()],
        )?;
        Ok(n > 0)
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
        use whatsapp_rust::waproto::buffa::Message as _;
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
        use whatsapp_rust::waproto::buffa::Message as _;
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
            "DELETE FROM reactions WHERE chat = ?1 AND msg_id NOT IN (SELECT id FROM messages WHERE chat = ?1)",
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
        self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, push_name) VALUES (?1, ?2)
                 ON CONFLICT(jid) DO UPDATE SET push_name = excluded.push_name",
            )?
            .execute(params![jid, name])?;
        Ok(())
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

    pub fn set_lid(&self, lid_user: &str, pn_user: &str) -> Result<()> {
        self.tx
            .prepare_cached("INSERT INTO lids (lid, pn) VALUES (?1, ?2) ON CONFLICT(lid) DO UPDATE SET pn = excluded.pn")?
            .execute(params![lid_user, pn_user])?;
        Ok(())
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
                    text = CASE WHEN messages.stub AND messages.sender <> excluded.sender THEN excluded.text
                                WHEN messages.revoked OR messages.edited THEN messages.text
                                ELSE coalesce(excluded.text, messages.text) END,
                    edited = CASE WHEN messages.stub AND messages.sender <> excluded.sender THEN 0
                                  ELSE messages.edited END,
                    sender = CASE WHEN messages.stub THEN excluded.sender ELSE messages.sender END,
                    from_me = CASE WHEN messages.stub THEN excluded.from_me ELSE messages.from_me END,
                    status = max(messages.status, excluded.status),
                    raw = CASE WHEN messages.revoked THEN NULL ELSE coalesce(excluded.raw, messages.raw) END,
                    -- A stub (built from an edit) takes the original's kind and time.
                    kind = CASE WHEN messages.stub AND NOT messages.revoked THEN excluded.kind ELSE messages.kind END,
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
        }
        Ok((seq, existing.is_none()))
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
                    self.advance_status(chat, id, *st)?;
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

    /// Deletes a message on this device only. It stays deleted: a later
    /// history sync or re-delivery does not bring it back.
    /// Saves (or, when empty, removes) the chat's unsent text; true if it
    /// changed.
    pub fn set_draft(&self, chat: &str, text: &str, reply_to: Option<&str>, now: i64) -> Result<bool> {
        if text.trim().is_empty() && reply_to.is_none() {
            let n = self.tx.prepare_cached("DELETE FROM drafts WHERE chat = ?1")?.execute([chat])?;
            return Ok(n > 0);
        }
        let n = self
            .tx
            .prepare_cached(
                "INSERT INTO drafts (chat, text, reply_to, updated) VALUES (?1, ?2, ?3, ?4)
                 ON CONFLICT(chat) DO UPDATE SET text = excluded.text, reply_to = excluded.reply_to,
                    updated = excluded.updated
                 WHERE drafts.text IS NOT excluded.text OR drafts.reply_to IS NOT excluded.reply_to",
            )?
            .execute(params![chat, text, reply_to, now])?;
        Ok(n > 0)
    }

    /// The chat's disappearing-messages timer (seconds, 0 = off).
    pub fn set_ephemeral(&self, chat: &str, secs: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE chats SET ephemeral = ?2 WHERE id = ?1 AND ephemeral != ?2")?
            .execute(params![chat, secs])?;
        Ok(n > 0)
    }

    /// A disappearing message: deleted locally after `expires_at`.
    pub fn set_expiry(&self, chat: &str, id: &str, expires_at: i64) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET expires_at = ?3 WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, expires_at])?;
        Ok(())
    }

    /// Deletes disappearing messages whose time is up (as WhatsApp does on
    /// every device); returns (chat, id) of each.
    pub fn purge_expired(&self, now: i64) -> Result<Vec<(String, String)>> {
        let expired: Vec<(String, String)> = self
            .tx
            .prepare_cached("SELECT chat, id FROM messages WHERE expires_at IS NOT NULL AND expires_at <= ?1")?
            .query_map([now], |r| Ok((r.get(0)?, r.get(1)?)))?
            .collect::<rusqlite::Result<_>>()?;
        for (chat, id) in &expired {
            self.delete_for_me(chat, id)?;
        }
        Ok(expired)
    }

    pub fn delete_for_me(&self, chat: &str, id: &str) -> Result<bool> {
        self.tx
            .prepare_cached("INSERT INTO deleted (chat, id) VALUES (?1, ?2) ON CONFLICT DO NOTHING")?
            .execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM pending_ops WHERE chat = ?1 AND target = ?2")?.execute(params![chat, id])?;
        self.tx.prepare_cached("DELETE FROM reactions WHERE chat = ?1 AND msg_id = ?2")?.execute(params![chat, id])?;
        let n = self
            .tx
            .prepare_cached("DELETE FROM messages WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id])?;
        Ok(n > 0)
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

    /// Records the album a photo or video belongs to.
    pub fn set_album(&self, chat: &str, id: &str, album: &str) -> Result<()> {
        self.tx
            .prepare_cached("UPDATE messages SET album = ?3 WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, album])?;
        Ok(())
    }

    /// Marks a voice note as listened to (or, for a new one, not yet).
    pub fn set_played(&self, chat: &str, id: &str, played: bool) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET played = ?3 WHERE chat = ?1 AND id = ?2 AND played != ?3")?
            .execute(params![chat, id, played])?;
        Ok(n > 0)
    }

    /// Queues a user action for the server; returns its sequence number.
    pub fn enqueue_action(&self, chat: &str, target: &str, payload: &str, now: i64) -> Result<i64> {
        self.tx
            .prepare_cached("INSERT INTO actions (chat, target, payload, created) VALUES (?1, ?2, ?3, ?4)")?
            .execute(params![chat, target, payload, now])?;
        Ok(self.tx.last_insert_rowid())
    }

    /// The action is done (accepted, or given up).
    pub fn finish_action(&self, seq: i64) -> Result<()> {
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
        if n == 0 && new_status > status::SENT && !self.message_exists(chat, id)? {
            self.defer(chat, id, pending_op::STATUS, "", None, 0, new_status)?;
        }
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
                 WHERE chat = ?1 AND id = ?2 AND sender = ?3 AND revoked = 0 AND edit_ts <= ?5
                   AND text IS NOT NULL AND text <> ?4",
            )?
            .execute(params![chat, id, author, text, edit_ts])?;
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET text = ?4, edited = 1, edit_ts = ?5
                 WHERE chat = ?1 AND id = ?2 AND sender = ?3 AND revoked = 0 AND edit_ts <= ?5",
            )?
            .execute(params![chat, id, author, text, edit_ts])?;
        if n == 0 && !self.message_exists(chat, id)? {
            self.defer(chat, id, pending_op::EDIT, author, Some(text), edit_ts, 0)?;
        }
        Ok(n > 0)
    }

    /// Deletes a message's content for everyone, on behalf of `author`. Only
    /// the sender can revoke, unless `any_author` (a group, where admins may
    /// delete others' messages; the server enforces who is an admin).
    /// Returns whether the stored message changed.
    pub fn revoke_message(&self, chat: &str, id: &str, author: &str, any_author: bool) -> Result<bool> {
        // zapfastX: what others delete for everyone may stay, marked deleted
        // (revoked = 2) with its content; ours always goes.
        let keep: bool = self
            .tx
            .prepare_cached("SELECT value IN ('1', '2') FROM meta WHERE key = 'keep_revoked'")?
            .query_row([], |r| r.get(0))
            .optional()?
            .unwrap_or(false);
        if keep {
            let kept = self
                .tx
                .prepare_cached(
                    "UPDATE messages SET revoked = 2
                     WHERE chat = ?1 AND id = ?2 AND (?4 OR sender = ?3) AND revoked = 0 AND from_me = 0",
                )?
                .execute(params![chat, id, author, any_author])?;
            if kept > 0 {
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
        if n == 0 && !self.message_exists(chat, id)? {
            self.defer(chat, id, pending_op::REVOKE, author, None, any_author as i64, 0)?;
        }
        Ok(n > 0)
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
            self.tx
                .prepare_cached(
                    "INSERT INTO chats (id, name, kind, last_ts, unread, pinned, muted_until, archived, local_muted_until)
                     SELECT ?2, name, kind, last_ts, unread, pinned, muted_until, archived, local_muted_until FROM chats WHERE id = ?1
                     ON CONFLICT(id) DO UPDATE SET
                        name = coalesce(chats.name, excluded.name),
                        last_ts = max(chats.last_ts, excluded.last_ts),
                        unread = max(chats.unread, excluded.unread),
                        pinned = max(chats.pinned, excluded.pinned),
                        muted_until = CASE WHEN chats.muted_until < 0 OR excluded.muted_until < 0 THEN -1
                                           ELSE max(chats.muted_until, excluded.muted_until) END,
                        local_muted_until = CASE WHEN chats.local_muted_until < 0 OR excluded.local_muted_until < 0 THEN -1
                                                 ELSE max(chats.local_muted_until, excluded.local_muted_until) END",
                )?
                .execute(params![from, to])?;
            self.tx
                .prepare_cached("UPDATE OR IGNORE messages SET chat = ?2 WHERE chat = ?1")?
                .execute(params![from, to])?;
            self.tx.prepare_cached("DELETE FROM messages WHERE chat = ?1")?.execute([&from])?;
            self.tx.prepare_cached("DELETE FROM chats WHERE id = ?1")?.execute([&from])?;
            self.tx
                .prepare_cached("UPDATE OR IGNORE pending_ops SET chat = ?2 WHERE chat = ?1")?
                .execute(params![from, to])?;
            self.tx.prepare_cached("DELETE FROM pending_ops WHERE chat = ?1")?.execute([&from])?;
            for table in ["reactions", "deleted"] {
                self.tx
                    .prepare_cached(&format!("UPDATE OR IGNORE {table} SET chat = ?2 WHERE chat = ?1"))?
                    .execute(params![from, to])?;
                self.tx.prepare_cached(&format!("DELETE FROM {table} WHERE chat = ?1"))?.execute([&from])?;
            }
        }
        // `LIKE '%@lid'` matches the partial indexes, so these stay cheap
        // when history sync delivers thousands of mappings.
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
        self.tx
            .prepare_cached(
                "INSERT INTO contacts (jid, push_name, full_name)
                 SELECT ?2, push_name, full_name FROM contacts WHERE jid = ?1
                 ON CONFLICT(jid) DO UPDATE SET
                    push_name = coalesce(contacts.push_name, excluded.push_name),
                    full_name = coalesce(contacts.full_name, excluded.full_name)",
            )?
            .execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM contacts WHERE jid = ?1")?.execute([&from])?;
        self.tx.prepare_cached(
            "INSERT INTO business_names (jid, name, verified, ts)
             SELECT ?2, name, verified, ts FROM business_names WHERE jid = ?1
             ON CONFLICT(jid) DO UPDATE SET
                name = coalesce(nullif(business_names.name, ''), excluded.name),
                verified = max(business_names.verified, excluded.verified),
                ts = max(business_names.ts, excluded.ts)",
        )?.execute(params![from, to])?;
        self.tx.prepare_cached("DELETE FROM business_names WHERE jid = ?1")?.execute([&from])?;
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

const MESSAGE_COLUMNS: &str = "m.seq, m.chat, m.id, m.sender, coalesce(c.full_name, c.push_name), \
     m.from_me, m.ts, m.kind, m.text, m.status, m.edited, m.forwarded, m.reply_id, \
     coalesce(q.sender, m.reply_sender), coalesce(rc.full_name, rc.push_name), \
     coalesce(q.from_me, coalesce(m.reply_sender, '') IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))), \
     coalesce(q.kind, m.reply_kind), CASE WHEN q.seq IS NULL THEN m.reply_text ELSE q.text END, \
     CASE WHEN m.kind IN (0, 1, 2, 3, 4, 5, 6, 7, 8, 9) THEN m.raw END, m.played, m.album, m.starred, m.revoked = 2";

/// The quoted original (`q`) when stored, so a quote shows its edits and
/// deletion; else the reply's snapshot.
const MESSAGE_FROM: &str = "FROM messages m LEFT JOIN contacts c ON c.jid = m.sender \
     LEFT JOIN messages q ON q.chat = m.chat AND q.id = m.reply_id \
     LEFT JOIN contacts rc ON rc.jid = coalesce(q.sender, m.reply_sender)";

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
        from_me: r.get(5)?,
        ts: r.get(6)?,
        kind: r.get(7)?,
        text: r.get(8)?,
        status: r.get(9)?,
        edited: r.get(10)?,
        forwarded: r.get(11)?,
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
    })
}

/// SQL for a shared media category and its two kind parameters (?2, ?3).
fn shared_filter(category: usize) -> (&'static str, (i64, i64)) {
    use content::kind;
    match category {
        0 => ("kind IN (?2, ?3) AND raw IS NOT NULL", (kind::IMAGE, kind::VIDEO)),
        1 => ("kind IN (?2, ?3)", (kind::DOCUMENT, kind::AUDIO)),
        2 => (
            "kind = ?2 AND ?3 = ?3 AND (text LIKE '%http://%' OR text LIKE '%https://%' OR text LIKE '%www.%')",
            (kind::TEXT, 0),
        ),
        _ => ("kind = ?2 AND ?3 = ?3", (kind::VOICE, 0)),
    }
}

impl Reader {
    /// Media a cleanup must keep: of messages kept after their deletion
    /// (zapfastX keeps them always), and favorite stickers.
    pub fn media_to_keep(&self) -> Result<std::collections::HashSet<String>> {
        let mut keep = std::collections::HashSet::new();
        let mut stmt = self.conn.prepare_cached("SELECT chat, id, raw FROM messages WHERE revoked = 2 AND raw IS NOT NULL")?;
        let rows = stmt.query_map([], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, Vec<u8>>(2)?)))?;
        for row in rows {
            let (chat, id, raw) = row?;
            if let Some(meta) = crate::media::meta(&raw, &chat, &id) {
                keep.insert(meta.cache_name);
            }
        }
        for (hash, _, _) in self.favorite_stickers()? {
            keep.insert(hash);
        }
        Ok(keep)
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
            .query_row("SELECT raw FROM messages WHERE chat = ?1 AND id = ?2", params![chat, id], |r| r.get(0))
            .optional()?
            .flatten())
    }

    pub fn edit_history(&self, chat: &str, id: &str) -> Result<Vec<(i64, String)>> {
        let mut stmt = self
            .conn
            .prepare_cached("SELECT ts, text FROM edit_history WHERE chat = ?1 AND id = ?2 ORDER BY ts, rowid")?;
        let rows = stmt.query_map(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// The message @mentions us or replies to one of ours (a mention
    /// sound plays for it).
    pub fn mentions_me(&self, chat: &str, id: &str) -> Result<bool> {
        use whatsapp_rust::waproto::buffa::Message as _;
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

    /// Shared media counts: [photos and videos, files, links, voice].
    pub fn shared_counts(&self, chat: &str) -> Result<[i64; 4]> {
        let mut out = [0i64; 4];
        for (i, slot) in out.iter_mut().enumerate() {
            let (sql, args) = shared_filter(i);
            *slot = self.conn.query_row(
                &format!("SELECT count(*) FROM messages WHERE chat = ?1 AND revoked = 0 AND {sql}"),
                params![chat, args.0, args.1],
                |r| r.get(0),
            )?;
        }
        Ok(out)
    }

    /// Ids of a shared media category (see `shared_counts`), newest first.
    pub fn shared_media(&self, chat: &str, category: usize, offset: i64, limit: i64) -> Result<Vec<String>> {
        let (sql, args) = shared_filter(category.min(3));
        let mut stmt = self.conn.prepare(&format!(
            "SELECT id FROM messages WHERE chat = ?1 AND revoked = 0 AND {sql}
             ORDER BY ts DESC, seq DESC LIMIT ?4 OFFSET ?5"
        ))?;
        let rows = stmt.query_map(params![chat, args.0, args.1, limit, offset], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Groups we are in that `jid` is in too (as last fetched).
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
        Ok(Self { conn })
    }

    /// Chat list order: pinned first, then most recent; with last-message preview.
    /// Recently seen stickers, newest first, one per distinct file:
    /// (chat, id, cache name). Scans at most `scan` sticker messages.
    /// WhatsApp's recent stickers: the ones we sent (from any of our
    /// devices), newest first, one per file, minus those taken off the list.
    pub fn recent_stickers(&self, limit: usize, scan: i64) -> Result<Vec<(String, String, String)>> {
        self.stickers_sent(true, limit, scan)
    }

    /// Stickers others sent us (newest first, one per file): to save.
    pub fn received_stickers(&self, limit: usize, scan: i64) -> Result<Vec<(String, String, String)>> {
        self.stickers_sent(false, limit, scan)
    }

    fn stickers_sent(&self, mine: bool, limit: usize, scan: i64) -> Result<Vec<(String, String, String)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT chat, id, raw, ts FROM messages
             WHERE kind = ?1 AND from_me = ?3 AND revoked = 0 AND raw IS NOT NULL
             ORDER BY ts DESC, seq DESC LIMIT ?2",
        )?;
        let rows = stmt.query_map(params![content::kind::STICKER, scan, mine], |r| {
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
            if mine && removed.get(&meta.cache_name).is_some_and(|until| ts <= *until) {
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
            "SELECT count(*), coalesce(sum(unread > 0), 0) FROM chats WHERE archived = 1",
            [],
            |r| Ok((r.get(0)?, r.get(1)?)),
        )?)
    }

    pub fn chat_list(&self, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT ch.id, ch.name, ch.kind, ch.last_ts, ch.unread, ch.pinned, ch.muted_until, ch.archived,
                    coalesce(ch.name, ct.full_name, nullif(bn.name, ''), ct.push_name),
                    -- A kept deletion shown covered stays covered here too.
                    CASE WHEN m.revoked = 2 AND (SELECT value FROM meta WHERE key = 'keep_revoked') = '2'
                         THEN NULL ELSE m.text END,
                    CASE WHEN m.revoked = 2 AND (SELECT value FROM meta WHERE key = 'keep_revoked') = '2'
                         THEN 10 ELSE m.kind END,
                    m.from_me, m.status,
                    coalesce(mc.full_name, mc.push_name),
                    d.text, ch.ephemeral, ch.marked_unread, lp.ts IS NOT NULL, coalesce(bn.verified, 0), ch.local_muted_until
             FROM chats ch
             LEFT JOIN local_pins lp ON lp.chat = ch.id
             LEFT JOIN business_names bn ON bn.jid = ch.id
             LEFT JOIN contacts ct ON ct.jid = ch.id
             LEFT JOIN drafts d ON d.chat = ch.id
             LEFT JOIN messages m ON m.seq = (
                SELECT seq FROM messages WHERE chat = ch.id ORDER BY ts DESC, seq DESC LIMIT 1)
             LEFT JOIN contacts mc ON mc.jid = m.sender
             WHERE ch.archived = ?1 AND ch.kind != 4 AND ch.id != 'status@broadcast'
             -- A fresh draft lifts its chat, as in Telegram.
             ORDER BY ch.pinned DESC, coalesce(lp.ts, 0) DESC, max(ch.last_ts, coalesce(d.updated, 0)) DESC LIMIT ?3 OFFSET ?2",
        )?;
        let rows = stmt
            .query_map(params![archived, offset, limit], |r| {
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
                })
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

    /// Who reacted to a message: (sender, emoji, is it us), newest first.
    pub fn reactors(&self, chat: &str, id: &str) -> Result<Vec<(String, String, bool)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT sender, emoji, sender IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))
             FROM reactions WHERE chat = ?1 AND msg_id = ?2 AND emoji != '' ORDER BY ts DESC",
        )?;
        let rows = stmt.query_map(params![chat, id], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Ids of the chat's photos and videos, oldest first (the media
    /// viewer's gallery; later the shared-media tab).
    pub fn chat_media_ids(&self, chat: &str) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT id FROM messages WHERE chat = ?1 AND kind IN (?2, ?3) AND raw IS NOT NULL
             ORDER BY ts, seq",
        )?;
        let rows = stmt.query_map(params![chat, content::kind::IMAGE, content::kind::VIDEO], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// The chat's unsent text and the message it answers.
    pub fn draft(&self, chat: &str) -> Result<Option<(String, Option<String>)>> {
        Ok(self
            .conn
            .query_row("SELECT text, reply_to FROM drafts WHERE chat = ?1", [chat], |r| Ok((r.get(0)?, r.get(1)?)))
            .optional()?)
    }

    pub fn chat_title(&self, chat: &str) -> Result<Option<String>> {
        // A privacy id (LID) names the same person as their phone number.
        if let Some(lid) = chat.strip_suffix("@lid") {
            let pn: Option<String> = self
                .conn
                .query_row("SELECT pn FROM lids WHERE lid = ?1", [lid], |r| r.get(0))
                .optional()?;
            if let Some(pn) = pn {
                return self.chat_title(&format!("{pn}@s.whatsapp.net"));
            }
        }
        Ok(self
            .conn
            .query_row(
                // A contact without a chat (yet) still has a name.
                "SELECT coalesce(
                     (SELECT name FROM chats WHERE id = ?1),
                     (SELECT full_name FROM contacts WHERE jid = ?1 AND full_name != ''),
                     (SELECT name FROM business_names WHERE jid = ?1 AND name != ''),
                     (SELECT push_name FROM contacts WHERE jid = ?1))",
                [chat],
                |r| r.get(0),
            )
            .optional()?
            .flatten())
    }

    /// People to start a chat with: address-book names first, then names
    /// they chose; phone-number accounts only. Sorted by name.
    /// People to start a chat with: our saved contacts (the phone's
    /// address book), by name. Only before the phone synced them: everyone
    /// we know a name for.
    pub fn contacts(&self) -> Result<Vec<(String, String)>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT jid, full_name FROM contacts
             WHERE jid LIKE '%@s.whatsapp.net' AND full_name IS NOT NULL AND full_name != ''
             ORDER BY full_name COLLATE NOCASE",
        )?;
        let saved: Vec<(String, String)> =
            stmt.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?;
        if !saved.is_empty() {
            return Ok(saved);
        }
        let mut stmt = self.conn.prepare_cached(
            "SELECT jid, coalesce(nullif(full_name, ''), push_name) AS name FROM contacts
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
                "SELECT coalesce(full_name, push_name) FROM contacts WHERE jid = ?1",
                [jid],
                |r| r.get(0),
            )
            .optional()?
            .flatten())
    }

    /// Up to `limit` messages strictly older than `anchor` (or the newest if
    /// `None`), returned oldest-first.
    pub fn messages_before(&self, chat: &str, anchor: Option<Anchor>, limit: i64) -> Result<Vec<MessageRow>> {
        let (ts, seq) = anchor.map_or((i64::MAX, i64::MAX), |a| (a.ts, a.seq));
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND (m.ts, m.seq) < (?2, ?3)
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?4"
        ))?;
        let mut rows: Vec<MessageRow> = stmt
            .query_map(params![chat, ts, seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
        rows.reverse();
        self.fill_reactions(&mut rows)?;
        Ok(rows)
    }

    /// Up to `limit` messages strictly newer than `anchor`, oldest-first.
    pub fn messages_after(&self, chat: &str, anchor: Anchor, limit: i64) -> Result<Vec<MessageRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} {MESSAGE_FROM}
             WHERE m.chat = ?1 AND (m.ts, m.seq) > (?2, ?3)
             ORDER BY m.ts ASC, m.seq ASC LIMIT ?4"
        ))?;
        let mut rows: Vec<MessageRow> = stmt
            .query_map(params![chat, anchor.ts, anchor.seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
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
             WHERE m.chat = ?1 AND m.id = ?2"
        ))?;
        let mut out = Vec::with_capacity(ids.len());
        for id in ids {
            if let Some(row) = stmt.query_row(params![chat, id], message_row).optional()? {
                out.push(row);
            }
        }
        self.fill_reactions(&mut out)?;
        Ok(out)
    }

    /// Reactions per message, grouped by emoji (most used first).
    fn fill_reactions(&self, rows: &mut [MessageRow]) -> Result<()> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT emoji, count(*),
                    max(sender IN (SELECT value FROM meta WHERE key IN ('me_pn', 'me_lid'))), min(ts)
             FROM reactions WHERE chat = ?1 AND msg_id = ?2 AND emoji <> ''
             GROUP BY emoji ORDER BY count(*) DESC, min(ts) ASC",
        )?;
        for row in rows.iter_mut() {
            row.reactions = stmt
                .query_map(params![row.chat, row.id], |r| {
                    Ok(ReactionCount { emoji: r.get(0)?, count: r.get(1)?, mine: r.get(2)? })
                })?
                .collect::<rusqlite::Result<_>>()?;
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
            "SELECT m.chat, coalesce(ch.name, cc.full_name, cc.push_name), m.id, m.seq, m.ts,
                    m.from_me, m.sender, coalesce(c.full_name, c.push_name), m.text
             FROM messages_fts f
             JOIN messages m ON m.seq = f.rowid
             LEFT JOIN contacts c ON c.jid = m.sender
             LEFT JOIN chats ch ON ch.id = m.chat
             LEFT JOIN contacts cc ON cc.jid = m.chat
             WHERE messages_fts MATCH ?1 AND m.revoked = 0 AND (?3 = '' OR m.chat = ?3)
               AND m.chat != 'status@broadcast'
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?2",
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

    /// The chat's pinned messages still in force, newest pin first.
    pub fn pins(&self, chat: &str, now: i64) -> Result<Vec<String>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT p.id FROM pins p JOIN messages m ON m.chat = p.chat AND m.id = p.id
             WHERE p.chat = ?1 AND p.expires_at > ?2 AND m.revoked = 0 ORDER BY p.pinned_at DESC",
        )?;
        let rows = stmt.query_map(params![chat, now], |r| r.get(0))?;
        Ok(rows.collect::<rusqlite::Result<_>>()?)
    }

    /// Starred messages across chats, newest first (shaped like search hits).
    pub fn starred_messages(&self, limit: i64) -> Result<Vec<SearchHit>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT m.chat, coalesce(ch.name, cc.full_name, cc.push_name), m.id, m.seq, m.ts,
                    m.from_me, m.sender, coalesce(c.full_name, c.push_name), coalesce(m.text, '')
             FROM messages m
             LEFT JOIN contacts c ON c.jid = m.sender
             LEFT JOIN chats ch ON ch.id = m.chat
             LEFT JOIN contacts cc ON cc.jid = m.chat
             WHERE m.starred = 1 AND m.revoked = 0
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?1",
        )?;
        let rows = stmt
            .query_map(params![limit], |r| {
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

    /// Checks the archive's invariants. Counts only, so it is safe to log.
    /// Full scans: run it off the UI thread.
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
            chat_ts_behind: count(
                "SELECT count(*) FROM chats c
                 WHERE c.last_ts < (SELECT max(ts) FROM messages WHERE chat = c.id)",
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
            b.merge_lid("123", "456")?;
            Ok(())
        }).unwrap();
        let reader = Reader::open(&dir.path().join("archive.db"), &key(1)).unwrap();
        let chats = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(chats.len(), 1);
        assert_eq!(chats[0].chat.id, pn);
        assert!(chats[0].verified);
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
        assert_eq!(reader.chat_media_ids("c").unwrap(), vec!["early".to_owned(), "late".to_owned()]);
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
        assert_eq!(reader.shared_media("c", 2, 0, 10).unwrap(), vec!["l".to_string()]);
        assert_eq!(reader.common_groups("c").unwrap(), vec!["g@g.us".to_string()]);
    }

    #[test]
    fn recent_stickers_are_ours_minus_removed() {
        let (_dir, path, mut store) = open_tmp(34);
        use whatsapp_rust::waproto::buffa::Message as _;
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
        use whatsapp_rust::waproto::buffa::Message as _;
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
                assert!(b.set_draft("a", "half typed", Some("1"), 300)?);
                assert!(!b.set_draft("a", "half typed", Some("1"), 301)?, "same draft is not a change");
                Ok(())
            })
            .unwrap();
        let reader = Reader::open(&path, &key(24)).unwrap();
        assert_eq!(reader.draft("a").unwrap(), Some(("half typed".to_owned(), Some("1".to_owned()))));
        let list = reader.chat_list(false, 0, 10).unwrap();
        assert_eq!(list[0].chat.id, "a", "a draft newer than the last message lifts the chat");
        assert_eq!(list[0].draft.as_deref(), Some("half typed"));
        store.batch(|b| b.set_draft("a", "  ", None, 400).map(|_| ())).unwrap();
        assert_eq!(reader.draft("a").unwrap(), None);
        assert_eq!(reader.chat_list(false, 0, 10).unwrap()[0].chat.id, "b");
    }

    #[test]
    fn disappearing_messages_expire() {
        let (_d, path, mut store) = open_tmp(23);
        store
            .batch(|b| {
                b.ensure_chat("c", chat_kind::USER)?;
                assert!(b.set_ephemeral("c", 86_400)?);
                assert!(!b.set_ephemeral("c", 86_400)?, "unchanged timer is not a change");
                b.upsert_message(&msg("c", "old", 10, "gone soon"))?;
                b.upsert_message(&msg("c", "new", 20, "stays"))?;
                b.upsert_message(&msg("c", "plain", 5, "not disappearing"))?;
                b.set_expiry("c", "old", 100)?;
                b.set_expiry("c", "new", 200)?;
                Ok(())
            })
            .unwrap();
        assert_eq!(store.chat_ephemeral("c").unwrap(), 86_400);
        let expired = store.batch(|b| b.purge_expired(150)).unwrap();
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
                 ALTER TABLE messages DROP COLUMN played;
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
                vec![ReactionCount { emoji: "😂".into(), count: 1, mine: false }],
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

}
