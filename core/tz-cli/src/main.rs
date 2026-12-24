//! tz-cli: headless driver for Whatagram's account runtime (feasibility E2 and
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
//!   tz-cli [--data DIR] check                    # archive invariants (offline, counts only)
//!
//! Two-number soak test (M3): link a second number in its own folder, then
//!   tz-cli --data D2 echo <jid-of-first> [SECS]  # answers "tz-soak" messages from that jid only
//!   tz-cli soak <jid-of-second> <N> [MS]         # sends N numbered messages every MS (1000)
//! The soak reports every message missing, duplicated or failed, ack and
//! echo latencies, and exits non-zero on any loss or duplicate. Toggle the
//! network or sleep the PC during a run to test recovery.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::{BTreeMap, HashSet};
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
    Check,
    MediaStats,
    Soak { jid: String, count: u32, interval: Duration },
    Echo { jid: String, secs: u64 },
    LoadOlder { jid: String, secs: u64 },
    /// Database keys in the credential store; with `prune`, delete those
    /// whose folder was deleted.
    Keys { prune: bool },
}

const SOAK_PREFIX: &str = "tz-soak ";
const ECHO_PREFIX: &str = "tz-echo ";

/// One soak message's life, from the sender's side.
#[derive(Default)]
struct SoakItem {
    sent_at: Option<Instant>,
    ids: HashSet<String>,
    acked: Option<Duration>,
    delivered: Option<Duration>,
    read: Option<Duration>,
    failed: bool,
    echoes: HashSet<String>,
    echo_at: Option<Duration>,
}

struct Soak {
    run: String,
    jid: String,
    count: u32,
    interval: Duration,
    next: u32,
    next_at: Option<Instant>,
    items: BTreeMap<u32, SoakItem>,
}

impl Soak {
    fn new(jid: String, count: u32, interval: Duration) -> Self {
        let nanos = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.subsec_nanos() ^ d.as_secs() as u32)
            .unwrap_or(0);
        Self { run: format!("{nanos:08x}"), jid, count, interval, next: 1, next_at: None, items: BTreeMap::new() }
    }

    fn text(&self, i: u32) -> String {
        format!("{SOAK_PREFIX}{} {i}/{}", self.run, self.count)
    }

    /// Parses "<prefix><run> <i>/<n>" for this run.
    fn index(&self, text: &str, prefix: &str) -> Option<u32> {
        let rest = text.strip_prefix(prefix)?.strip_prefix(&self.run)?.strip_prefix(' ')?;
        rest.split('/').next()?.parse().ok()
    }

    fn done(&self) -> bool {
        self.next > self.count
            && self.items.values().all(|i| i.failed || (i.acked.is_some() && !i.echoes.is_empty()))
    }

    fn observe(&mut self, row: &tz_core::store::MessageRow) {
        let Some(text) = row.text.as_deref() else { return };
        if row.from_me {
            let Some(i) = self.index(text, SOAK_PREFIX) else { return };
            let item = self.items.entry(i).or_default();
            item.ids.insert(row.id.clone());
            let Some(sent) = item.sent_at else { return };
            let elapsed = sent.elapsed();
            if row.status >= status::SENT {
                item.acked.get_or_insert(elapsed);
            }
            if row.status >= status::DELIVERED {
                item.delivered.get_or_insert(elapsed);
            }
            if row.status >= status::READ {
                item.read.get_or_insert(elapsed);
            }
            item.failed |= row.status == status::FAILED;
        } else if let Some(i) = self.index(text, ECHO_PREFIX) {
            let item = self.items.entry(i).or_default();
            item.echoes.insert(row.id.clone());
            if let Some(sent) = item.sent_at {
                item.echo_at.get_or_insert(sent.elapsed());
            }
        }
    }

    /// Prints the report; Err when anything was lost, duplicated or failed.
    fn report(&self) -> Result<()> {
        let pct = |mut v: Vec<Duration>, p: usize| -> String {
            if v.is_empty() {
                return "-".into();
            }
            v.sort();
            format!("{:?}", v[(v.len() - 1) * p / 100])
        };
        let col = |f: fn(&SoakItem) -> Option<Duration>| self.items.values().filter_map(f).collect::<Vec<_>>();
        let (acks, delivered, reads, echoes) =
            (col(|i| i.acked), col(|i| i.delivered), col(|i| i.read), col(|i| i.echo_at));
        let list = |f: &dyn Fn(&SoakItem) -> bool| -> Vec<u32> {
            (1..=self.count).filter(|n| self.items.get(n).is_none_or(f)).collect()
        };
        let unsent = list(&|i| i.sent_at.is_none());
        let unacked = list(&|i| i.acked.is_none());
        let failed = list(&|i| i.failed);
        let no_echo = list(&|i| i.echoes.is_empty());
        let dup_sent = list(&|i| i.ids.len() > 1);
        let dup_echo = list(&|i| i.echoes.len() > 1);
        println!("soak run {} to {}: {} messages", self.run, tag(&self.jid), self.count);
        println!("  server ack  {}/{}  p50 {}  p95 {}", acks.len(), self.count, pct(acks.clone(), 50), pct(acks, 95));
        println!("  delivered   {}/{}  p50 {}  p95 {}", delivered.len(), self.count, pct(delivered.clone(), 50), pct(delivered, 95));
        println!("  read        {}/{}", reads.len(), self.count);
        println!("  echoed      {}/{}  p50 {}  p95 {}", echoes.len(), self.count, pct(echoes.clone(), 50), pct(echoes, 95));
        let mut bad = false;
        for (what, v) in [
            ("never sent", &unsent),
            ("no server ack", &unacked),
            ("failed", &failed),
            ("no echo (lost in transit, or no echo peer)", &no_echo),
            ("stored twice under different ids (DUPLICATE)", &dup_sent),
            ("echoed more than once (DUPLICATE delivery)", &dup_echo),
        ] {
            if !v.is_empty() {
                bad = true;
                println!("  {what}: {v:?}");
            }
        }
        if bad { bail!("soak found problems") } else { Ok(()) }
    }
}

