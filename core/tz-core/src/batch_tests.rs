// SPDX-License-Identifier: GPL-3.0-or-later
//! ZF3: batched inbox projection and live event batches. Synthetic data only.
//!
//! `batched_drain_files_what_unbatched_filing_did` ports the idea of ZapFast
//! v0.22.0's `batched_history_files_what_unbatched_filing_did` (compare the
//! archive after batched and unbatched filing); no code is copied.

use super::*;
use super::bench::{chat_id, inbound};
use whatsapp_rust::types::events::{BatchOrigin, Event as ProtocolEvent, InboundMessage, MessageBatch};
use whatsapp_rust::types::message::MessageInfo;
use anyhow::ensure;

#[derive(Default)]
struct Log(Mutex<Vec<Event>>);
impl EventSink for Log {
    fn emit(&self, _: u32, event: Event) {
        self.0.lock().unwrap().push(event);
    }
}

impl Log {
    fn take(&self) -> Vec<Event> {
        std::mem::take(&mut *self.0.lock().unwrap())
    }
}

/// An offline worker and an inbox on its archive. `seed` keys the archive.
fn fixture(dir: &Path, seed: u8) -> Result<(tokio::runtime::Runtime, Worker, Inbox, Arc<Log>)> {
    let runtime = tokio::runtime::Builder::new_current_thread().enable_all().build()?;
    let dirs = AccountDirs { root: dir.into() };
    let key = StoreKey::from_bytes([seed; 32]);
    let store = Store::open(&dirs.archive_db(), &key)?;
    let inbox = Inbox::open(&dirs.archive_db(), &key, || {})?;
    let media = Arc::new(MediaCache::new(dirs.media_dir(), &key));
    let config = AccountConfig { id: 1, dirs, device_name: "batch".into(), offline: true };
    let log = Arc::new(Log::default());
    let worker = Worker::new(config, store, runtime.handle().clone(), log.clone(), mpsc::channel().0, media);
    Ok((runtime, worker, inbox, log))
}

fn reopen(dir: &Path, seed: u8) -> Result<Store> {
    Store::open(&AccountDirs { root: dir.into() }.archive_db(), &StoreKey::from_bytes([seed; 32]))
}

fn with_message(base: InboundMessage, id: &str, from_me: bool, message: wa::Message) -> InboundMessage {
    let mut info: MessageInfo = (*base.info).clone();
    info.id = id.into();
    info.source.is_from_me = from_me;
    InboundMessage::builder().info(Arc::new(info)).message(Arc::new(message)).build()
}

/// Texts and images across 1:1 and group chats, with reactions, edits and
/// revokes aimed at earlier messages, own messages, and an expired one.
fn synthetic(now: i64, count: usize) -> Vec<InboundMessage> {
    let mut out = Vec::new();
    for n in 0..count {
        let chat = chat_id(n % 17, 4);
        let ts = now - 3_600 + n as i64;
        let base = inbound(&chat, n, ts, n % 7 == 0);
        out.push(match n % 11 {
            3 if n >= 11 => {
                let mut reaction = wa::message::ReactionMessage::default();
                let mut key = wa::MessageKey::default();
                key.id = Some(format!("BENCH{:08}", n - 11));
                key.remote_jid = Some(chat.clone());
                reaction.key = Some(key).into();
                reaction.text = Some("👍".into());
                reaction.sender_timestamp_ms = Some(ts * 1000);
                let mut message = wa::Message::default();
                message.reaction_message = Some(reaction).into();
                with_message(base, &format!("REACT{n:08}"), false, message)
            }
            5 => with_message(base.clone(), &format!("OWN{n:08}"), true, (*base.message).clone()),
            8 if n >= 11 => {
                let mut protocol = wa::message::ProtocolMessage::default();
                let mut key = wa::MessageKey::default();
                key.id = Some(format!("BENCH{:08}", n - 11));
                protocol.key = Some(key).into();
                protocol.r#type = Some(wa::message::protocol_message::Type::Revoke.into());
                let mut message = wa::Message::default();
                message.protocol_message = Some(protocol).into();
                with_message(base, &format!("REVOKE{n:08}"), false, message)
            }
            9 => {
                // Already past its disappearing deadline when it arrives.
                let mut info: MessageInfo = (*base.info).clone();
                info.timestamp = whatsapp_rust::wacore::time::from_secs(now - 10 * 86_400).unwrap();
                InboundMessage::builder().info(Arc::new(info)).message(base.message.clone()).ephemeral_expiration(86_400).build()
            }
            _ => base,
        });
    }
    out
}

