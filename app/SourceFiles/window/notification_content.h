// SPDX-License-Identifier: GPL-3.0-or-later
//
// What a message notification says, by the privacy settings: Settings >
// Notifications "Show sender name" and "Show message text". One builder
// for the popups, the system tray and other accounts' messages, so none of
// them can show more than the settings allow.
#pragma once

#include <QtCore/QString>

#include <functional>
#include <optional>

namespace Window {

struct NotificationPolicy {
	bool showName = true;
	bool showText = true;

	// Whether `other` shows nothing this one hides.
	[[nodiscard]] bool atLeastAsPrivateAs(const NotificationPolicy &other) const {
		return (showName <= other.showName) && (showText <= other.showText);
	}
	friend inline bool operator==(
		const NotificationPolicy &,
		const NotificationPolicy &) = default;
};

[[nodiscard]] NotificationPolicy CurrentNotificationPolicy();

// The message, read only when its text may be shown.
struct NotificationMessage {
	QString text;
	QString kindLabel; // "Photo", "Voice message"... or empty
	QString sender; // group messages: who wrote it
};

struct NotificationContent {
	QString title;
	QString text;
	// The same with names hidden, so an open popup can be made more
	// private later without reading the message again.
	QString namelessTitle;
	QString namelessText;
	// Whether the message was read (false: not available yet, or not
	// needed with the text hidden).
	bool messageRead = false;
};

[[nodiscard]] QString HiddenNotificationText();
[[nodiscard]] QString HiddenNotificationTitle();

// `title` is the chat's name; `namelessTitle` what replaces it with names
// hidden (default "Whatagram"). `message` is never called while the
// policy hides the text.
[[nodiscard]] NotificationContent BuildNotificationContent(
	const NotificationPolicy &policy,
	const QString &title,
	const std::function<std::optional<NotificationMessage>()> &message,
	const QString &namelessTitle = QString());

// The content as `policy` allows: never shows more than it did.
[[nodiscard]] NotificationContent RestrictNotificationContent(
	NotificationContent content,
	const NotificationPolicy &policy);

} // namespace Window
