// SPDX-License-Identifier: GPL-3.0-or-later
//
// WhatsApp's text formatting, turned into lib_ui entities: *bold*,
// _italic_, ~strikethrough~, `inline code` and ```monospace```, plus links
// and @mentions (shown by name, clickable).
#pragma once

#include "ui/text/text_entity.h"

#include <functional>

namespace Ui::Telezap {

// Mentions link here; the chat view opens the chat instead of a browser.
inline constexpr auto kMentionScheme = QLatin1String("telezap-chat://");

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

} // namespace Ui::Telezap