/// Same resolution as the app (`DataDir()` in application.cpp):
/// WHATAGRAM_DATA_DIR, then legacy TELEZAP_DATA_DIR, then
/// %LOCALAPPDATA%/Whatagram (or legacy %LOCALAPPDATA%/Telezap if only it exists).
fn default_data_dir() -> PathBuf {
    for var in ["WHATAGRAM_DATA_DIR", "TELEZAP_DATA_DIR"] {
        if let Some(v) = std::env::var_os(var).filter(|v| !v.is_empty()) {
            return PathBuf::from(v);
        }
    }
    let base = std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_else(|| ".".into());
    let current = base.join("Whatagram");
    let legacy = base.join("Telezap");
    if !current.exists() && legacy.exists() { legacy } else { current }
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
        Some("check") => Cmd::Check,
        Some("media-stats") => Cmd::MediaStats,
        Some("keys") => Cmd::Keys { prune: args.next().as_deref() == Some("--prune") },
        Some("soak") => {
            let jid = args.next().context("soak <jid> <count> [interval-ms]")?;
            let count = args.next().context("soak <jid> <count> [interval-ms]")?.parse()?;
            let ms: u64 = args.next().map(|s| s.parse()).transpose()?.unwrap_or(1000);
            Cmd::Soak { jid, count, interval: Duration::from_millis(ms.max(50)) }
        }
        Some("echo") => {
            let jid = args.next().context("echo <jid> [SECS]")?;
            Cmd::Echo { jid, secs: args.next().map(|s| s.parse()).transpose()?.unwrap_or(600) }
        }
        Some("load-older") => {
            let jid = args.next().context("load-older <jid> [SECS]")?;
            Cmd::LoadOlder { jid, secs: args.next().map(|s| s.parse()).transpose()?.unwrap_or(30) }
        }
        _ => bail!(
            "usage: tz-cli [--data DIR] [--show] pair|chats|check|keys [--prune]|listen [SECS]|send <jid> <text>|load-older <jid> [SECS]|soak <jid> <N> [MS]|echo <jid> [SECS]"
        ),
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

    if let Cmd::Keys { prune } = opts.cmd {
        // Counts only: no folder names or key material.
        let report = tz_core::keystore::prune_keys(prune)?;
        println!("database keys: {} in use, {} orphaned (folder deleted), {} on a drive that is not present, {} unlabelled (made before keys recorded their folder)",
            report.in_use, report.orphaned, report.unavailable, report.unlabelled);
        if prune {
            println!("deleted {} orphaned keys", report.deleted);
        } else if report.orphaned > 0 {
            println!("run `tz-cli keys --prune` to delete the orphaned ones");
        }
        return Ok(());
    }

    let dirs = account::account_dirs(&opts.data, 1);
    // Read-only commands run beside the app (which holds the session lock)
    // and never touch account cleanup.
    if !matches!(opts.cmd, Cmd::Check | Cmd::MediaStats | Cmd::Chats) {
        account::wipe_if_logged_out(&dirs, 1).context("removing the logged-out account")?;
    }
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

    if let Cmd::MediaStats = opts.cmd {
        // Read-only counts about photos and videos (no ids or content).
        let reader = tz_core::store::Reader::open(&dirs.archive_db(), &key)?;
        let cache = tz_core::media::MediaCache::new(dirs.media_dir(), &key);
        let mut n = std::collections::BTreeMap::<&str, usize>::new();
        let mut thumb_sizes = Vec::new();
        let mut thumb_dims = Vec::new();
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs() as i64;
        for (chat, id, kind, raw, expiring, unavailable, ts) in reader.media_rows()? {
            let age = if now - ts < 2 * 86_400 { "<2d" } else if now - ts < 30 * 86_400 { "<30d" } else { "older" };
            let k = if kind == tz_core::content::kind::IMAGE { "image" } else { "video" };
            *n.entry(if k == "image" { "image" } else { "video" }).or_default() += 1;
            let Some(meta) = raw.as_deref().and_then(|r| tz_core::media::meta(r, &chat, &id)) else {
                *n.entry("no meta (view-once/raw missing)").or_default() += 1;
                continue;
            };
            if cache.contains(&meta.cache_name) { *n.entry(if k == "image" { "image cached" } else { "video cached" }).or_default() += 1; }
            if meta.thumbnail.is_empty() { *n.entry("no embedded thumb").or_default() += 1; } else {
                thumb_sizes.push(meta.thumbnail.len());
                // JPEG SOF0/SOF2 header: height, width (no pixels read).
                let t = &meta.thumbnail;
                if let Some(i) = (0..t.len().saturating_sub(9)).find(|&i| t[i] == 0xFF && (t[i + 1] == 0xC0 || t[i + 1] == 0xC2)) {
                    let w = u16::from_be_bytes([t[i + 7], t[i + 8]]);
                    let h = u16::from_be_bytes([t[i + 5], t[i + 6]]);
                    thumb_dims.push((w, h));
                }
            }
            if !meta.server_thumb.is_empty() {
                *n.entry(if k == "image" { "image has server thumb" } else { "video has server thumb" }).or_default() += 1;
                if cache.contains(&meta.server_thumb) { *n.entry("server thumb cached").or_default() += 1; }
            }
            if let Some(m) = raw.as_deref().and_then(|r| {
                use tz_core::whatsapp_rust::waproto::protobuf::Message as _;
                tz_core::whatsapp_rust::waproto::whatsapp::Message::decode_from_slice(r).ok()
            }) {
                use tz_core::whatsapp_rust::wacore::proto_helpers::MessageExt as _;
                let b = m.get_base_message();
                if let Some(x) = b.image_message.as_option() {
                    for (f, has) in [
                        ("img field: direct_path", x.direct_path.is_some()),
                        ("img field: url", x.url.is_some()),
                        ("img field: media_key", x.media_key.is_some()),
                        ("img field: jpeg_thumbnail", x.jpeg_thumbnail.as_ref().is_some_and(|t| !t.is_empty())),
                        (match age { "<2d" => "img <2d", "<30d" => "img <30d", _ => "img older" }, true),
                        (match age { "<2d" => "img <2d with thumb", "<30d" => "img <30d with thumb", _ => "img older with thumb" }, x.jpeg_thumbnail.as_ref().is_some_and(|t| !t.is_empty())),
                        ("img field: thumbnail_direct_path", x.thumbnail_direct_path.is_some()),
                        ("img field: thumbnail_sha256", x.thumbnail_sha256.is_some()),
                        ("img field: width", x.width.is_some()),
                    ] {
                        if has { *n.entry(f).or_default() += 1; }
                    }
                }
                let wrapped = m.image_message.as_option().is_none() && m.video_message.as_option().is_none();
                if wrapped { *n.entry("wrapped (ephemeral/edited/etc)").or_default() += 1; }
            }
            if expiring { *n.entry("disappearing").or_default() += 1; }
            if unavailable { *n.entry("marked unavailable").or_default() += 1; }
        }
        for (what, count) in &n { println!("{what:<36} {count}"); }
        if !thumb_dims.is_empty() {
            thumb_dims.sort_unstable();
            let at = |q: f64| thumb_dims[((thumb_dims.len() - 1) as f64 * q) as usize];
            println!("embedded thumb width p10/p50/p90/max   {:?}/{:?}/{:?}/{:?}", at(0.1), at(0.5), at(0.9), thumb_dims.iter().max_by_key(|d| d.0 as u32 * d.1 as u32));
        }
        thumb_sizes.sort_unstable();
        if !thumb_sizes.is_empty() {
            let at = |q: f64| thumb_sizes[((thumb_sizes.len() - 1) as f64 * q) as usize];
            println!("embedded thumb bytes p10/p50/p90       {}/{}/{}", at(0.1), at(0.5), at(0.9));
        }
        return Ok(());
    }

    if let Cmd::Check = opts.cmd {
        // Read-only on an existing archive, so it can run beside the app.
        if !dirs.archive_db().exists() {
            bail!("no archive at {}", dirs.archive_db().display());
        }
        let started = Instant::now();
        let reader = tz_core::store::Reader::open(&dirs.archive_db(), &key)?;
        let i = reader.integrity()?;
        if i.pending_edits > 0 {
            for (what, n) in reader.diagnose_pending_edits()? {
                println!("{what:<60} {n}");
            }
        }
        println!("archive: {} chats, {} messages, outbox {}, waiting ops {} ({:?})", i.chats, i.messages, i.outbox, i.pending_ops, started.elapsed());
        for (kind, chat, n, oldest) in reader.diagnose_outbox()? {
            println!("  outbox kind={kind:<3} {chat:<8} {n:>4} oldest {}h", oldest / 3600);
        }
        println!("{i:#?}");
        if i.violations() > 0 {
            bail!("{} invariant violations", i.violations());
        }
        println!("all invariants hold");
        return Ok(());
    }

    let runtime = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build()?;
    let (tx, rx) = mpsc::channel();
    let host = std::env::var("COMPUTERNAME").unwrap_or_else(|_| "PC".into());
    let mut account = Account::start(
        runtime.handle().clone(),
        AccountConfig { id: 1, dirs: dirs.clone(), device_name: format!("Whatagram ({host})"), offline: false },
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
        + match &opts.cmd {
            Cmd::Pair => Duration::from_secs(300),
            Cmd::Listen(s) => Duration::from_secs(*s),
            Cmd::LoadOlder { secs, .. } => Duration::from_secs(*secs),
            Cmd::Echo { secs, .. } => Duration::from_secs(*secs),
            // Room for a network outage or a sleep in the middle of the run.
            Cmd::Soak { count, interval, .. } => *interval * *count + Duration::from_secs(300),
            _ => Duration::from_secs(60),
        };
    let mut last_activity = Instant::now();
    let mut paired = false;
    let mut soak = match &opts.cmd {
        Cmd::Soak { jid, count, interval } => Some(Soak::new(jid.clone(), *count, *interval)),
        _ => None,
    };
    // Echo peer: answer only soak messages newer than this run's start.
    let echo_since = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs() as i64 - 60)
        .unwrap_or(0);
    let mut echoed: HashSet<String> = HashSet::new();
    let mut last_progress = Instant::now();

    let result: Result<()> = loop {
        let now = Instant::now();
        if let Some(s) = &mut soak {
            if let Some(at) = s.next_at
                && s.next <= s.count
                && now >= at
            {
                // Keeps going while offline: those sends queue in the outbox.
                let i = s.next;
                account.send(Command::SendText { chat: s.jid.clone(), text: s.text(i), reply_to: None, mentions: Vec::new(), preview: None });
                s.items.entry(i).or_default().sent_at = Some(now);
                s.next += 1;
                s.next_at = Some(at + s.interval);
            }
            if s.done() {
                break s.report();
            }
            if now.duration_since(last_progress) > Duration::from_secs(5) {
                last_progress = now;
                let acked = s.items.values().filter(|i| i.acked.is_some()).count();
                let echoed = s.items.values().filter(|i| !i.echoes.is_empty()).count();
                println!("{} soak: sent {}/{} acked {acked} echoed {echoed}", t(now), s.next - 1, s.count);
            }
        }
        if now >= deadline {
            if let Some(s) = &soak {
                println!("{} soak deadline reached", t(now));
                break s.report();
            }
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
        let wait = if soak.is_some() { Duration::from_millis(50) } else { Duration::from_millis(500) };
        let (at, event) = match rx.recv_timeout(wait) {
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
                if let Some(s) = &mut soak {
                    s.next_at.get_or_insert(Instant::now());
                }
                if let Cmd::Send { jid, text } = &opts.cmd
                    && sent_id.is_none()
                {
                    account.send(Command::SendText { chat: jid.clone(), text: text.clone(), reply_to: None, mentions: Vec::new(), preview: None });
                    sent_id = Some((jid.clone(), String::new(), Instant::now()));
                }
                if let Cmd::LoadOlder { jid, .. } = &opts.cmd
                    && sent_id.is_none()
                {
                    let before_count = reader.message_count(jid)?;
                    println!("{} requesting older history for {} (current msgs={before_count})", t(at), id(jid));
                    account.send(Command::LoadOlder { chat: jid.clone() });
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
            Event::OpenChat { .. } | Event::InviteLink { .. } | Event::GroupChanged { .. } | Event::BlockedChanged | Event::Profile { .. } | Event::Privacy(_) | Event::Call { .. } | Event::StickersChanged | Event::CallVideoFrame | Event::ScheduledChanged { .. } => {}
            Event::ProfileUpdated { .. } => {}
            Event::FullPicture { .. } | Event::JoinRequests { .. } => {}
            Event::SyncProgress(p) => {
                last_activity = at;
                println!("{} history sync {p}%", t(at));
            }
            Event::MessagesChanged { chat, ids } => {
                last_activity = at;
                message_events += 1;
                if let Cmd::LoadOlder { jid, .. } = &opts.cmd
                    && chat == *jid
                    && ids.is_empty()
                {
                    let count = reader.message_count(jid)?;
                    println!("{} history update for {}: msgs={count}", t(at), id(jid));
                }
                if let Some(s) = &mut soak {
                    if chat == s.jid && !ids.is_empty() {
                        for row in reader.messages_by_id(&chat, &ids)? {
                            s.observe(&row);
                        }
                    }
                    continue;
                }
                if let Cmd::Echo { jid, .. } = &opts.cmd {
                    if chat == *jid && !ids.is_empty() {
                        for row in reader.messages_by_id(&chat, &ids)? {
                            let Some(rest) = row.text.as_deref().and_then(|t| t.strip_prefix(SOAK_PREFIX)) else {
                                continue;
                            };
                            if row.from_me || row.ts < echo_since || !echoed.insert(row.id.clone()) {
                                continue;
                            }
                            account.send(Command::SendText { chat: chat.clone(), text: format!("{ECHO_PREFIX}{rest}"), reply_to: None, mentions: Vec::new(), preview: None });
                            println!("{} echoed {} ({} so far)", t(at), id(&row.id), echoed.len());
                        }
                    }
                    continue;
                }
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
            Event::Incoming { .. } | Event::Reaction { .. } | Event::OutgoingAck { .. } | Event::PictureChanged { .. } | Event::ChatInfo { .. } | Event::IdentityChanged { .. } | Event::BusinessProfile { .. } | Event::NumberChecked { .. } | Event::MediaProgress { .. } | Event::MediaFailed { .. } => {}
            Event::SyncStatus { kind, active, ok, text } => {
                println!("{} sync_status kind={kind} active={active} ok={ok} text={text}", t(at))
            }
            Event::Presence { chat, online, last_seen } => {
                println!("{} presence chat={} online={online} last_seen={last_seen}", t(at), id(&chat))
            }
            Event::SendActivity(_) => {},
            Event::Error(e) => println!("{} error: {e}", t(at)),
            Event::OlderHistoryFinished { chat, added, remote_state, timed_out } => {
                println!(
                    "{} older_history_finished chat={} added={} remote_state={} timed_out={}",
                    t(at), id(&chat), added, remote_state, timed_out
                );
            }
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

#[cfg(test)]
mod tests {
    use super::*;
    use tz_core::store::MessageRow;

    fn row(id: &str, from_me: bool, text: &str, status: i64) -> MessageRow {
        MessageRow {
            seq: 0,
            chat: "p@s.whatsapp.net".into(),
            id: id.into(),
            sender: String::new(),
            sender_name: None,
            sender_saved: false,
            from_me,
            ts: 0,
            expires_at: None,
            kept: false,
            kind: 0,
            text: Some(text.into()),
            status,
            edited: false,
            forwarded: false,
            forward: Default::default(),
            reply: None,
            reactions: Vec::new(),
            media: None,
            played: false,
            album: None,
            starred: false,
            deleted: false,
            status_text_style: (0, 0, 0),
            revoked_by: None,
            media_unavailable: false,
            own_view_once: None,
            card: None,
            preview: None,
            buttons: Vec::new(),
            sound: None,
            poll: None,
        }
    }

    #[test]
    fn soak_tracks_acks_echoes_and_duplicates() {
        let mut s = Soak::new("p@s.whatsapp.net".into(), 3, Duration::from_millis(10));
        for i in 1..=3 {
            s.items.entry(i).or_default().sent_at = Some(Instant::now());
        }
        s.next = 4;
        let run = s.run.clone();
        // Another run's messages and unrelated text are ignored.
        s.observe(&row("z", true, "tz-soak deadbeef 1/3", status::READ));
        s.observe(&row("y", false, "hello", 0));
        s.observe(&row("a", true, &s.text(1), status::SENT));
        s.observe(&row("a", true, &s.text(1), status::READ));
        s.observe(&row("b", true, &s.text(2), status::SENT));
        s.observe(&row("e1", false, &format!("tz-echo {run} 1/3"), 0));
        assert!(!s.done());
        s.observe(&row("e2", false, &format!("tz-echo {run} 2/3"), 0));
        s.observe(&row("c", true, &s.text(3), status::SENT));
        s.observe(&row("e3", false, &format!("tz-echo {run} 3/3"), 0));
        assert!(s.done());
        assert!(s.report().is_ok());
        assert_eq!(s.items[&1].ids.len(), 1);
        assert!(s.items[&1].read.is_some() && s.items[&2].read.is_none());

        // The same number stored under a second id, or echoed twice, fails.
        s.observe(&row("a2", true, &s.text(1), status::SENT));
        s.observe(&row("e3b", false, &format!("tz-echo {run} 3/3"), 0));
        assert!(s.report().is_err());
    }
}
