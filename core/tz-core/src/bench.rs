// SPDX-License-Identifier: GPL-3.0-or-later
//! ZF1 baseline benchmarks. All `#[ignore]`; synthetic data only (made-up
//! ids and text). Run one with:
//!
//! cargo test --release -p tz-core --lib <name> -- --ignored --nocapture
//!
//! Sizes come from env vars (`WHATAGRAM_BENCH_*`), like ZapFast's benches.
//! Compiled as a child of `account` so the real `Worker` path is measured:
//! inbox `save_messages` (its own connection, `synchronous = FULL`,
//! `secure_delete = ON`, SQLCipher) → `drain_inbox` → projection.
//!
//! `synthetic_history` is adapted from ZapFast v0.22.0; see its notice.

use super::*;
use crate::store::counters::Snapshot;
use std::io::Write as _;
use whatsapp_rust::types::events::InboundMessage;
use whatsapp_rust::types::message::{MessageInfo, MessageSource};
use whatsapp_rust::HistorySyncKey;

fn env_usize(name: &str, default: usize) -> usize {
    std::env::var(name).ok().and_then(|v| v.parse().ok()).unwrap_or(default)
}

struct NullSink;
impl EventSink for NullSink {
    fn emit(&self, _: u32, _: Event) {}
}

/// An offline worker over a fresh keyed archive, as the worker tests build it.
fn fixture(dir: &Path) -> Result<(tokio::runtime::Runtime, Worker, Inbox)> {
    let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build()?;
    let dirs = AccountDirs { root: dir.into() };
    let key = StoreKey::from_bytes([61; 32]);
    let store = Store::open(&dirs.archive_db(), &key)?;
    let inbox = Inbox::open(&dirs.archive_db(), &key, || {})?;
    let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
    let config = AccountConfig { id: 1, dirs, device_name: "bench".into(), offline: true };
    let worker = Worker::new(config, store, runtime.handle().clone(), Arc::new(NullSink), mpsc::channel().0, media);
    Ok((runtime, worker, inbox))
}

/// Drains the inbox completely the way the worker does (32 records per call).
fn drain_all(worker: &mut Worker) -> Result<usize> {
    let mut calls = 0;
    while worker.store.inbox_pending()? {
        worker.drain_inbox();
        calls += 1;
        ensure_progress(calls)?;
    }
    Ok(calls)
}

fn ensure_progress(calls: usize) -> Result<()> {
    if calls > 1_000_000 { bail!("inbox drain is not advancing"); }
    Ok(())
}

fn archive_bytes(dir: &Path) -> u64 {
    ["archive.db", "archive.db-wal"].iter()
        .filter_map(|f| std::fs::metadata(dir.join(f)).ok()).map(|m| m.len()).sum()
}

/// Bytes this process has written, where the OS reports it.
fn written_bytes() -> Option<u64> {
    let io = std::fs::read_to_string("/proc/self/io").ok()?;
    io.lines().find_map(|l| l.strip_prefix("write_bytes: ")).and_then(|v| v.trim().parse().ok())
}

fn bench_row(prompt: &str, metric: &str, value: String) {
    // Paste-ready BENCH.md row; the commit column is filled by whoever records it.
    println!("| {prompt} | <commit> | {metric} | {value} |");
}

pub(super) fn chat_id(c: usize, groups_every: usize) -> String {
    if c % groups_every == 0 { format!("1203630{c:08}@g.us") } else { format!("1555{c:08}@s.whatsapp.net") }
}