/// The worker's old filing: one transaction per record, no outer batch.
fn drain_unbatched(worker: &mut Worker) -> Result<()> {
    while let Some(record) = worker.store.inbox_next(false)? {
        ensure!(worker.project_inbox_message(&record, false), "unbatched projection failed");
    }
    Ok(())
}

fn drain_batched(worker: &mut Worker) -> Result<usize> {
    let mut calls = 0;
    while worker.store.inbox_pending()? {
        worker.drain_inbox();
        calls += 1;
        ensure!(calls < 10_000, "inbox drain is not advancing");
    }
    Ok(calls)
}

#[test]
fn batched_drain_files_what_unbatched_filing_did() -> Result<()> {
    let now = now_secs();
    let messages = synthetic(now, 650);
    let (plain_dir, batched_dir) = (tempfile::tempdir()?, tempfile::tempdir()?);

    let (_r1, mut plain, plain_inbox, _) = fixture(plain_dir.path(), 71)?;
    plain_inbox.save_messages(&messages, now)?;
    drain_unbatched(&mut plain)?;

    let (_r2, mut batched, batched_inbox, log) = fixture(batched_dir.path(), 71)?;
    batched_inbox.save_messages(&messages, now)?;
    let before = batched.store.counters().commits;
    let calls = drain_batched(&mut batched)?;
    let commits = batched.store.counters().commits - before;

    let (plain_dump, batched_dump) = (plain.store.test_dump()?, batched.store.test_dump()?);
    assert!(plain_dump.iter().any(|row| row.starts_with("messages:")));
    assert_eq!(plain_dump.len(), batched_dump.len());
    for (a, b) in plain_dump.iter().zip(&batched_dump) {
        assert_eq!(a, b);
    }
    // 650 records at ≤200 per transaction: 4 transactions, and nothing else
    // committed on its own.
    assert_eq!(commits, 4, "commits for 650 records over {calls} drains");

    // Each batch announced the chat list once and every chat once.
    let events = log.take();
    let chats_changed = events.iter().filter(|e| matches!(e, Event::ChatsChanged)).count();
    assert!(chats_changed <= 4, "{chats_changed} ChatsChanged");
    let messages_changed = events.iter().filter(|e| matches!(e, Event::MessagesChanged { .. })).count();
    assert!(messages_changed <= 4 * 17, "{messages_changed} MessagesChanged");
    Ok(())
}

