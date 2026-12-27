//! Turns a WhatsApp `Message` protobuf into what the UI shows: a kind and a
//! text (body, caption, or nothing), plus the protocol actions that modify
//! other messages (edit, revoke) instead of being messages themselves.
// SPDX-License-Identifier: GPL-3.0-or-later

use whatsapp_rust::wacore::proto_helpers::MessageExt;
use whatsapp_rust::waproto::whatsapp as wa;

/// Content kinds stored in `messages.kind` and shown by the UI.
pub mod kind {
    pub const TEXT: i64 = 0;
    pub const IMAGE: i64 = 1;
    pub const VIDEO: i64 = 2;
    pub const VOICE: i64 = 3;
    pub const AUDIO: i64 = 4;
    pub const DOCUMENT: i64 = 5;
    pub const STICKER: i64 = 6;
    pub const LOCATION: i64 = 7;
    pub const CONTACT: i64 = 8;
    pub const POLL: i64 = 9;
    pub const REVOKED: i64 = 10;
    pub const UNSUPPORTED: i64 = 11;
    /// View-once media: its keys go to the phone only, so a linked device
    /// shows a placeholder.
    pub const VIEW_ONCE: i64 = 12;
    /// A call, recorded here when it ends (WhatsApp keeps calls in the
    /// chat). Text: its title, a tab, then the seconds it lasted.
    pub const CALL: i64 = 13;
    pub const RECOVERING: i64 = 14;
    /// A system note shown centered in the chat (text only).
    pub const NOTICE: i64 = 15;
}

#[derive(Debug, Clone, PartialEq)]
pub enum Classified {
    /// A message to store and show.
    Show { kind: i64, text: Option<String> },
    /// Replaces the text of an earlier message.
    Edit { target_id: String, text: String },
    /// Deletes an earlier message for everyone.
    Revoke { target_id: String },
    /// An encrypted poll vote for poll `target_id` (decrypted later with
    /// the poll's secret).
    PollVote { target_id: String, enc_payload: Vec<u8>, enc_iv: Vec<u8>, ts_ms: i64 },
    /// A message was pinned (for `secs`) or unpinned in the chat.
    Pin { target_id: String, pinned: bool, secs: i64 },
    /// The chat's disappearing-messages timer changed (seconds, 0 = off).
    Ephemeral { secs: i64 },
    /// Sets (or, with an empty emoji, removes) the sender's reaction.
    React { target_id: String, emoji: String, ts_ms: i64 },
    /// A disappearing message was kept in the chat (or no longer kept).
    Keep { target_id: String, keep: bool },
    /// Not shown in the timeline (reactions, key distribution, receipts in
    /// message form, app-state keys…). Reactions arrive in M4.
    Ignore,
}

fn non_empty(s: &Option<String>) -> Option<String> {
    s.as_ref().filter(|s| !s.trim().is_empty()).cloned()
}

fn edit_text(message: &wa::Message) -> Option<String> {
    if crate::privacy::phone_only(message) {
        return None;
    }
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    let base = message.get_base_message();
    if let Some(text) = base.text_content() {
        return Some(text.to_owned());
    }
    if let Some(m) = base.image_message.as_option() {
        return non_empty(&m.caption);
    }
    if let Some(m) = base.video_message.as_option().or(base.ptv_message.as_option()) {
        return non_empty(&m.caption);
    }
    if let Some(m) = base.document_message.as_option() {
        return non_empty(&m.caption);
    }
    None
}

/// Disappearing-messages timer stamped on a message (seconds, 0 = none).
pub fn expiration(message: &wa::Message) -> i64 {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    message
        .get_base_message()
        .context_info()
        .and_then(|c| c.expiration)
        .map_or(0, i64::from)
}

/// `album_parent` of a stored protobuf.
pub fn album_parent_raw(raw: &[u8]) -> Option<String> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    album_parent(&wa::Message::decode_from_slice(raw).ok()?)
}

/// What a location or contact message shows as a card.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Card {
    pub title: String,
    pub subtitle: String,
    pub latitude: f64,
    pub longitude: f64,
    /// Contact cards: the number to message (digits), if the vCard has one.
    pub phone: String,
    /// Locations: the small map image WhatsApp sends along.
    pub thumbnail: Vec<u8>,
}

/// A poll: its question and options; the tally is filled in from the
/// stored votes (each vote names options by their SHA-256).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Poll {
    pub name: String,
    pub options: Vec<String>,
    /// How many options one voter may pick (0 or 1: one).
    pub selectable: u32,
    pub counts: Vec<i64>,
    pub mine: Vec<bool>,
    pub voters: i64,
}

fn poll_creation(base: &wa::Message) -> Option<&wa::message::PollCreationMessage> {
    base.poll_creation_message
        .as_option()
        .or(base.poll_creation_message_v2.as_option())
        .or(base.poll_creation_message_v3.as_option())
}

/// The poll of a stored poll message.
pub fn poll(raw: &[u8]) -> Option<Poll> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    let creation = poll_creation(message.get_base_message())?;
    let options: Vec<String> = creation.options.iter().filter_map(|o| o.option_name.clone()).collect();
    Some(Poll {
        name: creation.name.clone().unwrap_or_default(),
        counts: vec![0; options.len()],
        mine: vec![false; options.len()],
        options,
        selectable: creation.selectable_options_count.unwrap_or(1),
        voters: 0,
    })
}

/// The poll's secret (votes are encrypted with keys derived from it).
pub fn poll_secret(raw: &[u8]) -> Option<Vec<u8>> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    [&message, message.get_base_message()]
        .into_iter()
        .find_map(|m| m.message_context_info.as_option()?.message_secret.clone())
        .filter(|s| s.len() == 32)
}

/// How a vote names an option: the SHA-256 of its text.
pub fn option_hash(option: &str) -> Vec<u8> {
    use sha2::Digest as _;
    sha2::Sha256::digest(option.as_bytes()).to_vec()
}

/// A link preview carried by a text message (WhatsApp sends the page's
/// title, description and a small image along with the text).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct LinkPreview {
    pub url: String,
    pub title: String,
    pub description: String,
    pub thumbnail: Vec<u8>,
}

/// The link preview of a stored text message, if it has one.
pub fn link_preview(raw: &[u8]) -> Option<LinkPreview> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    link_preview_of(&wa::Message::decode_from_slice(raw).ok()?)
}

fn link_preview_of(message: &wa::Message) -> Option<LinkPreview> {
    let text = message.get_base_message().extended_text_message.as_option()?;
    let url = text.matched_text.clone().unwrap_or_default();
    let title = text.title.clone().unwrap_or_default();
    let description = text.description.clone().unwrap_or_default();
    let thumbnail = text.jpeg_thumbnail.clone().unwrap_or_default();
    if title.trim().is_empty() && description.trim().is_empty() && (url.trim().is_empty() || thumbnail.is_empty()) {
        return None;
    }
    Some(LinkPreview {
        url,
        title,
        description,
        thumbnail,
    })
}

/// A sticker's sound (WhatsApp's stickers with audio), as a message of its
/// own (an AudioMessage), to download and play like a voice note.
pub fn sticker_audio_raw(raw: &[u8]) -> Option<Vec<u8>> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    let sticker = message.get_base_message().sticker_message.as_option()?;
    let wa::message::sticker_message::Audio::AudioMessage(audio) = sticker.audio.as_ref()? else { return None };
    let mut out = wa::Message::default();
    out.audio_message = (**audio).clone().into();
    Some(out.encode_to_vec())
}

