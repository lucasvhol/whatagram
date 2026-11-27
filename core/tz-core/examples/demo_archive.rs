//! Writes a synthetic archive for UI screenshots and manual testing (no real
//! WhatsApp data, no network).
//!
//! cargo run -p tz-core --example demo_archive -- DATA_DIR
//! then: set TELEZAP_DATA_DIR=DATA_DIR & set TELEZAP_OFFLINE=1 & Telezap.exe
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::PathBuf;

use tz_core::account::account_dirs;
use tz_core::content::kind;
use tz_core::store::{ChatRow, NewMessage, Store, chat_kind, status};

fn main() -> anyhow::Result<()> {
    let base = PathBuf::from(std::env::args().nth(1).expect("usage: demo_archive DATA_DIR"));
    let dirs = account_dirs(&base, 1);
    std::fs::create_dir_all(&dirs.root)?;
    let key = tz_core::keystore::archive_key("1", &dirs.archive_db())?;
    let mut store = Store::open(&dirs.archive_db(), &key)?;
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs() as i64;
    let me = "15550000000@s.whatsapp.net";

    let people = [
        ("15550000001@s.whatsapp.net", "Ada Lovelace"),
        ("15550000002@s.whatsapp.net", "Grace Hopper"),
        ("15550000003@s.whatsapp.net", "Alan Turing"),
        ("15550000004@s.whatsapp.net", "Katherine Johnson"),
        ("15550000005@s.whatsapp.net", "Dorothy Vaughan"),
        ("15550000006@s.whatsapp.net", "Linus"),
        ("15550000007@s.whatsapp.net", "Margaret Hamilton"),
    ];
    store.batch(|b| {
        b.set_meta("me_pn", me)?;
        for (i, (jid, name)) in people.iter().enumerate() {
            b.set_push_name(jid, name)?;
            b.upsert_chat(&ChatRow {
                id: jid.to_string(),
                name: None,
                kind: chat_kind::USER,
                last_ts: 0,
                unread: if i == 1 { 3 } else { 0 },
                pinned: if i == 0 { now } else { 0 },
                muted_until: 0,
                archived: false,
            })?;
        }
        b.upsert_chat(&ChatRow {
            id: "120363000000000001@g.us".into(),
            name: Some("Analytical Engine Club".into()),
            kind: chat_kind::GROUP,
            last_ts: 0,
            unread: 12,
            pinned: 0,
            muted_until: -1,
            archived: false,
        })?;

        let ada = people[0].0;
        let script: &[(bool, i64, i64, &str)] = &[
            (false, 2 * 86400 + 600, kind::TEXT, "Have you looked at the notes on the engine?"),
            (true, 2 * 86400 + 540, kind::TEXT, "Yes! Note G is remarkable. Computing Bernoulli numbers with a machine…"),
            (true, 2 * 86400 + 530, kind::TEXT, "I still think the loops could be expressed more clearly."),
            (false, 86400 + 3000, kind::IMAGE, "Diagram of the mill and the store"),
            (false, 86400 + 2990, kind::TEXT, "The mill does the arithmetic, the store holds the numbers."),
            (true, 86400 + 2000, kind::TEXT, "Like a processor and memory, then. Mixed scripts render fine too: שלום, مرحبا, 你好."),
            (false, 4000, kind::VOICE, ""),
            (false, 3900, kind::TEXT, "Short one."),
            (false, 3800, kind::TEXT, "Emoji \u{1F389}\u{1F44D}\u{1F3FD} \u{2764}\u{FE0F} \u{1F468}\u{200D}\u{1F469}\u{200D}\u{1F467} \u{1F1E7}\u{1F1F7} and a lone \u{2764}"),
            (false, 3700, kind::TEXT, "\u{1F602}"),
            (true, 3000, kind::TEXT, "This is a longer message to show how bubbles wrap across several lines when the text is wider than the maximum bubble width, with the time placed after the last line."),
            (true, 120, kind::TEXT, "Sent"),
            (true, 60, kind::TEXT, "Delivered"),
            (true, 30, kind::TEXT, "Read ✓"),
        ];
        for (i, (from_me, ago, k, text)) in script.iter().enumerate() {
            let id = format!("ADA{i:03}");
            let st = if !from_me {
                status::NONE
            } else if i == script.len() - 3 {
                status::SENT
            } else if i == script.len() - 2 {
                status::DELIVERED
            } else {
                status::READ
            };
            b.upsert_message(&NewMessage {
                chat: ada,
                id: &id,
                sender: if *from_me { me } else { ada },
                from_me: *from_me,
                ts: now - ago,
                kind: *k,
                text: (!text.is_empty()).then_some(*text),
                status: st,
                raw: None,
                ..Default::default()
            })?;
        }
        // M4: replies (one quoting our text, one quoting a photo), a forward, reactions.
        b.upsert_message(&NewMessage {
            chat: ada,
            id: "ADA_R1",
            sender: ada,
            ts: now - 2500,
            kind: kind::TEXT,
            text: Some("Agreed, Note G deserves its own chapter."),
            reply_id: Some("ADA001"),
            reply_sender: Some(me),
            ..Default::default()
        })?;
        b.upsert_message(&NewMessage {
            chat: ada,
            id: "ADA_R2",
            sender: me,
            from_me: true,
            ts: now - 2400,
            kind: kind::TEXT,
            text: Some("Can you send a sharper version of this?"),
            status: status::READ,
            reply_id: Some("ADA003"),
            reply_sender: Some(ada),
            ..Default::default()
        })?;
        b.upsert_message(&NewMessage {
            chat: ada,
            id: "ADA_F1",
            sender: ada,
            ts: now - 2300,
            kind: kind::TEXT,
            text: Some("The Analytical Engine weaves algebraic patterns just as the Jacquard loom weaves flowers and leaves."),
            forwarded: true,
            ..Default::default()
        })?;
        b.set_reaction(ada, "ADA001", ada, "\u{2764}\u{FE0F}", 1)?;
        b.set_reaction(ada, "ADA_R1", me, "\u{1F44D}", 2)?;
        b.set_reaction(ada, "ADA_R1", people[1].0, "\u{1F44D}", 3)?;
        b.set_reaction(ada, "ADA_R1", people[2].0, "\u{1F602}", 4)?;
        for (i, (jid, _)) in people.iter().enumerate().skip(1) {
            let id = format!("P{i}");
            b.upsert_message(&NewMessage {
                chat: jid,
                id: &id,
                sender: jid,
                from_me: i % 3 == 0,
                ts: now - (i as i64) * 7200,
                kind: if i == 4 { kind::DOCUMENT } else { kind::TEXT },
                text: Some(["See you at the lab tomorrow", "Compiler works!", "Thanks for the slides", "orbit_calc.pdf", "lunch?", "Apollo guidance code attached"][i - 1]),
                status: if i % 3 == 0 { status::DELIVERED } else { status::NONE },
                raw: None,
                ..Default::default()
            })?;
        }
        let group = "120363000000000001@g.us";
        for i in 0..40i64 {
            let (sender, from_me) = if i % 5 == 4 { (me, true) } else { (people[(i % 4) as usize].0, false) };
            let id = format!("G{i:03}");
            let text = format!("Group message {} about difference engines and punch cards", i + 1);
            b.upsert_message(&NewMessage {
                chat: group,
                id: &id,
                sender,
                from_me,
                ts: now - 600 + i * 10,
                kind: kind::TEXT,
                text: Some(&text),
                status: if from_me { status::READ } else { status::NONE },
                raw: None,
                ..Default::default()
            })?;
        }
        // An archived chat with unread messages, and a muted one.
        b.set_archived(people[6].0, true)?;
        b.add_unread(people[6].0, 1)?;
        b.set_muted(people[3].0, -1)?;
        Ok(())
    })?;
    println!("demo archive written to {}", dirs.archive_db().display());
    Ok(())
}
