//! The SDK's acknowledgement gates use a short, independently keyed archive
//! transaction. The account worker projects these records through the same
//! paths as event-only traffic and removes them once projection commits.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::io::Write;
use std::path::Path;
use std::sync::{Arc, Mutex};

use anyhow::{Context, Result, ensure};
use base64::Engine;
use flate2::{Compression, write::ZlibEncoder};
use rusqlite::{Connection, OpenFlags, OptionalExtension, Transaction, params};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use whatsapp_rust::types::events::InboundMessage;
use whatsapp_rust::wacore::{history_sync::HistorySyncStream, stanza::business::VerifiedName, types::message::{MessageInfo, MessageSource}};
use whatsapp_rust::wacore_binary::JidExt;
use whatsapp_rust::waproto::{protobuf::Message as _, codec, whatsapp as wa};
use whatsapp_rust::{Client, HistorySyncDurabilityHook, HistorySyncKey, HistorySyncMetadata, HookResult, InboundDurabilityHook};

use crate::privacy::{self, Retention};
use crate::store::{StoreKey, open_keyed};

pub(crate) const MAX_HISTORY_DECOMPRESSED: u64 = 512 * 1024 * 1024;
const MAX_HISTORY_COMPRESSED: usize = 64 * 1024 * 1024;
const MAX_BYTES: i64 = 192 * 1024 * 1024;
const MAX_RECORDS: i64 = 8192;

pub(crate) const MESSAGE: i64 = 0;
pub(crate) const HISTORY: i64 = 1;
pub(crate) const NOTIFICATION: i64 = 2;

pub(crate) struct Record {
    pub seq: i64,
    pub kind: i64,
    pub key: HistorySyncKey,
    pub payload: Vec<u8>,
    pub applied: i64,
    pub session_id: Option<String>,
}

#[derive(Serialize, Deserialize)]
struct MessageRecord {
    sent: bool,
    status: bool,
    timestamp: i64,
    expiration: i64,
    sender_alt: Option<String>,
    recipient_alt: Option<String>,
    push_name: String,
    verified: Option<VerifiedName>,
    verified_level: Option<String>,
    proto: String,
}

impl MessageRecord {
    fn capture(item: &InboundMessage, now: i64) -> Self {
        let info = &item.info;
        let status = info.is_status_stanza || info.source.chat.is_status_broadcast();
        let timestamp = info.timestamp.as_secs();
        let expiration = item.ephemeral_expiration.map(i64::from).unwrap_or_else(|| crate::content::expiration(&item.message));
        let expires = privacy::deadline(timestamp, if status { 86_400 } else { expiration }, None);
        let (proto, push_name, verified, verified_level) = match privacy::retention(&item.message, expires, now) {
            Retention::Expired => (String::new(), String::new(), None, None),
            Retention::PhoneOnly => (encode(&privacy::phone_placeholder()), String::new(), None, None),
            Retention::Message => (
                encode(&privacy::scrub_quote(&item.message)), info.push_name.to_string(),
                info.verified_name.as_deref().map(|v| VerifiedName {
                    name: v.name.clone(), issuer: v.issuer.clone(), serial: None, certificate: None,
                    verified_level: v.verified_level.clone(),
                }), info.verified_level.clone(),
            ),
        };
        Self {
            sent: info.source.is_from_me, status, timestamp, expiration, push_name, verified, verified_level, proto,
            sender_alt: info.source.sender_alt.as_ref().map(ToString::to_string),
            recipient_alt: info.source.recipient_alt.as_ref().map(ToString::to_string),
        }
    }
}

fn encode(message: &wa::Message) -> String {
    base64::engine::general_purpose::STANDARD.encode(message.encode_to_vec())
}

