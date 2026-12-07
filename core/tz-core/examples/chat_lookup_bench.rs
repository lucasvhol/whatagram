//! PERF-01: one chat by id and the unread badge totals, against loading the
//! whole chat list (what the UI did before), on a 5,000-chat archive.
//!
//! cargo run --release -p tz-core --example chat_lookup_bench [-- DIR]

use std::path::PathBuf;
use std::time::Instant;

use rand::Rng;
use tz_core::store::{NewMessage, Reader, Store, StoreKey};

const CHATS: usize = 5_000;
const PER_CHAT: i64 = 20;
const RUNS: usize = 200;

fn report(label: &str, mut ms: Vec<f64>) {
    ms.sort_by(f64::total_cmp);
    let at = |p: f64| ms[((ms.len() as f64 - 1.0) * p).round() as usize];
    println!("{label:<44} p50={:.3}ms p95={:.3}ms max={:.3}ms", at(0.5), at(0.95), ms[ms.len() - 1]);
}

fn main() -> anyhow::Result<()> {
    let dir = std::env::args().nth(1).map(PathBuf::from).unwrap_or_else(std::env::temp_dir);
    let path = dir.join("tz_chat_lookup_bench.db");
    for ext in ["", "-wal", "-shm"] {
        let _ = std::fs::remove_file(format!("{}{ext}", path.display()));
    }
    let key = StoreKey::from_bytes(rand::rng().random());
    let mut store = Store::open(&path, &key)?;
    let ids: Vec<String> = (0..CHATS).map(|i| format!("1555{i:07}@s.whatsapp.net")).collect();
    for chunk in ids.chunks(500) {
        store.batch(|b| {
            for id in chunk {
                b.ensure_chat(id, 0)?;
                for n in 0..PER_CHAT {
                    b.upsert_message(&NewMessage {
                        chat: id,
                        id: &format!("{id}-{n}"),
                        sender: id,
                        from_me: n % 2 == 0,
                        ts: 1_700_000_000 + n,
                        text: Some("synthetic"),
                        ..Default::default()
                    })?;
                }
            }
            Ok(())
        })?;
    }
    store.batch(|b| {
        for (i, id) in ids.iter().enumerate() {
            if i % 7 == 0 {
                b.set_muted(id, if i % 2 == 0 { -1 } else { 0 })?;
            }
            if i % 3 == 0 {
                b.set_unread(id, (i % 5) as i64)?;
            }
        }
        Ok(())
    })?;
    drop(store);

    let reader = Reader::open(&path, &key)?;
    let mut rng = rand::rng();
    let (mut list, mut keyed, mut totals_list, mut totals) = (vec![], vec![], vec![], vec![]);
    for _ in 0..RUNS {
        let id = &ids[rng.random_range(0..CHATS)];
        let t = Instant::now();
        let found = [false, true]
            .into_iter()
            .flat_map(|a| reader.chat_list(a, 0, 100_000).unwrap())
            .find(|c| &c.chat.id == id);
        list.push(t.elapsed().as_secs_f64() * 1e3);
        let t = Instant::now();
        let one = reader.chat_row(id)?;
        keyed.push(t.elapsed().as_secs_f64() * 1e3);
        assert_eq!(found, one);

        let t = Instant::now();
        let all: i64 = [false, true]
            .into_iter()
            .flat_map(|a| reader.chat_list(a, 0, 100_000).unwrap())
            .map(|c| c.chat.unread)
            .sum();
        totals_list.push(t.elapsed().as_secs_f64() * 1e3);
        let t = Instant::now();
        let sum: i64 = reader.unread_chats()?.into_iter().map(|(n, _)| n).sum();
        totals.push(t.elapsed().as_secs_f64() * 1e3);
        assert_eq!(all, sum);
    }
    println!("{CHATS} chats, {} messages, {RUNS} runs", CHATS as i64 * PER_CHAT);
    report("chat by id: full list scan (before)", list);
    report("chat by id: chat_row (after)", keyed);
    report("unread totals: full list (before)", totals_list);
    report("unread totals: unread_chats (after)", totals);
    Ok(())
}