/// The card of a stored location / contact message.
pub fn card(raw: &[u8]) -> Option<Card> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    let base = message.get_base_message();
    if let Some(m) = base.location_message.as_option() {
        return Some(Card {
            title: non_empty(&m.name).unwrap_or_else(|| "Location".into()),
            subtitle: m.address.clone().unwrap_or_default(),
            latitude: m.degrees_latitude.unwrap_or(0.),
            longitude: m.degrees_longitude.unwrap_or(0.),
            thumbnail: m.jpeg_thumbnail.clone().unwrap_or_default(),
            ..Default::default()
        });
    }
    if let Some(m) = base.live_location_message.as_option() {
        return Some(Card {
            title: "Live location".into(),
            subtitle: "Live updates are shown on the phone".into(),
            latitude: m.degrees_latitude.unwrap_or(0.),
            longitude: m.degrees_longitude.unwrap_or(0.),
            thumbnail: m.jpeg_thumbnail.clone().unwrap_or_default(),
            ..Default::default()
        });
    }
    if let Some(m) = base.contact_message.as_option() {
        let vcard = m.vcard.clone().unwrap_or_default();
        let phone = vcard_phone(&vcard);
        return Some(Card {
            title: non_empty(&m.display_name).unwrap_or_else(|| "Contact".into()),
            subtitle: if phone.is_empty() { String::new() } else { format!("+{phone}") },
            phone,
            ..Default::default()
        });
    }
    if let Some(m) = base.contacts_array_message.as_option() {
        // Several contacts: the first one's card, "and N others".
        let first = m.contacts.first();
        let name = first
            .and_then(|c| non_empty(&c.display_name))
            .or_else(|| non_empty(&m.display_name))
            .unwrap_or_else(|| "Contacts".into());
        let others = m.contacts.len().saturating_sub(1);
        let phone = first.map(|c| vcard_phone(c.vcard.as_deref().unwrap_or_default())).unwrap_or_default();
        return Some(Card {
            title: match others {
                0 => name,
                1 => format!("{name} and 1 other contact"),
                n => format!("{name} and {n} other contacts"),
            },
            subtitle: if phone.is_empty() { String::new() } else { format!("+{phone}") },
            phone,
            ..Default::default()
        });
    }
    None
}

/// The first phone number in a vCard: WhatsApp's `waid=` (the account's
/// number) when present, else the TEL value's digits.
pub fn vcard_phone(vcard: &str) -> String {
    for line in vcard.lines() {
        let upper = line.to_ascii_uppercase();
        if !upper.starts_with("TEL") && !upper.contains(".TEL") {
            continue;
        }
        if let Some(i) = upper.find("WAID=") {
            let digits: String = line[i + 5..].chars().take_while(char::is_ascii_digit).collect();
            if !digits.is_empty() {
                return digits;
            }
        }
        if let Some((_, value)) = line.split_once(':') {
            let digits: String = value.chars().filter(char::is_ascii_digit).collect();
            if digits.len() >= 6 {
                return digits;
            }
        }
    }
    String::new()
}

/// The album (its parent message id) a photo or video belongs to.
pub fn album_parent(message: &wa::Message) -> Option<String> {
    use wa::message_association::AssociationType;
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    [message, message.get_base_message()].into_iter().find_map(|m| {
        let association = m.message_context_info.as_option()?.message_association.as_option()?;
        if association.association_type != Some(AssociationType::MEDIA_ALBUM) {
            return None;
        }
        association.parent_message_key.as_option()?.id.clone().filter(|id| !id.is_empty())
    })
}

/// An album's header: no bubble of its own, but reactions to the whole
/// album name it.
pub fn is_album_header(message: &wa::Message) -> bool {
    message.album_message.as_option().is_some() || message.get_base_message().album_message.as_option().is_some()
}

/// Messages WhatsApp shows no bubble for, although they carry media: an
/// album's header (its photos are messages of their own), the HD or
/// original-quality copy sent next to a photo or video, the video half of
/// a motion photo, and "mentioned this group in a status" notices.
fn is_companion(message: &wa::Message) -> bool {
    use wa::message_association::AssociationType as A;
    let association = |m: &wa::Message| {
        m.message_context_info
            .as_option()
            .and_then(|c| c.message_association.as_option())
            .and_then(|a| a.association_type)
    };
    let child = message.associated_child_message.as_option().and_then(|w| w.message.as_option());
    let companion = |m: &wa::Message| {
        matches!(
            association(m),
            Some(
                A::MOTION_PHOTO
                    | A::HD_IMAGE_DUAL_UPLOAD
                    | A::HD_VIDEO_DUAL_UPLOAD
                    | A::HEVC_VIDEO_DUAL_UPLOAD
                    | A::AV1_VIDEO_DUAL_UPLOAD
                    | A::ORIGINAL_IMAGE_DUAL_UPLOAD
                    | A::ORIGINAL_VIDEO_DUAL_UPLOAD
            )
        )
    };
    let motion_child = child
        .and_then(|c| c.video_message.as_option())
        .and_then(|v| v.context_info.as_option())
        .and_then(|c| c.paired_media_type)
        == Some(wa::context_info::PairedMediaType::MOTION_PHOTO_CHILD);
    message.album_message.as_option().is_some()
        || message.group_status_mention_message.as_option().is_some()
        || motion_child
        || (child.is_some() && (companion(message) || child.is_some_and(companion)))
}

