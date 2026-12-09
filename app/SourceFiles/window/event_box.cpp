// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/event_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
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
: RpWidget(parent)
, _name(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Event name"_q))
, _description(this, st::pollBoxField, Ui::InputField::Mode::MultiLine, rpl::single(u"Description (optional)"_q))
, _location(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Location (optional)"_q))
, _create(this, rpl::single(u"Create"_q), st::defaultActiveButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultLightButton)
, _start(DefaultStart()) {
	setMouseTracking(true);
	_create->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	_name->submits() | rpl::on_next([=] { _description->setFocus(); }, lifetime());
	_location->submits() | rpl::on_next([=] { submit(); }, lifetime());
	_description->heightChanges() | rpl::on_next([=] { layout(); update(); }, lifetime());
	setGeometry(parent->rect());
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

QRect EventBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto h = std::min(_contentHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

QRect EventBox::stepRect(int index) const {
	const auto panel = panelRect();
	const auto &padding = st::forwardPadding;
	const auto left = panel.x() + padding.left();
	const auto inner = panel.width() - padding.left() - padding.right();
	// Day: the left 60%; time: the rest.
	const auto dayWidth = inner * 3 / 5 - 8;
	const auto top = panel.y() + _whenTop + (kWhenHeight - kStepSize) / 2;
	switch (index) {
	case 0: return QRect(left, top, kStepSize, kStepSize);
	case 1: return QRect(left + dayWidth - kStepSize, top, kStepSize, kStepSize);
	case 2: return QRect(left + dayWidth + 16, top, kStepSize, kStepSize);
	case 3: return QRect(left + inner - kStepSize, top, kStepSize, kStepSize);
	}
	return {};
}

void EventBox::layout() {
	const auto &padding = st::forwardPadding;
	const auto fieldWidth = std::min(st::forwardWidth, width() - 2 * st::forwardMargin) - padding.left() - padding.right();
	_name->resizeToWidth(fieldWidth);
	_description->resizeToWidth(fieldWidth);
	_location->resizeToWidth(fieldWidth);
	const auto skip = 8;
	auto y = st::forwardTitleHeight;
	const auto nameTop = y;
	y += _name->height() + skip;
	const auto descriptionTop = y;
	y += _description->height() + skip;
	const auto locationTop = y;
	y += _location->height() + skip;
	y += st::settingsSectionHeight; // "Starts"
	_whenTop = y;
	y += kWhenHeight + 2 * skip;
	const auto buttonsTop = y;
	y += _create->height() + padding.bottom() + skip;
	_contentHeight = y;

	const auto panel = panelRect();
	const auto left = panel.x() + padding.left();
	_name->move(left, panel.y() + nameTop);
	_description->move(left, panel.y() + descriptionTop);
	_location->move(left, panel.y() + locationTop);
	_create->moveToLeft(panel.right() + 1 - padding.right() - _create->width(), panel.y() + buttonsTop);
	_cancel->moveToLeft(_create->x() - 8 - _cancel->width(), panel.y() + buttonsTop);
}

void EventBox::resizeEvent(QResizeEvent *e) {
	layout();
}

void EventBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	const auto &padding = st::forwardPadding;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"New Event"_q);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	const auto headerTop = panel.y() + _whenTop - st::settingsSectionHeight;
	p.drawText(
		panel.x() + padding.left(),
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
	const auto textTop = panel.y() + _whenTop;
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
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void EventBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void EventBox::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