/// A record that fails mid-batch (after it wrote) is undone alone: the rest
/// commit, it stays queued for a later retry, and nothing is announced for it.
#[test]
fn a_poison_record_stays_queued_and_the_rest_are_filed() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let (_r, mut worker, inbox, log) = fixture(dir.path(), 72)?;
    let poison_chat = "15550000777@s.whatsapp.net";
    let mut messages: Vec<_> = (0..20).map(|n| inbound(&chat_id(n % 3, 4), n, now - 60 + n as i64, false)).collect();
    messages.insert(10, inbound(poison_chat, 999, now - 30, false));
    inbox.save_messages(&messages, now)?;
    // Fails the poison record's message insert, after its chat row was written.
    worker.store.test_conn().execute_batch(
        "CREATE TEMP TRIGGER poison BEFORE INSERT ON messages WHEN NEW.id = 'BENCH00000999'
         BEGIN SELECT RAISE(ABORT, 'synthetic poison'); END;")?;
    worker.drain_inbox();

    assert_eq!(worker.store.message_rows()?, 20);
    assert!(!worker.store.chat_exists(poison_chat)?, "the poison record's chat write was rolled back");
    let left: Vec<(String, i64)> = worker.store.test_conn().prepare("SELECT id, attempts FROM sync_inbox")?
        .query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<_>>()?;
    assert_eq!(left, vec![("BENCH00000999".to_owned(), 1)]);
    assert!(log.take().iter().all(|e| !matches!(e, Event::MessagesChanged { chat, .. } | Event::Incoming { chat, .. } if chat == poison_chat)));

    // Retried once the cause is gone.
    worker.store.test_conn().execute_batch("DROP TRIGGER poison; UPDATE sync_inbox SET retry_after = 0;")?;
    worker.drain_inbox();
    assert_eq!(worker.store.message_rows()?, 21);
    assert!(!worker.store.inbox_pending()?);
    Ok(())
}

/// Crash before the batch commits: nothing lost, nothing counted twice, and
/// rows the batch didn't touch (deferred own reads) intact.
#[test]
fn a_crash_before_commit_loses_nothing_and_counts_nothing_twice() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let chat = "15550000888@s.whatsapp.net";
    let messages: Vec<_> = (0..30).map(|n| inbound(chat, n, now - 60 + n as i64, false)).collect();
    {
        let (_r, mut worker, inbox, log) = fixture(dir.path(), 73)?;
        worker.store.batch(|b| b.own_read_receipt("15550000999@s.whatsapp.net", "READ1", now))?;
        inbox.save_messages(&messages, now)?;
        assert!(worker.begin_batch());
        for _ in 0..12 {
            let record = worker.store.inbox_next(false)?.unwrap();
            assert!(worker.project_inbox_message(&record, true));
        }
        assert!(log.take().is_empty(), "nothing is announced before the commit");
        // The process dies here: the worker and its store go without committing.
        worker.held.borrow_mut().take();
    }
    let store = reopen(dir.path(), 73)?;
    assert_eq!(store.message_rows()?, 0);
    let queued: i64 = store.test_conn().query_row("SELECT count(*) FROM sync_inbox", [], |r| r.get(0))?;
    assert_eq!(queued, 30);
    let deferred: i64 = store.test_conn().query_row("SELECT count(*) FROM deferred_own_reads WHERE id = 'READ1'", [], |r| r.get(0))?;
    assert_eq!(deferred, 1);
    drop(store);

    let (_r, mut worker, _inbox, _log) = fixture(dir.path(), 73)?;
    drain_batched(&mut worker)?;
    assert_eq!(worker.store.message_rows()?, 30);
    let unread: i64 = worker.store.test_conn().query_row("SELECT unread FROM chats WHERE id = ?1", [chat], |r| r.get(0))?;
    assert_eq!(unread, 30);
    Ok(())
}

fn live(message: InboundMessage) -> Input {
    Input::Wa(Arc::new(ProtocolEvent::Messages(
        MessageBatch::builder().origin(BatchOrigin::Live).messages(Arc::from([message])).build())))
}

/// Queued live events share one transaction; the first command ends the
/// batch and comes back to be handled after the commit, and what follows it
/// waits its turn.
#[test]
fn a_live_batch_stops_at_a_command() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let (_r, mut worker, _inbox, log) = fixture(dir.path(), 74)?;
    let chat = "15550000555@s.whatsapp.net";
    let (tx, rx) = mpsc::channel();
    for n in 0..3 { tx.send(live(inbound(chat, n, now - 10 + n as i64, false)))?; }
    tx.send(Input::Cmd(Command::Shutdown))?;
    tx.send(live(inbound(chat, 3, now, false)))?;

    let Ok(Input::Wa(first)) = rx.recv() else { bail!("expected an event first") };
    let before = worker.store.counters().commits;
    let carried = worker.live_batch(first, &rx);
    assert!(matches!(carried, Some(Input::Cmd(Command::Shutdown))));
    assert_eq!(worker.store.counters().commits - before, 1);
    assert_eq!(worker.store.message_rows()?, 3);
    assert!(matches!(rx.try_recv(), Ok(Input::Wa(_))), "the event after the command is still queued");
    let changed: Vec<_> = log.take().into_iter().filter_map(|e| match e {
        Event::MessagesChanged { chat, ids } => Some((chat, ids.len())),
        _ => None,
    }).collect();
    assert_eq!(changed, vec![(chat.to_owned(), 3)], "one merged MessagesChanged after the commit");
    Ok(())
}

