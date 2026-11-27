//! Encrypted local archive: chats and messages, paged for the UI.
//!
//! One writer connection is owned by the core's sync worker. The UI reads
//! through separate read-only connections (WAL mode lets them run while the
//! writer commits), so opening or scrolling a chat never waits for sync.
//!
//! Schema design notes (independent implementation; ZapFast's archive was used
//! as a reference for what WhatsApp data must be kept):
//! - `messages.raw` keeps the original protobuf, because media keys and
//!   anything not yet modelled live there and must survive app upgrades.
//! - Paging uses the keyset `(chat, ts, seq)`, never OFFSET, so the cost of
//!   loading a page does not depend on how deep in history it is.
// SPDX-License-Identifier: GPL-3.0-or-later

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

    fn pragma(&self) -> Zeroizing<String> {
        let mut hex = String::with_capacity(64);
        for b in self.0.iter() {
            hex.push_str(&format!("{b:02x}"));
        }
        Zeroizing::new(format!("PRAGMA key = \"x'{hex}'\";"))
    }
}

const SCHEMA_VERSION: i64 = 1;

const SCHEMA: &str = "
CREATE TABLE IF NOT EXISTS chats (
    id          TEXT PRIMARY KEY,
    name        TEXT,
    kind        INTEGER NOT NULL DEFAULT 0,   -- 0 user, 1 group, 2 broadcast, 3 newsletter
    last_ts     INTEGER NOT NULL DEFAULT 0,
    unread      INTEGER NOT NULL DEFAULT 0,
    pinned      INTEGER NOT NULL DEFAULT 0,   -- pin order, 0 = not pinned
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
    kind      INTEGER NOT NULL,               -- content kind for the UI
    text      TEXT,
    status    INTEGER NOT NULL DEFAULT 0,     -- pending/sent/delivered/read
    edited    INTEGER NOT NULL DEFAULT 0,
    raw       BLOB,                           -- original protobuf
    UNIQUE (chat, id)
);
CREATE INDEX IF NOT EXISTS messages_page ON messages(chat, ts, seq);
";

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

#[derive(Debug, Clone, PartialEq)]
pub struct MessageRow {
    pub seq: i64,
    pub chat: String,
    pub id: String,
    pub sender: String,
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
             PRAGMA synchronous = NORMAL;
             PRAGMA foreign_keys = ON;",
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
}

pub struct Batch<'a> {
    tx: &'a rusqlite::Transaction<'a>,
}

impl Batch<'_> {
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

    /// Inserts a message, or updates it in place if `(chat, id)` exists
    /// (history sync and live delivery can both deliver the same message).
    /// Returns its `seq`.
    pub fn upsert_message(&self, m: &NewMessage<'_>) -> Result<i64> {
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
        Ok(seq)
    }
}

/// Read-only view for the UI thread pool. Cheap to open; open several.
pub struct Reader {
    conn: Connection,
}

const MESSAGE_COLUMNS: &str = "seq, chat, id, sender, from_me, ts, kind, text, status, edited";

fn message_row(r: &rusqlite::Row<'_>) -> rusqlite::Result<MessageRow> {
    Ok(MessageRow {
        seq: r.get(0)?,
        chat: r.get(1)?,
        id: r.get(2)?,
        sender: r.get(3)?,
        from_me: r.get(4)?,
        ts: r.get(5)?,
        kind: r.get(6)?,
        text: r.get(7)?,
        status: r.get(8)?,
        edited: r.get(9)?,
    })
}

impl Reader {
    pub fn open(path: &Path, key: &StoreKey) -> Result<Self> {
        let flags = OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = open_keyed(path, key, flags)?;
        Ok(Self { conn })
    }

    /// Chat list order: pinned first, then most recent.
    pub fn chats(&self, archived: bool, offset: i64, limit: i64) -> Result<Vec<ChatRow>> {
        let mut stmt = self.conn.prepare_cached(
            "SELECT id, name, kind, last_ts, unread, pinned, muted_until, archived
             FROM chats WHERE archived = ?1
             ORDER BY pinned DESC, last_ts DESC LIMIT ?3 OFFSET ?2",
        )?;
        let rows = stmt
            .query_map(params![archived, offset, limit], |r| {
                Ok(ChatRow {
                    id: r.get(0)?,
                    name: r.get(1)?,
                    kind: r.get(2)?,
                    last_ts: r.get(3)?,
                    unread: r.get(4)?,
                    pinned: r.get(5)?,
                    muted_until: r.get(6)?,
                    archived: r.get(7)?,
                })
            })?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows)
    }

    /// Up to `limit` messages strictly older than `anchor` (or the newest if
    /// `None`), returned oldest-first.
    pub fn messages_before(&self, chat: &str, anchor: Option<Anchor>, limit: i64) -> Result<Vec<MessageRow>> {
        let (ts, seq) = anchor.map_or((i64::MAX, i64::MAX), |a| (a.ts, a.seq));
        let mut stmt = self.conn.prepare_cached(&format!(
            "SELECT {MESSAGE_COLUMNS} FROM messages
             WHERE chat = ?1 AND (ts, seq) < (?2, ?3)
             ORDER BY ts DESC, seq DESC LIMIT ?4"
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
            "SELECT {MESSAGE_COLUMNS} FROM messages
             WHERE chat = ?1 AND (ts, seq) > (?2, ?3)
             ORDER BY ts ASC, seq ASC LIMIT ?4"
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
        NewMessage { chat, id, sender: "s", from_me: false, ts, kind: 0, text: Some(text), status: 0, raw: None }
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
    fn upsert_is_idempotent_and_keeps_best_status() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let mut store = Store::open(&path, &key(3)).unwrap();
        let s1 = store
            .batch(|b| b.upsert_message(&NewMessage { status: 2, ..msg("c", "a", 1, "t") }))
            .unwrap();
        let s2 = store
            .batch(|b| b.upsert_message(&NewMessage { status: 1, ..msg("c", "a", 1, "t") }))
            .unwrap();
        assert_eq!(s1, s2);
        let reader = Reader::open(&path, &key(3)).unwrap();
        let rows = reader.messages_before("c", None, 10).unwrap();
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].status, 2);
    }
}