pub fn classify(message: &wa::Message) -> Classified {
    if crate::privacy::phone_only(message) {
        return Classified::Show { kind: kind::VIEW_ONCE, text: None };
    }
    if is_companion(message) {
        return Classified::Ignore;
    }
    let base = message.get_base_message();
    if base.album_message.as_option().is_some() || base.group_status_mention_message.as_option().is_some() {
        return Classified::Ignore;
    }

    if let Some(protocol) = base.protocol_message.as_option() {
        use wa::message::protocol_message::Type;
        let target = protocol.key.as_option().and_then(|k| k.id.clone());
        return match (protocol.r#type, target) {
            (Some(Type::REVOKE), Some(target_id)) => Classified::Revoke { target_id },
            (Some(Type::EPHEMERAL_SETTING), _) => {
                Classified::Ephemeral { secs: i64::from(protocol.ephemeral_expiration.unwrap_or(0)) }
            }
            (Some(Type::MESSAGE_EDIT), Some(target_id)) => {
                match protocol.edited_message.as_option().and_then(edit_text) {
                    Some(text) => Classified::Edit { target_id, text },
                    None => Classified::Ignore,
                }
            }
            _ => Classified::Ignore,
        };
    }
    if let Some(update) = base.poll_update_message.as_option() {
        let target = update.poll_creation_message_key.as_option().and_then(|k| k.id.clone());
        let vote = update.vote.as_option();
        return match (target, vote) {
            (Some(target_id), Some(vote)) => Classified::PollVote {
                target_id,
                enc_payload: vote.enc_payload.clone().unwrap_or_default(),
                enc_iv: vote.enc_iv.clone().unwrap_or_default(),
                ts_ms: update.sender_timestamp_ms.unwrap_or(0),
            },
            _ => Classified::Ignore,
        };
    }
    if let Some(keep) = base.keep_in_chat_message.as_option() {
        let Some(target_id) = keep.key.as_option().and_then(|k| k.id.clone()) else { return Classified::Ignore };
        return match keep.keep_type {
            Some(wa::KeepType::KEEP_FOR_ALL) => Classified::Keep { target_id, keep: true },
            Some(wa::KeepType::UNDO_KEEP_FOR_ALL) => Classified::Keep { target_id, keep: false },
            _ => Classified::Ignore,
        };
    }
    if let Some(pin) = base.pin_in_chat_message.as_option() {
        use wa::message::pin_in_chat_message::Type;
        let Some(target_id) = pin.key.as_option().and_then(|k| k.id.clone()) else { return Classified::Ignore };
        // How long the pin lasts rides along in the message's context.
        let secs = [message, base]
            .into_iter()
            .find_map(|m| m.message_context_info.as_option()?.message_add_on_duration_in_secs)
            .map_or(7 * 86_400, i64::from);
        return match pin.r#type {
            Some(Type::PIN_FOR_ALL) => Classified::Pin { target_id, pinned: true, secs },
            Some(Type::UNPIN_FOR_ALL) => Classified::Pin { target_id, pinned: false, secs: 0 },
            _ => Classified::Ignore,
        };
    }
    if let Some(reaction) = base.reaction_message.as_option() {
        return match reaction.key.as_option().and_then(|k| k.id.clone()) {
            Some(target_id) => Classified::React {
                target_id,
                emoji: reaction.text.clone().unwrap_or_default(),
                ts_ms: reaction.sender_timestamp_ms.unwrap_or(0),
            },
            None => Classified::Ignore,
        };
    }
    if base.sender_key_distribution_message.as_option().is_some() && base.text_content().is_none() {
        return Classified::Ignore;
    }
    if let Some(text) = base.text_content() {
        return Classified::Show { kind: kind::TEXT, text: Some(text.to_owned()) };
    }
    if let Some(m) = base.image_message.as_option() {
        return Classified::Show { kind: kind::IMAGE, text: non_empty(&m.caption) };
    }
    if let Some(m) = base.video_message.as_option().or(base.ptv_message.as_option()) {
        return Classified::Show { kind: kind::VIDEO, text: non_empty(&m.caption) };
    }
    if let Some(m) = base.audio_message.as_option() {
        let k = if m.ptt.unwrap_or(false) { kind::VOICE } else { kind::AUDIO };
        return Classified::Show { kind: k, text: None };
    }
    if let Some(m) = base.document_message.as_option() {
        let text = non_empty(&m.caption).or_else(|| non_empty(&m.file_name)).or_else(|| non_empty(&m.title));
        return Classified::Show { kind: kind::DOCUMENT, text };
    }
    if base.sticker_message.as_option().is_some() {
        return Classified::Show { kind: kind::STICKER, text: None };
    }
    if let Some(m) = base.location_message.as_option() {
        return Classified::Show { kind: kind::LOCATION, text: non_empty(&m.name) };
    }
    if base.live_location_message.as_option().is_some() {
        return Classified::Show { kind: kind::LOCATION, text: None };
    }
    if let Some(m) = base.contact_message.as_option() {
        return Classified::Show { kind: kind::CONTACT, text: non_empty(&m.display_name) };
    }
    if let Some(m) = base.contacts_array_message.as_option() {
        let text = non_empty(&m.display_name)
            .or_else(|| m.contacts.first().and_then(|c| non_empty(&c.display_name)))
            .map(|name| if m.contacts.len() > 1 { format!("{name} +{}", m.contacts.len() - 1) } else { name });
        return Classified::Show { kind: kind::CONTACT, text };
    }
    if let Some(m) = base
        .poll_creation_message
        .as_option()
        .or(base.poll_creation_message_v2.as_option())
        .or(base.poll_creation_message_v3.as_option())
    {
        return Classified::Show { kind: kind::POLL, text: non_empty(&m.name) };
    }
    if let Some(text) = business_text(base) {
        return Classified::Show { kind: kind::TEXT, text: Some(text) };
    }
    if let Some(text) = other_text(base) {
        return Classified::Show { kind: kind::TEXT, text: Some(text) };
    }
    if is_hidden(base) {
        return Classified::Ignore;
    }
    if base.sender_key_distribution_message.as_option().is_some()
        || base.message_context_info.as_option().is_some() && is_effectively_empty(base)
    {
        return Classified::Ignore;
    }
    Classified::Show { kind: kind::UNSUPPORTED, text: None }
}

/// What a business button does when clicked (`Button::kind`).
pub mod button_kind {
    /// Opens `target` (a web address).
    pub const URL: i32 = 0;
    /// Calls `target` (a phone number).
    pub const CALL: i32 = 1;
    /// Copies `target` (a code) to the clipboard.
    pub const COPY: i32 = 2;
    /// Sends a reply naming the button.
    pub const REPLY: i32 = 3;
    /// Opens the message's list of options to pick one.
    pub const LIST: i32 = 4;
    /// Something only the phone does (a catalog, a payment, a form).
    pub const PHONE: i32 = 5;
    /// Joins the group a group invite message invites to.
    pub const JOIN: i32 = 6;
    /// Answers an event: `target` is "going" or "not_going" (EVT-01).
    pub const RSVP: i32 = 7;
}

/// A business message's button, drawn under its text.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Button {
    pub label: String,
    pub kind: i32,
    /// The address, number or code (URL, CALL, COPY), else empty.
    pub target: String,
    /// The id the business gave the button (sent back by a REPLY).
    pub id: String,
}

/// One option of a list message (or of a native-flow single select).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct ListRow {
    pub section: String,
    pub title: String,
    pub description: String,
    pub id: String,
}

fn trimmed(text: Option<&String>) -> Option<String> {
    text.map(|t| t.trim()).filter(|t| !t.is_empty()).map(str::to_owned)
}

/// A native-flow button's parameters (`{"display_text": "Access", "url": ...}`).
fn flow_params(b: &wa::message::interactive_message::native_flow_message::NativeFlowButton) -> serde_json::Value {
    b.button_params_json.as_deref().and_then(|j| serde_json::from_str(j).ok()).unwrap_or_default()
}

fn json_str(v: &serde_json::Value, key: &str) -> String {
    v.get(key).and_then(|v| v.as_str()).map(|s| s.trim().to_owned()).unwrap_or_default()
}

fn interactive_message(base: &wa::Message) -> Option<&wa::message::InteractiveMessage> {
    use wa::message::template_message::Format;
    base.interactive_message.as_option().or_else(|| {
        match &base.template_message.as_option()?.format {
            Some(Format::InteractiveMessageTemplate(message)) => Some(&**message),
            _ => None,
        }
    })
}

fn native_flow(base: &wa::Message) -> Option<&wa::message::interactive_message::NativeFlowMessage> {
    use wa::message::interactive_message::InteractiveMessage as Kind;
    match &interactive_message(base)?.interactive_message {
        Some(Kind::NativeFlowMessage(flow)) => Some(&**flow),
        _ => None,
    }
}

fn hydrated_template(base: &wa::Message) -> Option<&wa::message::template_message::HydratedFourRowTemplate> {
    use wa::message::template_message::Format;
    let t = base.template_message.as_option()?;
    match &t.format {
        Some(Format::HydratedFourRowTemplate(h)) => Some(&**h),
        Some(Format::InteractiveMessageTemplate(_)) => None,
        _ => t.hydrated_template.as_option(),
    }
}

