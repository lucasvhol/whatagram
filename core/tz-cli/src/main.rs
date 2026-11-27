//! tz-cli: feasibility harness E2 for Telezap.
//!
//! Verifies on Windows (MSVC, stable Rust) that whatsapp-rust can:
//!   1. pair as a companion device by QR,
//!   2. receive the initial history sync,
//!   3. send a text and get the server ack,
//!   4. receive live messages,
//!   5. reconnect from the persisted session without re-pairing.
//!
//! Privacy: by default it prints counts, timings and redacted identifiers only.
//! Pass `--show` to print chat names and message text (only to your terminal).
//!
//! Usage:
//!   tz-cli [--data DIR] [--show] pair            # QR, then wait for first history sync
//!   tz-cli [--data DIR] [--show] chats           # list chats saved from history sync (offline)
//!   tz-cli [--data DIR] [--show] listen [SECS]   # connect, log events (default 60 s)
//!   tz-cli [--data DIR] send <jid> <text...>     # connect, send, wait for ack

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::{Context, Result, anyhow, bail};
use serde::{Deserialize, Serialize};
use tokio::sync::mpsc;
use whatsapp_rust::prelude::*;
use whatsapp_rust::wacore::history_sync::HistorySyncStream;
use whatsapp_rust::wacore::proto_helpers::MessageExt;
use whatsapp_rust::wacore::store::DevicePropsOverride;
use whatsapp_rust::waproto::whatsapp as wa;

const MAX_DECOMPRESSED: u64 = 256 * 1024 * 1024;

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
struct ChatSummary {
    id: String,
    name: Option<String>,
    last_ts: u64,
    unread: u32,
    messages_seen: usize,
}

#[derive(Default, Serialize, Deserialize)]
struct ChatsFile {
    chats: BTreeMap<String, ChatSummary>,
}

struct Opts {
    data: PathBuf,
    show: bool,
    cmd: Cmd,
}

enum Cmd {
    Pair,
    Chats,
    Listen(u64),
    Send { jid: String, text: String },
}

fn parse_args() -> Result<Opts> {
    let mut args = std::env::args().skip(1).peekable();
    let mut data = default_data_dir();
    let mut show = false;
    while let Some(a) = args.peek() {
        match a.as_str() {
            "--data" => {
                args.next();
                data = PathBuf::from(args.next().context("--data needs a path")?);
            }
            "--show" => {
                args.next();
                show = true;
            }
            _ => break,
        }
    }
    let cmd = match args.next().as_deref() {
        Some("pair") => Cmd::Pair,
        Some("chats") => Cmd::Chats,
        Some("listen") => Cmd::Listen(args.next().map(|s| s.parse()).transpose()?.unwrap_or(60)),
        Some("send") => {
            let jid = args.next().context("send <jid> <text>")?;
            let text: Vec<String> = args.collect();
            if text.is_empty() {
                bail!("send <jid> <text>");
            }
            Cmd::Send { jid, text: text.join(" ") }
        }
        _ => bail!("usage: tz-cli [--data DIR] [--show] pair|chats|listen [SECS]|send <jid> <text>"),
    };
    Ok(Opts { data, show, cmd })
}

fn default_data_dir() -> PathBuf {
    let base = std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(|| ".".into());
    base.join("Telezap-dev").join("tz-cli")
}

/// Stable short tag for an identifier, so logs can correlate without exposing it.
fn tag(s: &str) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in s.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    let kind = s.rsplit('@').next().unwrap_or("?");
    format!("{:08x}@{kind}", h as u32)
}

struct Ctx {
    show: bool,
    start: Instant,
    chats_path: PathBuf,
    chats: Mutex<ChatsFile>,
    tx: mpsc::UnboundedSender<Signal>,
}

#[derive(Debug)]
enum Signal {
    Connected,
    Paired,
    HistoryChunk,
    LoggedOut,
    Ack(String, Option<String>),
    Fatal(String),
}

impl Ctx {
    fn t(&self) -> String {
        format!("[{:>7.3}s]", self.start.elapsed().as_secs_f64())
    }
    fn id(&self, s: &str) -> String {
        if self.show { s.to_string() } else { tag(s) }
    }
    fn save_chats(&self) {
        let chats = self.chats.lock().unwrap();
        if let Ok(json) = serde_json::to_vec_pretty(&*chats) {
            let tmp = self.chats_path.with_extension("json.tmp");
            if std::fs::write(&tmp, json).is_ok() {
                let _ = std::fs::rename(&tmp, &self.chats_path);
            }
        }
    }
}

