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

use std::collections::{BTreeSet, HashMap, HashSet};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::time::{Duration, SystemTime};

use anyhow::{Context, Result, anyhow};
use whatsapp_rust::prelude::*;
use whatsapp_rust::wacore::history_sync::HistorySyncStream;
use whatsapp_rust::wacore::store::DevicePropsOverride;
use whatsapp_rust::waproto::whatsapp as wa;
use whatsapp_rust::wacore::types::presence::{ChatActivity, PresenceStatus, ReceiptType};
use whatsapp_rust::{MessageId, PresencePolicy, SendOptions, Server};

use crate::content::{self, Classified};
use crate::store::{self, NewMessage, Reader, Store, StoreKey, chat_kind, status};

const MAX_HISTORY_DECOMPRESSED: u64 = 512 * 1024 * 1024;
const OLDER_BATCH: i32 = 50;
/// History sync types (`HistorySync.HistorySyncType`) that answer a request
/// for older messages. They carry stale chat metadata (unread, pin, mute),
/// which must not overwrite what is stored.
const SYNC_ON_DEMAND: i32 = 6;
const SYNC_RECENT_ON_DEMAND: i32 = 9;
/// A failed send is retried this many times (on reconnect, or after a delay
/// while connected) before the message shows as failed.
const MAX_SEND_ATTEMPTS: u32 = 3;
/// The sleep/resume watchdog ticks this often; a longer wall-clock gap
/// between ticks means the process was suspended.
const WATCHDOG_TICK: Duration = Duration::from_secs(5);
const SUSPEND_GAP: Duration = Duration::from_secs(30);

/// Connection / linking state shown by the UI.
#[derive(Debug, Clone, PartialEq)]
pub enum LinkState {
    Starting,
    /// Not linked: show this QR payload.
    Qr(String),
    Connecting,
    Connected,
    Disconnected,
    LoggedOut,
    Failed(String),
}

/// What changed, for the UI to re-read.
#[derive(Debug, Clone, PartialEq)]
pub enum Event {
    Link(LinkState),
    /// The chat list (order, previews, unread counts) changed.
    ChatsChanged,
    /// Messages in `chat` were added or changed. Empty `ids` = reload the chat.
    MessagesChanged { chat: String, ids: Vec<String> },
    Typing { chat: String, sender: String, active: bool },
    /// A watched contact went online or offline. `last_seen` is a unix
    /// time, or 0 when hidden by their privacy settings or unknown.
    Presence { chat: String, online: bool, last_seen: i64 },
    /// Initial history sync progress, 0..=100.
    SyncProgress(u32),
    /// A non-fatal problem worth showing.
    Error(String),
}

#[derive(Debug, Clone)]
pub enum Command {
    SendText { chat: String, text: String },
    MarkRead { chat: String },
    SetComposing { chat: String, composing: bool },
    /// Ask the phone for messages older than the oldest stored one.
    LoadOlder { chat: String },
    /// The window gained or lost focus. While inactive we announce
    /// `unavailable`, so the phone keeps notifying the user (the server
    /// treats an available device as the one being read).
    SetActive(bool),
    /// Follow this chat's online/last-seen state (the open chat).
    WatchPresence { chat: String },
    Shutdown,
}

pub trait EventSink: Send + Sync + 'static {
    fn emit(&self, account: u32, event: Event);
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
}

pub struct AccountConfig {
    pub id: u32,
    pub dirs: AccountDirs,
    /// Shown in the phone's Linked Devices list.
    pub device_name: String,
    /// Do not connect (tests, demos, reading the archive without network).
    pub offline: bool,
}

enum Input {
    Cmd(Command),
    Wa(Arc<whatsapp_rust::types::events::Event>),
    SendDone { chat: String, id: String, error: Option<String> },
    BotReady(Result<(Arc<Client>, BotHandle), String>),
    /// Re-send whatever is in the outbox and not in flight.
    FlushOutbox,
    /// The process was suspended (sleep/hibernate): the socket is likely dead.
    Resumed,
}

