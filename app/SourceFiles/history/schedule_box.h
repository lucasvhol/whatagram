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

// When to send: quick choices, or any future day on a month calendar
// and a time that can be stepped, scrolled or typed.
class ScheduleBox final : public Window::LayerPanel {
public:
	ScheduleBox(QWidget *parent, Fn<void(int64_t at)> chosen);
	// The same calendar and time for something else that starts later: no
	// quick choices, and `start` picked at first.
	struct Moment {
		QString title;
		QString confirm;
		QString summary; // "Starts": then "today at 14:00"
		QDateTime start;
	};
	ScheduleBox(QWidget *parent, Moment moment, Fn<void(int64_t at)> chosen);
	// Only the calendar, for a day that has been: from `first` to today. A
	// click chooses it.
	struct PastDay {
		QString title;
		QDate first;
		QDate shown; // picked at first
	};
	ScheduleBox(QWidget *parent, PastDay day, Fn<void(QDate)> chosen);

protected:
	void paintContent(QPainter &p, QRect panel) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Quick {
		QString text;
		QDateTime at;
	};
	enum class Segment {
		None,
		Hour,
		Minute,
	};
	int layoutContent(int left, int top, int width) override;
	[[nodiscard]] int quickCount() const; // the ones there is room for
	[[nodiscard]] int calendarTop() const;
	[[nodiscard]] int timeTop() const;
	[[nodiscard]] QRect quickRect(int index) const;
	[[nodiscard]] QRect monthArrowRect(int index) const; // 0 previous, 1 next
	[[nodiscard]] QRect cellRect(int index) const; // 0..41
	[[nodiscard]] QDate cellDate(int index) const;
	[[nodiscard]] QRect segmentRect(Segment segment) const;
	[[nodiscard]] QRect stepRect(int index) const; // hour up/down, minute up/down
	[[nodiscard]] QRect periodRect(int index) const; // 0 AM, 1 PM
	[[nodiscard]] int hitTest(QPoint point) const;
	[[nodiscard]] bool canGoBack() const;
	[[nodiscard]] bool canGoForward() const;
	// Whether the day can be picked.
	[[nodiscard]] bool allowed(QDate date) const;
	void chooseDay();
	void moveDay(int delta);
	[[nodiscard]] QDateTime picked() const;
	void showMonth(int delta);
	void stepHour(int delta);
	void stepMinute(int delta);
	void typeDigit(int digit);
	void focusSegment(Segment segment);
	void choose(const QDateTime &at);
	void init(const QDateTime &start);

	Fn<void(int64_t)> _chosen;
	Fn<void(QDate)> _dayChosen; // days that have been, no time
	QDate _firstDay;
	QString _summary;
	std::vector<Quick> _quick;
	QDate _month; // first day of the shown month
	QDate _date;
	int _hour = 0;
	int _minute = 0;
	bool _twelveHour = false;
	Segment _segment = Segment::None;
	QString _typed;
	int _wheel = 0;
	int _left = 0;
	int _top = 0;
	int _width = 0;
	int _cellHeight = 0;
	bool _quickShown = true;
	int _over = -1;
	bool _tooSoon = false;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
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