pub(crate) fn decode_message(record: &Record) -> Result<InboundMessage> {
    let stored: MessageRecord = serde_json::from_slice(&record.payload)?;
    let proto = base64::engine::general_purpose::STANDARD.decode(stored.proto)?;
    let message = wa::Message::decode_from_slice(&proto)?;
    let source = MessageSource {
        chat: record.key.chat.parse()?, sender: record.key.sender.parse()?, is_from_me: stored.sent,
        sender_alt: stored.sender_alt.as_deref().map(str::parse).transpose()?,
        recipient_alt: stored.recipient_alt.as_deref().map(str::parse).transpose()?,
        ..Default::default()
    };
    let info = MessageInfo {
        source, is_status_stanza: stored.status, id: record.key.id.as_str().into(),
        timestamp: whatsapp_rust::wacore::time::from_secs(stored.timestamp).context("invalid inbox timestamp")?,
        push_name: stored.push_name.into(), verified_name: stored.verified.map(Box::new), verified_level: stored.verified_level,
        ..Default::default()
    };
    Ok(InboundMessage::builder().info(Arc::new(info)).message(Arc::new(message))
        .maybe_ephemeral_expiration(u32::try_from(stored.expiration).ok()).build())
}

#[derive(Clone)]
pub(crate) struct Inbox {
    conn: Arc<Mutex<Connection>>,
    wake: Arc<dyn Fn() + Send + Sync>,
    empty: Arc<dyn Fn(EmptyHistory) + Send + Sync>,
}

/// A history notification without a file or inline data. It isn't a failed
/// download: it is the phone's whole answer, there is nothing (more) to send.
#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) struct EmptyHistory {
    pub(crate) session_id: Option<String>,
    /// `HistorySyncType`.
    pub(crate) sync_type: Option<i32>,
}

/// `None` when the notification leads to messages.
pub(crate) fn empty_history(notification: &[u8]) -> Result<Option<EmptyHistory>> {
    let parsed = codec::history_sync_notification_decode(notification)?;
    let present = |bytes: &Option<Vec<u8>>| bytes.as_ref().is_some_and(|b| !b.is_empty());
    let file = parsed.direct_path.as_ref().is_some_and(|path| !path.is_empty())
        && (present(&parsed.media_key) || present(&parsed.file_sha256));
    if file || parsed.initial_hist_bootstrap_inline_payload.is_some() {
        return Ok(None);
    }
    Ok(Some(EmptyHistory {
        session_id: parsed.peer_data_request_session_id.as_deref().map(str::to_owned),
        sync_type: parsed.sync_type.map(|kind| kind as i32),
    }))
}

impl Inbox {
    pub(crate) fn open(path: &Path, key: &StoreKey, wake: impl Fn() + Send + Sync + 'static) -> Result<Self> {
        let conn = open_keyed(path, key, OpenFlags::SQLITE_OPEN_READ_WRITE)?;
        conn.execute_batch("PRAGMA synchronous = FULL; PRAGMA secure_delete = ON; PRAGMA temp_store = MEMORY;")?;
        Ok(Self { conn: Arc::new(Mutex::new(conn)), wake: Arc::new(wake), empty: Arc::new(|_| {}) })
    }

    /// Hears about history answers that carry nothing.
    pub(crate) fn on_empty_history(mut self, f: impl Fn(EmptyHistory) + Send + Sync + 'static) -> Self {
        self.empty = Arc::new(f);
        self
    }

    /// Counts statements on the inbox connection (tests and benches only).
    #[cfg(any(test, feature = "bench"))]
    pub(crate) fn count_statements(&self) -> Arc<crate::store::counters::StoreStats> {
        let conn = self.conn.lock().unwrap();
        let stats = crate::store::counters::install(&conn);
        // The trace context must outlive the connection, which lives as long
        // as any Inbox clone; a bench-only leak of one small struct.
        std::mem::forget(stats.clone());
        stats
    }