pub(super) fn inbound(chat: &str, n: usize, ts: i64, image: bool) -> InboundMessage {
    let group = chat.ends_with("@g.us");
    let sender = if group { format!("1666{:08}@s.whatsapp.net", n % 31) } else { chat.to_string() };
    let info = MessageInfo {
        source: MessageSource {
            chat: chat.parse().unwrap(), sender: sender.parse().unwrap(), is_group: group, ..Default::default()
        },
        id: format!("BENCH{n:08}").into(),
        push_name: format!("Synthetic {}", n % 97).into(),
        timestamp: whatsapp_rust::wacore::time::from_secs(ts).unwrap(),
        ..Default::default()
    };
    let mut message = wa::Message::default();
    if image {
        let mut media = wa::message::ImageMessage::default();
        media.mimetype = Some("image/jpeg".into());
        media.caption = Some(format!("synthetic caption {n}"));
        media.media_key = Some(vec![(n % 251) as u8; 32]);
        media.file_sha256 = Some(vec![(n % 241) as u8; 32]);
        media.file_enc_sha256 = Some(vec![(n % 239) as u8; 32]);
        media.file_length = Some(120_000);
        media.direct_path = Some(format!("/v/t62.7118-24/bench-{n}.enc"));
        media.width = Some(1280);
        media.height = Some(960);
        media.jpeg_thumbnail = Some(vec![0xff; 600]);
        message.image_message = Some(media).into();
    } else {
        message.conversation = Some(format!("synthetic message {n}: a line of ordinary chat text of ordinary length"));
    }
    InboundMessage::builder().info(Arc::new(info)).message(Arc::new(message)).build()
}

/// Catch-up: N live messages through the durable inbox and the projection.
/// WHATAGRAM_BENCH_MESSAGES (2000), _CHATS (50), _BATCH (200 per hook call,
/// the library's offline batch size, as ZapFast's catch_up_bench notes),
/// _ARCHIVED (0 older rows stored first).
#[test]
#[ignore]
fn catch_up_bench() -> Result<()> {
    let messages = env_usize("WHATAGRAM_BENCH_MESSAGES", 2_000);
    let chats = env_usize("WHATAGRAM_BENCH_CHATS", 50).max(1);
    let per_hook = env_usize("WHATAGRAM_BENCH_BATCH", 200).max(1);
    let archived = env_usize("WHATAGRAM_BENCH_ARCHIVED", 0);
    let dir = tempfile::tempdir()?;
    let (_runtime, mut worker, inbox) = fixture(dir.path())?;
    let now = now_secs();

    if archived > 0 {
        let t = Instant::now();
        let text = "an older archived synthetic message of ordinary length";
        for start in (0..archived).step_by(10_000) {
            worker.store.batch(|b| {
                for i in start..(start + 10_000).min(archived) {
                    let chat = chat_id(i % chats, 3);
                    b.ensure_chat(&chat, if chat.ends_with("@g.us") { chat_kind::GROUP } else { 0 })?;
                    b.upsert_message(&NewMessage {
                        chat: &chat, id: &format!("OLD{i:09}"), sender: "15559999999@s.whatsapp.net",
                        ts: now - 86_400 * 30 + i as i64 / 100, text: Some(text), status: 3, ..Default::default()
                    })?;
                }
                Ok(())
            })?;
        }
        println!("archived {archived} older rows in {:?}", t.elapsed());
    }

    let batch: Vec<InboundMessage> = (0..messages)
        .map(|n| inbound(&chat_id(n % chats, 3), n, now - (messages - n) as i64, n % 20 == 19))
        .collect();
    let inbox_stats = inbox.count_statements();
    let before = worker.store.counters();
    let started = Instant::now();
    let mut hook_commits = 0;
    let mut saved = Duration::ZERO;
    let mut drained = Duration::ZERO;
    // The protocol runtime hands the inbox one batch at a time and the
    // worker drains between them, as during a real offline catch-up.
    for chunk in batch.chunks(per_hook) {
        let t = Instant::now();
        inbox.save_messages(chunk, now)?;
        saved += t.elapsed();
        hook_commits += 1;
        let t = Instant::now();
        drain_all(&mut worker)?;
        drained += t.elapsed();
    }
    let wall = started.elapsed();
    let projection = worker.store.counters() - before;
    let inbox_statements = inbox_stats.snapshot().statements;
    let rate = messages as f64 / wall.as_secs_f64();
    println!("catch_up_bench: {messages} msgs, {chats} chats (1/3 groups, 1/20 images), {per_hook} per hook, {archived} archived");
    println!("  wall {wall:?} ({rate:.0} msgs/s); inbox save {saved:?}, drain+projection {drained:?}");
    println!("  inbox: {hook_commits} commits, {inbox_statements} statements");
    println!("  archive: {} commits, {} statements ({:.1} statements/msg)",
        projection.commits, projection.statements, projection.statements as f64 / messages as f64);
    assert_eq!(worker.store.inbox_pending()?, false);
    bench_row("ZF1", "catch_up msgs/s (2k msgs, 50 chats)", format!("{rate:.0}"));
    bench_row("ZF1", "catch_up wall", format!("{:.0} ms", wall.as_secs_f64() * 1e3));
    bench_row("ZF1", "catch_up archive commits", projection.commits.to_string());
    bench_row("ZF1", "catch_up archive statements", projection.statements.to_string());
    bench_row("ZF1", "catch_up inbox commits / statements", format!("{hook_commits} / {inbox_statements}"));
    Ok(())
}

