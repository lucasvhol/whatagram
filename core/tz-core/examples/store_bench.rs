//! E4: encrypted store paging benchmark.
//!
//! cargo run --release -p tz-core --example store_bench [-- DIR]
//!
//! Builds an SQLCipher archive with one 200k-message chat plus 300 chats of
//! 1k messages (500k rows), then measures 50-message page queries at random
//! anchors from a read-only connection: first idle, then while a writer
//! commits batches concurrently (WAL). Prints p50/p95/p99/max.

use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::time::{Duration, Instant};

use rand::Rng;
use tz_core::store::{Anchor, NewMessage, Reader, Store, StoreKey};

const BIG_CHAT: &str = "big@s.whatsapp.net";
const BIG: i64 = 200_000;
const SMALL_CHATS: i64 = 300;
const SMALL: i64 = 1_000;
const QUERIES: usize = 2_000;

fn percentile(sorted: &[f64], p: f64) -> f64 {
    sorted[((sorted.len() as f64 - 1.0) * p).round() as usize]
}

fn report(label: &str, mut samples: Vec<f64>) {
    samples.sort_by(f64::total_cmp);
    println!(
        "{label:<38} n={:<5} p50={:.3}ms p95={:.3}ms p99={:.3}ms max={:.3}ms",
        samples.len(),
        percentile(&samples, 0.50),
        percentile(&samples, 0.95),
        percentile(&samples, 0.99),
        samples.last().unwrap()
    );
}

