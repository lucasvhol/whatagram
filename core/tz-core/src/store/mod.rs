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
//!   phone-number JID once the mapping is known (see `lids`).
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::HashMap;
use std::path::Path;

use anyhow::{Context, Result, bail};
use rusqlite::{Connection, OpenFlags, OptionalExtension, params};
use zeroize::Zeroizing;

/// 32-byte SQLCipher key. Passed as a raw key (`x'..'`), so no KDF runs on open.
pub struct StoreKey(Zeroizing<[u8; 32]>);

impl StoreKey {
    pub fn from_bytes(bytes: [u8; 32]) -> Self {
        Self(Zeroizing::new(bytes))
    }

    pub fn clone_key(&self) -> Self {
        Self(Zeroizing::new(*self.0))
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

const SCHEMA_VERSION: i64 = 1;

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
    archived    INTEGER NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS chats_order ON chats(archived, pinned DESC, last_ts DESC);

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
    UNIQUE (chat, id)
);
CREATE INDEX IF NOT EXISTS messages_page ON messages(chat, ts, seq);

CREATE TABLE IF NOT EXISTS contacts (
    jid        TEXT PRIMARY KEY,
    push_name  TEXT,
    full_name  TEXT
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
}

/// Delivery state of a message we sent. Only ever moves forward.
pub mod status {
    pub const NONE: i64 = 0; // incoming, or unknown
    pub const PENDING: i64 = 1; // queued locally, not acked by the server
    pub const SENT: i64 = 2; // server ack
    pub const DELIVERED: i64 = 3; // recipient device ack
    pub const READ: i64 = 4; // read receipt
    pub const FAILED: i64 = -1;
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
#[derive(Debug, Clone, PartialEq)]
pub struct ChatListRow {
    pub chat: ChatRow,
    /// Display name: chat name, else the contact's name, else None (UI shows the number).
    pub title: Option<String>,
    pub last_text: Option<String>,
    pub last_kind: i64,
    pub last_from_me: bool,
    pub last_status: i64,
    pub last_sender_name: Option<String>,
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
#[derive(Debug, Clone)]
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
        conn.execute_batch(SCHEMA)?;
        let version: i64 = conn.query_row("PRAGMA user_version", [], |r| r.get(0))?;
        if version == 0 {
            conn.execute_batch(&format!("PRAGMA user_version = {SCHEMA_VERSION};"))?;
        } else if version > SCHEMA_VERSION {
            bail!("archive schema {version} is newer than this build ({SCHEMA_VERSION})");
        }
        Ok(Self { conn })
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
        self.tx
            .prepare_cached(
                "INSERT INTO chats (id, name, kind, last_ts, unread, pinned, muted_until, archived)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
                 ON CONFLICT(id) DO UPDATE SET
                    name = coalesce(excluded.name, chats.name),
                    kind = excluded.kind,
                    last_ts = max(chats.last_ts, excluded.last_ts),
                    unread = excluded.unread,
                    pinned = excluded.pinned,
                    muted_until = excluded.muted_until,
                    archived = excluded.archived",
            )?
            .execute(params![
                chat.id,
                chat.name,
                chat.kind,
                chat.last_ts,
                chat.unread,
                chat.pinned,
                chat.muted_until,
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
    /// Returns `(seq, inserted)`.
    pub fn upsert_message(&self, m: &NewMessage<'_>) -> Result<(i64, bool)> {
        let existing: Option<i64> = self
            .tx
            .prepare_cached("SELECT seq FROM messages WHERE chat = ?1 AND id = ?2")?
            .query_row(params![m.chat, m.id], |r| r.get(0))
            .optional()?;
        let seq = self
            .tx
            .prepare_cached(
                "INSERT INTO messages (chat, id, sender, from_me, ts, kind, text, status, raw)
                 VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)
                 ON CONFLICT(chat, id) DO UPDATE SET
                    text = coalesce(excluded.text, messages.text),
                    status = max(messages.status, excluded.status),
                    raw = coalesce(excluded.raw, messages.raw)
                 RETURNING seq",
            )?
            .query_row(
                params![m.chat, m.id, m.sender, m.from_me, m.ts, m.kind, m.text, m.status, m.raw],
                |r| r.get(0),
            )?;
        self.tx
            .prepare_cached("UPDATE chats SET last_ts = max(last_ts, ?2) WHERE id = ?1")?
            .execute(params![m.chat, m.ts])?;
        Ok((seq, existing.is_none()))
    }

    /// Moves a message's delivery status forward (never backward). Returns
    /// whether a row changed.
    pub fn advance_status(&self, chat: &str, id: &str, new_status: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached(
                "UPDATE messages SET status = ?3
                 WHERE chat = ?1 AND id = ?2 AND from_me = 1 AND (status < ?3 OR ?3 = -1 AND status = 1)",
            )?
            .execute(params![chat, id, new_status])?;
        Ok(n > 0)
    }

    pub fn edit_message(&self, chat: &str, id: &str, text: &str) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET text = ?3, edited = 1 WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, text])?;
        Ok(n > 0)
    }