// --- synthetic history -------------------------------------------------
//
// Adapted from ZapFast v0.22.0 src/backend/worker/write_batching.rs
// (MIT, (c) 2026 Carmine Paolino): the chat weighting (a few busy chats,
// most quiet), a quarter groups with 25 members, newest-first message
// order, and receipts on our own group messages. Rewritten to build the
// wire `HistorySync` the inbox stores instead of ZapFast's parsed model.
//
// MIT License
// Copyright (c) 2026 Carmine Paolino
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to
// the following conditions: The above copyright notice and this permission
// notice shall be included in all copies or substantial portions of the
// Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
// EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
// NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
// DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
// USE OR OTHER DEALINGS IN THE SOFTWARE.

fn history_entry(chat: &str, n: usize, ts: u64, participant: Option<String>, from_me: bool, recipients: &[String])
    -> wa::HistorySyncMsg {
    let mut message = wa::Message::default();
    message.conversation = Some(format!("synthetic message {n}: a line of ordinary chat text of ordinary length"));
    let mut info = wa::WebMessageInfo::default();
    let mut key = wa::MessageKey::default();
    key.remote_jid = Some(chat.into());
    key.from_me = Some(from_me);
    key.id = Some(format!("M{n}"));
    key.participant = participant;
    info.key = Some(key).into();
    info.message = Some(message).into();
    info.message_timestamp = Some(ts);
    if !from_me {
        info.push_name = Some(format!("Person {}", n % 97));
    }
    info.status = Some(if from_me { wa::web_message_info::Status::READ } else { wa::web_message_info::Status::DELIVERY_ACK });
    info.user_receipt = recipients.iter().map(|r| {
        let mut receipt = wa::UserReceipt::default();
        receipt.user_jid = r.clone();
        receipt.receipt_timestamp = Some(ts as i64 + 2);
        receipt.read_timestamp = Some(ts as i64 + 60);
        receipt
    }).collect();
    let mut record = wa::HistorySyncMsg::default();
    record.msg_order_id = Some(n as u64);
    record.message = Some(info).into();
    record
}