fn main() -> anyhow::Result<()> {
    let mut args = std::env::args().skip(1);
    let first = args.next();
    let shared_only = first.as_deref() == Some("--shared-only");
    let dir = (if shared_only { args.next() } else { first })
        .map(PathBuf::from)
        .unwrap_or_else(std::env::temp_dir);
    let key = StoreKey::from_bytes(rand::rng().random());
    if shared_only {
        return bench_shared(&dir, &key);
    }
    let path = dir.join("tz_store_bench.db");
    for ext in ["", "-wal", "-shm"] {
        let _ = std::fs::remove_file(format!("{}{ext}", path.display()));
    }
    let text = "A typical message body of moderate length, around eighty characters or so. ";

    // ---- populate
    let t = Instant::now();
    let mut store = Store::open(&path, &key)?;
    println!("open+schema: {:?}", t.elapsed());
    let t = Instant::now();
    // Chat rows, so the chat list below has something to list.
    store.batch(|b| {
        b.ensure_chat(BIG_CHAT, 0)?;
        for c in 0..SMALL_CHATS {
            b.ensure_chat(&format!("chat{c}@s.whatsapp.net"), 0)?;
        }
        Ok(())
    })?;
    let mut id = String::new();
    for chunk in 0..(BIG / 10_000) {
        store.batch(|b| {
            for i in chunk * 10_000..(chunk + 1) * 10_000 {
                id.clear();
                id.push_str(&format!("BIG{i:08}"));
                b.upsert_message(&NewMessage {
                    chat: BIG_CHAT, id: &id, sender: "peer", from_me: i % 2 == 0,
                    ts: 1_600_000_000 + i * 7, kind: 0, text: Some(text), status: 3, raw: Some(&[0u8; 120]), ..Default::default()
                })?;
            }
            Ok(())
        })?;
    }
    for c in 0..SMALL_CHATS {
        let chat = format!("chat{c}@s.whatsapp.net");
        store.batch(|b| {
            for i in 0..SMALL {
                let id = format!("S{c}-{i}");
                b.upsert_message(&NewMessage {
                    chat: &chat, id: &id, sender: "peer", from_me: false,
                    ts: 1_600_000_000 + i * 31, kind: 0, text: Some(text), status: 3, raw: Some(&[0u8; 120]), ..Default::default()
                })?;
            }
            Ok(())
        })?;
    }
    let rows = BIG + SMALL_CHATS * SMALL;
    let el = t.elapsed();
    println!("inserted {rows} rows in {el:?} ({:.0} rows/s, batches of 10k / 1k)", rows as f64 / el.as_secs_f64());
    let size = std::fs::metadata(&path)?.len() + std::fs::metadata(format!("{}-wal", path.display())).map(|m| m.len()).unwrap_or(0);
    println!("archive size: {:.1} MB", size as f64 / 1e6);

    // ---- reader open
    let t = Instant::now();
    let reader = Reader::open(&path, &key)?;
    println!("reader open (keyed, verified): {:?}", t.elapsed());
    assert_eq!(reader.message_count(BIG_CHAT)?, BIG);

    let mut rng = rand::rng();
    let run_queries = |reader: &Reader, rng: &mut rand::rngs::ThreadRng| -> anyhow::Result<(Vec<f64>, Vec<f64>, Vec<f64>)> {
        let (mut newest, mut before, mut around) = (Vec::new(), Vec::new(), Vec::new());
        for _ in 0..QUERIES {
            let t = Instant::now();
            let page = reader.messages_before(BIG_CHAT, None, 50)?;
            newest.push(t.elapsed().as_secs_f64() * 1e3);
            assert_eq!(page.len(), 50);

            let i = rng.random_range(100..BIG);
            let anchor = Anchor { ts: 1_600_000_000 + i * 7, seq: i + 1 };
            let t = Instant::now();
            let page = reader.messages_before(BIG_CHAT, Some(anchor), 50)?;
            before.push(t.elapsed().as_secs_f64() * 1e3);
            assert_eq!(page.len(), 50);

            let t = Instant::now();
            let page = reader.messages_around(BIG_CHAT, anchor, 50, 50)?;
            around.push(t.elapsed().as_secs_f64() * 1e3);
            assert!(page.len() >= 51);
        }
        Ok((newest, before, around))
    };

    let (a, b, c) = run_queries(&reader, &mut rng)?;
    println!("-- idle (no concurrent writer)");
    report("newest 50 (open chat)", a);
    report("50 before random anchor (scroll up)", b);
    report("50+1+50 around random anchor (jump)", c);

    let t = Instant::now();
    let chats = reader.chat_list(false, 0, 100)?;
    println!("chat list first 100: {:?} ({} rows)", t.elapsed(), chats.len());
    assert_eq!(chats.len(), 100, "the chat list is measured on real rows");

    // ---- concurrent writer: 100-message batches as fast as possible.
    let stop = Arc::new(AtomicBool::new(false));
    let written = Arc::new(AtomicU64::new(0));
    let writer = {
        let stop = stop.clone();
        let written = written.clone();
        std::thread::spawn(move || -> anyhow::Result<Vec<f64>> {
            let mut commits = Vec::new();
            let mut n = 0i64;
            while !stop.load(Ordering::Relaxed) {
                let t = Instant::now();
                store.batch(|b| {
                    for _ in 0..100 {
                        let id = format!("LIVE{n}");
                        b.upsert_message(&NewMessage {
                            chat: BIG_CHAT, id: &id, sender: "peer", from_me: false,
                            ts: 1_700_000_000 + n, kind: 0, text: Some("live"), status: 1, raw: None, ..Default::default()
                        })?;
                        n += 1;
                    }
                    Ok(())
                })?;
                commits.push(t.elapsed().as_secs_f64() * 1e3);
                written.fetch_add(100, Ordering::Relaxed);
            }
            Ok(commits)
        })
    };
    std::thread::sleep(Duration::from_millis(50));
    let (a, b, c) = run_queries(&reader, &mut rng)?;
    stop.store(true, Ordering::Relaxed);
    let commits = writer.join().unwrap()?;
    println!("-- with concurrent writer ({} rows committed during queries)", written.load(Ordering::Relaxed));
    report("newest 50 (open chat)", a);
    report("50 before random anchor (scroll up)", b);
    report("50+1+50 around random anchor (jump)", c);
    report("writer commit (100 rows)", commits);
    bench_shared(&dir, &key)
}