    fn transaction<T>(&self, f: impl FnOnce(&Transaction<'_>) -> Result<T>) -> Result<T> {
        let mut conn = self.conn.lock().map_err(|_| anyhow::anyhow!("archive inbox writer stopped"))?;
        let tx = conn.transaction_with_behavior(rusqlite::TransactionBehavior::Immediate)?;
        let result = f(&tx)?;
        // Totals kept by triggers (store v40), not a scan of the inbox.
        let (count, bytes) = usage(&tx)?;
        ensure!(count <= MAX_RECORDS && bytes <= MAX_BYTES, "archive inbox capacity reached");
        tx.commit()?;
        Ok(result)
    }

    pub(crate) fn save_messages(&self, batch: &[InboundMessage], now: i64) -> Result<()> {
        let rows = batch.iter().map(|m| {
            let key = HistorySyncKey::new(m.info.source.chat.to_string(), m.info.source.sender.to_string(), m.info.id.to_string());
            let payload = serde_json::to_vec(&MessageRecord::capture(m, now))?;
            Ok((key, payload))
        }).collect::<Result<Vec<_>>>()?;
        self.transaction(|tx| {
            let mut statement = tx.prepare_cached("INSERT OR IGNORE INTO sync_inbox (kind, chat, sender, id, digest, payload)
                                                    VALUES (0, ?1, ?2, ?3, X'', ?4)")?;
            for (key, payload) in &rows {
                statement.execute(params![key.chat, key.sender, key.id, payload])?;
            }
            Ok(())
        })?;
        (self.wake)();
        Ok(())
    }

    fn save_notification(&self, key: &HistorySyncKey, payload: &[u8]) -> Result<()> {
        let digest = Sha256::digest(payload);
        self.transaction(|tx| {
            if history_digest(tx, key)?.is_none() {
                let existing = tx.query_row("SELECT digest FROM sync_inbox WHERE kind = 2 AND chat = ?1 AND sender = ?2 AND id = ?3",
                    params![key.chat, key.sender, key.id], |r| r.get::<_, Vec<u8>>(0)).optional()?;
                if let Some(existing) = existing {
                    ensure!(existing.as_slice() == digest.as_slice(), "history notification changed for a pending key");
                } else {
                    insert(tx, NOTIFICATION, key, digest.as_slice(), payload, None)?;
                }
            }
            Ok(())
        })
    }

    pub(crate) fn save_history(&self, key: &HistorySyncKey, compressed: &[u8], session_id: Option<&str>, now: i64) -> Result<()> {
        ensure!(compressed.len() <= MAX_HISTORY_COMPRESSED, "history chunk exceeds the archive limit");
        let digest = Sha256::digest(compressed);
        {
            let conn = self.conn.lock().map_err(|_| anyhow::anyhow!("archive inbox writer stopped"))?;
            if let Some(existing) = history_digest(&conn, key)? {
                ensure!(existing.as_slice() == digest.as_slice(), "history chunk changed for an existing key");
                return Ok(());
            }
        }
        let safe = sanitized_history(compressed, now)?;
        self.transaction(|tx| {
            if let Some(existing) = history_digest(tx, key)? {
                ensure!(existing.as_slice() == digest.as_slice(), "history chunk changed for an existing key");
            } else {
                insert(tx, HISTORY, key, digest.as_slice(), &safe, session_id)?;
            }
            tx.execute("DELETE FROM sync_inbox WHERE kind = 2 AND chat = ?1 AND sender = ?2 AND id = ?3",
                params![key.chat, key.sender, key.id])?;
            Ok(())
        })?;
        (self.wake)();
        Ok(())
    }
}

/// The inbox's record count and payload bytes, from `sync_inbox_usage`.
fn usage(conn: &Connection) -> Result<(i64, i64)> {
    Ok(conn.query_row("SELECT records, bytes FROM sync_inbox_usage WHERE id = 0", [], |r| Ok((r.get(0)?, r.get(1)?)))?)
}

fn history_digest(conn: &Connection, key: &HistorySyncKey) -> Result<Option<Vec<u8>>> {
    Ok(conn.query_row("SELECT digest FROM sync_history_done WHERE chat = ?1 AND sender = ?2 AND id = ?3
                       UNION ALL SELECT digest FROM sync_inbox WHERE kind = 1 AND chat = ?1 AND sender = ?2 AND id = ?3 LIMIT 1",
        params![key.chat, key.sender, key.id], |r| r.get(0)).optional()?)
}

fn insert(tx: &Transaction<'_>, kind: i64, key: &HistorySyncKey, digest: &[u8], payload: &[u8], session_id: Option<&str>) -> Result<()> {
    tx.execute("INSERT INTO sync_inbox (kind, chat, sender, id, digest, payload, session_id, retry_after)
                VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, CASE WHEN ?1 = 2 THEN unixepoch() + 90 ELSE 0 END)",
        params![kind, key.chat, key.sender, key.id, digest, payload, session_id])?;
    Ok(())
}

#[async_trait::async_trait]
impl InboundDurabilityHook for Inbox {
    async fn on_messages(&self, _client: Arc<Client>, batch: &[InboundMessage]) -> HookResult {
        let inbox = self.clone();
        let batch = batch.to_vec();
        tokio::task::spawn_blocking(move || inbox.save_messages(&batch, crate::account::now_secs())).await??;
        Ok(())
    }
}

#[async_trait::async_trait]
impl HistorySyncDurabilityHook for Inbox {
    async fn on_notification(&self, key: &HistorySyncKey, metadata: &HistorySyncMetadata<'_>, notification: &[u8]) -> HookResult {
        check_history_size(notification)?;
        let inbox = self.clone();
        let key = key.clone();
        let inline = metadata.inline_payload_len.is_some();
        let session_id = metadata.peer_data_request_session_id.map(str::to_owned);
        let notification = notification.to_vec();
        tokio::task::spawn_blocking(move || {
            if inline {
                let parsed = codec::history_sync_notification_decode(&notification)?;
                let bytes = parsed.initial_hist_bootstrap_inline_payload.context("missing inline history")?;
                inbox.save_history(&key, &bytes, session_id.as_deref(), crate::account::now_secs())
            } else if let Some(empty) = empty_history(&notification)? {
                (inbox.empty)(empty);
                Ok(())
            } else {
                inbox.save_notification(&key, &notification)
            }
        }).await??;
        Ok(())
    }