fn load_chats(path: &Path) -> ChatsFile {
    std::fs::read(path).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}

fn render_qr(code: &str) {
    match qrcode::QrCode::new(code.as_bytes()) {
        Ok(qr) => {
            let s = qr
                .render::<qrcode::render::unicode::Dense1x2>()
                .dark_color(qrcode::render::unicode::Dense1x2::Light)
                .light_color(qrcode::render::unicode::Dense1x2::Dark)
                .quiet_zone(true)
                .build();
            println!("{s}");
        }
        Err(e) => eprintln!("could not render QR: {e}"),
    }
}

async fn handle_event(ctx: Arc<Ctx>, event: Arc<Event>) {
    match &*event {
        Event::PairingQrCode(qr) => {
            println!("{} Scan with WhatsApp > Linked devices > Link a device (valid {:?}):", ctx.t(), qr.timeout);
            render_qr(&qr.code);
        }
        Event::PairingQrCodesExhausted(_) => {
            let _ = ctx.tx.send(Signal::Fatal("QR codes exhausted; run `pair` again".into()));
        }
        Event::PairSuccess(_) => {
            println!("{} PAIR SUCCESS", ctx.t());
            let _ = ctx.tx.send(Signal::Paired);
        }
        Event::PairError(e) => {
            let _ = ctx.tx.send(Signal::Fatal(format!("pair error: {e:?}")));
        }
        Event::Connected(_) => {
            println!("{} CONNECTED", ctx.t());
            let _ = ctx.tx.send(Signal::Connected);
        }
        Event::Disconnected(d) => println!("{} disconnected: {:?}", ctx.t(), d.reason),
        Event::LoggedOut(_) => {
            println!("{} LOGGED OUT", ctx.t());
            let _ = ctx.tx.send(Signal::LoggedOut);
        }
        Event::StreamReplaced(_) => {
            let _ = ctx.tx.send(Signal::Fatal("stream replaced: another client uses these keys".into()));
        }
        Event::TemporaryBan(b) => {
            let _ = ctx.tx.send(Signal::Fatal(format!("temporary ban: {b:?}")));
        }
        Event::ClientOutdated(_) => {
            let _ = ctx.tx.send(Signal::Fatal("client outdated".into()));
        }
        Event::HistorySync(lazy) => {
            let started = Instant::now();
            let sync_type = lazy.sync_type();
            let progress = lazy.progress();
            let compressed = lazy.compressed_bytes().clone();
            // Parse off the async runtime: chunks can be tens of MB inflated.
            let parsed = tokio::task::spawn_blocking(move || -> Result<Vec<wa::Conversation>> {
                let mut stream = HistorySyncStream::new(&compressed, MAX_DECOMPRESSED);
                let mut out = Vec::new();
                while let Some(c) = stream.next_conversation().map_err(|e| anyhow!("{e}"))? {
                    out.push(c);
                }
                Ok(out)
            })
            .await;
            let convs = match parsed {
                Ok(Ok(c)) => c,
                Ok(Err(e)) => {
                    eprintln!("{} history parse error: {e}", ctx.t());
                    return;
                }
                Err(e) => {
                    eprintln!("{} history task error: {e}", ctx.t());
                    return;
                }
            };
            let mut msgs = 0usize;
            {
                let mut chats = ctx.chats.lock().unwrap();
                for c in &convs {
                    msgs += c.messages.len();
                    let entry = chats.chats.entry(c.id.clone()).or_insert_with(|| ChatSummary {
                        id: c.id.clone(),
                        ..Default::default()
                    });
                    if c.name.is_some() {
                        entry.name = c.name.clone();
                    }
                    let ts = c.conversation_timestamp.or(c.last_msg_timestamp).unwrap_or(0);
                    entry.last_ts = entry.last_ts.max(ts);
                    if let Some(u) = c.unread_count {
                        entry.unread = u;
                    }
                    entry.messages_seen += c.messages.len();
                }
            }
            ctx.save_chats();
            println!(
                "{} history sync type={sync_type} progress={progress:?}: {} conversations, {msgs} messages, parsed in {:?}",
                ctx.t(),
                convs.len(),
                started.elapsed()
            );
            let _ = ctx.tx.send(Signal::HistoryChunk);
        }
        Event::OfflineSyncCompleted(_) => println!("{} offline sync completed", ctx.t()),
        Event::Messages(batch) => {
            for m in batch.messages.iter() {
                let src = &m.info.source;
                let text = m.message.text_content().map(str::to_owned);
                {
                    let mut chats = ctx.chats.lock().unwrap();
                    let chat = src.chat.to_string();
                    let entry = chats.chats.entry(chat.clone()).or_insert_with(|| ChatSummary {
                        id: chat,
                        ..Default::default()
                    });
                    entry.last_ts = entry.last_ts.max(m.info.timestamp.as_secs().max(0) as u64);
                    entry.messages_seen += 1;
                }
                let body = match (&text, ctx.show) {
                    (Some(t), true) => t.clone(),
                    (Some(t), false) => format!("<text {} chars>", t.chars().count()),
                    (None, _) => "<non-text>".into(),
                };
                println!(
                    "{} MSG chat={} from={} me={} id={} : {body}",
                    ctx.t(),
                    ctx.id(&src.chat.to_string()),
                    ctx.id(&src.sender.to_string()),
                    src.is_from_me,
                    m.info.id
                );
            }
            ctx.save_chats();
        }
        Event::Receipt(r) => println!(
            "{} receipt {:?} chat={} ids={}",
            ctx.t(),
            r.r#type,
            ctx.id(&r.source.chat.to_string()),
            r.message_ids.len()
        ),
        Event::ChatPresence(p) => println!(
            "{} chat presence chat={} {:?}",
            ctx.t(),
            ctx.id(&p.source.chat.to_string()),
            p.state
        ),
        Event::Presence(p) => println!("{} presence {} {:?}", ctx.t(), ctx.id(&p.from.to_string()), p.status),
        Event::ServerAck(a) => {
            let _ = ctx.tx.send(Signal::Ack(a.id.clone(), a.error.clone()));
        }
        Event::UndecryptableMessage(_) => println!("{} undecryptable message", ctx.t()),
        _ => {}
    }
}