/// A batch whose commit fails announces nothing, and its records stay queued.
#[test]
fn a_failed_commit_announces_nothing() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let (_r, mut worker, inbox, log) = fixture(dir.path(), 75)?;
    inbox.save_messages(&(0..5).map(|n| inbound("15550000444@s.whatsapp.net", n, now, false)).collect::<Vec<_>>(), now)?;
    assert!(worker.begin_batch());
    while let Some(record) = worker.store.inbox_next(false)? {
        assert!(worker.project_inbox_message(&record, true));
    }
    // SQLite gives up the transaction (as after an I/O error) before the commit.
    worker.store.test_conn().execute_batch("ROLLBACK")?;
    worker.end_batch();
    assert!(log.take().is_empty());
    assert_eq!(worker.store.message_rows()?, 0);
    let queued: i64 = worker.store.test_conn().query_row("SELECT count(*) FROM sync_inbox", [], |r| r.get(0))?;
    assert_eq!(queued, 5);
    Ok(())
}

/// A photo of ours in the album `album`, or (no `id`) the album's header.
fn album_part(id: Option<&str>, album: &str) -> wa::Message {
    let mut message = wa::Message::default();
    let Some(id) = id else {
        message.album_message = wa::message::AlbumMessage::default().into();
        return message;
    };
    let mut image = wa::message::ImageMessage::default();
    image.mimetype = Some("image/jpeg".into());
    image.direct_path = Some(format!("/v/{id}.enc"));
    message.image_message = image.into();
    attach_album_association(&mut message, "15550000333@s.whatsapp.net", album);
    message
}

fn reaction_to(target: &str, emoji: &str, ms: i64) -> wa::Message {
    let mut reaction = wa::message::ReactionMessage::default();
    let mut key = wa::MessageKey::default();
    key.id = Some(target.into());
    key.from_me = Some(true);
    reaction.key = Some(key).into();
    reaction.text = Some(emoji.into());
    reaction.sender_timestamp_ms = Some(ms);
    let mut message = wa::Message::default();
    message.reaction_message = Some(reaction).into();
    message
}

