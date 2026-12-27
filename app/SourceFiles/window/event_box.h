// SPDX-License-Identifier: GPL-3.0-or-later
//
// New event (WhatsApp's Event, EVT-01): a name, an optional description
// and location, and when it starts (stepped, or picked on a calendar).
#pragma once

#include "window/group_boxes.h"

#include <QtCore/QDateTime>

namespace Ui {
class InputField;
class RoundButton;
} // namespace Ui

namespace Window {

struct NewEvent {
	QString name;
	QString description;
	QString location;
	QDateTime start;
};

class EventBox final : public LayerPanel {
public:
	explicit EventBox(QWidget *parent);

	[[nodiscard]] rpl::producer<NewEvent> created() const;

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	// The steppers: day back, day on, time back, time on.
	[[nodiscard]] QRect stepRect(int index) const;
	// The day and the time between them: a click opens the calendar.
	[[nodiscard]] QRect valueRect(int index) const;
	[[nodiscard]] int valueWidth(int index) const;
	[[nodiscard]] int hitTest(QPoint point) const; // 0..3 steps, 4..5 values
	void step(int index);
	void pick();
	void submit();

	object_ptr<Ui::InputField> _name;
	object_ptr<Ui::InputField> _description;
	object_ptr<Ui::InputField> _location;
	object_ptr<Ui::RoundButton> _create;
	object_ptr<Ui::RoundButton> _cancel;
	QDateTime _start;
	int _whenTop = 0;
	bool _stacked = false; // the time under the day
	int _left = 0;
	int _width = 0;
	int _over = -1;
	rpl::event_stream<NewEvent> _created;
};

} // namespace Window
