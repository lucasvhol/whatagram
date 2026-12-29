//! Writes a synthetic archive for UI screenshots and manual testing (no real
//! WhatsApp data, no network).
//!
//! cargo run -p tz-core --example demo_archive -- DATA_DIR
//! then: set WHATAGRAM_DATA_DIR=DATA_DIR & set WHATAGRAM_OFFLINE=1 & Whatagram.exe
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::PathBuf;

use tz_core::account::account_dirs;
use tz_core::content::kind;
use tz_core::store::{ChatRow, NewMessage, Store, chat_kind, status};

/// A 24-bit BMP (Qt reads it like a JPEG): stands in for real photos.
fn bmp(w: u32, h: u32, color: impl Fn(u32, u32) -> [u8; 3]) -> Vec<u8> {
    let row = (w * 3).div_ceil(4) * 4;
    let size = 54 + row * h;
    let mut out = Vec::with_capacity(size as usize);
    out.extend_from_slice(b"BM");
    out.extend_from_slice(&size.to_le_bytes());
    out.extend_from_slice(&[0; 4]);
    out.extend_from_slice(&54u32.to_le_bytes());
    out.extend_from_slice(&40u32.to_le_bytes());
    out.extend_from_slice(&(w as i32).to_le_bytes());
    out.extend_from_slice(&(h as i32).to_le_bytes());
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&24u16.to_le_bytes());
    out.extend_from_slice(&[0; 24]);
    for y in (0..h).rev() {
        let start = out.len();
        for x in 0..w {
            let [r, g, b] = color(x, y);
            out.extend_from_slice(&[b, g, r]);
        }
        out.resize(start + row as usize, 0);
    }
    out
}

/// A sunset-like gradient with a sun, at any size (so the thumbnail and the
/// full image show the same picture).
fn scene(w: u32, h: u32) -> Vec<u8> {
    bmp(w, h, |x, y| {
        let fy = y as f32 / h as f32;
        let (dx, dy) = (x as f32 / w as f32 - 0.7, fy - 0.35);
        if dx * dx * 1.6 + dy * dy < 0.012 {
            return [255, 214, 102];
        }
        if fy > 0.7 {
            return [40, (70.0 + 60.0 * (1.0 - fy)) as u8, 110];
        }
        [(250.0 - 120.0 * fy) as u8, (120.0 + 60.0 * fy) as u8, (90.0 + 140.0 * fy) as u8]
    })
}

