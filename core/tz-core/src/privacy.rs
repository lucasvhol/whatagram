//! Policy for WhatsApp content before archive or durable handoff serialization.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::borrow::Cow;

use whatsapp_rust::wacore::proto_helpers::MessageExt;
use whatsapp_rust::waproto::whatsapp as wa;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum Retention {
    Message,
    PhoneOnly,
    Expired,
}

pub(crate) fn deadline(timestamp: i64, expiration: i64, start: Option<i64>) -> Option<i64> {
    (expiration > 0).then(|| start.filter(|start| *start > 0).unwrap_or(timestamp).saturating_add(expiration))
}

pub(crate) fn history_deadline(info: &wa::WebMessageInfo, message: &wa::Message, status: bool) -> Option<i64> {
    let timestamp = info.message_timestamp.unwrap_or_default() as i64;
    if status {
        return deadline(timestamp, 86_400, None);
    }
    // Kept in the chat by someone: no longer disappears.
    if info.keep_in_chat.as_option().and_then(|k| k.keep_type) == Some(wa::KeepType::KEEP_FOR_ALL) {
        return None;
    }
    let duration = info.ephemeral_duration.map(i64::from).unwrap_or_else(|| crate::content::expiration(message));
    deadline(timestamp, duration, info.ephemeral_start_timestamp.and_then(|at| i64::try_from(at).ok()))
}

pub(crate) fn timer_timestamp(message: &wa::Message) -> Option<i64> {
    let base = message.get_base_message();
    base.protocol_message.as_option().and_then(|m| m.ephemeral_setting_timestamp)
        .or_else(|| base.context_info().and_then(|m| m.ephemeral_setting_timestamp))
        .filter(|at| *at > 0)
}

pub(crate) fn retention(message: &wa::Message, expires: Option<i64>, now: i64) -> Retention {
    if expires.is_some_and(|at| at <= now) {
        Retention::Expired
    } else if phone_only(message) {
        Retention::PhoneOnly
    } else {
        Retention::Message
    }
}

pub(crate) fn phone_only(message: &wa::Message) -> bool {
    let base = message.get_base_message();
    message.is_view_once() || base.is_view_once()
        || base.ptv_message.as_option().and_then(|video| video.view_once) == Some(true)
        || base.protocol_message.as_option().and_then(|protocol| protocol.edited_message.as_option())
            .is_some_and(MessageExt::is_view_once)
}

pub(crate) fn phone_placeholder() -> wa::Message {
    let mut message = wa::Message::default();
    message.view_once_message = Some(wa::message::FutureProofMessage::default()).into();
    message
}

fn restricted_quote(quote: &wa::Message) -> bool {
    phone_only(quote) || quote.is_ephemeral() || crate::content::expiration(quote) > 0
}

/// Replies keep their reference, but never keep a second copy of a protected
/// quote (whose expiry cannot reliably be derived from the reply timestamp).
pub(crate) fn scrub_quote(message: &wa::Message) -> Cow<'_, wa::Message> {
    let base = message.get_base_message();
    let Some(context) = base.context_info() else { return Cow::Borrowed(message) };
    let Some(quote) = context.quoted_message.as_option() else { return Cow::Borrowed(message) };
    let nested = quote.get_base_message().context_info().is_some_and(|context| context.quoted_message.is_set());
    if !restricted_quote(quote) && !nested {
        return Cow::Borrowed(message);
    }
    let mut context = context.clone();
    if phone_only(quote) {
        context.quoted_message = Some(phone_placeholder()).into();
    } else {
        context.quoted_message = Default::default();
    }
    let mut safe = base.clone();
    safe.set_context_info(context);
    if !safe.message_context_info.is_set() {
        safe.message_context_info = message.message_context_info.clone();
    }
    Cow::Owned(safe)
}