/// Handle owned by the UI side.
pub struct Account {
    id: u32,
    tx: mpsc::Sender<Input>,
    archive: PathBuf,
    key: StoreKey,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Account {
    pub fn start(
        runtime: tokio::runtime::Handle,
        config: AccountConfig,
        key: StoreKey,
        sink: Arc<dyn EventSink>,
    ) -> Result<Self> {
        std::fs::create_dir_all(&config.dirs.root)
            .with_context(|| format!("create {}", config.dirs.root.display()))?;
        let archive = config.dirs.archive_db();
        // Open (and migrate) the archive before the UI opens readers on it.
        let store = Store::open(&archive, &key)?;
        spawn_integrity_check(archive.clone(), key.clone_key());
        let (tx, rx) = mpsc::channel();
        let id = config.id;
        let worker_tx = tx.clone();
        let thread = std::thread::Builder::new()
            .name(format!("tz-account-{id}"))
            .spawn(move || {
                let mut worker = Worker::new(config, store, runtime, sink, worker_tx);
                worker.run(rx);
            })?;
        Ok(Self { id, tx, archive, key, thread: Some(thread) })
    }

    pub fn id(&self) -> u32 {
        self.id
    }

    pub fn send(&self, command: Command) {
        let _ = self.tx.send(Input::Cmd(command));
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
    /// LID user → PN user.
    lids: HashMap<String, String>,
    me_pn: Option<String>,
    me_lid: Option<String>,
    /// Our sent message id → chat, until the server acks it.
    awaiting_ack: HashMap<String, String>,
    /// Message ids whose `send` call has not returned yet.
    in_flight: HashSet<String>,
    /// Failed send attempts per message id (this run only).
    attempts: HashMap<String, u32>,
    /// Chats read while offline: their receipts go out once connected.
    pending_reads: BTreeSet<String>,
    connected: bool,
    /// The window has focus (see `Command::SetActive`).
    active: bool,
    /// The chat whose presence is followed.
    watched: Option<String>,
    /// Set when the worker exits; background tasks poll it.
    stop: Arc<AtomicBool>,
}

fn now_secs() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

fn chat_kind_of(jid: &Jid) -> i64 {
    match jid.server {
        Server::Group => chat_kind::GROUP,
        Server::Broadcast => chat_kind::BROADCAST,
        Server::Newsletter => chat_kind::NEWSLETTER,
        _ => chat_kind::USER,
    }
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

impl Worker {
    fn new(
        config: AccountConfig,
        store: Store,
        runtime: tokio::runtime::Handle,
        sink: Arc<dyn EventSink>,
        tx: mpsc::Sender<Input>,
    ) -> Self {
        let lids = store.lid_map().unwrap_or_default();
        let me_pn = store.meta("me_pn").ok().flatten();
        let me_lid = store.meta("me_lid").ok().flatten();
        Self {
            config,
            store,
            runtime,
            sink,
            tx,
            client: None,
            bot: None,
            lids,
            me_pn,
            me_lid,
            awaiting_ack: HashMap::new(),
            in_flight: HashSet::new(),
            attempts: HashMap::new(),
            pending_reads: BTreeSet::new(),
            connected: false,
            active: false,
            watched: None,
            stop: Arc::new(AtomicBool::new(false)),
        }
    }

    fn emit(&self, event: Event) {
        self.sink.emit(self.config.id, event);
    }

    fn run(&mut self, rx: mpsc::Receiver<Input>) {
        self.emit(Event::Link(LinkState::Starting));
        if !self.config.offline {
            self.start_bot();
            self.start_watchdog();
        }
        while let Ok(input) = rx.recv() {
            match input {
                Input::Cmd(Command::Shutdown) => break,
                Input::Cmd(cmd) => {
                    if let Err(e) = self.command(cmd) {
                        log::warn!("command failed: {e:#}");
                        self.emit(Event::Error(format!("{e:#}")));
                    }
                }
                Input::Wa(event) => {
                    if let Err(e) = self.protocol_event(&event) {
                        log::warn!("event handling failed: {e:#}");
                    }
                }
                Input::SendDone { chat, id, error } => self.send_done(chat, id, error),
                Input::BotReady(Ok((client, bot))) => {
                    self.client = Some(client);
                    self.bot = Some(bot);
                }
                Input::BotReady(Err(e)) => self.emit(Event::Link(LinkState::Failed(e))),
                Input::FlushOutbox => {
                    if let Err(e) = self.flush_outbox() {
                        log::warn!("outbox flush failed: {e:#}");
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
        self.stop.store(true, Ordering::Release);
        if let Some(bot) = self.bot.take() {
            let _ = self.runtime.block_on(async {
                tokio::time::timeout(Duration::from_secs(3), bot.shutdown()).await
            });
        }
    }

    fn start_bot(&self) {
        let tx = self.tx.clone();
        let session = self.config.dirs.session_db();
        let device = self.config.device_name.clone();
        self.runtime.spawn(async move {
            let result = async {
                let path = session.to_str().ok_or_else(|| anyhow!("non-UTF-8 data path"))?.to_owned();
                let store = SqliteStore::open(&path).await.map_err(|e| anyhow!("open session store: {e}"))?;
                let events = tx.clone();
                let bot = Bot::builder()
                    .with_backend(store)
                    .with_device_props(
                        DevicePropsOverride::new()
                            .with_os(device)
                            .with_platform_type(wa::device_props::PlatformType::DESKTOP),
                    )
                    // We announce availability from window focus ourselves.
                    .with_presence_policy(PresencePolicy::Manual)
                    .on_event(move |event, _client| {
                        let _ = events.send(Input::Wa(event));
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

    /// Detects process suspension: a wall-clock gap between ticks far longer
    /// than the tick. Ends when the worker stops.
    fn start_watchdog(&self) {
        let tx = self.tx.clone();
        let stop = self.stop.clone();
        self.runtime.spawn(async move {
            let mut last = SystemTime::now();
            while !stop.load(Ordering::Acquire) {
                tokio::time::sleep(WATCHDOG_TICK).await;
                let now = SystemTime::now();
                let gap = now.duration_since(last).unwrap_or_default();
                last = now;
                if gap > SUSPEND_GAP && tx.send(Input::Resumed).is_err() {
                    break;
                }
            }
        });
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
        let merged = self.store.batch(|b| {
            b.set_lid(&l, &p)?;
            b.merge_lid(&l, &p)
        })?;
        self.lids.insert(l, p);
        if merged {
            self.emit(Event::ChatsChanged);
        }
        Ok(true)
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

    // ---- protocol events

    fn protocol_event(&mut self, event: &whatsapp_rust::types::events::Event) -> Result<()> {
        use whatsapp_rust::types::events::Event as E;
        match event {
            E::PairingQrCode(qr) => self.emit(Event::Link(LinkState::Qr(qr.code.clone()))),
            E::PairingQrCodesExhausted(_) => {
                // WhatsApp stops issuing codes on this connection; reconnect for fresh ones.
                if let Some(client) = self.client.clone() {
                    self.runtime.spawn(async move { client.reconnect_immediately().await });
                }
            }
            E::PairSuccess(pair) => {
                self.store.batch(|b| {
                    b.set_meta("me_pn", &pair.id.to_non_ad_string())?;
                    b.set_meta("me_lid", &pair.lid.to_non_ad_string())
                })?;
                self.me_pn = Some(pair.id.to_non_ad_string());
                self.me_lid = Some(pair.lid.to_non_ad_string());
                let (lid, pn) = (pair.lid.clone(), pair.id.clone());
                self.learn_pair(&lid, &pn)?;
                self.emit(Event::Link(LinkState::Connecting));
            }
            E::PairError(e) => self.emit(Event::Link(LinkState::Failed(format!("{e:?}")))),
            E::Connected(_) => {
                self.connected = true;
                self.remember_identity()?;
                self.emit(Event::Link(LinkState::Connected));
                // Manual presence policy: the server forgets our state per
                // connection, so restate it.
                self.announce_presence();
                if let Some(chat) = self.watched.clone() {
                    self.watch_presence(chat);
                }
                for chat in std::mem::take(&mut self.pending_reads) {
                    self.command(Command::MarkRead { chat })?;
                }
                self.flush_outbox()?;
            }
            E::Disconnected(_) => {
                self.connected = false;
                // Sends in flight will fail or never be acked; they stay in
                // the outbox and go out again on the next connection.
                self.awaiting_ack.clear();
                self.emit(Event::Link(LinkState::Disconnected));
            }
            E::LoggedOut(_) => {
                self.connected = false;
                self.emit(Event::Link(LinkState::LoggedOut));
            }
            E::StreamReplaced(_) => self.emit(Event::Link(LinkState::Failed(
                "Another session with this device's keys connected".into(),
            ))),
            E::TemporaryBan(b) => self.emit(Event::Link(LinkState::Failed(format!("Temporarily banned: {b:?}")))),
            E::ClientOutdated(_) => self.emit(Event::Link(LinkState::Failed("Client outdated".into()))),
            E::HistorySync(lazy) => self.history_sync(lazy)?,
            E::Messages(batch) => self.messages(batch)?,
            E::Receipt(r) => self.receipt(r)?,
            E::ServerAck(ack) => {
                if ack.class.as_deref().is_none_or(|c| c == "message") {
                    if let Some(chat) = self.awaiting_ack.remove(&ack.id) {
                        let st = if ack.error.is_some() { status::FAILED } else { status::SENT };
                        let id = ack.id.clone();
                        if self.store.batch(|b| b.advance_status(&chat, &id, st))? {
                            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
                            self.emit(Event::ChatsChanged);
                        }
                    }
                }
            }
            E::Presence(p) => {
                let chat = self.canonical(&p.from);
                let online = matches!(p.status, PresenceStatus::Available);
                let last_seen = p.last_seen.map(|t| t.as_secs()).unwrap_or(0);
                self.emit(Event::Presence { chat, online, last_seen });
            }
            E::ChatPresence(p) => {
                let chat = self.canonical(&p.source.chat);
                let sender = self.canonical(&p.source.sender);
                let active = matches!(p.state, ChatActivity::Typing | ChatActivity::RecordingAudio);
                self.emit(Event::Typing { chat, sender, active });
            }
            E::ContactUpdate(c) => {
                if let Some(name) = c.action.full_name.as_ref().filter(|n| !n.is_empty()) {
                    let jid = self.canonical(&c.jid);
                    self.store.batch(|b| b.set_full_name(&jid, name))?;
                    self.emit(Event::ChatsChanged);
                }
            }
            E::MarkChatAsReadUpdate(u) => {
                let chat = self.canonical(&u.jid);
                if u.action.read.unwrap_or(false) {
                    self.store.batch(|b| b.set_unread(&chat, 0))?;
                    self.emit(Event::ChatsChanged);
                }
            }
            _ => {}
        }
        Ok(())
    }

    fn history_sync(&mut self, lazy: &whatsapp_rust::types::events::LazyHistorySync) -> Result<()> {
        let started = std::time::Instant::now();
        let compressed = lazy.compressed_bytes().clone();
        let mut stream = HistorySyncStream::new(&compressed, MAX_HISTORY_DECOMPRESSED);
        let mut conversations = Vec::new();
        while let Some(c) = stream.next_conversation().map_err(|e| anyhow!("history parse: {e}"))? {
            conversations.push(c);
        }
        let rest = stream.remainder().map_err(|e| anyhow!("history parse: {e}"))?;
        // Mappings first, so conversations in this chunk land under canonical ids.
        let mappings: Vec<(String, String)> = rest
            .phone_number_to_lid_mappings
            .iter()
            .filter_map(|m| {
                let lid = m.lid_jid.as_ref()?.parse::<Jid>().ok()?;
                let pn = m.pn_jid.as_ref()?.parse::<Jid>().ok()?;
                Some((lid.user_base().to_owned(), pn.user_base().to_owned()))
            })
            .collect();
        let new_mappings: Vec<(String, String)> = mappings
            .into_iter()
            .filter(|(l, p)| self.lids.get(l) != Some(p))
            .collect();
        for (l, p) in &new_mappings {
            self.lids.insert(l.clone(), p.clone());
        }
        let on_demand = matches!(lazy.sync_type(), SYNC_ON_DEMAND | SYNC_RECENT_ON_DEMAND);
        let me = self.me();
        let mut touched = BTreeSet::new();
        let mut message_count = 0usize;
        // Evidence for how history sync carries edited messages: edits whose
        // record id equals their target, and edits that became stubs.
        let (mut edits, mut self_keyed, mut stubs) = (0usize, 0usize, 0usize);
        // Resolve ids before entering the transaction (canonical() borrows self).
        struct Row {
            chat: String,
            id: String,
            sender: String,
            from_me: bool,
            ts: i64,
            classified: Classified,
            status: i64,
            push_name: Option<String>,
            raw: Vec<u8>,
            is_group: bool,
        }
        let mut chats = Vec::new();
        let mut rows = Vec::new();
        for c in &conversations {
            let Ok(jid) = c.id.parse::<Jid>() else { continue };
            let chat = self.canonical(&jid);
            chats.push(store::ChatRow {
                id: chat.clone(),
                name: c.name.clone().filter(|n| !n.is_empty()),
                kind: chat_kind_of(&jid),
                last_ts: c.conversation_timestamp.or(c.last_msg_timestamp).unwrap_or(0) as i64,
                unread: c.unread_count.unwrap_or(0) as i64,
                pinned: c.pinned.unwrap_or(0) as i64,
                muted_until: c.mute_end_time.unwrap_or(0) as i64,
                archived: c.archived.unwrap_or(false),
            });
            for hm in &c.messages {
                let Some(info) = hm.message.as_option() else { continue };
                let Some(key) = info.key.as_option() else { continue };
                let Some(id) = key.id.clone() else { continue };
                let Some(message) = info.message.as_option() else { continue };
                let from_me = key.from_me.unwrap_or(false);
                let sender = if from_me {
                    me.clone()
                } else {
                    let raw = info.participant.as_ref().or(key.participant.as_ref()).unwrap_or(&c.id);
                    self.canonical_str(raw)
                };
                use whatsapp_rust::waproto::buffa::Message as _;
                rows.push(Row {
                    chat: chat.clone(),
                    id,
                    sender,
                    from_me,
                    ts: info.message_timestamp.unwrap_or(0) as i64,
                    classified: content::classify(message),
                    status: if from_me { history_status(info.status) } else { status::NONE },
                    push_name: info.push_name.clone().filter(|n| !n.is_empty() && !from_me),
                    raw: message.encode_to_vec(),
                    is_group: jid.server == Server::Group,
                });
            }
            touched.insert(chat);
        }
        let push_names: Vec<(String, String)> = rest
            .pushnames
            .iter()
            .filter_map(|p| Some((self.canonical_str(p.id.as_ref()?), p.pushname.clone()?)))
            .collect();
        let merged = self.store.batch(|b| {
            let mut merged = false;
            for (l, p) in &new_mappings {
                b.set_lid(l, p)?;
                merged |= b.merge_lid(l, p)?;
            }
            for chat in &chats {
                if on_demand {
                    // Only older messages are new here; the chat's state is not.
                    b.ensure_chat(&chat.id, chat.kind)?;
                } else {
                    b.upsert_chat(chat)?;
                }
            }
            for (jid, name) in &push_names {
                b.set_push_name(jid, name)?;
            }
            for r in &rows {
                if let Some(name) = &r.push_name {
                    b.set_push_name(&r.sender, name)?;
                }
                match &r.classified {
                    Classified::Show { kind, text } => {
                        b.upsert_message(&NewMessage {
                            chat: &r.chat,
                            id: &r.id,
                            sender: &r.sender,
                            from_me: r.from_me,
                            ts: r.ts,
                            kind: *kind,
                            text: text.as_deref(),
                            status: r.status,
                            raw: Some(&r.raw),
                        })?;
                        message_count += 1;
                    }
                    Classified::Edit { target_id, text } => {
                        edits += 1;
                        self_keyed += usize::from(r.id == *target_id);
                        let existed = b.message_exists(&r.chat, target_id)?;
                        b.edit_or_stub(&r.chat, target_id, &r.sender, r.from_me, text, r.ts, r.status)?;
                        stubs += usize::from(!existed);
                    }
                    Classified::Revoke { target_id } => {
                        b.revoke_message(&r.chat, target_id, &r.sender, r.is_group)?;
                    }
                    Classified::Ignore => {}
                }
            }
            Ok(merged)
        })?;
        if merged {
            log::info!("merged privacy-id chats into phone-number chats");
        }
        log::info!(
            "history sync type={} chunk={:?}: {} chats, {} messages, {} edits ({} self-keyed, {} stubs) in {:?}",
            lazy.sync_type(),
            lazy.chunk_order(),
            chats.len(),
            message_count,
            edits,
            self_keyed,
            stubs,
            started.elapsed()
        );
        if let Some(p) = lazy.progress() {
            self.emit(Event::SyncProgress(p.min(100)));
        }
        self.emit(Event::ChatsChanged);
        for chat in touched {
            self.emit(Event::MessagesChanged { chat, ids: Vec::new() });
        }
        Ok(())
    }

    fn messages(&mut self, batch: &whatsapp_rust::types::events::MessageBatch) -> Result<()> {
        let mut changed: HashMap<String, Vec<String>> = HashMap::new();
        for m in batch.messages.iter() {
            let src = &m.info.source;
            if let Some(alt) = &src.sender_alt {
                self.learn_pair(&src.sender, alt)?;
            }
            if let Some(alt) = &src.recipient_alt {
                self.learn_pair(&src.chat, alt)?;
            }
            if m.info.is_status_stanza || src.chat.server == Server::Broadcast && src.chat.user == "status" {
                continue; // Status updates are not chats.
            }
            let chat = self.canonical(&src.chat);
            let from_me = src.is_from_me;
            let sender = if from_me { self.me() } else { self.canonical(&src.sender) };
            let id = m.info.id.to_string();
            let ts = m.info.timestamp.as_secs();
            let kind = chat_kind_of(&src.chat);
            let push_name = (!from_me && !m.info.push_name.is_empty()).then(|| m.info.push_name.to_string());
            let classified = content::classify(&m.message);
            use whatsapp_rust::waproto::buffa::Message as _;
            let raw = m.message.encode_to_vec();
            let changed_id = self.store.batch(|b| {
                b.ensure_chat(&chat, kind)?;
                if let Some(name) = &push_name {
                    b.set_push_name(&sender, name)?;
                }
                Ok(match classified {
                    Classified::Show { kind, text } => {
                        let (_, inserted) = b.upsert_message(&NewMessage {
                            chat: &chat,
                            id: &id,
                            sender: &sender,
                            from_me,
                            ts,
                            kind,
                            text: text.as_deref(),
                            status: if from_me { status::SENT } else { status::NONE },
                            raw: Some(&raw),
                        })?;
                        if inserted && !from_me {
                            b.add_unread(&chat, 1)?;
                        }
                        Some(id.clone())
                    }
                    Classified::Edit { target_id, text } => {
                        b.edit_message(&chat, &target_id, &sender, &text, ts)?.then_some(target_id)
                    }
                    Classified::Revoke { target_id } => {
                        let any_author = kind == chat_kind::GROUP;
                        b.revoke_message(&chat, &target_id, &sender, any_author)?.then_some(target_id)
                    }
                    Classified::Ignore => None,
                })
            })?;
            if let Some(id) = changed_id {
                changed.entry(chat).or_default().push(id);
            }
        }
        if !changed.is_empty() {
            self.emit(Event::ChatsChanged);
            for (chat, ids) in changed {
                self.emit(Event::MessagesChanged { chat, ids });
            }
        }
        Ok(())
    }

    fn receipt(&mut self, r: &whatsapp_rust::types::events::Receipt) -> Result<()> {
        let chat = self.canonical(&r.source.chat);
        if r.source.is_from_me {
            // Our own other device read this chat.
            if matches!(r.r#type, ReceiptType::Read | ReceiptType::ReadSelf) {
                self.store.batch(|b| b.set_unread(&chat, 0))?;
                self.emit(Event::ChatsChanged);
            }
            return Ok(());
        }
        let st = match r.r#type {
            ReceiptType::Delivered => status::DELIVERED,
            ReceiptType::Read | ReceiptType::Played => status::READ,
            _ => return Ok(()),
        };
        let ids: Vec<String> = r.message_ids.iter().map(|id| id.to_string()).collect();
        let changed: Vec<String> = self.store.batch(|b| {
            let mut out = Vec::new();
            for id in &ids {
                if b.advance_status(&chat, id, st)? {
                    out.push(id.clone());
                }
            }
            Ok(out)
        })?;
        if !changed.is_empty() {
            self.emit(Event::MessagesChanged { chat, ids: changed });
            self.emit(Event::ChatsChanged);
        }
        Ok(())
    }

    // ---- commands

    fn command(&mut self, cmd: Command) -> Result<()> {
        match cmd {
            Command::SendText { chat, text } => {
                let text = text.trim().to_owned();
                if text.is_empty() {
                    return Ok(());
                }
                // Ids come from the protocol client; before it exists (the
                // first seconds after start) there is nothing to queue under.
                let client = self.client.clone().ok_or_else(|| anyhow!("still starting, try again"))?;
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let id = client.generate_message_id().to_string();
                let me = self.me();
                let mut message = wa::Message::default();
                message.conversation = Some(text.clone());
                use whatsapp_rust::waproto::buffa::Message as _;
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
                    })?;
                    b.set_unread(&chat, 0)
                })?;
                self.emit(Event::MessagesChanged { chat: chat.clone(), ids: vec![id.clone()] });
                self.emit(Event::ChatsChanged);
                // Stored as pending first: if we are offline, or the app
                // quits before the ack, the outbox sends it later.
                self.dispatch(chat, id, message);
            }
            Command::MarkRead { chat } => {
                let pending = self.store.unread_incoming(&chat, 200)?;
                if pending.is_empty() {
                    return Ok(());
                }
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    // Keep the unread count until the receipts can actually go out.
                    self.pending_reads.insert(chat);
                    return Ok(());
                };
                self.store.batch(|b| b.set_unread(&chat, 0))?;
                self.emit(Event::ChatsChanged);
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                let is_group = jid.server == Server::Group;
                // Group read receipts name the sender of each message.
                let mut by_sender: HashMap<Option<String>, Vec<String>> = HashMap::new();
                for (id, sender) in pending {
                    by_sender.entry(is_group.then_some(sender)).or_default().push(id);
                }
                self.runtime.spawn(async move {
                    for (sender, ids) in by_sender {
                        let sender = sender.and_then(|s| s.parse::<Jid>().ok());
                        let refs: Vec<&str> = ids.iter().map(String::as_str).collect();
                        if let Err(e) = client.mark_as_read(&jid, sender.as_ref(), &refs).await {
                            log::warn!("mark_as_read failed: {e}");
                        }
                    }
                });
            }
            Command::SetComposing { chat, composing } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    let chatstate = client.chatstate();
                    let r = if composing { chatstate.send_composing(&jid).await } else { chatstate.send_paused(&jid).await };
                    if let Err(e) = r {
                        log::debug!("chatstate failed: {e}");
                    }
                });
            }
            Command::LoadOlder { chat } => {
                let Some(client) = self.client.clone().filter(|_| self.connected) else {
                    log::debug!("load older skipped: offline");
                    return Ok(());
                };
                let Some((id, from_me, ts)) = self.store.oldest_message(&chat)? else { return Ok(()) };
                let jid: Jid = chat.parse().map_err(|e| anyhow!("bad chat id {chat}: {e:?}"))?;
                self.runtime.spawn(async move {
                    // The phone answers with an on-demand HistorySync event.
                    if let Err(e) = client.fetch_message_history(&jid, &id, from_me, ts, OLDER_BATCH).await {
                        log::warn!("fetch_message_history failed: {e}");
                    }
                });
            }
            Command::SetActive(active) => {
                if self.active != active {
                    self.active = active;
                    self.announce_presence();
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
    fn watch_presence(&self, chat: String) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(jid) = chat.parse::<Jid>() else { return };
        if jid.server != Server::Pn && jid.server != Server::Lid {
            return;
        }
        self.runtime.spawn(async move {
            if let Err(e) = client.presence().subscribe(jid).await {
                log::debug!("presence subscribe failed: {e:?}");
            }
        });
    }

    /// Sends one outbox message under its stored id, unless offline or
    /// already in flight. Re-sending an id is safe: recipients dedupe by id.
    fn dispatch(&mut self, chat: String, id: String, message: wa::Message) {
        let Some(client) = self.client.clone().filter(|_| self.connected) else { return };
        let Ok(jid) = chat.parse::<Jid>() else { return };
        let Ok(message_id) = id.parse::<MessageId>() else { return };
        if !self.in_flight.insert(id.clone()) {
            return;
        }
        self.awaiting_ack.insert(id.clone(), chat.clone());
        let tx = self.tx.clone();
        self.runtime.spawn(async move {
            let request = SendRequest::new(&jid, message)
                .with_options(SendOptions::default().with_message_id(message_id));
            let error = client.send(request).await.err().map(|e| e.to_string());
            let _ = tx.send(Input::SendDone { chat, id, error });
        });
    }

    /// Sends every pending message that is not in flight, oldest first.
    fn flush_outbox(&mut self) -> Result<()> {
        if !self.connected {
            return Ok(());
        }
        for row in self.store.outbox()? {
            if self.in_flight.contains(&row.id) {
                continue;
            }
            let message = match row.raw.as_deref().map(<wa::Message as whatsapp_rust::waproto::buffa::Message>::decode_from_slice) {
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
            log::info!("outbox: sending queued message");
            self.dispatch(row.chat, row.id, message);
        }
        Ok(())
    }

    fn send_done(&mut self, chat: String, id: String, error: Option<String>) {
        self.in_flight.remove(&id);
        let Some(error) = error else { return };
        self.awaiting_ack.remove(&id);
        let attempts = self.attempts.entry(id.clone()).or_insert(0);
        *attempts += 1;
        log::warn!("send failed (attempt {attempts}): {error}");
        if *attempts < MAX_SEND_ATTEMPTS {
            // Stays pending. Offline: the next connection flushes it.
            // Online: retry after a short, growing delay.
            if self.connected {
                let delay = Duration::from_secs(3 * u64::from(*attempts));
                let tx = self.tx.clone();
                self.runtime.spawn(async move {
                    tokio::time::sleep(delay).await;
                    let _ = tx.send(Input::FlushOutbox);
                });
            }
            return;
        }
        self.attempts.remove(&id);
        if self.store.batch(|b| b.advance_status(&chat, &id, status::FAILED)).unwrap_or(false) {
            self.emit(Event::MessagesChanged { chat, ids: vec![id] });
            self.emit(Event::ChatsChanged);
        }
        self.emit(Event::Error(format!("Message not sent: {error}")));
    }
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
pub fn account_dirs(base: &Path, id: u32) -> AccountDirs {
    AccountDirs { root: base.join("accounts").join(id.to_string()) }
}