/// The buttons of a business message, in order (empty for other kinds).
fn buttons_of(base: &wa::Message) -> Vec<Button> {
    let mut out = Vec::new();
    let mut push = |label: Option<&String>, kind: i32, target: Option<&String>, id: Option<&String>| {
        let target = trimmed(target).unwrap_or_default();
        let Some(label) = trimmed(label).or_else(|| (!target.is_empty()).then(|| target.clone())) else { return };
        out.push(Button { label, kind, target, id: trimmed(id).unwrap_or_default() });
    };
    if let Some(h) = hydrated_template(base) {
        use wa::hydrated_template_button::HydratedButton;
        for b in &h.hydrated_buttons {
            match &b.hydrated_button {
                Some(HydratedButton::UrlButton(u)) => push(u.display_text.as_ref(), button_kind::URL, u.url.as_ref(), None),
                Some(HydratedButton::CallButton(c)) => {
                    push(c.display_text.as_ref(), button_kind::CALL, c.phone_number.as_ref(), None)
                }
                Some(HydratedButton::QuickReplyButton(q)) => {
                    push(q.display_text.as_ref(), button_kind::REPLY, None, q.id.as_ref())
                }
                _ => {}
            }
        }
    } else if let Some(flow) = native_flow(base) {
        for b in &flow.buttons {
            let params = flow_params(b);
            // A single select names its button "title".
            let label = [json_str(&params, "display_text"), json_str(&params, "title")]
                .into_iter()
                .find(|l| !l.is_empty());
            let id = Some(json_str(&params, "id"));
            let (kind, target) = match b.name.as_deref().unwrap_or_default() {
                "cta_url" => (button_kind::URL, json_str(&params, "url")),
                "cta_call" => (button_kind::CALL, json_str(&params, "phone_number")),
                "cta_copy" => (button_kind::COPY, json_str(&params, "copy_code")),
                "quick_reply" => (button_kind::REPLY, String::new()),
                "single_select" => (button_kind::LIST, String::new()),
                _ if !json_str(&params, "url").is_empty() => (button_kind::URL, json_str(&params, "url")),
                _ => (button_kind::PHONE, String::new()),
            };
            if kind == button_kind::URL && target.is_empty() {
                continue;
            }
            push(label.as_ref(), kind, Some(&target), id.as_ref());
        }
    } else if let Some(m) = base.buttons_message.as_option() {
        for b in &m.buttons {
            push(
                b.button_text.as_option().and_then(|t| t.display_text.as_ref()),
                button_kind::REPLY,
                None,
                b.button_id.as_ref(),
            );
        }
    } else if base.group_invite_message.as_option().is_some() {
        push(Some(&"Join group".to_owned()), button_kind::JOIN, None, None);
    } else if let Some(m) = base.event_message.as_option().filter(|m| m.is_canceled != Some(true)) {
        if m.join_link.as_deref().is_some_and(|l| !l.trim().is_empty()) {
            push(Some(&"Join call".to_owned()), button_kind::URL, m.join_link.as_ref(), None);
        }
        push(Some(&"Going".to_owned()), button_kind::RSVP, Some(&"going".to_owned()), None);
        push(Some(&"Can't go".to_owned()), button_kind::RSVP, Some(&"not_going".to_owned()), None);
    } else if let Some(m) = base.event_invite_message.as_option().filter(|m| m.is_canceled != Some(true) && m.call_link.as_deref().is_some_and(|l| !l.trim().is_empty())) {
        push(Some(&"Join call".to_owned()), button_kind::URL, m.call_link.as_ref(), None);
    } else if let Some(m) = base.list_message.as_option() {
        let fallback = "Options".to_owned();
        push(m.button_text.as_ref().filter(|t| !t.trim().is_empty()).or(Some(&fallback)), button_kind::LIST, None, None);
    }
    out
}

/// The buttons of a stored business message.
pub fn buttons(raw: &[u8]) -> Vec<Button> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    match wa::Message::decode_from_slice(raw) {
        Ok(message) => buttons_of(message.get_base_message()),
        Err(_) => Vec::new(),
    }
}

/// A stored text message's link preview and business buttons, decoded once.
pub fn text_extras(raw: &[u8]) -> (Option<LinkPreview>, Vec<Button>) {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let Ok(message) = wa::Message::decode_from_slice(raw) else { return (None, Vec::new()) };
    (link_preview_of(&message), buttons_of(message.get_base_message()))
}

/// The options of a list message, or of its button `index` when that is a
/// native-flow single select.
pub fn list_rows(raw: &[u8], index: usize) -> Vec<ListRow> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let Ok(message) = wa::Message::decode_from_slice(raw) else { return Vec::new() };
    let base = message.get_base_message();
    let mut rows = Vec::new();
    if let Some(m) = base.list_message.as_option() {
        for section in &m.sections {
            let title = section.title.clone().unwrap_or_default();
            for row in &section.rows {
                rows.push(ListRow {
                    section: title.clone(),
                    title: row.title.clone().unwrap_or_default(),
                    description: row.description.clone().unwrap_or_default(),
                    id: row.row_id.clone().unwrap_or_default(),
                });
            }
        }
    } else if let Some(b) = native_flow(base).and_then(|f| f.buttons.get(index)) {
        let params = flow_params(b);
        for section in params.get("sections").and_then(|s| s.as_array()).into_iter().flatten() {
            let title = json_str(section, "title");
            for row in section.get("rows").and_then(|r| r.as_array()).into_iter().flatten() {
                rows.push(ListRow {
                    section: title.clone(),
                    title: json_str(row, "title"),
                    description: json_str(row, "description"),
                    id: json_str(row, "id"),
                });
            }
        }
    }
    rows.retain(|r| !r.title.is_empty());
    rows
}

/// The reply WhatsApp sends when button `index` of a stored business
/// message is clicked (or, for a list, its option `row` is picked), quoting
/// it with `context`. Also returns the text the reply shows.
pub fn button_reply(raw: &[u8], index: usize, row: Option<usize>, context: wa::ContextInfo) -> Option<(wa::Message, String)> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    let base = message.get_base_message();
    let mut out = wa::Message::default();
    if let Some(row) = row {
        let picked = list_rows(raw, index).into_iter().nth(row)?;
        if base.list_message.as_option().is_some() {
            use wa::message::list_response_message::{ListType, SingleSelectReply};
            let mut reply = wa::message::ListResponseMessage::default();
            reply.title = Some(picked.title.clone());
            if !picked.description.is_empty() {
                reply.description = Some(picked.description.clone());
            }
            reply.list_type = Some(ListType::SINGLE_SELECT);
            let mut select = SingleSelectReply::default();
            select.selected_row_id = Some(picked.id.clone());
            reply.single_select_reply = select.into();
            reply.context_info = context.into();
            out.list_response_message = reply.into();
        } else {
            out.interactive_response_message =
                interactive_response(&picked.title, "single_select", &picked.id, context).into();
        }
        return Some((out, picked.title));
    }
    let button = buttons_of(base).into_iter().nth(index).filter(|b| b.kind == button_kind::REPLY)?;
    if let Some(h) = hydrated_template(base) {
        // The quick reply's own index among the template's buttons.
        use wa::hydrated_template_button::HydratedButton;
        let template_index = h
            .hydrated_buttons
            .iter()
            .find(|b| match &b.hydrated_button {
                Some(HydratedButton::QuickReplyButton(q)) => {
                    q.display_text.as_deref().map(str::trim) == Some(button.label.as_str())
                }
                _ => false,
            })
            .and_then(|b| b.index)
            .unwrap_or(index as u32);
        let mut reply = wa::message::TemplateButtonReplyMessage::default();
        reply.selected_id = Some(button.id.clone());
        reply.selected_display_text = Some(button.label.clone());
        reply.selected_index = Some(template_index);
        reply.context_info = context.into();
        out.template_button_reply_message = reply.into();
    } else if base.buttons_message.as_option().is_some() {
        use wa::message::buttons_response_message::{Response, Type};
        let mut reply = wa::message::ButtonsResponseMessage::default();
        reply.selected_button_id = Some(button.id.clone());
        reply.response = Some(Response::SelectedDisplayText(button.label.clone()));
        reply.r#type = Some(Type::DISPLAY_TEXT);
        reply.context_info = context.into();
        out.buttons_response_message = reply.into();
    } else if native_flow(base).is_some() {
        out.interactive_response_message = interactive_response(&button.label, "quick_reply", &button.id, context).into();
    } else {
        return None;
    }
    Some((out, button.label))
}

fn interactive_response(text: &str, name: &str, id: &str, context: wa::ContextInfo) -> wa::message::InteractiveResponseMessage {
    use wa::message::interactive_response_message::{Body, InteractiveResponseMessage as Kind, NativeFlowResponseMessage};
    let mut body = Body::default();
    body.text = Some(text.to_owned());
    let mut flow = NativeFlowResponseMessage::default();
    flow.name = Some(name.to_owned());
    flow.params_json = Some(serde_json::json!({ "id": id }).to_string());
    flow.version = Some(3);
    let mut reply = wa::message::InteractiveResponseMessage::default();
    reply.body = body.into();
    reply.interactive_response_message = Some(Kind::NativeFlowResponseMessage(Box::new(flow)));
    reply.context_info = context.into();
    reply
}