#[tokio::main(flavor = "multi_thread", worker_threads = 2)]
async fn main() -> Result<()> {
    env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("warn")).init();
    let opts = parse_args()?;
    std::fs::create_dir_all(&opts.data).with_context(|| format!("create {}", opts.data.display()))?;
    let chats_path = opts.data.join("chats.json");

    if let Cmd::Chats = opts.cmd {
        let file = load_chats(&chats_path);
        let mut v: Vec<_> = file.chats.values().collect();
        v.sort_by(|a, b| b.last_ts.cmp(&a.last_ts));
        println!("{} chats", v.len());
        for c in v.iter().take(40) {
            let name = if opts.show { c.name.clone().unwrap_or_default() } else { String::new() };
            let id = if opts.show { c.id.clone() } else { tag(&c.id) };
            println!("  {id:<40} ts={:<11} unread={:<4} msgs={:<5} {name}", c.last_ts, c.unread, c.messages_seen);
        }
        return Ok(());
    }

    let start = Instant::now();
    let (tx, mut rx) = mpsc::unbounded_channel();
    let ctx = Arc::new(Ctx {
        show: opts.show,
        start,
        chats_path: chats_path.clone(),
        chats: Mutex::new(load_chats(&chats_path)),
        tx,
    });

    let session_db = opts.data.join("session.db");
    let fresh = !session_db.exists();
    let store = SqliteStore::open(session_db.to_str().context("non-UTF-8 data path")?)
        .await
        .map_err(|e| anyhow!("open session store: {e}"))?;
    println!("{} store open ({}) in {:?}", ctx.t(), if fresh { "new" } else { "existing" }, start.elapsed());

    let host = std::env::var("COMPUTERNAME").unwrap_or_else(|_| "PC".into());
    let ectx = ctx.clone();
    let bot = Bot::builder()
        .with_backend(store)
        .with_device_props(
            DevicePropsOverride::new()
                .with_os(format!("Telezap ({host})"))
                .with_platform_type(wa::device_props::PlatformType::DESKTOP),
        )
        .on_event(move |event, _client| {
            let ctx = ectx.clone();
            async move { handle_event(ctx, event).await }
        })
        .build()
        .await
        .map_err(|e| anyhow!("build bot: {e}"))?;
    let handle = bot.spawn();
    let client = handle.client();

    let result = drive(&opts, &ctx, &client, &mut rx).await;
    ctx.save_chats();
    let report = handle.shutdown().await;
    log::info!("shutdown: {report:?}");
    result
}