/// Compressed history chunks: `chats` chats holding `messages` messages,
/// `per_chunk` chats per chunk. Returns (zlib chunks, messages generated).
fn synthetic_history(chats: usize, messages: usize, per_chunk: usize, now: u64) -> Result<(Vec<Vec<u8>>, usize)> {
    use flate2::{Compression, write::ZlibEncoder};
    use whatsapp_rust::waproto::protobuf::Message as _;
    let weights: Vec<usize> = (0..chats).map(|i| 1 + 40 / (1 + i % 50)).collect();
    let total: usize = weights.iter().sum();
    let mut n = 0;
    let mut conversations = Vec::new();
    for (i, weight) in weights.iter().enumerate() {
        let group = i % 4 == 0;
        let id = if group { format!("1203630{i:08}@g.us") } else { format!("4915{i:08}@s.whatsapp.net") };
        let members: Vec<String> = (0..if group { 25 } else { 0 }).map(|m| format!("4917{i:04}{m:04}@s.whatsapp.net")).collect();
        let count = (messages * weight / total).max(1);
        let mut conversation = wa::Conversation::default();
        conversation.id = id.clone();
        conversation.name = Some(format!("Chat {i}"));
        conversation.messages = (0..count).map(|k| {
            n += 1;
            let from_me = k % 3 == 0;
            let participant = (group && !from_me).then(|| members[k % members.len()].clone());
            let recipients: &[String] = if group && from_me { &members } else { &[] };
            history_entry(&id, n, now - 86_400 + n as u64, participant, from_me, recipients)
        }).collect();
        conversation.messages.reverse();
        conversation.conversation_timestamp = Some(now - 86_400 + n as u64);
        conversations.push(conversation);
    }
    let mut chunks = Vec::new();
    let mut iter = conversations.into_iter().peekable();
    while iter.peek().is_some() {
        let mut history = wa::HistorySync::default();
        history.sync_type = wa::history_sync::HistorySyncType::INITIAL_BOOTSTRAP;
        history.conversations = iter.by_ref().take(per_chunk).collect();
        let mut encoder = ZlibEncoder::new(Vec::new(), Compression::fast());
        encoder.write_all(&history.encode_to_vec())?;
        chunks.push(encoder.finish()?);
    }
    Ok((chunks, n))
}

/// History projection. WHATAGRAM_BENCH_HISTORY_CHATS (400),
/// _HISTORY_MESSAGES (20000), _HISTORY_PER_CHUNK (50 chats).
#[test]
#[ignore]
fn history_write_bench() -> Result<()> {
    let chats = env_usize("WHATAGRAM_BENCH_HISTORY_CHATS", 400).max(1);
    let messages = env_usize("WHATAGRAM_BENCH_HISTORY_MESSAGES", 20_000);
    let per_chunk = env_usize("WHATAGRAM_BENCH_HISTORY_PER_CHUNK", 50).max(1);
    let dir = tempfile::tempdir()?;
    let (_runtime, mut worker, inbox) = fixture(dir.path())?;
    let now = now_secs();
    let (chunks, generated) = synthetic_history(chats, messages, per_chunk, now as u64)?;
    let compressed: usize = chunks.iter().map(Vec::len).sum();
    for (i, chunk) in chunks.iter().enumerate() {
        let key = HistorySyncKey::new(
            "1@s.whatsapp.net", "1@s.whatsapp.net", format!("chunk{i}"));
        inbox.save_history(&key, chunk, None, now)?;
    }
    let size_before = archive_bytes(dir.path());
    let io_before = written_bytes();
    let before = worker.store.counters();
    let started = Instant::now();
    drain_all(&mut worker)?;
    let wall = started.elapsed();
    let projection = worker.store.counters() - before;
    let stored = worker.store.message_rows()?;
    let rate = stored as f64 / wall.as_secs_f64();
    let io = io_before.zip(written_bytes()).map(|(a, b)| format!("{:.1} MB", (b - a) as f64 / 1e6))
        .unwrap_or_else(|| "n/a (no /proc/self/io)".into());
    println!("history_write_bench: {generated} msgs in {chats} chats, {} chunks ({:.1} MB compressed)",
        chunks.len(), compressed as f64 / 1e6);
    println!("  wall {wall:?}; {stored} rows ({rate:.0} rows/s)");
    println!("  archive: {} commits, {} statements; file growth {:.1} MB; process writes {io}",
        projection.commits, projection.statements,
        (archive_bytes(dir.path()) as f64 - size_before as f64) / 1e6);
    bench_row("ZF1", "history rows/s (20k msgs, 400 chats)", format!("{rate:.0}"));
    bench_row("ZF1", "history commits / statements", format!("{} / {}", projection.commits, projection.statements));
    bench_row("ZF1", "history bytes written", io);
    Ok(())
}