/// Reacting to a group of photos names the album's header, which shows no
/// bubble: the first photo shows the reaction and is what the UI refreshes.
#[test]
fn a_reaction_to_an_album_refreshes_its_first_photo() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let (_r, mut worker, _inbox, log) = fixture(dir.path(), 76)?;
    let chat = "15550000333@s.whatsapp.net";
    let send = |worker: &mut Worker, n: usize, id: &str, from_me: bool, message: wa::Message| {
        worker.project_messages(&[with_message(inbound(chat, n, now - 60 + n as i64, false), id, from_me, message)], None)
    };
    send(&mut worker, 0, "ALBUM", true, album_part(None, "ALBUM"))?;
    for (n, id) in ["P1", "P2", "P3"].into_iter().enumerate() {
        send(&mut worker, n + 1, id, true, album_part(Some(id), "ALBUM"))?;
    }
    let refreshed = |log: &Log| -> Vec<String> {
        log.take().into_iter().filter_map(|e| match e {
            Event::MessagesChanged { ids, .. } => Some(ids),
            _ => None,
        }).flatten().collect()
    };
    let shown = |id: &str| -> Result<Vec<(String, i64, bool)>> {
        let reader = Reader::open(&AccountDirs { root: dir.path().into() }.archive_db(), &StoreKey::from_bytes([76; 32]))?;
        Ok(reader.messages_by_id(chat, &[id.to_owned()])?.remove(0).reactions.into_iter()
            .map(|r| (r.emoji, r.count, r.mine)).collect())
    };
    log.take();
    send(&mut worker, 5, "R1", false, reaction_to("ALBUM", "❤️", now * 1000))?;
    let events = log.take();
    let told: Vec<_> = events.iter().filter_map(|e| match e {
        Event::Reaction { id, sender, emoji, .. } => Some((id.as_str(), sender.as_str(), emoji.as_str())),
        _ => None,
    }).collect();
    assert_eq!(told, [("P1", chat, "❤️")], "it is to a message of ours: a notification");
    log.0.lock().unwrap().extend(events);
    assert_eq!(refreshed(&log), ["P1"]);
    assert_eq!(shown("P1")?, [("❤️".to_owned(), 1, false)]);
    // A reaction to one photo stays on that photo.
    send(&mut worker, 6, "R2", false, reaction_to("P2", "👍", now * 1000 + 1))?;
    assert_eq!(refreshed(&log), ["P2"]);
    // Taken back: no notification.
    send(&mut worker, 7, "R3", false, reaction_to("ALBUM", "", now * 1000 + 2))?;
    let events = log.take();
    assert!(!events.iter().any(|e| matches!(e, Event::Reaction { .. })));
    log.0.lock().unwrap().extend(events);
    assert_eq!(refreshed(&log), ["P1"]);
    assert!(shown("P1")?.is_empty());

    // Ours, given to the album on the phone: clicking it changes that one
    // instead of adding a second to the photo that shows it.
    let me = worker.me();
    worker.store.batch(|b| {
        b.set_meta("me_pn", &me)?;
        b.set_reaction(chat, "ALBUM", &me, "😂", now * 1000)
    })?;
    assert_eq!(shown("P1")?, [("😂".to_owned(), 1, true)]);
    log.take();
    worker.command(Command::React { chat: chat.into(), id: "P1".into(), emoji: String::new() })?;
    assert_eq!(refreshed(&log), ["P1"]);
    assert!(shown("P1")?.is_empty());
    let target: String = worker.store.test_conn().query_row("SELECT target FROM actions", [], |r| r.get(0))?;
    assert_eq!(target, "ALBUM");

    // A new one, from any of its photos, is to the group; one we gave to a
    // photo before is changed there.
    let targets = |worker: &Worker| -> Result<Vec<String>> {
        Ok(worker.store.test_conn().prepare("SELECT target FROM actions ORDER BY seq")?
            .query_map([], |r| r.get(0))?.collect::<rusqlite::Result<_>>()?)
    };
    worker.command(Command::React { chat: chat.into(), id: "P3".into(), emoji: "🎉".into() })?;
    assert_eq!(shown("P1")?, [("🎉".to_owned(), 1, true)]);
    worker.command(Command::React { chat: chat.into(), id: "P1".into(), emoji: String::new() })?;
    worker.store.batch(|b| b.set_reaction(chat, "P2", &me, "😮", now * 1000))?;
    worker.command(Command::React { chat: chat.into(), id: "P2".into(), emoji: "👏".into() })?;
    assert_eq!(targets(&worker)?.last().map(String::as_str), Some("P2"));
    assert!(targets(&worker)?.iter().rev().skip(1).all(|t| t == "ALBUM"));

    // Pinned and starred on the phone as one: taken back here the same way.
    worker.store.batch(|b| {
        b.set_pin(chat, "ALBUM", true, now, now + 86_400)?;
        b.apply_remote_star(chat, "ALBUM", true, 1).map(|_| ())
    })?;
    worker.command(Command::PinMessage { chat: chat.into(), id: "P1".into(), secs: 0 })?;
    assert_eq!(worker.store.pin(chat, "ALBUM")?, None);
    assert_eq!(targets(&worker)?.last().map(String::as_str), Some("ALBUM"));
    worker.command(Command::Star { chat: chat.into(), id: "P2".into(), starred: false })?;
    assert_eq!(&targets(&worker)?[targets(&worker)?.len() - 2..], ["ALBUM", "P2"]);
    assert!(!worker.store.synced_star(chat, "ALBUM")?);
    Ok(())
}