async fn drive(
    opts: &Opts,
    ctx: &Arc<Ctx>,
    client: &Arc<Client>,
    rx: &mut mpsc::UnboundedReceiver<Signal>,
) -> Result<()> {
    match &opts.cmd {
        Cmd::Chats => unreachable!(),
        Cmd::Pair => {
            // Wait (up to 3 min) for pairing, then until history sync goes quiet for 20 s.
            let mut paired = false;
            let mut chunks = 0usize;
            let deadline = Instant::now() + Duration::from_secs(180);
            loop {
                let quiet = if paired { Duration::from_secs(20) } else { Duration::from_secs(5) };
                match tokio::time::timeout(quiet, rx.recv()).await {
                    Ok(Some(Signal::Paired)) => paired = true,
                    Ok(Some(Signal::Connected)) => {}
                    Ok(Some(Signal::HistoryChunk)) => chunks += 1,
                    Ok(Some(Signal::Fatal(e))) => bail!(e),
                    Ok(Some(Signal::LoggedOut)) => bail!("logged out"),
                    Ok(Some(Signal::Ack(..))) => {}
                    Ok(None) => bail!("event channel closed"),
                    Err(_) if paired && chunks > 0 => break,
                    Err(_) if Instant::now() > deadline => bail!("timed out waiting for pairing/history"),
                    Err(_) => {}
                }
            }
            let n = ctx.chats.lock().unwrap().chats.len();
            println!("{} done: {chunks} history chunks, {n} chats saved to chats.json", ctx.t());
            Ok(())
        }
        Cmd::Listen(secs) => {
            let until = Instant::now() + Duration::from_secs(*secs);
            loop {
                let left = until.saturating_duration_since(Instant::now());
                if left.is_zero() {
                    break;
                }
                match tokio::time::timeout(left, rx.recv()).await {
                    Ok(Some(Signal::Fatal(e))) => bail!(e),
                    Ok(Some(Signal::LoggedOut)) => bail!("logged out"),
                    Ok(Some(_)) => {}
                    Ok(None) => bail!("event channel closed"),
                    Err(_) => break,
                }
            }
            Ok(())
        }
        Cmd::Send { jid, text } => {
            wait_connected(ctx, rx).await?;
            let to: Jid = jid.parse().map_err(|e| anyhow!("bad jid: {e:?}"))?;
            let mut message = wa::Message::default();
            message.conversation = Some(text.clone());
            let sent_at = Instant::now();
            let res = client
                .send(SendRequest::new(&to, message))
                .await
                .map_err(|e| anyhow!("send failed: {e}"))?;
            let id = res.message_id.to_string();
            println!("{} send() returned id={id} in {:?}", ctx.t(), sent_at.elapsed());
            let deadline = Instant::now() + Duration::from_secs(15);
            loop {
                let left = deadline.saturating_duration_since(Instant::now());
                match tokio::time::timeout(left, rx.recv()).await {
                    Ok(Some(Signal::Ack(ack, err))) if ack == id => {
                        if let Some(code) = err {
                            bail!("server nacked message: {code}");
                        }
                        println!("{} SERVER ACK after {:?}", ctx.t(), sent_at.elapsed());
                        return Ok(());
                    }
                    Ok(Some(Signal::Fatal(e))) => bail!(e),
                    Ok(Some(_)) => {}
                    Ok(None) => bail!("event channel closed"),
                    Err(_) => bail!("no server ack within 15 s"),
                }
            }
        }
    }
}

async fn wait_connected(ctx: &Arc<Ctx>, rx: &mut mpsc::UnboundedReceiver<Signal>) -> Result<()> {
    let deadline = Instant::now() + Duration::from_secs(45);
    loop {
        let left = deadline.saturating_duration_since(Instant::now());
        match tokio::time::timeout(left, rx.recv()).await {
            Ok(Some(Signal::Connected)) => {
                println!("{} ready", ctx.t());
                return Ok(());
            }
            Ok(Some(Signal::Fatal(e))) => bail!(e),
            Ok(Some(Signal::LoggedOut)) => bail!("logged out; run `pair`"),
            Ok(Some(_)) => {}
            Ok(None) => bail!("event channel closed"),
            Err(_) => bail!("not connected within 45 s (not paired? run `pair`)"),
        }
    }
}