    async fn on_compressed_chunk(&self, key: &HistorySyncKey, metadata: &HistorySyncMetadata<'_>, compressed: &[u8]) -> HookResult {
        check_history_size(compressed)?;
        let inbox = self.clone();
        let key = key.clone();
        let session_id = metadata.peer_data_request_session_id.map(str::to_owned);
        let compressed = compressed.to_vec();
        tokio::task::spawn_blocking(move || inbox.save_history(&key, &compressed, session_id.as_deref(), crate::account::now_secs())).await??;
        Ok(())
    }
}

fn check_history_size(bytes: &[u8]) -> Result<()> {
    ensure!(bytes.len() <= MAX_HISTORY_COMPRESSED, "history payload exceeds the archive limit");
    Ok(())
}

fn sanitized_history(compressed: &[u8], now: i64) -> Result<Vec<u8>> {
    let mut stream = HistorySyncStream::new(compressed, MAX_HISTORY_DECOMPRESSED);
    let mut encoded = Vec::new();
    let mut output = ZlibEncoder::new(Vec::new(), Compression::fast());
    while let Some(mut conversation) = stream.next_conversation()? {
        for record in &mut conversation.messages {
            if let Some(info) = record.message.as_option_mut() {
                scrub_history_message(info, false, now);
            }
        }
        let mut piece = wa::HistorySync::default();
        piece.conversations.push(conversation);
        encoded.clear();
        codec::history_sync_encode_into(&piece, &mut encoded);
        output.write_all(&encoded)?;
        ensure!(output.get_ref().len() <= MAX_HISTORY_COMPRESSED, "filtered history exceeds the archive limit");
    }
    ensure!(stream.skipped_conversations() == 0, "history contains an invalid conversation");
    let remainder = stream.remainder()?;
    let mut projection = wa::HistorySync::default();
    projection.sync_type = remainder.sync_type;
    projection.progress = remainder.progress;
    projection.status_v3_messages = remainder.status_v3_messages;
    projection.pushnames = remainder.pushnames;
    projection.phone_number_to_lid_mappings = remainder.phone_number_to_lid_mappings;
    for info in &mut projection.status_v3_messages {
        scrub_history_message(info, true, now);
    }
    // Concatenation merges protobuf fields. The streamed records contain only
    // conversations and the required default sync type. The actual metadata is
    // written last so the original scalar fields take precedence.
    encoded.clear();
    codec::history_sync_encode_into(&projection, &mut encoded);
    output.write_all(&encoded)?;
    let bytes = output.finish()?;
    ensure!(bytes.len() <= MAX_HISTORY_COMPRESSED, "filtered history exceeds the archive limit");
    Ok(bytes)
}

fn scrub_history_message(info: &mut wa::WebMessageInfo, status: bool, now: i64) {
    let Some(message) = info.message.as_option() else { return };
    let expiry = privacy::history_deadline(info, message, status);
    match privacy::retention(message, expiry, now) {
        Retention::Message => {
            if let std::borrow::Cow::Owned(safe) = privacy::scrub_quote(message) {
                info.message = Some(safe).into();
                info.quoted_sticker_data = Default::default();
            }
        }
        retention => {
            let mut safe = wa::WebMessageInfo::default();
            safe.key = std::mem::take(&mut info.key);
            safe.participant = info.participant.take();
            safe.message_timestamp = info.message_timestamp;
            safe.ephemeral_start_timestamp = info.ephemeral_start_timestamp;
            safe.ephemeral_duration = info.ephemeral_duration.or_else(|| u32::try_from(crate::content::expiration(message)).ok());
            let message = if retention == Retention::PhoneOnly { privacy::phone_placeholder() } else { wa::Message::default() };
            safe.message = Some(message).into();
            *info = safe;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::Store;

    fn inbound(id: &str, timestamp: i64, message: wa::Message) -> InboundMessage {
        let info = MessageInfo {
            source: MessageSource {
                chat: "120@g.us".parse().unwrap(), sender: "1555001@s.whatsapp.net".parse().unwrap(),
                ..Default::default()
            },
            id: id.into(),
            timestamp: whatsapp_rust::wacore::time::from_secs(timestamp).unwrap(),
            ..Default::default()
        };
        InboundMessage::builder().info(Arc::new(info)).message(Arc::new(message)).build()
    }

    fn view_once() -> wa::Message {
        let mut media = wa::message::ImageMessage::default();
        media.caption = Some("synthetic-private-caption".into());
        media.media_key = Some(vec![77; 32]);
        media.view_once = Some(true);
        let mut message = wa::Message::default();
        message.image_message = Some(media).into();
        message
    }

    fn text() -> wa::Message {
        let mut message = wa::Message::default();
        message.conversation = Some("ordinary synthetic message".into());
        message
    }

    fn scanned(conn: &Connection) -> (i64, i64) {
        conn.query_row("SELECT count(*), coalesce(sum(length(payload)), 0) FROM sync_inbox", [],
            |r| Ok((r.get(0)?, r.get(1)?))).unwrap()
    }

    /// Inserts on the inbox connection, deletes on the archive connection
    /// (as `finish_inbound`/`finish_history` do), rejected inserts, and
    /// duplicates: the trigger-kept totals always equal a full scan.
    #[test]
    fn inbox_totals_stay_exact_across_both_connections() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let db = dir.path().join("archive.db");
        let key = StoreKey::from_bytes([94; 32]);
        let mut store = Store::open(&db, &key)?;
        let inbox = Inbox::open(&db, &key, || {})?;
        let now = crate::account::now_secs();
        let mut seed = 0x2545_f491_u64;
        let mut next = move || { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; seed };
        for round in 0..400 {
            match next() % 5 {
                0 | 1 => {
                    let n = 1 + (next() % 4) as usize;
                    let batch: Vec<_> = (0..n).map(|i| {
                        let mut message = wa::Message::default();
                        message.conversation = Some("x".repeat((next() % 300) as usize));
                        inbound(&format!("m{}", next() % 64 + i as u64), now, message)
                    }).collect();
                    inbox.save_messages(&batch, now)?; // duplicates are ignored
                }
                2 => {
                    let key = HistorySyncKey::new("1@s.whatsapp.net", "1@s.whatsapp.net", format!("n{}", next() % 16));
                    let _ = inbox.save_notification(&key, format!("ref {round}").as_bytes()); // a changed digest is refused
                }
                _ => {
                    let seqs: Vec<(i64, i64)> = store.test_conn().prepare("SELECT seq, kind FROM sync_inbox")?
                        .query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?;
                    if let Some(&(seq, kind)) = seqs.get((next() as usize) % seqs.len().max(1)) {
                        let fail = next() % 4 == 0;
                        let _ = store.batch(|b| {
                            if kind == MESSAGE { b.finish_inbound(seq)?; } else { b.conn().execute("DELETE FROM sync_inbox WHERE seq = ?1", [seq])?; }
                            if fail { anyhow::bail!("synthetic rollback"); }
                            Ok(())
                        });
                    }
                }
            }
            let conn = inbox.conn.lock().unwrap();
            assert_eq!(usage(&conn)?, scanned(&conn), "round {round}");
        }
        drop(inbox);
        drop(store);
        let store = Store::open(&db, &key)?;
        assert_eq!(usage(store.test_conn())?, scanned(store.test_conn()));
        Ok(())
    }

    #[test]
    fn failed_handoff_rolls_back_and_a_committed_batch_survives_restart() -> Result<()> {
        let dir = tempfile::tempdir()?;
        let db = dir.path().join("archive.db");
        let key = StoreKey::from_bytes([92; 32]);
        let mut store = Store::open(&db, &key)?;
        let inbox = Inbox::open(&db, &key, || {})?;
        let now = crate::account::now_secs();
        let batch = [inbound("first", now, text()), inbound("second", now, view_once())];
        inbox.conn.lock().unwrap().execute_batch("CREATE TEMP TRIGGER fail_second BEFORE INSERT ON sync_inbox
            WHEN NEW.id = 'second' BEGIN SELECT RAISE(ABORT, 'synthetic transaction failure'); END;")?;
        assert!(inbox.save_messages(&batch, now).is_err());
        assert!(!store.inbox_pending()?);
        inbox.conn.lock().unwrap().execute_batch("DROP TRIGGER fail_second;")?;
        inbox.save_messages(&batch, now)?;
        inbox.save_messages(&batch, now)?;
        drop(inbox);
        drop(store);

        store = Store::open(&db, &key)?;
        let first = store.inbox_next(false)?.unwrap();
        assert_eq!(first.key.id, "first");
        assert_eq!(decode_message(&first)?.message.conversation, text().conversation);
        assert!(store.batch(|b| {
            b.finish_inbound(first.seq)?;
            Err::<(), _>(anyhow::anyhow!("synthetic failure during projection commit"))
        }).is_err());
        assert_eq!(store.inbox_next(false)?.unwrap().key.id, "first");
        store.batch(|b| b.finish_inbound(first.seq))?;
        let second = store.inbox_next(false)?.unwrap();
        let message = decode_message(&second)?;
        assert!(privacy::phone_only(&message.message));
        assert!(!message.message.image_message.is_set());
        assert!(crate::media::downloadable(&message.message).is_none());
        store.batch(|b| b.finish_inbound(second.seq))?;
        assert!(!store.inbox_pending()?);
        Ok(())
    }

    #[test]
    fn offline_account_start_replays_messages_and_notifies_at_the_expiry_deadline() -> Result<()> {
        use crate::account::{Account, AccountConfig, Event, EventSink, account_dirs};

        struct Sink(std::sync::mpsc::Sender<Event>);
        impl EventSink for Sink {
            fn emit(&self, _: u32, event: Event) { let _ = self.0.send(event); }
        }

        let directory = tempfile::tempdir()?;
        let dirs = account_dirs(directory.path(), 1);
        std::fs::create_dir_all(&dirs.root)?;
        let key = StoreKey::from_bytes([97; 32]);
        let db = dirs.archive_db();
        let now = crate::account::now_secs();
        {
            let mut store = Store::open(&db, &key)?;
            let inbox = Inbox::open(&db, &key, || {})?;
            inbox.save_messages(&[inbound("recover", now, text())], now)?;
            store.batch(|b| {
                b.ensure_chat("120@g.us", crate::store::chat_kind::GROUP)?;
                b.upsert_message(&crate::store::NewMessage {
                    chat: "120@g.us", id: "timed", sender: "1555001@s.whatsapp.net", ts: now,
                    text: Some("expires at a known deadline"), ..Default::default()
                })?;
                b.set_expiry("120@g.us", "timed", now + 2)
            })?;
        }
        let runtime = tokio::runtime::Runtime::new()?;
        let (tx, rx) = std::sync::mpsc::channel();
        let account = Account::start(runtime.handle().clone(), AccountConfig {
            id: 1, dirs, device_name: "synthetic offline".into(), offline: true,
        }, key.clone_key(), Arc::new(Sink(tx)))?;
        let mut recovered = false;
        let mut expired = false;
        while !recovered || !expired {
            if let Event::MessagesChanged { ids, .. } = rx.recv_timeout(std::time::Duration::from_secs(4))? {
                recovered |= ids.iter().any(|id| id == "recover");
                expired |= ids.iter().any(|id| id == "timed");
            }
        }
        assert_eq!(account.reader()?.messages_by_id("120@g.us", &["recover".into()])?.len(), 1);
        assert!(account.reader()?.messages_by_id("120@g.us", &["timed".into()])?.is_empty());
        drop(account);
        assert!(!Store::open(&db, &key)?.inbox_pending()?);
        Ok(())
    }

    #[test]
    fn history_is_filtered_in_bounded_pieces_and_replay_is_idempotent() -> Result<()> {
        let now = crate::account::now_secs();
        let mut history = wa::HistorySync::default();
        history.sync_type = wa::history_sync::HistorySyncType::RECENT;
        history.progress = Some(42);
        for number in 0..96 {
            let mut conversation = wa::Conversation::default();
            conversation.id = format!("15550{number}@s.whatsapp.net");
            for index in 0..128 {
                let mut info = wa::WebMessageInfo::default();
                let mut key = wa::MessageKey::default();
                key.id = Some(index.to_string());
                info.key = Some(key).into();
                info.message_timestamp = Some(now as u64);
                if index == 1 {
                    info.ephemeral_start_timestamp = Some((now - 10) as u64);
                    info.ephemeral_duration = Some(1);
                }
                info.message = Some(if index <= 1 { view_once() } else { text() }).into();
                let mut record = wa::HistorySyncMsg::default();
                record.message = Some(info).into();
                conversation.messages.push(record);
            }
            history.conversations.push(conversation);
        }
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(&history.encode_to_vec())?;
        let bytes = encoder.finish()?;
        let dir = tempfile::tempdir()?;
        let db = dir.path().join("archive.db");
        let db_key = StoreKey::from_bytes([93; 32]);
        let mut store = Store::open(&db, &db_key)?;
        let inbox = Inbox::open(&db, &db_key, || {})?;
        let key = HistorySyncKey::new("1@s.whatsapp.net", "1@s.whatsapp.net", "chunk");
        inbox.save_notification(&key, b"synthetic remote reference")?;
        assert!(inbox.save_notification(&key, b"different reference").is_err());
        assert!(inbox.save_history(&key, b"corrupt history", None, now).is_err());
        inbox.save_history(&key, &bytes, Some("req-1"), now)?;
        let row = store.inbox_next(false)?.unwrap();
        assert_eq!(row.session_id.as_deref(), Some("req-1"));
        let mut stream = HistorySyncStream::new(&row.payload, MAX_HISTORY_DECOMPRESSED);
        let mut count = 0;
        while let Some(conversation) = stream.next_conversation()? {
            let private = conversation.messages[0].message.as_option().unwrap().message.as_option().unwrap();
            assert!(privacy::phone_only(private));
            assert!(!private.image_message.is_set());
            let expired = conversation.messages[1].message.as_option().unwrap().message.as_option().unwrap();
            assert_eq!(*expired, wa::Message::default());
            count += conversation.messages.len();
        }
        let remainder = stream.remainder()?;
        assert_eq!(remainder.progress, Some(42));
        assert_eq!(remainder.sync_type, wa::history_sync::HistorySyncType::RECENT);
        assert_eq!(count, 96 * 128);
        store.batch(|b| b.advance_history(row.seq, 8))?;
        drop(store);
        store = Store::open(&db, &db_key)?;
        assert_eq!(store.inbox_next(false)?.unwrap().applied, 8);
        store.batch(|b| b.finish_history(row.seq))?;
        assert!(store.history_captured(&bytes)?);
        inbox.save_history(&key, &bytes, Some("req-1"), now)?;
        assert!(!store.inbox_pending()?);
        Ok(())
    }
}
