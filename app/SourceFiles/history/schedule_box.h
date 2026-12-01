// SPDX-License-Identifier: GPL-3.0-or-later
//
// Scheduled messages (from zapfastX, in tdesktop's look): a box to choose
// when a message goes, and the list of a chat's queued messages.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "window/group_boxes.h"

#include <QtCore/QDateTime>

namespace Ui {
class RoundButton;
} // namespace Ui

namespace History {

// When to send: quick choices, or a day of the coming week and a time.
class ScheduleBox final : public Window::LayerPanel {
public:
	ScheduleBox(QWidget *parent, Fn<void(int64_t at)> chosen);

protected:
	void paintContent(QPainter &p, QRect panel) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Quick {
		QString text;
		QDateTime at;
	};
	int layoutContent(int left, int top, int width) override;
	[[nodiscard]] QRect quickRect(int index) const;
	[[nodiscard]] QRect dayRect(int index) const;
	[[nodiscard]] QRect stepRect(int index) const; // hour -, hour +, minute -, minute +
	[[nodiscard]] QDateTime picked() const;
	void choose(const QDateTime &at);

	Fn<void(int64_t)> _chosen;
	std::vector<Quick> _quick;
	int _day = 0; // 0 today .. 6
	int _hour = 0;
	int _minute = 0;
	int _left = 0;
	int _top = 0;
	int _width = 0;
	int _over = -1;
	Ui::Telezap::HoverAnimator<int> _hover;
	Ui::Telezap::RowRipple<int> _ripple;
	int _pressedQuick = -1;
	object_ptr<Ui::RoundButton> _schedule;
	object_ptr<Ui::RoundButton> _cancel;
};

// A chat's queued messages: when, what, send now or cancel.
class ScheduledListBox final : public Window::LayerPanel {
public:
	ScheduledListBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

protected:
	void paintContent(QPainter &p, QRect panel) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;

private:
	int layoutContent(int left, int top, int width) override;
	void refresh();
	[[nodiscard]] QRect rowRect(int index) const;
	[[nodiscard]] QRect sendRect(int index) const;
	[[nodiscard]] QRect cancelRect(int index) const;

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	std::vector<Bridge::ScheduledEntry> _entries;
	int _left = 0;
	int _top = 0;
	int _width = 0;
	QPoint _point;
};

} // namespace History
