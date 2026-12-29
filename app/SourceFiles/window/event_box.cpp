// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/event_box.h"

#include "history/schedule_box.h"
#include "ui/box_button.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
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
// Closer than this, a day of the next year can't be taken for this year's.
constexpr auto kYearFromDays = 300;
constexpr auto kWhenHeight = 44;
constexpr auto kStepSize = 32;
constexpr auto kValueHit = 4;

// Sizes are written at 100%: the interface scale grows them.
[[nodiscard]] int Px(int size) {
	return style::ConvertScale(size);
}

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
, _create(Ui::Whatagram::MakeBoxButton(this, u"Create"_q, Ui::Whatagram::BoxButton::Main))
, _cancel(Ui::Whatagram::MakeBoxButton(this, u"Cancel"_q))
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
	// The calendar goes further: from there, back still works.
	if (at > _start && now.daysTo(at) > kMaxDaysAhead) {
		return;
	}
	_start = at;
	update();
}

QRect EventBox::stepRect(int index) const {
	const auto left = _left;
	const auto inner = _width;
	// The day, then the time in what it needs; under each other where they
	// don't fit in one row.
	const auto size = Px(kStepSize);
	const auto timeWidth = _stacked ? inner : std::max(inner * 2 / 5 - Px(8), valueWidth(1));
	const auto dayWidth = _stacked ? inner : (inner - Px(16) - timeWidth);
	const auto top = _whenTop + (Px(kWhenHeight) - size) / 2;
	const auto timeTop = top + (_stacked ? Px(kWhenHeight) : 0);
	switch (index) {
	case 0: return QRect(left, top, size, size);
	case 1: return QRect(left + dayWidth - size, top, size, size);
	case 2: return QRect(left + inner - timeWidth, timeTop, size, size);
	case 3: return QRect(left + inner - size, timeTop, size, size);
	}
	return {};
}

// The widest day or time with its two steppers.
int EventBox::valueWidth(int index) const {
	const auto locale = QLocale::system();
	const auto text = index
		? locale.toString(QTime(22, 45), QLocale::ShortFormat)
		: locale.toString(QDate(2028, 9, 27), u"MMM d, yyyy"_q);
	return 2 * Px(kStepSize) + st::semiboldFont->width(text) + Px(24);
}

QRect EventBox::valueRect(int index) const {
	const auto before = stepRect(index * 2);
	const auto after = stepRect(index * 2 + 1);
	return QRect(before.right() + 1, before.y(), after.x() - before.right() - 1, before.height());
}

int EventBox::hitTest(QPoint point) const {
	for (auto i = 0; i != kValueHit; ++i) {
		if (stepRect(i).contains(point)) {
			return i;
		}
	}
	for (auto i = 0; i != 2; ++i) {
		if (valueRect(i).contains(point)) {
			return kValueHit + i;
		}
	}
	return -1;
}

void EventBox::pick() {
	Ui::CreateChild<History::ScheduleBox>(parentWidget(), History::ScheduleBox::Moment{
		.title = u"When does it start?"_q,
		.confirm = u"Done"_q,
		.summary = u"Starts"_q,
		.start = _start,
	}, crl::guard(this, [=](int64_t at) {
		_start = QDateTime::fromSecsSinceEpoch(at);
		update();
	}));
}

int EventBox::layoutContent(int left, int top, int width) {
	const auto skip = Px(8);
	_left = left;
	_width = width;
	_stacked = (width < valueWidth(0) + Px(16) + valueWidth(1));
	auto y = top + skip;
	for (const auto field : { _name.data(), _description.data(), _location.data() }) {
		field->resizeToWidth(width);
		field->moveToLeft(left, y);
		y += field->height() + skip;
	}
	y += st::settingsSectionHeight; // "Starts"
	_whenTop = y;
	y += (_stacked ? 2 : 1) * Px(kWhenHeight);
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
			c + QPointF(-Px(3) * d, -Px(6)),
			c + QPointF(Px(3) * d, 0.),
			c + QPointF(-Px(3) * d, Px(6)),
		});
	}
	const auto locale = QLocale::system();
	const auto today = QDate::currentDate();
	const auto date = _start.date();
	const auto day = (date == today)
		? u"Today"_q
		: (date == today.addDays(1))
		? u"Tomorrow"_q
		: locale.toString(date, (today.daysTo(date) < kYearFromDays) ? u"ddd, MMM d"_q : u"MMM d, yyyy"_q);
	const auto time = locale.toString(_start.time(), QLocale::ShortFormat);
	p.setFont(st::semiboldFont);
	for (auto i = 0; i != 2; ++i) {
		const auto r = valueRect(i);
		p.setPen(Qt::NoPen);
		p.setBrush((_over == kValueHit + i) ? st::windowBgRipple : st::windowBgOver);
		p.drawRoundedRect(r.adjusted(Px(4), 0, -Px(4), 0), Px(8), Px(8));
		p.setPen(st::windowBoldFg);
		p.drawText(r, Qt::AlignCenter, i ? time : day);
	}
}

void EventBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = hitTest(e->pos());
	if (_over != over) {
		_over = over;
		setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void EventBox::mousePressEvent(QMouseEvent *e) {
	const auto hit = hitTest(e->pos());
	if (hit >= kValueHit) {
		pick();
		return;
	} else if (hit >= 0) {
		step(hit);
		return;
	}
	LayerPanel::mousePressEvent(e);
}

} // namespace Window
