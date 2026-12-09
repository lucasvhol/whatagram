// SPDX-License-Identifier: GPL-3.0-or-later
//
// WhatsApp's text formatting, turned into lib_ui entities: *bold*,
// _italic_, ~strikethrough~, `inline code` and ```monospace```, plus links
// and @mentions (shown by name, clickable).
#pragma once

#include "ui/text/text_entity.h"

#include <functional>

namespace Ui::Whatagram {

// Formatting ranges in the original draft, with markers left in place.
[[nodiscard]] EntitiesInText WhatsAppDraftSpans(const QString &raw);

// Mentions link here; the chat view opens the chat instead of a browser.
inline constexpr auto kMentionScheme = QLatin1String("whatagram-chat://");
// Phone numbers in text link here (WhatsApp: tap a number to chat).
inline constexpr auto kPhoneScheme = QLatin1String("whatagram-phone://");

// Maps the digits after '@' to a display name (empty: leave as typed)
// and the JID to open.
struct MentionTarget {
	QString name;
	QString jid;
};
using MentionResolver = std::function<MentionTarget(const QString &digits)>;

[[nodiscard]] TextWithEntities WhatsAppMarkup(
	const QString &raw,
	const MentionResolver &mentions = nullptr);

// The text without the formatting markers (chat list, notifications).
[[nodiscard]] QString WhatsAppPlain(const QString &raw);

// The message field's formatting (lib_ui tags: bold, italic, strike,
// code, pre, quote) as WhatsApp markup, and back (to edit a message or
// restore a draft).
[[nodiscard]] QString WhatsAppFromTags(const TextWithTags &text);
[[nodiscard]] TextWithTags TagsFromWhatsApp(const QString &raw);

} // namespace Ui::Whatagram