/// History sync carries an album's reactions on its header's record.
#[test]
fn history_keeps_the_reactions_of_an_albums_header() -> Result<()> {
    let now = now_secs();
    let dir = tempfile::tempdir()?;
    let (_r, mut worker, _inbox, _log) = fixture(dir.path(), 77)?;
    let chat = "15550000333@s.whatsapp.net";
    let record = |id: &str, n: u64, message: wa::Message, emoji: Option<&str>| {
        let mut info = wa::WebMessageInfo::default();
        let mut key = wa::MessageKey::default();
        key.id = Some(id.into());
        key.remote_jid = Some(chat.into());
        key.from_me = Some(true);
        info.key = Some(key).into();
        info.message_timestamp = Some(now as u64 - 60 + n);
        info.message = message.into();
        if let Some(emoji) = emoji {
            let mut reaction = wa::Reaction::default();
            let mut key = wa::MessageKey::default();
            key.from_me = Some(false);
            reaction.key = key.into();
            reaction.text = Some(emoji.into());
            reaction.sender_timestamp_ms = Some(now * 1000);
            info.reactions = vec![reaction];
        }
        let mut history = wa::HistorySyncMsg::default();
        history.message = Some(info).into();
        history
    };
    let mut conversation = wa::Conversation::default();
    conversation.id = chat.into();
    conversation.messages = vec![
        record("P2", 2, album_part(Some("P2"), "ALBUM"), None),
        record("P1", 1, album_part(Some("P1"), "ALBUM"), None),
        record("ALBUM", 0, album_part(None, "ALBUM"), Some("❤️")),
    ];
    worker.project_history_rows(&conversation, false, None, &mut Default::default(), &mut 0, &mut Default::default())?;
    let reader = Reader::open(&AccountDirs { root: dir.path().into() }.archive_db(), &StoreKey::from_bytes([77; 32]))?;
    let rows = reader.messages_by_id(chat, &["P1".into(), "P2".into()])?;
    let shown: Vec<_> = rows.iter().map(|m| m.reactions.iter().map(|r| r.emoji.as_str()).collect::<Vec<_>>()).collect();
    assert_eq!(shown, [vec!["❤️"], vec![]]);
    Ok(())
}

#[test]
fn held_events_merge_per_chat() {
    let merged = merge_held(vec![
        Held::Event(Event::ChatsChanged),
        Held::Event(Event::MessagesChanged { chat: "a".into(), ids: vec!["1".into()] }),
        Held::Event(Event::Incoming { chat: "a".into(), id: "1".into() }),
        Held::Event(Event::MessagesChanged { chat: "b".into(), ids: vec!["2".into()] }),
        Held::Event(Event::ChatsChanged),
        Held::Event(Event::MessagesChanged { chat: "a".into(), ids: vec!["3".into(), "1".into()] }),
        Held::Event(Event::MessagesChanged { chat: "b".into(), ids: vec![] }),
        Held::Event(Event::MessagesChanged { chat: "b".into(), ids: vec!["4".into()] }),
    ]);
    let shape: Vec<String> = merged.iter().map(|h| match h {
        Held::Event(Event::ChatsChanged) => "chats".to_owned(),
        Held::Event(Event::MessagesChanged { chat, ids }) => format!("{chat}:{}", ids.join(",")),
        Held::Event(Event::Incoming { id, .. }) => format!("incoming {id}"),
        _ => "other".to_owned(),
    }).collect();
    assert_eq!(shape, ["chats", "a:1,3", "incoming 1", "b:"]);
}
