//! tz-cli: headless driver for Telezap's account runtime (feasibility E2 and
//! a smoke-test tool afterwards). It runs the same `tz_core::account` code as
//! the app and uses the same data folder and archive key, so linking here
//! also links the app. Never run it while the app is running: two clients
//! with the same device keys disconnect each other.
//!
//! Privacy: prints counts, timings and hashed ids by default. `--show` prints
//! names and message text (to your terminal only).
//!
//! Usage:
//!   tz-cli [--data DIR] [--show] pair            # QR, then wait for history sync to settle
//!   tz-cli [--data DIR] [--show] chats           # chat list from the local archive (offline)
//!   tz-cli [--data DIR] [--show] listen [SECS]   # connect and log events (default 60 s)
//!   tz-cli [--data DIR] send <jid> <text...>     # send, wait for server ack / delivery
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::PathBuf;
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

use anyhow::{Context, Result, bail};
use tz_core::account::{self, Account, AccountConfig, Command, Event, EventSink, LinkState};
use tz_core::store::status;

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

fn default_data_dir() -> PathBuf {
    let base = std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(|| ".".into());
    base.join("Telezap")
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

/// Stable short tag for an identifier, so logs correlate without exposing it.
fn tag(s: &str) -> String {
    let mut h: u64 = 0xcbf29ce484222325;
    for b in s.bytes() {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    let kind = s.rsplit('@').next().unwrap_or("?");
    format!("{:08x}@{kind}", h as u32)
}

struct Sink(mpsc::Sender<(Instant, Event)>);

impl EventSink for Sink {
    fn emit(&self, _account: u32, event: Event) {
        let _ = self.0.send((Instant::now(), event));
    }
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

fn main() -> Result<()> {
    env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("warn,tz_core=info")).init();
    let opts = parse_args()?;
    let start = Instant::now();
    let t = |at: Instant| format!("[{:>7.3}s]", at.duration_since(start).as_secs_f64());
    let id = |s: &str| if opts.show { s.to_owned() } else { tag(s) };

    let dirs = account::account_dirs(&opts.data, 1);
    let key = tz_core::keystore::archive_key("1", &dirs.archive_db())?;

    if let Cmd::Chats = opts.cmd {
        // Opening the writer creates/migrates the archive if needed.
        std::fs::create_dir_all(&dirs.root)?;
        drop(tz_core::store::Store::open(&dirs.archive_db(), &key)?);
        let reader = tz_core::store::Reader::open(&dirs.archive_db(), &key)?;
        let list = reader.chat_list(false, 0, 40)?;
        println!("{} chats shown (newest first)", list.len());
        for c in list {
            let title = if opts.show { c.title.clone().unwrap_or_default() } else { String::new() };
            println!(
                "  {:<26} unread={:<4} msgs={:<6} last_ts={:<11} {title}",
                id(&c.chat.id),
                c.chat.unread,
                reader.message_count(&c.chat.id)?,
                c.chat.last_ts
            );
        }
        return Ok(());
    }

    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;
    let (tx, rx) = mpsc::channel();
    let host = std::env::var("COMPUTERNAME").unwrap_or_else(|_| "PC".into());
    let mut account = Account::start(
        runtime.handle().clone(),
        AccountConfig { id: 1, dirs: dirs.clone(), device_name: format!("Telezap ({host})"), offline: false },
        key,
        Arc::new(Sink(tx)),
    )?;
    let reader = account.reader()?;
    println!("{} archive open, runtime started", t(Instant::now()));

    let mut connected_at = None;
    let mut chats_changed = 0usize;
    let mut message_events = 0usize;
    let mut sent_id: Option<(String, String, Instant)> = None;
    let deadline = Instant::now()
        + match opts.cmd {
            Cmd::Pair => Duration::from_secs(300),
            Cmd::Listen(s) => Duration::from_secs(s),
            _ => Duration::from_secs(60),
        };
    let mut last_activity = Instant::now();
    let mut paired = false;

    let result: Result<()> = loop {
        let now = Instant::now();
        if now >= deadline {
            break match opts.cmd {
                Cmd::Pair => {
                    if paired {
                        Ok(())
                    } else {
                        Err(anyhow::anyhow!("timed out waiting for pairing"))
                    }
                }
                Cmd::Send { .. } => Err(anyhow::anyhow!("no server ack within the time limit")),
                _ => Ok(()),
            };
        }
        // Pair: stop 20 s after history sync activity settles.
        if matches!(opts.cmd, Cmd::Pair) && connected_at.is_some() && now.duration_since(last_activity) > Duration::from_secs(20) {
            break Ok(());
        }
        let (at, event) = match rx.recv_timeout(Duration::from_millis(500)) {
            Ok(x) => x,
            Err(mpsc::RecvTimeoutError::Timeout) => continue,
            Err(mpsc::RecvTimeoutError::Disconnected) => break Err(anyhow::anyhow!("account stopped")),
        };
        match event {
            Event::Link(LinkState::Qr(code)) => {
                if matches!(opts.cmd, Cmd::Pair) {
                    println!("{} Scan with WhatsApp > Linked devices > Link a device:", t(at));
                    render_qr(&code);
                } else {
                    break Err(anyhow::anyhow!("not linked; run `tz-cli pair` first"));
                }
            }
            Event::Link(LinkState::Connected) => {
                connected_at.get_or_insert(at);
                last_activity = at;
                println!("{} CONNECTED", t(at));
                if let Cmd::Send { jid, text } = &opts.cmd
                    && sent_id.is_none()
                {
                    account.send(Command::SendText { chat: jid.clone(), text: text.clone() });
                    sent_id = Some((jid.clone(), String::new(), Instant::now()));
                }
            }
            Event::Link(LinkState::Connecting) => {
                paired = true;
                println!("{} PAIRED, connecting", t(at));
            }
            Event::Link(LinkState::Failed(why)) => break Err(anyhow::anyhow!("link failed: {why}")),
            Event::Link(LinkState::LoggedOut) => break Err(anyhow::anyhow!("logged out")),
            Event::Link(state) => println!("{} link: {state:?}", t(at)),
            Event::ChatsChanged => chats_changed += 1,
            Event::SyncProgress(p) => {
                last_activity = at;
                println!("{} history sync {p}%", t(at));
            }
            Event::MessagesChanged { chat, ids } => {
                last_activity = at;
                message_events += 1;
                if let Some((send_chat, sid, sent_at)) = &mut sent_id
                    && *send_chat == chat
                {
                    for row in reader.messages_by_id(&chat, &ids)? {
                        if !row.from_me {
                            continue;
                        }
                        if sid.is_empty() {
                            *sid = row.id.clone();
                        }
                        if row.id == *sid {
                            println!("{} own message {} status={} after {:?}", t(at), id(&row.id), row.status, sent_at.elapsed());
                            if row.status == status::FAILED {
                                break;
                            }
                        }
                    }
                    if let Some(row) = reader.messages_by_id(&chat, std::slice::from_ref(sid))?.first()
                        && row.status >= status::SENT
                    {
                        println!("{} SERVER ACK after {:?}", t(at), sent_at.elapsed());
                        break Ok(());
                    }
                } else if !ids.is_empty() && matches!(opts.cmd, Cmd::Listen(_)) {
                    for row in reader.messages_by_id(&chat, &ids)? {
                        let body = match (&row.text, opts.show) {
                            (Some(text), true) => text.clone(),
                            (Some(text), false) => format!("<{} chars>", text.chars().count()),
                            (None, _) => format!("<kind {}>", row.kind),
                        };
                        println!(
                            "{} MSG chat={} from={} me={} status={} : {body}",
                            t(at),
                            id(&chat),
                            id(&row.sender),
                            row.from_me,
                            row.status
                        );
                    }
                }
            }
            Event::Typing { chat, active, .. } => println!("{} typing chat={} active={active}", t(at), id(&chat)),
            Event::Presence { chat, online, last_seen } => {
                println!("{} presence chat={} online={online} last_seen={last_seen}", t(at), id(&chat))
            }
            Event::Error(e) => println!("{} error: {e}", t(at)),
        }
    };

    let list = reader.chat_list(false, 0, 100_000)?;
    let total_msgs: i64 = list.iter().map(|c| reader.message_count(&c.chat.id).unwrap_or(0)).sum();
    println!(
        "{} summary: connected_after={:?} chats={} messages={} chat_events={} message_events={}",
        t(Instant::now()),
        connected_at.map(|c| c.duration_since(start)),
        list.len(),
        total_msgs,
        chats_changed,
        message_events
    );
    account.shutdown();
    result
}
