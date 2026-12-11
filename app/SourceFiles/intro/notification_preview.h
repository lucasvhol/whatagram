// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"
#include "window/notifications.h"

namespace Intro {

// A notification as the settings would show it now: the real popup card
// (Window::PaintNotificationCard) with a sample message, built by
// Window::BuildNotificationContent. Faded while notifications are off.
class NotificationPreview final : public Ui::RpWidget {
public:
	explicit NotificationPreview(QWidget *parent);

	[[nodiscard]] const Window::NotificationData &data() const {
		return _data;
	}

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	void refresh();

	Window::NotificationData _data;
	bool _enabled = true;
};

} // namespace Intro