/// A stored group invite message's group, code and expiry (unix seconds).
pub fn group_invite(raw: &[u8]) -> Option<(String, String, i64)> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    let m = message.get_base_message().group_invite_message.as_option()?;
    Some((m.group_jid.clone()?, m.invite_code.clone()?, m.invite_expiration.unwrap_or(0)))
}

/// Whether a message is a business message with buttons.
pub fn is_business(base: &wa::Message) -> bool {
    base.template_message.as_option().is_some()
        || base.interactive_message.as_option().is_some()
        || base.buttons_message.as_option().is_some()
        || base.list_message.as_option().is_some()
}

/// Businesses' messages with buttons (an order's tracking with "Access",
/// a booking with "Call", a menu): their title, text and footer; the
/// buttons are drawn under it (`buttons`). Also the replies to such
/// buttons. None for other kinds.
fn business_text(base: &wa::Message) -> Option<String> {
    let mut lines: Vec<String> = Vec::new();
    let mut add = |text: Option<&String>| {
        if let Some(t) = trimmed(text) {
            lines.push(t);
        }
    };
    if let Some(h) = hydrated_template(base) {
        use wa::message::template_message::hydrated_four_row_template::Title;
        if let Some(Title::HydratedTitleText(title)) = &h.title {
            add(Some(title));
        }
        add(h.hydrated_content_text.as_ref());
        add(h.hydrated_footer_text.as_ref());
    } else if let Some(m) = interactive_message(base) {
        if let Some(header) = m.header.as_option() {
            add(header.title.as_ref());
            add(header.subtitle.as_ref());
        }
        add(m.body.as_option().and_then(|b| b.text.as_ref()));
        add(m.footer.as_option().and_then(|f| f.text.as_ref()));
    } else if let Some(m) = base.buttons_message.as_option() {
        use wa::message::buttons_message::Header;
        if let Some(Header::Text(text)) = &m.header {
            add(Some(text));
        }
        add(m.content_text.as_ref());
        add(m.footer_text.as_ref());
    } else if let Some(m) = base.list_message.as_option() {
        add(m.title.as_ref());
        add(m.description.as_ref());
        add(m.footer_text.as_ref());
    } else if let Some(m) = base.group_invite_message.as_option() {
        let name = trimmed(m.group_name.as_ref()).unwrap_or_else(|| "a group".into());
        add(Some(&format!("Invitation to join *{name}*")));
        add(m.caption.as_ref());
    } else if let Some(m) = base.template_button_reply_message.as_option() {
        add(m.selected_display_text.as_ref());
    } else if let Some(m) = base.buttons_response_message.as_option() {
        use wa::message::buttons_response_message::Response;
        if let Some(Response::SelectedDisplayText(text)) = &m.response {
            add(Some(text));
        }
    } else if let Some(m) = base.interactive_response_message.as_option() {
        add(m.body.as_option().and_then(|b| b.text.as_ref()));
    } else if let Some(m) = base.list_response_message.as_option() {
        add(m.title.as_ref());
    } else {
        return None;
    }
    if lines.is_empty() {
        // Only buttons: their labels stand for the text (the chat list).
        lines = buttons_of(base).into_iter().map(|b| b.label).collect();
    }
    (!lines.is_empty()).then(|| lines.join("\n"))
}

/// Whether the PC's clock shows AM and PM (set by the app at start).
static TWELVE_HOURS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

pub fn set_twelve_hours(on: bool) {
    TWELVE_HOURS.store(on, std::sync::atomic::Ordering::Relaxed);
}

/// A moment as WhatsApp shows it in a message, in local time
/// ("Sat, Nov 29 at 14:00", or "at 2:00 PM" where clocks show that).
fn when(secs: i64) -> Option<String> {
    let at = time::OffsetDateTime::from_unix_timestamp(secs).ok()?;
    let at = match time::UtcOffset::current_local_offset() {
        Ok(offset) => at.to_offset(offset),
        Err(_) => at,
    };
    if TWELVE_HOURS.load(std::sync::atomic::Ordering::Relaxed) {
        at.format(time::macros::format_description!(
            "[weekday repr:short], [month repr:short] [day padding:none] at [hour repr:12 padding:none]:[minute] [period]"
        ))
    } else {
        at.format(time::macros::format_description!(
            "[weekday repr:short], [month repr:short] [day padding:none] at [hour]:[minute]"
        ))
    }
    .ok()
}

/// An amount in thousandths (WhatsApp's `amount1000`) with its currency.
fn money(amount1000: i64, currency: Option<&String>) -> String {
    let currency = currency.map(String::as_str).unwrap_or_default();
    format!("{currency} {:.2}", amount1000 as f64 / 1000.).trim().to_owned()
}

/// Messages shown as text with what WhatsApp shows of them (events,
/// products, orders, payments, scheduled calls, sticker packs, poll
/// results, channel admin invitations). None for other kinds.
fn other_text(base: &wa::Message) -> Option<String> {
    let mut lines: Vec<String> = Vec::new();
    let mut add = |text: Option<String>| {
        if let Some(t) = text.map(|t| t.trim().to_owned()).filter(|t| !t.is_empty()) {
            lines.push(t);
        }
    };
    if let Some(m) = base.event_message.as_option() {
        let name = trimmed(m.name.as_ref()).unwrap_or_else(|| "Event".into());
        add(Some(if m.is_canceled == Some(true) { format!("\u{1F4C5} ~{name}~ (canceled)") } else { format!("\u{1F4C5} *{name}*") }));
        add(m.start_time.and_then(when));
        add(m.location.as_option().and_then(|l| trimmed(l.name.as_ref()).or_else(|| trimmed(l.address.as_ref()))).map(|l| format!("\u{1F4CD} {l}")));
        add(m.description.clone());
    } else if let Some(m) = base.event_invite_message.as_option() {
        let name = trimmed(m.event_title.as_ref()).unwrap_or_else(|| "Event".into());
        add(Some(format!("\u{1F4C5} *{name}*")));
        add(m.start_time.and_then(when));
        add(m.location_name.clone().map(|l| format!("\u{1F4CD} {l}")));
        add(m.caption.clone());
    } else if let Some(m) = base.scheduled_call_creation_message.as_option() {
        let title = trimmed(m.title.as_ref()).unwrap_or_else(|| "Call".into());
        add(Some(format!("\u{1F4DE} Scheduled call: *{title}*")));
        add(m.scheduled_timestamp_ms.and_then(|ms| when(ms / 1000)));
    } else if let Some(m) = base.product_message.as_option() {
        if let Some(p) = m.product.as_option() {
            add(p.title.clone().map(|t| format!("\u{1F6CD} *{t}*")));
            add(p.price_amount1000.map(|a| money(a, p.currency_code.as_ref())));
            add(p.description.clone());
            add(p.url.clone());
        }
        add(m.body.clone());
    } else if let Some(m) = base.order_message.as_option() {
        let items = m.item_count.unwrap_or(0);
        add(Some(format!(
            "\u{1F6D2} *{}* ({items} item{})",
            trimmed(m.order_title.as_ref()).unwrap_or_else(|| "Order".into()),
            if items == 1 { "" } else { "s" }
        )));
        add(m.total_amount1000.map(|a| money(a, m.total_currency_code.as_ref())));
        add(m.message.clone());
    } else if let Some(m) = base.request_payment_message.as_option() {
        add(Some(format!("\u{1F4B8} Payment request: {}", money(m.amount1000.unwrap_or(0) as i64, m.currency_code_iso4217.as_ref()))));
        add(m.note_message.as_option().and_then(|n| n.text_content().map(str::to_owned)));
        add(Some("Open it on your phone to pay.".into()));
    } else if let Some(m) = base.send_payment_message.as_option() {
        add(Some("\u{1F4B8} Payment".into()));
        add(m.note_message.as_option().and_then(|n| n.text_content().map(str::to_owned)));
    } else if base.decline_payment_request_message.as_option().is_some() {
        add(Some("\u{1F4B8} Payment request declined".into()));
    } else if base.cancel_payment_request_message.as_option().is_some() {
        add(Some("\u{1F4B8} Payment request canceled".into()));
    } else if base.payment_invite_message.as_option().is_some() {
        add(Some("\u{1F4B8} Invitation to set up payments (open it on your phone)".into()));
    } else if let Some(m) = base.invoice_message.as_option() {
        add(Some("\u{1F9FE} Invoice".into()));
        add(m.note.clone());
    } else if base.request_phone_number_message.as_option().is_some() {
        add(Some("Asked for your phone number (share it from your phone)".into()));
    } else if let Some(m) = base.sticker_pack_message.as_option() {
        let name = trimmed(m.name.as_ref()).unwrap_or_else(|| "Sticker pack".into());
        add(Some(format!("Sticker pack: *{name}* ({} stickers)", m.stickers.len())));
        add(m.publisher.clone());
        add(m.caption.clone());
    } else if let Some(m) = base.poll_result_snapshot_message.as_option().or(base.poll_result_snapshot_message_v3.as_option()) {
        add(Some(format!("\u{1F4CA} Poll results: *{}*", m.name.clone().unwrap_or_default())));
        for vote in &m.poll_votes {
            let count = vote.option_vote_count.unwrap_or(0);
            add(Some(format!("{}: {count} vote{}", vote.option_name.clone().unwrap_or_default(), if count == 1 { "" } else { "s" })));
        }
    } else if let Some(m) = base.newsletter_admin_invite_message.as_option() {
        let name = trimmed(m.newsletter_name.as_ref()).unwrap_or_else(|| "a channel".into());
        add(Some(format!("Invitation to be an admin of *{name}* (accept it on your phone)")));
        add(m.caption.clone());
    } else {
        return None;
    }
    (!lines.is_empty()).then(|| lines.join("\n"))
}

