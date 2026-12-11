// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/notification_content.h"

#include "settings/settings_preferences.h"

namespace Window {

NotificationPolicy CurrentNotificationPolicy() {
	return {
		.showName = NotifyShowName(),
		.showText = NotificationPreview(),
	};
}

QString HiddenNotificationText() {
	return u"New message"_q;
}

QString HiddenNotificationTitle() {
	return u"Whatagram"_q;
}

NotificationContent BuildNotificationContent(
		const NotificationPolicy &policy,
		const QString &title,
		const std::function<std::optional<NotificationMessage>()> &message,
		const QString &namelessTitle) {
	auto result = NotificationContent();
	result.namelessTitle = namelessTitle.isEmpty()
		? HiddenNotificationTitle()
		: namelessTitle;
	result.title = policy.showName ? title : result.namelessTitle;
	if (!policy.showText) {
		// The message is not even read.
		result.text = result.namelessText = HiddenNotificationText();
		return result;
	}
	const auto parts = message ? message() : std::nullopt;
	if (!parts) {
		return result;
	}
	result.messageRead = true;
	const auto body = parts->text.isEmpty()
		? parts->kindLabel
		: parts->kindLabel.isEmpty()
		? parts->text
		: (parts->kindLabel + u", "_q + parts->text);
	result.namelessText = body;
	result.text = (policy.showName && !parts->sender.isEmpty())
		? (parts->sender + u": "_q + body)
		: body;
	return result;
}

NotificationContent RestrictNotificationContent(
		NotificationContent content,
		const NotificationPolicy &policy) {
	if (!policy.showName) {
		content.title = content.namelessTitle.isEmpty()
			? HiddenNotificationTitle()
			: content.namelessTitle;
		content.text = content.namelessText;
	}
	if (!policy.showText) {
		content.text = content.namelessText = HiddenNotificationText();
	}
	return content;
}

} // namespace Window