fn main() -> anyhow::Result<()> {
    let base = PathBuf::from(std::env::args().nth(1).expect("usage: demo_archive DATA_DIR [ACCOUNT]"));
    // A second demo account tests multiple accounts.
    let account: u32 = std::env::args().nth(2).and_then(|a| a.parse().ok()).unwrap_or(1);
    let dirs = account_dirs(&base, account);
    std::fs::create_dir_all(&dirs.root)?;
    let key = tz_core::keystore::archive_key(&account.to_string(), &dirs.archive_db())?;
    let mut store = Store::open(&dirs.archive_db(), &key)?;
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH)?.as_secs() as i64;
    let status_expiry_override = std::env::var("WHATAGRAM_DEMO_STATUS_TTL")
        .ok().and_then(|ttl| ttl.parse::<i64>().ok()).map(|ttl| now + ttl.clamp(0, 86_400));
    let status_expiry = |ts| status_expiry_override.unwrap_or(ts + 86_400);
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
        // GRP-01/02: a community with its announcements, our group and one to join.
        b.set_community("120363000000000099@g.us", "Engine Society", &[
            ("120363000000000098@g.us".into(), "Announcements".into(), 1, Some(40)),
            ("120363000000000001@g.us".into(), "Analytical Engine Club".into(), 0, Some(5)),
            ("120363000000000097@g.us".into(), "Difference Engine Builders".into(), 0, Some(12)),
        ])?;
        b.set_community_details("120363000000000099@g.us",
            Some("Builders of calculating engines. Plans and notes: https://example.org/engines"), Some(57))?;
        // CH-02: a channel we own (its role, followers and description).
        b.ensure_chat("120363000000000088@newsletter", chat_kind::NEWSLETTER)?;
        b.set_chat_name("120363000000000088@newsletter", "Engine Notes")?;
        b.set_meta("channel_facts/120363000000000088@newsletter", "2	1843	Updates from the Analytical Engine workshop.")?;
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
        // WHATAGRAM_DEMO_CONTACTS=1: an address book, with people who have no
        // chat (they are found by searching, accents or not).
        if std::env::var("WHATAGRAM_DEMO_CONTACTS").is_ok_and(|v| v == "1") {
            for (jid, name) in people.iter() {
                b.set_full_name(jid, name)?;
            }
            b.set_full_name("15550000021@s.whatsapp.net", "Zo\u{e9} Ch\u{e2}telet")?;
            b.set_full_name("15550000022@s.whatsapp.net", "Jo\u{e3}o Silva")?;
        }
        b.set_business_name(people[1].0, Some("Grace Hopper"), Some(true))?;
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
            (false, 25, kind::TEXT, "Formatting: *bold*, _italic_, ~struck~ and `code`. Link: https://example.com/a_b_c and ask @15550000002 about it."),
            (false, 3800, kind::TEXT, "Emoji \u{1F389}\u{1F44D}\u{1F3FD} \u{2764}\u{FE0F} \u{1F468}\u{200D}\u{1F469}\u{200D}\u{1F467} \u{1F1E7}\u{1F1F7} and a lone \u{2764}"),
            (false, 3700, kind::TEXT, "\u{1F602}"),
            (true, 3000, kind::TEXT, "This is a longer message to show how bubbles wrap across several lines when the text is wider than the maximum bubble width, with the time placed after the last line."),
            (false, 10, kind::TEXT, "> The engine might compose elaborate pieces of music
Quoting my notes. Call me on +1 555 000 0007 or visit www.example.org.
```let n = 7;
print(bernoulli(n))```"),
            (true, 120, kind::TEXT, "Sent"),
            (true, 60, kind::TEXT, "Delivered"),
            (true, 30, kind::TEXT, "Read ✓"),
            (false, 20, kind::TEXT, "❤️"),
            (true, 10, kind::TEXT, "😂👍"),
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
        // Forwarded many times, and a channel post forwarded into the chat.
        {
            use tz_core::whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
            use tz_core::whatsapp_rust::waproto::protobuf::Message as _;
            use tz_core::whatsapp_rust::waproto::whatsapp as wa;
            let mut many = wa::ContextInfo::default();
            many.is_forwarded = Some(true);
            many.forwarding_score = Some(7);
            let many_text = "Free punch cards for everyone who visits the lab this week!";
            let many_raw = wa::Message::text_with_context(many_text.to_owned(), many).encode_to_vec();
            b.upsert_message(&NewMessage {
                chat: ada,
                id: "ADA_F2",
                sender: ada,
                ts: now - 2250,
                kind: kind::TEXT,
                text: Some(many_text),
                raw: Some(&many_raw),
                forwarded: true,
                ..Default::default()
            })?;
            let mut channel = wa::ContextInfo::default();
            channel.is_forwarded = Some(true);
            channel.forwarding_score = Some(1);
            let mut origin = wa::context_info::ForwardedNewsletterMessageInfo::default();
            origin.newsletter_name = Some("Computing History".to_owned());
            origin.newsletter_jid = Some("120363000000000077@newsletter".to_owned());
            channel.forwarded_newsletter_message_info = Some(origin).into();
            let channel_text = "On this day in 1843, Ada Lovelace published her Notes on the Analytical Engine.";
            let channel_raw = wa::Message::text_with_context(channel_text.to_owned(), channel).encode_to_vec();
            b.upsert_message(&NewMessage {
                chat: ada,
                id: "ADA_F3",
                sender: ada,
                ts: now - 2200,
                kind: kind::TEXT,
                text: Some(channel_text),
                raw: Some(&channel_raw),
                forwarded: true,
                ..Default::default()
            })?;
        }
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
            // One of the unread ones @mentions us (the jump-to-mention button).
            let mention = i == 38;
            let text = if mention {
                "@15550000000 could you check the punch cards before Friday?".to_owned()
            } else {
                format!("Group message {} about difference engines and punch cards", i + 1)
            };
            let raw = mention.then(|| {
                use tz_core::whatsapp_rust::waproto::protobuf::Message as _;
                use tz_core::whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
                let mut context = tz_core::whatsapp_rust::waproto::whatsapp::ContextInfo::default();
                context.mentioned_jid = vec![me.to_owned()];
                tz_core::whatsapp_rust::waproto::whatsapp::Message::text_with_context(text.clone(), context).encode_to_vec()
            });
            b.upsert_message(&NewMessage {
                chat: group,
                id: &id,
                sender,
                from_me,
                ts: now - 600 + i * 10,
                kind: kind::TEXT,
                text: Some(&text),
                status: if from_me { status::READ } else { status::NONE },
                raw: raw.as_deref(),
                ..Default::default()
            })?;
        }
        // M5: media in Grace Hopper's chat: a cached photo (thumbnail +
        // full image in the encrypted cache), a video and a document that
        // are not downloaded, and a voice message.
        {
            use sha2::Digest as _;
            use tz_core::whatsapp_rust::waproto::protobuf::Message as _;
            use tz_core::whatsapp_rust::waproto::whatsapp as wa;
            let grace = people[1].0;
            let cache = tz_core::media::MediaCache::new(dirs.media_dir(), &key);
            // DEMO_PHOTO: a real picture, for example a very large one.
            let full = std::env::var("DEMO_PHOTO").ok().and_then(|p| std::fs::read(p).ok()).unwrap_or_else(|| scene(640, 400));
            let hash = sha2::Sha256::digest(&full).to_vec();
            let name: String = hash.iter().map(|b| format!("{b:02x}")).collect();
            cache.put(&name, &full)?;
            let mut image = wa::message::ImageMessage::default();
            image.width = Some(640);
            image.height = Some(400);
            image.file_sha256 = Some(hash);
            image.jpeg_thumbnail = Some(scene(32, 20));
            image.caption = Some("Sunset over the harbor".into());
            let mut photo = wa::Message::default();
            photo.image_message = image.into();
            let photo_raw = photo.encode_to_vec();
            if let Some(count) = std::env::var("WHATAGRAM_DEMO_GALLERY_ITEMS")
                .ok()
                .and_then(|value| value.parse::<i64>().ok())
            {
                // Omit the embedded preview so the visible pixels require a
                // decode from the same encrypted cache as normal media.
                let mut cached_photo = photo.clone();
                if let Some(image) = cached_photo.image_message.as_option_mut() {
                    image.jpeg_thumbnail = None;
                }
                let raw = cached_photo.encode_to_vec();
                for n in 0..count {
                    let id = format!("GALLERY{n:06}");
                    b.upsert_message(&NewMessage {
                        chat: grace,
                        id: &id,
                        sender: grace,
                        ts: now - 1 - (n / 4) * 86_400,
                        kind: kind::IMAGE,
                        raw: Some(&raw),
                        ..Default::default()
                    })?;
                }
            }
            // A wide panorama with fine stripes: shows whether the cropped
            // preview is decoded sharp or blown up from a smaller copy.
            let pano_raw = {
                let full = bmp(3000, 600, |x, y| {
                    let stripe = ((x / 3) + (y / 3)) % 2 == 0;
                    if stripe { [240, 240, 240] } else { [30, 60, 120] }
                });
                let hash = sha2::Sha256::digest(&full).to_vec();
                let name: String = hash.iter().map(|b| format!("{b:02x}")).collect();
                cache.put(&name, &full)?;
                let mut image = wa::message::ImageMessage::default();
                image.width = Some(3000);
                image.height = Some(600);
                image.file_sha256 = Some(hash);
                image.jpeg_thumbnail = Some(bmp(50, 10, |_, _| [128, 128, 160]));
                let mut m = wa::Message::default();
                m.image_message = image.into();
                m.encode_to_vec()
            };

            let mut video = wa::message::VideoMessage::default();
            video.width = Some(720);
            video.height = Some(1280);
            video.seconds = Some(83);
            video.file_sha256 = Some(vec![0x11; 32]);
            video.mimetype = Some("video/mp4".into());
            // A real clip when DEMO_VIDEO points at an .mp4 (else not downloaded).
            if let Some(clip) = std::env::var("DEMO_VIDEO").ok().and_then(|p| std::fs::read(p).ok()) {
                video.file_length = Some(clip.len() as u64);
                // DEMO_GIF: it is a GIF. DEMO_SLOW: it "downloads" for that
                // many seconds once the archive is written (see the end).
                video.gif_playback = std::env::var_os("DEMO_GIF").map(|_| true);
                if std::env::var_os("DEMO_SLOW").is_some() {
                    use whatsapp_rust::wacore::{download::MediaType, upload::MediaEncryptor};
                    let key = [0x42; 32];
                    let mut encryptor = MediaEncryptor::with_key_and_sidecar(key, MediaType::Video, true)?;
                    let mut sealed = Vec::new();
                    encryptor.update(&clip, &mut sealed);
                    video.streaming_sidecar = encryptor.finalize(&mut sealed)?.streaming_sidecar;
                    video.media_key = Some(key.to_vec());
                } else {
                    cache.put(&"11".repeat(32), &clip)?;
                }
            }
            video.jpeg_thumbnail = Some(scene(18, 32));
            let mut clip = wa::Message::default();
            clip.video_message = video.into();
            let clip_raw = clip.encode_to_vec();
            // View once: one received (only a placeholder), and a photo and
            // a video (with DEMO_VIDEO) we sent, which the viewer opens.
            if std::env::var_os("WHATAGRAM_DEMO_VIEW_ONCE").is_some() {
                b.upsert_message(&NewMessage {
                    chat: grace,
                    id: "ONCE_IN",
                    sender: grace,
                    ts: now,
                    kind: kind::VIEW_ONCE,
                    ..Default::default()
                })?;
                for (id, kind, raw, file, text) in [
                    ("ONCE_PHOTO", kind::IMAGE, &photo_raw, name.clone(), "Photo"),
                    ("ONCE_VIDEO", kind::VIDEO, &clip_raw, "11".repeat(32), "Video"),
                ] {
                    b.upsert_message(&NewMessage {
                        chat: grace,
                        id,
                        sender: "me@s.whatsapp.net",
                        from_me: true,
                        ts: now,
                        kind,
                        status: status::READ,
                        raw: Some(raw),
                        ..Default::default()
                    })?;
                    b.make_view_once(grace, id, text)?;
                    b.keep_own_view_once(grace, id, raw, &file)?;
                }
            }
            // As many chats as a real account has.
            if let Some(count) = std::env::var("WHATAGRAM_DEMO_MANY_CHATS").ok().and_then(|v| v.parse::<i64>().ok()) {
                for n in 0..count {
                    let jid = format!("1666{n:07}@s.whatsapp.net");
                    b.ensure_chat(&jid, chat_kind::USER)?;
                    b.set_push_name(&jid, &format!("Person {n}"))?;
                    for k in 0..3 {
                        b.upsert_message(&NewMessage {
                            chat: &jid,
                            id: &format!("MANY{n}-{k}"),
                            sender: &jid,
                            ts: now - 86_400 - n * 600 - k * 60,
                            text: Some("See you at the harbor tomorrow, bring the charts."),
                            ..Default::default()
                        })?;
                    }
                }
            }
            // A long chat: thousands of messages, one in four a photo and
            // one in eight a video.
            if let Some(count) = std::env::var("WHATAGRAM_DEMO_LONG_CHAT").ok().and_then(|v| v.parse::<i64>().ok()) {
                for n in 0..count {
                    let id = format!("LONG{n:06}");
                    let text = "An older message about the harbor, the tides and the lighthouse. ".repeat(1 + (n % 5) as usize);
                    b.upsert_message(&NewMessage {
                        chat: grace,
                        id: &id,
                        sender: grace,
                        ts: now - 40 * 86_400 - n * 900,
                        kind: if n % 4 == 0 { kind::IMAGE } else if n % 8 == 1 { kind::VIDEO } else { kind::TEXT },
                        raw: if n % 4 == 0 { Some(&photo_raw) } else if n % 8 == 1 { Some(&clip_raw) } else { None },
                        text: Some(&text),
                        ..Default::default()
                    })?;
                }
            }

            let mut document = wa::message::DocumentMessage::default();
            document.file_name = Some("COBOL-specification.pdf".into());
            document.file_length = Some(2_457_600);
            document.mimetype = Some("application/pdf".into());
            document.file_sha256 = Some(vec![0x22; 32]);
            let mut doc = wa::Message::default();
            doc.document_message = document.into();
            let doc_raw = doc.encode_to_vec();

            let mut audio = wa::message::AudioMessage::default();
            audio.ptt = Some(true);
            audio.seconds = Some(14);
            audio.file_sha256 = Some(vec![0x33; 32]);
            audio.mimetype = Some("audio/ogg; codecs=opus".into());
            // WhatsApp's loudness bars (64 values, 0..100).
            audio.waveform = Some((0..64u32).map(|i| ((i * 37 % 97) as f32 * 0.8 + 20.0 * ((i as f32) / 6.0).sin().abs()) as u8).collect());
            // A playable fixture when DEMO_VOICE is supplied.
            let voice_bytes = std::env::var("DEMO_VOICE")
                .ok()
                .and_then(|p| std::fs::read(p).ok())
                .unwrap_or_else(|| b"demo voice note".to_vec());
            if voice_bytes.starts_with(b"RIFF") && voice_bytes.get(8..12) == Some(b"WAVE") {
                audio.mimetype = Some("audio/wav".into());
            } else if voice_bytes.get(4..8) == Some(b"ftyp") {
                audio.mimetype = Some("audio/mp4".into());
            }
            cache.put(&"33".repeat(32), &voice_bytes)?;
            let mut voice = wa::Message::default();
            voice.audio_message = audio.into();
            let voice_raw = voice.encode_to_vec();
            // The same bytes as a music file (not push-to-talk): it plays
            // through the streaming cache reader instead of from memory.
            let song_raw = {
                let mut m = voice.clone();
                if let Some(a) = m.audio_message.as_option_mut() {
                    a.ptt = Some(false);
                    a.waveform = None;
                }
                m.encode_to_vec()
            };

            // A sticker (any image format Qt reads stands in for WebP).
            let sticker_bytes = std::env::var("DEMO_STICKER").ok()
                .and_then(|path| std::fs::read(path).ok()).unwrap_or_else(|| bmp(128, 128, |x, y| {
                let (dx, dy) = (x as i32 - 64, y as i32 - 64);
                if dx * dx + dy * dy < 56 * 56 { [255, 200, 60] } else { [255, 255, 255] }
            }));
            let sticker_hash = sha2::Sha256::digest(&sticker_bytes).to_vec();
            let sticker_name: String = sticker_hash.iter().map(|b| format!("{b:02x}")).collect();
            cache.put(&sticker_name, &sticker_bytes)?;
            let mut st = wa::message::StickerMessage::default();
            st.width = Some(128);
            st.height = Some(128);
            st.file_sha256 = Some(sticker_hash);
            st.mimetype = Some("image/webp".into());
            let mut sticker = wa::Message::default();
            sticker.sticker_message = st.into();
            let sticker_raw = sticker.encode_to_vec();
            // A sticker with sound (WhatsApp's, the sound not downloaded).
            let sound_sticker_raw = {
                let mut audio = wa::message::AudioMessage::default();
                audio.mimetype = Some("audio/ogg; codecs=opus".into());
                audio.seconds = Some(2);
                audio.file_sha256 = Some(vec![7; 32]);
                let mut m = sticker.clone();
                if let Some(st) = m.sticker_message.as_option_mut() {
                    st.audio = Some(wa::message::sticker_message::Audio::AudioMessage(Box::new(audio)));
                }
                m.encode_to_vec()
            };
            // ...and a favorite (synced from the phone in real use).
            b.set_favorite_sticker(&sticker_name, &sticker_raw, now)?;
            for (id, sender, from_me, ago, k, text, raw) in [
                ("GH_PHOTO", grace, false, 4600, kind::IMAGE, Some("Sunset over the harbor"), &photo_raw),
                ("GH_PANO", grace, false, 4590, kind::IMAGE, None, &pano_raw),
                ("GH_VIDEO", me, true, 4560, kind::VIDEO, None, &clip_raw),
                ("GH_DOC", grace, false, 4570, kind::DOCUMENT, Some("COBOL-specification.pdf"), &doc_raw),
                ("GH_VOICE", grace, false, 4700, kind::VOICE, None, &voice_raw),
                ("GH_SONG", grace, false, 4690, kind::AUDIO, None, &song_raw),
                ("GH_STICKER", grace, false, 4650, kind::STICKER, None, &sticker_raw),
                // One we sent back: it shows under Recent.
                ("GH_STICKER_ME", me, true, 4640, kind::STICKER, None, &sticker_raw),
                ("GH_STICKER_SOUND", grace, false, 60, kind::STICKER, None, &sound_sticker_raw),
            ] {
                b.upsert_message(&NewMessage {
                    chat: grace,
                    id,
                    sender,
                    from_me,
                    ts: now - ago,
                    kind: k,
                    text,
                    status: if from_me { status::READ } else { status::NONE },
                    raw: Some(raw),
                    ..Default::default()
                })?;
            }
            // A location (with WhatsApp's small map image) and a contact.
            {
                let alan = people[2].0;
                let mut loc = wa::message::LocationMessage::default();
                loc.degrees_latitude = Some(52.0406);
                loc.degrees_longitude = Some(-0.7594);
                loc.name = Some("Bletchley Park".into());
                loc.address = Some("Sherwood Dr, Bletchley, Milton Keynes".into());
                loc.jpeg_thumbnail = Some(scene(100, 60));
                let mut m = wa::Message::default();
                m.location_message = loc.into();
                b.upsert_message(&NewMessage {
                    chat: alan, id: "AT_LOC", sender: alan, from_me: false, ts: now - 200,
                    kind: kind::LOCATION, text: Some("Bletchley Park"), status: status::NONE,
                    raw: Some(&m.encode_to_vec()), ..Default::default()
                })?;
                let mut contact = wa::message::ContactMessage::default();
                contact.display_name = Some("Joan Clarke".into());
                contact.vcard = Some("BEGIN:VCARD\nVERSION:3.0\nFN:Joan Clarke\nTEL;type=CELL;waid=15550000009:+1 555-000-0009\nEND:VCARD".into());
                let mut m = wa::Message::default();
                m.contact_message = contact.into();
                b.upsert_message(&NewMessage {
                    chat: alan, id: "AT_CONTACT", sender: alan, from_me: false, ts: now - 190,
                    kind: kind::CONTACT, text: Some("Joan Clarke"), status: status::NONE,
                    raw: Some(&m.encode_to_vec()), ..Default::default()
                })?;
            }
            // zapfastX: an edit with its history, and a message its sender
            // deleted for everyone, kept here.
            {
                let alan = people[2].0;
                b.upsert_message(&NewMessage {
                    chat: alan, id: "AT_EDITED", sender: alan, from_me: false, ts: now - 165,
                    kind: kind::TEXT, text: Some("Meet at the lab at 4"), status: status::NONE,
                    ..Default::default()
                })?;
                b.edit_message(alan, "AT_EDITED", alan, "Meet at the lab at 5", now - 160)?;
                b.upsert_message(&NewMessage {
                    chat: alan, id: "AT_DELETED", sender: alan, from_me: false, ts: now - 150,
                    kind: kind::TEXT, text: Some("Forget what I said about the Enigma rotor settings"), status: status::NONE,
                    ..Default::default()
                })?;
                b.set_meta("keep_revoked", "1")?;
                b.revoke_message(alan, "AT_DELETED", alan, false)?;
                b.set_meta("keep_revoked", "0")?;
            }
            // A message waiting to go tomorrow (scheduled).
            b.add_scheduled(&tz_core::store::Scheduled {
                chat: people[0].0.into(),
                at: now + 86_400,
                text: "Happy birthday, Ada!".into(),
                ..Default::default()
            })?;
            // Calls kept in the chat.
            {
                let alan = people[2].0;
                for (id, from_me, ts, text) in [
                    ("CALL-1", true, now - 180, "Outgoing voice call	151"),
                    ("CALL-2", false, now - 175, "Missed video call	0"),
                    ("CALL-3", false, now - 170, "Incoming video call	3725"),
                ] {
                    b.upsert_message(&NewMessage {
                        chat: alan, id, sender: if from_me { me } else { alan }, from_me, ts,
                        kind: kind::CALL, text: Some(text), status: status::READ,
                        ..Default::default()
                    })?;
                }
            }
            // A text with a link preview (title, description, image).
            {
                let alan = people[2].0;
                let mut text = wa::message::ExtendedTextMessage::default();
                text.text = Some("The original paper: https://www.example.org/computable-numbers".into());
                text.matched_text = Some("https://www.example.org/computable-numbers".into());
                text.title = Some("On Computable Numbers, with an Application to the Entscheidungsproblem".into());
                text.description = Some("The 1936 paper that introduced the universal machine and the halting problem.".into());
                text.jpeg_thumbnail = Some(scene(60, 60));
                let mut m = wa::Message::default();
                m.extended_text_message = text.into();
                b.upsert_message(&NewMessage {
                    chat: alan, id: "AT_LINK", sender: alan, from_me: false, ts: now - 180,
                    kind: kind::TEXT, text: Some("The original paper: https://www.example.org/computable-numbers"),
                    status: status::NONE, raw: Some(&m.encode_to_vec()), ..Default::default()
                })?;
                // Business messages with buttons (WhatsApp's, under the text).
                let shown = |m: &wa::Message| match tz_core::content::classify(m) {
                    tz_core::content::Classified::Show { text, .. } => text,
                    _ => None,
                };
                {
                    use wa::hydrated_template_button::{HydratedButton, HydratedCallButton, HydratedQuickReplyButton, HydratedURLButton};
                    use wa::message::template_message::hydrated_four_row_template::Title;
                    let mut url = HydratedURLButton::default();
                    url.display_text = Some("Access".into());
                    url.url = Some("https://www.example.org/track/42".into());
                    let mut call = HydratedCallButton::default();
                    call.display_text = Some("Call us".into());
                    call.phone_number = Some("+15550000042".into());
                    let mut quick = HydratedQuickReplyButton::default();
                    quick.display_text = Some("Stop updates".into());
                    quick.id = Some("stop".into());
                    let mut hydrated = wa::message::template_message::HydratedFourRowTemplate::default();
                    hydrated.title = Some(Title::HydratedTitleText("Your order has shipped".into()));
                    hydrated.hydrated_content_text = Some("Order #42 is on its way and should arrive on Friday. Follow it with the link below.".into());
                    hydrated.hydrated_footer_text = Some("Bletchley Supplies".into());
                    for (i, button) in [
                        HydratedButton::UrlButton(Box::new(url)),
                        HydratedButton::CallButton(Box::new(call)),
                        HydratedButton::QuickReplyButton(Box::new(quick)),
                    ]
                    .into_iter()
                    .enumerate()
                    {
                        let mut b = wa::HydratedTemplateButton::default();
                        b.index = Some(i as u32);
                        b.hydrated_button = Some(button);
                        hydrated.hydrated_buttons.push(b);
                    }
                    let mut template = wa::message::TemplateMessage::default();
                    template.hydrated_template = hydrated.into();
                    let mut m = wa::Message::default();
                    m.template_message = template.into();
                    b.upsert_message(&NewMessage {
                        chat: alan, id: "AT_ORDER", sender: alan, from_me: false, ts: now - 175,
                        kind: kind::TEXT, text: shown(&m).as_deref(), status: status::NONE,
                        raw: Some(&m.encode_to_vec()), ..Default::default()
                    })?;
                }
                {
                    use wa::message::interactive_message::{Body, InteractiveMessage as Kind, NativeFlowMessage};
                    let mut flow = NativeFlowMessage::default();
                    let mut copy = wa::message::interactive_message::native_flow_message::NativeFlowButton::default();
                    copy.name = Some("cta_copy".into());
                    copy.button_params_json = Some(r#"{"display_text":"Copy code","copy_code":"ENIGMA10"}"#.into());
                    flow.buttons.push(copy);
                    let mut body = Body::default();
                    body.text = Some("Thanks for your order! Here is 10% off the next one.".into());
                    let mut interactive = wa::message::InteractiveMessage::default();
                    interactive.body = body.into();
                    interactive.interactive_message = Some(Kind::NativeFlowMessage(Box::new(flow)));
                    let mut m = wa::Message::default();
                    m.interactive_message = interactive.into();
                    b.upsert_message(&NewMessage {
                        chat: alan, id: "AT_COUPON", sender: alan, from_me: false, ts: now - 174,
                        kind: kind::TEXT, text: shown(&m).as_deref(), status: status::NONE,
                        raw: Some(&m.encode_to_vec()), ..Default::default()
                    })?;
                    let mut invite = wa::message::GroupInviteMessage::default();
                    invite.group_jid = Some("120363000000000009@g.us".into());
                    invite.invite_code = Some("demo".into());
                    invite.group_name = Some("Codebreakers".into());
                    let mut m = wa::Message::default();
                    m.group_invite_message = invite.into();
                    b.upsert_message(&NewMessage {
                        chat: alan, id: "AT_INVITE", sender: alan, from_me: false, ts: now - 173,
                        kind: kind::TEXT, text: shown(&m).as_deref(), status: status::NONE,
                        raw: Some(&m.encode_to_vec()), ..Default::default()
                    })?;
                    let mut event = wa::message::EventMessage::default();
                    event.name = Some("Hut 8 reunion".into());
                    event.description = Some("Bring your notes.".into());
                    event.start_time = Some(now + 3 * 86_400);
                    event.join_link = Some("https://call.whatsapp.com/video/demo".into());
                    let mut m = wa::Message::default();
                    m.event_message = event.into();
                    b.upsert_message(&NewMessage {
                        chat: alan, id: "AT_EVENT", sender: alan, from_me: false, ts: now - 172,
                        kind: kind::TEXT, text: shown(&m).as_deref(), status: status::NONE,
                        raw: Some(&m.encode_to_vec()), ..Default::default()
                    })?;
                }
            }
            // A poll in the group, with votes (ours on "Tuesday").
            {
                let group = "120363000000000001@g.us";
                let mut creation = wa::message::PollCreationMessage::default();
                creation.name = Some("When shall we meet?".into());
                for name in ["Monday", "Tuesday", "Friday"] {
                    let mut option = wa::message::poll_creation_message::Option::default();
                    option.option_name = Some(name.into());
                    creation.options.push(option);
                }
                creation.selectable_options_count = Some(1);
                let mut m = wa::Message::default();
                m.poll_creation_message_v3 = creation.into();
                let mut context = wa::MessageContextInfo::default();
                context.message_secret = Some(vec![9; 32]);
                m.message_context_info = context.into();
                b.upsert_message(&NewMessage {
                    chat: group, id: "AE_POLL", sender: people[0].0, from_me: false, ts: now - 30,
                    kind: kind::POLL, text: Some("When shall we meet?"), status: status::NONE,
                    raw: Some(&m.encode_to_vec()), ..Default::default()
                })?;
                let hash = |s: &str| tz_core::content::option_hash(s);
                b.set_poll_vote(group, "AE_POLL", people[0].0, &[hash("Tuesday")], 1)?;
                b.set_poll_vote(group, "AE_POLL", people[1].0, &[hash("Friday")], 1)?;
                b.set_poll_vote(group, "AE_POLL", people[2].0, &[hash("Tuesday")], 1)?;
                b.set_poll_vote(group, "AE_POLL", me, &[hash("Tuesday")], 1)?;
            }
            // Not listened to yet: shows the unheard dot.
            b.set_played(grace, "GH_VOICE", false)?;
            // An album: photos and a video sent together (one grid).
            for (n, (w, h)) in [(640u32, 400u32), (400, 640), (640, 480)].into_iter().enumerate() {
                let full = scene(w, h);
                let hash = sha2::Sha256::digest(&full).to_vec();
                let name: String = hash.iter().map(|b| format!("{b:02x}")).collect();
                cache.put(&name, &full)?;
                let mut image = wa::message::ImageMessage::default();
                image.width = Some(w);
                image.height = Some(h);
                image.file_sha256 = Some(hash);
                // Exercise the shared gallery's cache fallback on the first photo.
                image.jpeg_thumbnail = (n != 0).then(|| scene(w / 20, h / 20));
                let mut photo = wa::Message::default();
                photo.image_message = image.into();
                let id = format!("GH_ALBUM{n}");
                b.upsert_message(&NewMessage {
                    chat: grace,
                    id: &id,
                    sender: grace,
                    from_me: false,
                    ts: now - 4500 + n as i64,
                    kind: kind::IMAGE,
                    text: None,
                    status: status::NONE,
                    raw: Some(&photo.encode_to_vec()),
                    ..Default::default()
                })?;
                b.set_album(grace, &id, "GH_ALBUM")?;
            }
            b.upsert_message(&NewMessage {
                chat: grace,
                id: "GH_ALBUM_VIDEO",
                sender: grace,
                from_me: false,
                ts: now - 4497,
                kind: kind::VIDEO,
                raw: Some(&clip_raw),
                ..Default::default()
            })?;
            b.set_album(grace, "GH_ALBUM_VIDEO", "GH_ALBUM")?;
            // To the whole album (its header, which has no bubble) and to one photo.
            b.set_reaction(grace, "GH_ALBUM", grace, "\u{2764}\u{FE0F}", now * 1000 - 4000)?;
            b.set_reaction(grace, "GH_ALBUM2", me, "\u{1F44D}", now * 1000 - 3000)?;
            // Photos of ours in the group, reacted to as a whole and one by
            // one, and pinned as a whole; the chat's last messages.
            if std::env::var_os("WHATAGRAM_DEMO_OWN_ALBUM").is_some() {
                for (n, (w, h)) in [(640u32, 420u32), (420, 640), (600, 480)].into_iter().enumerate() {
                    let full = scene(w, h);
                    let hash = sha2::Sha256::digest(&full).to_vec();
                    let name: String = hash.iter().map(|b| format!("{b:02x}")).collect();
                    cache.put(&name, &full)?;
                    let mut image = wa::message::ImageMessage::default();
                    image.width = Some(w);
                    image.height = Some(h);
                    image.file_sha256 = Some(hash);
                    image.jpeg_thumbnail = Some(scene(w / 20, h / 20));
                    let mut photo = wa::Message::default();
                    photo.image_message = image.into();
                    let id = format!("AE_ALBUM{n}");
                    b.upsert_message(&NewMessage {
                        chat: group, id: &id, sender: me, from_me: true, ts: now - 20 + n as i64, kind: kind::IMAGE,
                        status: status::READ, raw: Some(&photo.encode_to_vec()), ..Default::default()
                    })?;
                    b.set_album(group, &id, "AE_ALBUM")?;
                }
                let at = now * 1000;
                b.set_reaction(group, "AE_ALBUM", me, "\u{2764}\u{FE0F}", at - 9000)?;
                b.set_reaction(group, "AE_ALBUM", people[0].0, "\u{2764}\u{FE0F}", at - 8000)?;
                b.set_reaction(group, "AE_ALBUM1", people[1].0, "\u{2764}\u{FE0F}", at - 7000)?;
                b.set_reaction(group, "AE_ALBUM2", people[2].0, "\u{1F44D}", at - 6000)?;
                b.set_pin(group, "AE_ALBUM", true, now, now + 86_400)?;
            }
            let status_chat = tz_core::store::STATUS_CHAT;
            b.ensure_chat(status_chat, chat_kind::STATUS)?;
            for (id, sender, kind, caption, raw) in [
                ("ST_PHOTO", grace, kind::IMAGE, Some("Sunset over the harbor"), &photo_raw),
                ("ST_VIDEO", people[3].0, kind::VIDEO, None, &clip_raw),
                ("ST_AUDIO", people[4].0, kind::VOICE, None, &voice_raw),
            ] {
                b.upsert_message(&NewMessage {
                    chat: status_chat, id, sender, ts: now - 60, kind, text: caption,
                    status: status::NONE, raw: Some(raw), ..Default::default()
                })?;
                b.set_expiry(status_chat, id, status_expiry(now - 60))?;
            }
        }
        // Statuses (stories) from the last day.
        {
            use tz_core::store::chat_kind;
            let status_chat = tz_core::store::STATUS_CHAT;
            b.ensure_chat(status_chat, chat_kind::STATUS)?;
            if std::env::var_os("WHATAGRAM_DEMO_MUTED_STATUS").is_some() {
                b.set_status_mute(people[0].0, true)?;
            }
            for (i, (sender, text)) in [
                (people[0].0, "Finished the notes on the Analytical Engine"),
                (people[0].0, "The engine might act upon other things besides number."),
                (people[2].0, "Can machines think?"),
            ]
            .into_iter()
            .enumerate()
            {
                let id = format!("ST{i}");
                b.upsert_message(&NewMessage {
                    chat: status_chat, id: &id, sender, from_me: false, ts: now - 3600 * (3 - i as i64),
                    kind: kind::TEXT, text: Some(text), status: status::NONE, raw: None, ..Default::default()
                })?;
                b.set_expiry(status_chat, &id, status_expiry(now - 3600 * (3 - i as i64)))?;
            }
            // Run again with this set: Ada posts another one, unseen.
            if std::env::var_os("WHATAGRAM_DEMO_NEW_STATUS").is_some() {
                b.upsert_message(&NewMessage {
                    chat: status_chat, id: "ST_NEW", sender: people[0].0, from_me: false, ts: now - 30,
                    kind: kind::TEXT, text: Some("One more note"), status: status::NONE, raw: None, ..Default::default()
                })?;
                b.set_expiry(status_chat, "ST_NEW", status_expiry(now - 30))?;
            }
        }
        // An archived chat with unread messages, and a muted one.
        b.set_archived(people[6].0, true)?;
        b.add_unread(people[6].0, 1)?;
        b.set_muted(people[3].0, -1)?;
        b.set_muted(people[1].0, now + 3 * 3600)?;
        // A message of ours that could not be sent (red mark, "Retry").
        b.upsert_message(&NewMessage {
            chat: people[3].0,
            id: "KJ_FAIL",
            sender: me,
            from_me: true,
            ts: now - 5,
            kind: kind::TEXT,
            text: Some("This one did not go through"),
            status: status::PENDING,
            ..Default::default()
        })?;
        b.advance_status(people[3].0, "KJ_FAIL", status::FAILED)?;
        // A disappearing message (its menu offers "Keep in Chat").
        b.upsert_message(&NewMessage {
            chat: people[5].0,
            id: "LI_KEEP",
            sender: people[5].0,
            ts: now - 2,
            kind: kind::TEXT,
            text: Some("This one disappears tomorrow"),
            ..Default::default()
        })?;
        b.set_expiry(people[5].0, "LI_KEEP", now + 86_400)?;
        // Reactions on Ada's newest message (the menu lists who reacted).
        b.set_reaction(people[0].0, "ADA008", people[0].0, "\u{2764}\u{FE0F}", now * 1000)?;
        b.set_reaction(people[0].0, "ADA008", me, "\u{1F44D}", now * 1000 - 5000)?;
        b.set_starred(people[0].0, "ADA008", true)?;
        b.set_marked_unread("15550000005@s.whatsapp.net", true)?;
        // Linus is blocked.
        b.set_blocklist(&[people[5].0.to_string()])?;
        // The group's details as fetched: we are an admin, Ada the owner.
        b.set_group_info(
            "120363000000000001@g.us",
            &tz_core::store::GroupInfo {
                description: "Notes, punch cards and the occasional Bernoulli number.".into(),
                settings: 8,
                my_role: 1,
                members: vec![
                    (people[0].0.to_string(), 2),
                    (me.to_string(), 1),
                    (people[1].0.to_string(), 1),
                    (people[2].0.to_string(), 0),
                    (people[3].0.to_string(), 0),
                ],
            },
        )?;
        // Message info for our newest group message.
        {
            let group = "120363000000000001@g.us";
            b.set_receipt(group, "G039", people[0].0, status::READ, now - 50)?;
            b.set_receipt(group, "G039", people[1].0, status::READ, now - 3600)?;
            b.set_receipt(group, "G039", people[2].0, status::DELIVERED, now - 7200)?;
            // One of the readers reacted, and so did we.
            b.set_reaction(group, "G039", people[0].0, "\u{1F44D}", (now - 45) * 1000)?;
            b.set_reaction(group, "G039", me, "\u{2764}\u{FE0F}", (now - 44) * 1000)?;
            b.set_reaction(group, "G037", people[2].0, "\u{1F44D}", (now - 43) * 1000)?;
            b.set_reaction(group, "G037", me, "\u{1F602}", (now - 42) * 1000)?;
            b.set_receipt(people[0].0, "ADA017", people[0].0, status::READ, now - 5)?;
        }
        // Group notes name people by number.
        b.insert_notice("120363000000000001@g.us", "NOTICE-demo", people[2].0, now - 30, "@15550000003 added @15550000004")?;
        // WHATAGRAM_DEMO_MENTIONS=1: chats whose newest message names us, by
        // privacy id and by number, or someone else; one of them is pinned.
        if std::env::var("WHATAGRAM_DEMO_MENTIONS").is_ok_and(|v| v == "1") {
            b.set_meta("me_lid", "223456789012345@lid")?;
            let group = "120363000000000001@g.us";
            let texts = [
                (group, people[1].0, "@223456789012345 can you bring the *punch cards*?"),
                (people[1].0, people[1].0, "@15550000000 and @15550000003 are on the list"),
                (people[4].0, people[4].0, "@15559999999 and @15550000000 are invited"),
            ];
            for (i, (chat, sender, text)) in texts.into_iter().enumerate() {
                b.upsert_message(&NewMessage {
                    chat,
                    id: &format!("MENTION{i}"),
                    sender,
                    ts: now - 20 + i as i64,
                    kind: kind::TEXT,
                    text: Some(text),
                    status: status::NONE,
                    ..Default::default()
                })?;
            }
            // Ours, new enough to edit, and a draft with a mention.
            b.upsert_message(&NewMessage {
                chat: people[3].0,
                id: "MENTION-OURS",
                sender: "15550000000@s.whatsapp.net",
                from_me: true,
                ts: now - 5,
                kind: kind::TEXT,
                text: Some("@15550000001 brings *two* drawings"),
                status: status::SENT,
                ..Default::default()
            })?;
            b.set_draft(group, "@15550000002 and @15550000003, see you at _five_", None, None, now)?;
            // Flags in a name and in a preview.
            b.set_chat_name(people[1].0, "Alan \u{1F1E7}\u{1F1F7} Turing")?;
            b.upsert_message(&NewMessage {
                chat: people[1].0,
                id: "FLAGS",
                sender: people[1].0,
                ts: now - 4,
                kind: kind::TEXT,
                text: Some("\u{1F1E7}\u{1F1F7} 2 x 1 \u{1F1F5}\u{1F1F9} \u{1F600} \u{1F3F4}\u{E0067}\u{E0062}\u{E0065}\u{E006E}\u{E0067}\u{E007F} next"),
                status: status::NONE,
                ..Default::default()
            })?;
            b.set_pin(group, "MENTION0", true, now - 10, now + 86_400)?;
            b.set_starred(group, "MENTION0", true)?;
        }
        // Two pinned messages in Ada's chat.
        b.set_pin(people[0].0, "ADA000", true, now - 100, now + 7 * 86400)?;
        b.set_pin(people[0].0, "ADA004", true, now - 50, now + 86400)?;
        // Disappearing messages on (7 days) in Katherine's chat.
        b.set_ephemeral(people[3].0, 7 * 86400)?;
        // An unsent draft in Alan's chat (shown as "Draft:" in the list).
        b.set_draft(people[2].0, "Shall we meet at *5 pm*?", None, None, now)?;
        Ok(())
    })?;
    println!("demo archive written to {}", dirs.archive_db().display());
    if let (Some(secs), Ok(clip)) = (
        std::env::var("DEMO_SLOW").ok().and_then(|s| s.parse::<u64>().ok()),
        std::env::var("DEMO_VIDEO"),
    ) {
        use std::io::Write as _;
        let clip = std::fs::read(clip)?;
        let cache = tz_core::media::MediaCache::new(dirs.media_dir(), &key);
        let mut writer = cache.writer(&"11".repeat(32), clip.len() as u64)?;
        let steps = (secs * 10).max(1);
        for piece in clip.chunks(clip.len() / steps as usize + 1) {
            writer.write_all(piece)?;
            std::thread::sleep(std::time::Duration::from_millis(100));
        }
        writer.commit()?;
        println!("the slow download is complete");
    }
    Ok(())
}