/// Not messages to show: event answers, comments, history bundles, key
/// and secret distribution, placeholders for messages still on the way.
fn is_hidden(base: &wa::Message) -> bool {
    base.enc_event_response_message.as_option().is_some()
        || base.enc_comment_message.as_option().is_some()
        || base.comment_message.as_option().is_some()
        || base.message_history_bundle.as_option().is_some()
        || base.message_history_notice.as_option().is_some()
        || base.root_secret_distribute_message.as_option().is_some()
        || base.secret_encrypted_message.as_option().is_some()
        || base.keep_in_chat_message.as_option().is_some()
        || base.call_log_messsage.as_option().is_some()
        || base.split_payment_update_message.as_option().is_some()
}

/// What a message quotes (`ContextInfo` of a reply).
#[derive(Debug, Clone, PartialEq)]
pub struct Quote {
    pub id: String,
    /// Raw JID of the quoted message's sender, when given (groups always).
    pub sender: Option<String>,
    /// Snapshot of the quoted message, shown if it is not stored locally.
    pub kind: i64,
    pub text: Option<String>,
}

/// Reply and forward metadata of a shown message.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Context {
    pub quote: Option<Quote>,
    pub forwarded: bool,
}

pub fn context(message: &wa::Message) -> Context {
    let Some(info) = message.context_info() else { return Context::default() };
    let quote = info.stanza_id.clone().filter(|id| !id.is_empty()).map(|id| {
        let (kind, text) = match info.quoted_message.as_option().map(classify) {
            Some(Classified::Show { kind, text }) => (kind, text),
            _ => (kind::UNSUPPORTED, None),
        };
        Quote { id, sender: info.participant.clone().filter(|p| !p.is_empty()), kind, text }
    });
    Context { quote, forwarded: info.is_forwarded.unwrap_or(false) }
}

/// Forwards a message went through to reach us (WhatsApp's score; the
/// original sender is never sent), and the channel it came from, for a
/// channel post forwarded into a chat.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct ForwardInfo {
    pub score: u32,
    pub channel: Option<String>,
}

/// From 5 forwards on WhatsApp shows "Forwarded many times".
pub const FORWARDED_MANY_TIMES: u32 = 5;

pub fn forward_info(raw: &[u8]) -> ForwardInfo {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let Ok(message) = wa::Message::decode_from_slice(raw) else { return ForwardInfo::default() };
    let Some(info) = message.context_info() else { return ForwardInfo::default() };
    let channel = info
        .forwarded_newsletter_message_info
        .as_option()
        .and_then(|n| n.newsletter_name.clone())
        .map(|n| n.trim().to_owned())
        .filter(|n| !n.is_empty());
    ForwardInfo { score: info.forwarding_score.unwrap_or(0).max(0) as u32, channel }
}

/// JIDs a message @mentions.
pub fn mentioned(message: &wa::Message) -> Vec<String> {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    message
        .get_base_message()
        .context_info()
        .map(|c| c.mentioned_jid.clone())
        .unwrap_or_default()
}

/// Extracts HTTP(S), `www.`, and bare domain links from text or media captions.
pub fn extract_links(text: Option<&str>) -> Vec<String> {
    const EXCLUDED_EXTS: &[&str] = &[
        "pdf", "png", "jpg", "jpeg", "gif", "webp", "bmp", "svg", "ico", "heic",
        "mp4", "mov", "mkv", "avi", "webm", "m4v", "3gp",
        "mp3", "ogg", "opus", "wav", "flac", "aac", "m4a",
        "zip", "rar", "7z", "tar", "gz", "bz2", "xz",
        "doc", "docx", "xls", "xlsx", "ppt", "pptx", "txt", "csv", "json", "xml",
        "exe", "msi", "apk", "dll", "so", "dmg", "iso",
    ];
    let Some(body) = text else { return Vec::new() };
    let mut out = Vec::new();
    for raw in body.split_whitespace() {
        let token = raw
            .trim_start_matches(['(', '[', '{', '<', '"', '\''])
            .trim_end_matches(['.', ',', ';', ':', '!', '?', ')', ']', '}', '>', '"', '\'']);
        if token.is_empty() {
            continue;
        }
        let lower = token.to_ascii_lowercase();
        let is_url = if lower.starts_with("http://") || lower.starts_with("https://") {
            token.len() > "http://a".len()
        } else if lower.starts_with("www.") {
            token.len() > 6 && token[4..].contains('.')
        } else if !token.contains('@') {
            let host = token.split(['/', '?', '#']).next().unwrap_or("");
            if let Some((left, tld)) = host.rsplit_once('.') {
                !left.is_empty()
                    && left.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '.')
                    && (2..=12).contains(&tld.len())
                    && tld.chars().all(|c| c.is_ascii_alphabetic())
                    && !EXCLUDED_EXTS.contains(&tld.to_ascii_lowercase().as_str())
            } else {
                false
            }
        } else {
            false
        };
        if is_url {
            out.push(token.to_owned());
        }
    }
    out
}

pub fn contains_link(text: Option<&str>) -> bool {
    !extract_links(text).is_empty()
}