/// Media cache: put_from_file and get at 1/5/50 MB, and staging + encrypt
/// against a plain write of the same bytes (input to ZF6's D7).
/// WHATAGRAM_BENCH_MEDIA_MB ("1,5,50").
#[test]
#[ignore]
fn media_cache_bench() -> Result<()> {
    let sizes: Vec<usize> = std::env::var("WHATAGRAM_BENCH_MEDIA_MB").ok()
        .map(|v| v.split(',').filter_map(|s| s.trim().parse().ok()).collect())
        .unwrap_or_else(|| vec![1, 5, 50]);
    let dir = tempfile::tempdir()?;
    let cache = MediaCache::new(dir.path().join("media"), &StoreKey::from_bytes([62; 32]));
    let mb_s = |mb: usize, d: Duration| mb as f64 / d.as_secs_f64();
    for mb in sizes {
        let bytes: Vec<u8> = (0..mb * 1_000_000).map(|i| (i * 31 % 251) as u8).collect();
        // Plaintext write alone (what an unencrypted cache would cost).
        let plain = dir.path().join(format!("plain-{mb}"));
        let t = Instant::now();
        { let mut f = std::fs::File::create(&plain)?; f.write_all(&bytes)?; f.sync_all()?; }
        let plain_write = t.elapsed();
        // Today's path: plaintext staged to a temp file, then encrypted in.
        let staged = dir.path().join(format!("staged-{mb}"));
        let t = Instant::now();
        { let mut f = std::fs::File::create(&staged)?; f.write_all(&bytes)?; f.sync_all()?; }
        let stage = t.elapsed();
        let name = format!("{mb:064x}");
        let t = Instant::now();
        cache.put_from_file(&name, &staged)?;
        let put = t.elapsed();
        let t = Instant::now();
        let back = cache.get(&name)?.unwrap();
        let get = t.elapsed();
        assert_eq!(back.len(), bytes.len());
        // ZF6: the encrypting writer, fed in 64 KiB pieces like the SDK.
        let direct_name = format!("{:064x}", mb + 1_000_000);
        let t = Instant::now();
        {
            let mut writer = cache.writer(&direct_name, bytes.len() as u64)?;
            for piece in bytes.chunks(64 * 1024) {
                writer.write_all(piece)?;
            }
            writer.commit()?;
        }
        let direct = t.elapsed();
        assert_eq!(cache.get(&direct_name)?.unwrap().len(), bytes.len());
        println!("media_cache_bench {mb} MB: encrypting writer {direct:?} ({:.0} MB/s)", mb_s(mb, direct));
        bench_row("ZF6", &format!("media {mb} MB direct encrypt"), format!("{:.1} ms", direct.as_secs_f64() * 1e3));
        println!("media_cache_bench {mb} MB: plain write {plain_write:?} ({:.0} MB/s); stage {stage:?} + put_from_file {put:?} = {:?} ({:.0} MB/s); get {get:?} ({:.0} MB/s)",
            mb_s(mb, plain_write), stage + put, mb_s(mb, stage + put), mb_s(mb, get));
        bench_row("ZF1", &format!("media {mb} MB plain write"), format!("{:.1} ms", plain_write.as_secs_f64() * 1e3));
        bench_row("ZF1", &format!("media {mb} MB stage+encrypt"), format!("{:.1} ms", (stage + put).as_secs_f64() * 1e3));
        bench_row("ZF1", &format!("media {mb} MB get"), format!("{:.1} ms", get.as_secs_f64() * 1e3));
    }
    Ok(())
}

