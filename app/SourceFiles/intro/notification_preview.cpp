// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/notification_preview.h"

#include "settings/settings_preferences.h"
#include "window/notification_card.h"
#include "window/notification_content.h"
#include "styles/style_whatagram.h"

#include <QtGui/QPainter>

namespace Intro {

NotificationPreview::NotificationPreview(QWidget *parent)
: RpWidget(parent) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	refresh();
	Window::SettingsChanges() | rpl::on_next([=] {
		refresh();
	}, lifetime());
}

void NotificationPreview::refresh() {
	const auto content = Window::BuildNotificationContent(
		Window::CurrentNotificationPolicy(),
		u"Alex"_q,
		[] {
			return std::make_optional(Window::NotificationMessage{
				.text = u"Are we still on for lunch tomorrow?"_q,
			});
		});
	_data = {
		.chat = u"preview"_q,
		.title = content.title,
		.text = content.text,
		.namelessTitle = content.namelessTitle,
		.namelessText = content.namelessText,
	};
	_enabled = Window::DesktopNotifications();
	update();
}

int NotificationPreview::resizeGetHeight(int newWidth) {
	return st::introPrefsNotificationPreviewHeight;
}

void NotificationPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto shadow = st::introPrefsNotificationPreviewShadow;
	const auto cardWidth = std::min(
		width() - 2 * shadow,
		int(st::introPrefsNotificationPreviewWidth));
	const auto card = QRect(
		shadow,
		shadow,
		cardWidth,
		height() - 2 * shadow);
	p.setOpacity(_enabled ? 1. : 0.45);
	Window::PaintNotificationCard(p, card, _data, shadow);
}

} // namespace Intro
