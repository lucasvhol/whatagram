// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/event_box.h"

#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_layers.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QLocale>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kStepMinutes = 15;
constexpr auto kMaxDaysAhead = 366;
constexpr auto kWhenHeight = 44;
constexpr auto kStepSize = 32;

[[nodiscard]] QDateTime DefaultStart() {
	// The next full hour after the coming one: time to read the invite.
	auto at = QDateTime::currentDateTime().addSecs(3600);
	at.setTime(QTime(at.time().hour(), 0));
	return at.addSecs(3600);
}

} // namespace

EventBox::EventBox(QWidget *parent)
: LayerPanel(parent, u"New event"_q)
, _name(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Event name"_q))
, _description(this, st::pollBoxField, Ui::InputField::Mode::MultiLine, rpl::single(u"Description (optional)"_q))
, _location(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Location (optional)"_q))
, _create(this, rpl::single(u"Create"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton)
, _start(DefaultStart()) {
	setMouseTracking(true);
	_create->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	_name->submits() | rpl::on_next([=] { _description->setFocus(); }, lifetime());
	_location->submits() | rpl::on_next([=] { submit(); }, lifetime());
	_description->heightChanges() | rpl::on_next([=] { relayout(); }, lifetime());
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_name->setFocus();
}

rpl::producer<NewEvent> EventBox::created() const {
	return _created.events();
}

void EventBox::submit() {
	auto event = NewEvent{
		.name = _name->getLastText().trimmed(),
		.description = _description->getLastText().trimmed(),
		.location = _location->getLastText().trimmed(),
		.start = _start,
	};
	if (event.name.isEmpty()) {
		_name->showError();
		return;
	}
	close();
	_created.fire(std::move(event));
}

void EventBox::step(int index) {
	auto at = _start;
	switch (index) {
	case 0: at = at.addDays(-1); break;
	case 1: at = at.addDays(1); break;
	case 2: at = at.addSecs(-kStepMinutes * 60); break;
	case 3: at = at.addSecs(kStepMinutes * 60); break;
	}
	const auto now = QDateTime::currentDateTime();
	if (at < now) {
		// Not in the past: the next step from now.
		at = now.addSecs(kStepMinutes * 60 - (now.time().minute() % kStepMinutes) * 60);
		at.setTime(QTime(at.time().hour(), at.time().minute() - at.time().minute() % kStepMinutes));
	}
	if (now.daysTo(at) > kMaxDaysAhead) {
		return;
	}
	_start = at;
	update();
}

QRect EventBox::stepRect(int index) const {
	const auto left = _left;
	const auto inner = _width;
	// Day: the left 60%; time: the rest.
	const auto dayWidth = inner * 3 / 5 - 8;
	const auto top = _whenTop + (kWhenHeight - kStepSize) / 2;
	switch (index) {
	case 0: return QRect(left, top, kStepSize, kStepSize);
	case 1: return QRect(left + dayWidth - kStepSize, top, kStepSize, kStepSize);
	case 2: return QRect(left + dayWidth + 16, top, kStepSize, kStepSize);
	case 3: return QRect(left + inner - kStepSize, top, kStepSize, kStepSize);
	}
	return {};
}

int EventBox::layoutContent(int left, int top, int width) {
	const auto skip = 8;
	_left = left;
	_width = width;
	auto y = top + skip;
	for (const auto field : { _name.data(), _description.data(), _location.data() }) {
		field->resizeToWidth(width);
		field->moveToLeft(left, y);
		y += field->height() + skip;
	}
	y += st::settingsSectionHeight; // "Starts"
	_whenTop = y;
	y += kWhenHeight;
	y += placeButtons(left, y, width, { _create.data(), _cancel.data() });
	return y - top;
}

void EventBox::paintContent(QPainter &p, QRect panel) {
	auto hq = PainterHighQualityEnabler(p);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	const auto headerTop = _whenTop - st::settingsSectionHeight;
	p.drawText(
		_left,
		headerTop + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
		u"Starts"_q);

	// The steppers, with the day and the time between them.
	for (auto i = 0; i != 4; ++i) {
		const auto r = stepRect(i);
		if (i == _over) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(r);
		}
		auto pen = QPen(st::windowSubTextFg->c);
		pen.setWidthF(1.8);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto c = QPointF(r.center()) + QPointF(0.5, 0.5);
		const auto d = (i % 2) ? 1. : -1.;
		p.drawPolyline(QPolygonF{
			c + QPointF(-3. * d, -6.),
			c + QPointF(3. * d, 0.),
			c + QPointF(-3. * d, 6.),
		});
	}
	const auto locale = QLocale::system();
	const auto today = QDate::currentDate();
	const auto date = _start.date();
	const auto day = (date == today)
		? u"Today"_q
		: (date == today.addDays(1))
		? u"Tomorrow"_q
		: locale.toString(date, (date.year() == today.year()) ? u"ddd, MMM d"_q : u"ddd, MMM d yyyy"_q);
	const auto time = locale.toString(_start.time(), QLocale::ShortFormat);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	const auto textTop = _whenTop;
	const auto dayRect = QRect(stepRect(0).right() + 1, textTop, stepRect(1).x() - stepRect(0).right() - 1, kWhenHeight);
	const auto timeRect = QRect(stepRect(2).right() + 1, textTop, stepRect(3).x() - stepRect(2).right() - 1, kWhenHeight);
	p.drawText(dayRect, Qt::AlignCenter, day);
	p.drawText(timeRect, Qt::AlignCenter, time);
}

void EventBox::mouseMoveEvent(QMouseEvent *e) {
	auto over = -1;
	for (auto i = 0; i != 4; ++i) {
		if (stepRect(i).contains(e->pos())) {
			over = i;
		}
	}
	if (_over != over) {
		_over = over;
		setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void EventBox::mousePressEvent(QMouseEvent *e) {
	for (auto i = 0; i != 4; ++i) {
		if (stepRect(i).contains(e->pos())) {
			step(i);
			return;
		}
	}
	LayerPanel::mousePressEvent(e);
}

} // namespace Window