/// Open plus first chat-list page on a large archive (examples/store_bench.rs
/// layout: one 200k chat and 300 chats of 1k). WHATAGRAM_BENCH_ROWS (500000).
#[test]
#[ignore]
fn archive_open_bench() -> Result<()> {
    let rows = env_usize("WHATAGRAM_BENCH_ROWS", 500_000) as i64;
    let big = rows * 2 / 5;
    let small_chats = 300i64;
    let small = ((rows - big) / small_chats).max(1);
    let dir = tempfile::tempdir()?;
    let path = dir.path().join("archive.db");
    let key = StoreKey::from_bytes([63; 32]);
    let text = "A typical message body of moderate length, around eighty characters or so. ";
    let t = Instant::now();
    {
        let mut store = Store::open(&path, &key)?;
        store.batch(|b| {
            b.ensure_chat("big@s.whatsapp.net", 0)?;
            for c in 0..small_chats { b.ensure_chat(&format!("chat{c}@s.whatsapp.net"), 0)?; }
            Ok(())
        })?;
        for start in (0..big).step_by(10_000) {
            store.batch(|b| {
                for i in start..(start + 10_000).min(big) {
                    b.upsert_message(&NewMessage {
                        chat: "big@s.whatsapp.net", id: &format!("BIG{i:08}"), sender: "peer", from_me: i % 2 == 0,
                        ts: 1_600_000_000 + i * 7, text: Some(text), status: 3, raw: Some(&[0u8; 120]), ..Default::default()
                    })?;
                }
                Ok(())
            })?;
        }
        for c in 0..small_chats {
            let chat = format!("chat{c}@s.whatsapp.net");
            store.batch(|b| {
                for i in 0..small {
                    b.upsert_message(&NewMessage {
                        chat: &chat, id: &format!("S{c}-{i}"), sender: "peer",
                        ts: 1_600_000_000 + i * 31, text: Some(text), status: 3, raw: Some(&[0u8; 120]), ..Default::default()
                    })?;
                }
                Ok(())
            })?;
        }
    }
    println!("archive_open_bench: built {} rows in {:?} ({:.0} MB)", big + small * small_chats, t.elapsed(),
        archive_bytes(dir.path()) as f64 / 1e6);
    let t = Instant::now();
    let store = Store::open(&path, &key)?;
    let writer_open = t.elapsed();
    let t = Instant::now();
    let reader = Reader::open(&path, &key)?;
    let reader_open = t.elapsed();
    let t = Instant::now();
    let page = reader.chat_list(false, 0, 50)?;
    let first_page = t.elapsed();
    let t = Instant::now();
    let _ = reader.chat_list(false, 0, 50)?;
    let warm_page = t.elapsed();
    assert_eq!(page.len(), 50);
    drop(store);
    println!("  writer open {writer_open:?}; reader open {reader_open:?}; first chat_list(0,50) {first_page:?}; warm {warm_page:?}");
    bench_row("ZF1", "archive 500k writer open", format!("{:.1} ms", writer_open.as_secs_f64() * 1e3));
    bench_row("ZF1", "archive 500k reader open", format!("{:.1} ms", reader_open.as_secs_f64() * 1e3));
    bench_row("ZF1", "archive 500k first chat_list(0,50)", format!("{:.1} ms", first_page.as_secs_f64() * 1e3));
    Ok(())
}

/// The counters themselves: one commit per batch, statements counted.
#[test]
fn store_counters_count_commits_and_statements() -> Result<()> {
    let dir = tempfile::tempdir()?;
    let mut store = Store::open(&dir.path().join("archive.db"), &StoreKey::from_bytes([64; 32]))?;
    let before = store.counters();
    store.batch(|b| b.set_meta("bench_probe", "1"))?;
    let after = store.counters() - before;
    assert_eq!(after.commits, 1);
    assert!(after.statements >= 1);
    let _: Snapshot = after;
    Ok(())
}