fn bench_shared(dir: &std::path::Path, key: &StoreKey) -> anyhow::Result<()> {
    use tz_core::store::shared_category::{FILES, MEDIA};
    // ---- shared media index benchmarks across 100 / 1k / 10k / 25k items
    for scale in [100i64, 1_000, 10_000, 25_000] {
        let bench_path = dir.join(format!("tz_shared_bench_{scale}.db"));
        for ext in ["", "-wal", "-shm"] {
            let _ = std::fs::remove_file(format!("{}{ext}", bench_path.display()));
        }
        let mut s = Store::open(&bench_path, key)?;
        let chat = "shared@s.whatsapp.net";
        let t_ins = Instant::now();
        for base in (0..scale).step_by(2_000) {
            let end = (base + 2_000).min(scale);
            s.batch(|b| {
                b.ensure_chat(chat, 0)?;
                for i in base..end {
                    let id = format!("SH{i:06}");
                    let (kind, body, raw): (i64, Option<&str>, Option<&[u8]>) = match i % 8 {
                        0 => (1, Some("caption https://example.com"), Some(&[0x0a, 0x00])),
                        1 => (5, Some("report.pdf"), None),
                        2 => (4, Some("track.mp3"), None),
                        3 => (3, None, None),
                        4 => (0, Some("check https://github.com/lucasvhol"), None),
                        5 => (2, None, Some(&[0x0a, 0x00])),
                        6 => (9, Some("Where next?"), None),
                        _ => (1, None, Some(&[0x0a, 0x00])),
                    };
                    b.upsert_message(&NewMessage {
                        chat, id: &id, sender: "peer", from_me: i % 2 == 0,
                        ts: 1_700_000_000 + i * 5, kind, text: body, status: 3, raw, ..Default::default()
                    })?;
                }
                Ok(())
            })?;
        }
        let r = Reader::open(&bench_path, key)?;
        println!("-- shared index, {scale} messages, build {:.1}ms", t_ins.elapsed().as_secs_f64() * 1e3);
        let deep_anchor = Anchor { ts: 1_700_000_000 + (scale / 10) * 5, seq: scale / 10 };
        let mid_anchor = Anchor { ts: 1_700_000_000 + (scale / 2) * 5, seq: scale / 2 };
        let measure = |label: &str, query: &mut dyn FnMut() -> anyhow::Result<()>| -> anyhow::Result<()> {
            query()?;
            let mut times = Vec::new();
            for _ in 0..120 {
                let start = Instant::now();
                query()?;
                times.push(start.elapsed().as_secs_f64() * 1e3);
            }
            report(label, times);
            Ok(())
        };
        measure("shared category counts", &mut || { r.shared_category_counts(chat)?; Ok(()) })?;
        measure("newest 60 media", &mut || { r.shared_media_page(chat, MEDIA, None, 60, true, None)?; Ok(()) })?;
        measure("deep page of 60", &mut || { r.shared_media_page(chat, MEDIA, Some(deep_anchor), 60, true, None)?; Ok(()) })?;
        measure("date jump", &mut || {
            r.shared_media_page(chat, MEDIA, Some(Anchor { ts: mid_anchor.ts, seq: 0 }), 60, true, None)?;
            Ok(())
        })?;
        measure("files matching report.pdf", &mut || { r.shared_media_page(chat, FILES, None, 60, true, Some("report.pdf"))?; Ok(()) })?;
        measure("viewer 24+1+24 items", &mut || { r.chat_media_window(chat, 0, Some(mid_anchor), 24, 24)?; Ok(()) })?;
        drop(r);
        drop(s);
        for ext in ["", "-wal", "-shm"] {
            let _ = std::fs::remove_file(format!("{}{ext}", bench_path.display()));
        }
    }
    Ok(())
}