/// True for envelopes that carry only metadata (no user-visible payload).
fn is_effectively_empty(m: &wa::Message) -> bool {
    let mut probe = m.clone();
    probe.message_context_info = Default::default();
    probe == wa::Message::default()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn interactive_business_template_recovers_archived_content() {
        use wa::message::interactive_message::{Body, InteractiveMessage as Kind, NativeFlowMessage};
        use wa::message::template_message::Format;
        use whatsapp_rust::waproto::protobuf::Message as _;

        let mut body = Body::default();
        body.text = Some("A synthetic account notice.".into());
        let mut button = wa::message::interactive_message::native_flow_message::NativeFlowButton::default();
        button.name = Some("cta_copy".into());
        button.button_params_json = Some(r#"{"display_text":"Copy reference","copy_code":"DEMO-01"}"#.into());
        let mut flow = NativeFlowMessage::default();
        flow.buttons.push(button);
        let mut interactive = wa::message::InteractiveMessage::default();
        interactive.body = body.into();
        interactive.interactive_message = Some(Kind::NativeFlowMessage(Box::new(flow)));
        let mut template = wa::message::TemplateMessage::default();
        template.format = Some(Format::InteractiveMessageTemplate(Box::new(interactive)));
        let mut message = wa::Message::default();
        message.template_message = template.into();
        let raw = message.encode_to_vec();
        assert_eq!(buttons(&raw)[0].kind, button_kind::COPY);
        assert_eq!(buttons(&raw)[0].target, "DEMO-01");

        use crate::store::{NewMessage, Reader, Store, StoreKey};
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("archive.db");
        let key = StoreKey::from_bytes([7; 32]);
        let mut store = Store::open(&path, &key).unwrap();
        store.batch(|b| {
            b.upsert_message(&NewMessage {
                chat: "demo",
                id: "notice",
                sender: "demo",
                ts: 1,
                kind: kind::UNSUPPORTED,
                raw: Some(&raw),
                ..Default::default()
            })?;
            assert_eq!(b.reclassify_unsupported()?, 1);
            Ok(())
        }).unwrap();
        let reader = Reader::open(&path, &key).unwrap();
        let rows = reader.messages_before("demo", None, 1).unwrap();
        assert_eq!(rows[0].kind, kind::TEXT);
        assert_eq!(rows[0].text.as_deref(), Some("A synthetic account notice."));
    }

    #[test]
    fn business_messages_show_their_text_and_buttons() {
        use wa::message::template_message::hydrated_four_row_template::Title;
        let mut url = wa::hydrated_template_button::HydratedURLButton::default();
        url.display_text = Some("Access".into());
        url.url = Some("https://example.com/track/1".into());
        let mut button = wa::HydratedTemplateButton::default();
        button.hydrated_button = Some(wa::hydrated_template_button::HydratedButton::UrlButton(Box::new(url)));
        let mut hydrated = wa::message::template_message::HydratedFourRowTemplate::default();
        hydrated.title = Some(Title::HydratedTitleText("Your order".into()));
        hydrated.hydrated_content_text = Some("It is on its way.".into());
        hydrated.hydrated_buttons.push(button);
        let mut template = wa::message::TemplateMessage::default();
        template.hydrated_template = hydrated.into();
        let mut m = wa::Message::default();
        m.template_message = template.into();
        assert_eq!(
            classify(&m),
            Classified::Show {
                kind: kind::TEXT,
                text: Some("Your order
It is on its way.".into())
            }
        );

        use wa::message::interactive_message::{Body, InteractiveMessage as Kind, NativeFlowMessage};
        let mut flow = NativeFlowMessage::default();
        let mut b = wa::message::interactive_message::native_flow_message::NativeFlowButton::default();
        b.name = Some("cta_url".into());
        b.button_params_json = Some(r#"{"display_text":"Track","url":"https://example.com/t"}"#.into());
        flow.buttons.push(b);
        let mut body = Body::default();
        body.text = Some("Shipped".into());
        let mut interactive = wa::message::InteractiveMessage::default();
        interactive.body = body.into();
        interactive.interactive_message = Some(Kind::NativeFlowMessage(Box::new(flow)));
        let mut m = wa::Message::default();
        m.interactive_message = interactive.into();
        assert_eq!(
            classify(&m),
            Classified::Show { kind: kind::TEXT, text: Some("Shipped".into()) }
        );
        assert_eq!(
            buttons_of(&m),
            vec![Button { label: "Track".into(), kind: button_kind::URL, target: "https://example.com/t".into(), id: String::new() }]
        );
    }

    #[test]
    fn quick_replies_answer_with_their_id() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut quick = wa::hydrated_template_button::HydratedQuickReplyButton::default();
        quick.display_text = Some("Yes".into());
        quick.id = Some("confirm-1".into());
        let mut button = wa::HydratedTemplateButton::default();
        button.index = Some(2);
        button.hydrated_button = Some(wa::hydrated_template_button::HydratedButton::QuickReplyButton(Box::new(quick)));
        let mut hydrated = wa::message::template_message::HydratedFourRowTemplate::default();
        hydrated.hydrated_content_text = Some("Confirm?".into());
        hydrated.hydrated_buttons.push(button);
        let mut template = wa::message::TemplateMessage::default();
        template.hydrated_template = hydrated.into();
        let mut m = wa::Message::default();
        m.template_message = template.into();
        let raw = m.encode_to_vec();
        assert_eq!(buttons(&raw)[0].kind, button_kind::REPLY);
        let (reply, text) = button_reply(&raw, 0, None, wa::ContextInfo::default()).unwrap();
        assert_eq!(text, "Yes");
        let r = reply.template_button_reply_message.as_option().unwrap();
        assert_eq!(r.selected_id.as_deref(), Some("confirm-1"));
        assert_eq!(r.selected_index, Some(2));
        assert_eq!(classify(&reply), Classified::Show { kind: kind::TEXT, text: Some("Yes".into()) });
    }

    #[test]
    fn lists_offer_their_rows() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut row = wa::message::list_message::Row::default();
        row.title = Some("Pizza".into());
        row.row_id = Some("p1".into());
        let mut section = wa::message::list_message::Section::default();
        section.title = Some("Food".into());
        section.rows.push(row);
        let mut list = wa::message::ListMessage::default();
        list.description = Some("Pick one".into());
        list.button_text = Some("Menu".into());
        list.sections.push(section);
        let mut m = wa::Message::default();
        m.list_message = list.into();
        let raw = m.encode_to_vec();
        assert_eq!(buttons(&raw)[0].kind, button_kind::LIST);
        assert_eq!(list_rows(&raw, 0)[0].id, "p1");
        let (reply, text) = button_reply(&raw, 0, Some(0), wa::ContextInfo::default()).unwrap();
        assert_eq!(text, "Pizza");
        assert!(reply.list_response_message.as_option().is_some());
    }

    #[test]
    fn invitations_events_and_contact_lists_show() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut invite = wa::message::GroupInviteMessage::default();
        invite.group_jid = Some("123@g.us".into());
        invite.invite_code = Some("abc".into());
        invite.group_name = Some("Chess club".into());
        let mut m = wa::Message::default();
        m.group_invite_message = invite.into();
        assert_eq!(classify(&m), Classified::Show { kind: kind::TEXT, text: Some("Invitation to join *Chess club*".into()) });
        let raw = m.encode_to_vec();
        assert_eq!(buttons(&raw)[0].kind, button_kind::JOIN);
        assert_eq!(group_invite(&raw), Some(("123@g.us".into(), "abc".into(), 0)));

        let mut event = wa::message::EventMessage::default();
        event.name = Some("Launch".into());
        event.join_link = Some("https://call.whatsapp.com/video/x".into());
        let mut m = wa::Message::default();
        m.event_message = event.into();
        assert_eq!(classify(&m), Classified::Show { kind: kind::TEXT, text: Some("\u{1F4C5} *Launch*".into()) });
        assert_eq!(buttons_of(&m)[0].target, "https://call.whatsapp.com/video/x");

        let mut list = wa::message::ContactsArrayMessage::default();
        for name in ["Ada", "Alan"] {
            let mut c = wa::message::ContactMessage::default();
            c.display_name = Some(name.into());
            c.vcard = Some("BEGIN:VCARD\nTEL;waid=15550000001:+1\nEND:VCARD".into());
            list.contacts.push(c);
        }
        let mut m = wa::Message::default();
        m.contacts_array_message = list.into();
        assert_eq!(classify(&m), Classified::Show { kind: kind::CONTACT, text: Some("Ada +1".into()) });
        let card = card(&m.encode_to_vec()).unwrap();
        assert_eq!((card.title.as_str(), card.phone.as_str()), ("Ada and 1 other contact", "15550000001"));
    }

    fn associated(kind: wa::message_association::AssociationType, parent: &str) -> wa::MessageContextInfo {
        let mut key = wa::MessageKey::default();
        key.id = Some(parent.into());
        let mut association = wa::MessageAssociation::default();
        association.association_type = Some(kind);
        association.parent_message_key = key.into();
        let mut context = wa::MessageContextInfo::default();
        context.message_association = association.into();
        context
    }

    #[test]
    fn polls_read_options_and_secret() {
        let mut creation = wa::message::PollCreationMessage::default();
        creation.name = Some("Lunch?".into());
        for name in ["Pizza", "Sushi"] {
            let mut option = wa::message::poll_creation_message::Option::default();
            option.option_name = Some(name.into());
            creation.options.push(option);
        }
        creation.selectable_options_count = Some(1);
        let mut m = wa::Message::default();
        m.poll_creation_message_v3 = creation.into();
        let mut context = wa::MessageContextInfo::default();
        context.message_secret = Some(vec![7; 32]);
        m.message_context_info = context.into();
        use whatsapp_rust::waproto::protobuf::Message as _;
        let raw = m.encode_to_vec();
        let p = poll(&raw).unwrap();
        assert_eq!((p.name.as_str(), p.options.len(), p.selectable), ("Lunch?", 2, 1));
        assert_eq!(poll_secret(&raw), Some(vec![7; 32]));
        assert_eq!(option_hash("Pizza").len(), 32);
    }

    #[test]
    fn vcard_phone_prefers_waid() {
        let vcard = "BEGIN:VCARD\nFN:Ada\nitem1.TEL;waid=5511987654321:+55 11 98765-4321\nEND:VCARD";
        assert_eq!(vcard_phone(vcard), "5511987654321");
        assert_eq!(vcard_phone("TEL;TYPE=CELL:+1 (555) 000-0001"), "15550000001");
        assert_eq!(vcard_phone("FN:Nobody"), "");
    }

    #[test]
    fn albums_group_and_companions_hide() {
        use wa::message_association::AssociationType as A;
        // The album header shows nothing; its photos show and name it.
        let mut header = wa::Message::default();
        header.album_message = wa::message::AlbumMessage::default().into();
        assert_eq!(classify(&header), Classified::Ignore);
        let mut photo = wa::Message::default();
        photo.image_message = wa::message::ImageMessage::default().into();
        photo.message_context_info = associated(A::MEDIA_ALBUM, "ALBUM1").into();
        assert!(matches!(classify(&photo), Classified::Show { kind: kind::IMAGE, .. }));
        assert_eq!(album_parent(&photo).as_deref(), Some("ALBUM1"));
        // The HD copy beside a photo is not a second message.
        let mut hd_child = wa::Message::default();
        hd_child.image_message = wa::message::ImageMessage::default().into();
        hd_child.message_context_info = associated(A::HD_IMAGE_DUAL_UPLOAD, "P1").into();
        let mut wrapper = wa::message::FutureProofMessage::default();
        wrapper.message = hd_child.into();
        let mut hd = wa::Message::default();
        hd.associated_child_message = wrapper.into();
        assert_eq!(classify(&hd), Classified::Ignore);
        assert_eq!(album_parent(&hd), None);
    }

    #[test]
    fn text_and_extended_text() {
        let mut m = wa::Message::default();
        m.conversation = Some("hi".into());
        assert_eq!(classify(&m), Classified::Show { kind: kind::TEXT, text: Some("hi".into()) });

        let mut ext = wa::message::ExtendedTextMessage::default();
        ext.text = Some("link https://example.com".into());
        let mut m = wa::Message::default();
        m.extended_text_message = ext.into();
        assert!(matches!(classify(&m), Classified::Show { kind: kind::TEXT, .. }));
    }

    #[test]
    fn revoke_and_edit() {
        let mut key = wa::MessageKey::default();
        key.id = Some("ABC".into());
        let mut p = wa::message::ProtocolMessage::default();
        p.r#type = Some(wa::message::protocol_message::Type::REVOKE);
        p.key = key.clone().into();
        let mut m = wa::Message::default();
        m.protocol_message = p.into();
        assert_eq!(classify(&m), Classified::Revoke { target_id: "ABC".into() });

        let mut edited = wa::Message::default();
        edited.conversation = Some("new".into());
        let mut p = wa::message::ProtocolMessage::default();
        p.r#type = Some(wa::message::protocol_message::Type::MESSAGE_EDIT);
        p.key = key.into();
        p.edited_message = edited.into();
        let mut m = wa::Message::default();
        m.protocol_message = p.into();
        assert_eq!(classify(&m), Classified::Edit { target_id: "ABC".into(), text: "new".into() });
    }

    #[test]
    fn image_caption_and_caption_edit() {
        let mut img = wa::message::ImageMessage::default();
        img.caption = Some("look".into());
        let mut m = wa::Message::default();
        m.image_message = img.clone().into();
        assert_eq!(classify(&m), Classified::Show { kind: kind::IMAGE, text: Some("look".into()) });

        let mut img2 = img;
        img2.caption = Some("updated".into());
        let mut edited = wa::Message::default();
        edited.image_message = img2.into();
        let mut key = wa::MessageKey::default();
        key.id = Some("IMG1".into());
        let mut p = wa::message::ProtocolMessage::default();
        p.r#type = Some(wa::message::protocol_message::Type::MESSAGE_EDIT);
        p.key = key.into();
        p.edited_message = edited.into();
        let mut m = wa::Message::default();
        m.protocol_message = p.into();
        assert_eq!(classify(&m), Classified::Edit { target_id: "IMG1".into(), text: "updated".into() });
    }

    #[test]
    fn extract_links_handles_schemes_bare_domains_and_exclusions() {
        assert_eq!(
            extract_links(Some("Check https://example.com/a?b=1 and www.github.com/lucasvhol.")),
            vec![
                "https://example.com/a?b=1".to_string(),
                "www.github.com/lucasvhol".to_string(),
            ]
        );
        assert_eq!(extract_links(Some("bare domain docs.rs/serde ok")), vec!["docs.rs/serde".to_string()]);
        assert!(!contains_link(Some("see report.pdf or v1.2 or user@example.com")));
    }
}