    pub fn revoke_message(&self, chat: &str, id: &str, revoked_kind: i64) -> Result<bool> {
        let n = self
            .tx
            .prepare_cached("UPDATE messages SET text = NULL, kind = ?3, raw = NULL WHERE chat = ?1 AND id = ?2")?
            .execute(params![chat, id, revoked_kind])?;
        Ok(n > 0)
    }
}

/// Read-only view for the UI. Cheap to open; open several.
pub struct Reader {
    conn: Connection,
}

const MESSAGE_COLUMNS: &str = "m.seq, m.chat, m.id, m.sender, coalesce(c.full_name, c.push_name), \
     m.from_me, m.ts, m.kind, m.text, m.status, m.edited";

fn message_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<MessageRow> {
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
    })
}

impl Reader {
    pub fn open(path: &Path, key: &StoreKey) -> Result<Self> {
        let flags = OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = open_keyed(path, key, flags)?;
        Ok(Self { conn })
    }

    /// Chat list order: pinned first, then most recent; with last-message preview.
    pub fn chat_list(&self, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatListRow>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT ch.id, ch.name, ch.kind, ch.last_ts, ch.unread, ch.pinned, ch.muted_until, ch.archived,
                    coalesce(ch.name, ct.full_name, ct.push_name),
                    m.text, m.kind, m.from_me, m.status,
                    coalesce(mc.full_name, mc.push_name)
             FROM chats ch
             LEFT JOIN contacts ct ON ct.jid = ch.id
             LEFT JOIN messages m ON m.seq = (
                SELECT seq FROM messages WHERE chat = ch.id ORDER BY ts DESC, seq DESC LIMIT 1)
             LEFT JOIN contacts mc ON mc.jid = m.sender
             WHERE ch.archived = ?1
             ORDER BY ch.pinned DESC, ch.last_ts DESC LIMIT ?3 OFFSET ?2",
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
                })
            })?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    pub fn chat_title(&self, chat: &str) -> Result<Option<String>> {
        Ok(self
            .conn
            .query_row(
                "SELECT coalesce(ch.name, ct.full_name, ct.push_name) FROM chats ch
                 LEFT JOIN contacts ct ON ct.jid = ch.id WHERE ch.id = ?1",
                [chat],
                |r| r.get(0),
            )
            .optional()?
            .flatten())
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
            "SELECT {MESSAGE_COLUMNS} FROM messages m LEFT JOIN contacts c ON c.jid = m.sender
             WHERE m.chat = ?1 AND (m.ts, m.seq) < (?2, ?3)
             ORDER BY m.ts DESC, m.seq DESC LIMIT ?4"
        ))?;
        let mut rows: Vec<MessageRow> = stmt
            .query_map(params![chat, ts, seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
        rows.reverse();
        Ok(rows)
    }

    /// Up to `limit` messages strictly newer than `anchor`, oldest-first.
    pub fn messages_after(&self, chat: &str, anchor: Anchor, limit: i64) -> Result<Vec<MessageRow>> {
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} FROM messages m LEFT JOIN contacts c ON c.jid = m.sender
             WHERE m.chat = ?1 AND (m.ts, m.seq) > (?2, ?3)
             ORDER BY m.ts ASC, m.seq ASC LIMIT ?4"
        ))?;
        let rows = stmt
            .query_map(params![chat, anchor.ts, anchor.seq, limit], message_row)?
            .collect::<rusqlite::Result<_>>()?;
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
            "SELECT {MESSAGE_COLUMNS} FROM messages m LEFT JOIN contacts c ON c.jid = m.sender
             WHERE m.chat = ?1 AND m.id = ?2"
        ))?;
        let mut out = Vec::with_capacity(ids.len());
        for id in ids {
            if let Some(row) = stmt.query_row(params![chat, id], message_row).optional()? {
                out.push(row);
            }
        }
        Ok(out)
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
        NewMessage { chat, id, sender: "s@s.whatsapp.net", from_me: false, ts, kind: 0, text: Some(text), status: 0, raw: None }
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
}
