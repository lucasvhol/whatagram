// SPDX-License-Identifier: GPL-3.0-or-later
//
// New event (WhatsApp's Event, EVT-01): a name, an optional description
// and location, and when it starts (day and time, stepped).
#pragma once

#include "ui/rp_widget.h"
#include "base/object_ptr.h"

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

class EventBox final : public Ui::RpWidget {
public:
	explicit EventBox(QWidget *parent);

	[[nodiscard]] rpl::producer<NewEvent> created() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	// The steppers: day back, day on, time back, time on.
	[[nodiscard]] QRect stepRect(int index) const;
	[[nodiscard]] QRect panelRect() const;
	void step(int index);
	void layout();
	void submit();
	void close();

	object_ptr<Ui::InputField> _name;
	object_ptr<Ui::InputField> _description;
	object_ptr<Ui::InputField> _location;
	object_ptr<Ui::RoundButton> _create;
	object_ptr<Ui::RoundButton> _cancel;
	QDateTime _start;
	int _whenTop = 0;
	int _contentHeight = 0;
	int _over = -1;
	rpl::event_stream<NewEvent> _created;
};

} // namespace Window