pub fn status_text_style(raw: &[u8]) -> (u32, u32, i32) {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let Ok(message) = wa::Message::decode_from_slice(raw) else { return (0, 0, 0) };
    let Some(text) = message.extended_text_message.as_option() else { return (0, 0, 0) };
    (text.background_argb.unwrap_or_default(), text.text_argb.unwrap_or_default(), text.font.map_or(0, |font| font as i32))
}

#[cfg(test)]
mod forward_tests {
    use super::*;
    use whatsapp_rust::wacore::proto_helpers::MessageBuilderExt as _;
    use whatsapp_rust::waproto::protobuf::Message as _;

    #[test]
    fn forwards_carry_their_score_and_channel() {
        let mut context = wa::ContextInfo::default();
        context.is_forwarded = Some(true);
        context.forwarding_score = Some(6);
        let raw = wa::Message::text_with_context(String::from("x"), context.clone()).encode_to_vec();
        assert_eq!(forward_info(&raw), ForwardInfo { score: 6, channel: None });

        let mut origin = wa::context_info::ForwardedNewsletterMessageInfo::default();
        origin.newsletter_name = Some(" News ".into());
        context.forwarded_newsletter_message_info = Some(origin).into();
        let raw = wa::Message::text_with_context(String::from("x"), context).encode_to_vec();
        assert_eq!(forward_info(&raw).channel.as_deref(), Some("News"));
        assert_eq!(forward_info(b"not a message"), ForwardInfo::default());
    }
}
