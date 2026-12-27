// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/schedule_box.h"

#include "ui/helpers.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/wa_markup.h"
#include "ui/widgets/buttons.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/style_layers.h"
#include "styles/palette.h"

#include <QtCore/QLocale>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kQuickHeight = 54;
constexpr auto kQuickGap = 8;
constexpr auto kQuickRadius = 10.;
constexpr auto kSectionSkip = 14;
constexpr auto kMonthHeight = 40;
constexpr auto kWeekdaysHeight = 26;
constexpr auto kCellHeight = 38;
constexpr auto kCellCircle = 34;
constexpr auto kCells = 42;
constexpr auto kTimeSkip = 12;
constexpr auto kTimeHeight = 46;
constexpr auto kSegmentWidth = 68;
constexpr auto kStepWidth = 22;
constexpr auto kColonWidth = 16;
constexpr auto kPeriodWidth = 44;
constexpr auto kSummaryHeight = 34;
constexpr auto kButtonsSkip = 6;
constexpr auto kButtonsBottom = 14;

// Hit-test ids, also the hover keys.
constexpr auto kHitQuick = 0;
constexpr auto kHitCell = 100;
constexpr auto kHitArrow = 200;
constexpr auto kHitSegment = 300;
constexpr auto kHitStep = 310;
constexpr auto kHitPeriod = 320;

// Sizes are written at 100%: the interface scale grows them.
[[nodiscard]] int Px(int size) {
	return style::ConvertScale(size);
}

QString TimeText(const QTime &time) {
	return QLocale().toString(time, QLocale::ShortFormat);
}

QString WhenText(const QDateTime &at) {
	const auto today = QDate::currentDate();
	const auto days = today.daysTo(at.date());
	const auto time = TimeText(at.time());
	if (days == 0) {
		return u"Today at "_q + time;
	} else if (days == 1) {
		return u"Tomorrow at "_q + time;
	}
	const auto format = (at.date().year() == today.year())
		? u"ddd d MMM"_q
		: u"ddd d MMM yyyy"_q;
	return QLocale().toString(at.date(), format) + u" at "_q + time;
}

QString SummaryText(const QString &what, const QDateTime &at) {
	const auto today = QDate::currentDate();
	const auto days = today.daysTo(at.date());
	const auto time = TimeText(at.time());
	if (days == 0) {
		return what + u" today at "_q + time;
	} else if (days == 1) {
		return what + u" tomorrow at "_q + time;
	}
	const auto format = (at.date().year() == today.year())
		? u"dddd, d MMMM"_q
		: u"dddd, d MMMM yyyy"_q;
	return what + u" on "_q
		+ QLocale().toString(at.date(), format)
		+ u" at "_q
		+ time;
}

bool LocaleUsesTwelveHours() {
	const auto format = QLocale().timeFormat(QLocale::ShortFormat);
	return format.contains(u"a"_q, Qt::CaseInsensitive);
}

void PaintChevron(QPainter &p, QPointF center, qreal size, int direction) {
	// direction: 0 left, 1 right, 2 up, 3 down.
	auto path = QPainterPath();
	const auto s = size / 2.;
	switch (direction) {
	case 0:
		path.moveTo(center.x() + s / 2., center.y() - s);
		path.lineTo(center.x() - s / 2., center.y());
		path.lineTo(center.x() + s / 2., center.y() + s);
		break;
	case 1:
		path.moveTo(center.x() - s / 2., center.y() - s);
		path.lineTo(center.x() + s / 2., center.y());
		path.lineTo(center.x() - s / 2., center.y() + s);
		break;
	case 2:
		path.moveTo(center.x() - s, center.y() + s / 2.);
		path.lineTo(center.x(), center.y() - s / 2.);
		path.lineTo(center.x() + s, center.y() + s / 2.);
		break;
	default:
		path.moveTo(center.x() - s, center.y() - s / 2.);
		path.lineTo(center.x(), center.y() + s / 2.);
		path.lineTo(center.x() + s, center.y() - s / 2.);
		break;
	}
	p.setBrush(Qt::NoBrush);
	p.drawPath(path);
}

} // namespace

ScheduleBox::ScheduleBox(QWidget *parent, Fn<void(int64_t at)> chosen)
: LayerPanel(parent, u"Schedule message"_q)
, _chosen(std::move(chosen))
, _summary(u"Will be sent"_q)
, _twelveHour(LocaleUsesTwelveHours())
, _schedule(this, rpl::single(u"Schedule"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	const auto now = QDateTime::currentDateTime();
	const auto at = [&](int days, int hour) {
		return QDateTime(now.date().addDays(days), QTime(hour, 0));
	};
	_quick.push_back({ u"In 1 hour"_q, now.addSecs(3600) });
	_quick.push_back({ u"In 3 hours"_q, now.addSecs(3 * 3600) });
	if (now.time().hour() < 19) {
		_quick.push_back({ u"This evening"_q, at(0, 20) });
		_quick.push_back({ u"Tomorrow morning"_q, at(1, 9) });
	} else {
		_quick.push_back({ u"Tomorrow morning"_q, at(1, 9) });
		_quick.push_back({ u"Tomorrow evening"_q, at(1, 20) });
	}
	// The custom choice starts an hour from now, rounded up to 5 minutes.
	auto start = now.addSecs(3600);
	const auto extra = (5 - start.time().minute() % 5) % 5;
	init(start.addSecs(extra * 60));
}

ScheduleBox::ScheduleBox(QWidget *parent, Moment moment, Fn<void(int64_t at)> chosen)
: LayerPanel(parent, moment.title)
, _chosen(std::move(chosen))
, _summary(moment.summary)
, _twelveHour(LocaleUsesTwelveHours())
, _schedule(this, rpl::single(moment.confirm), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	init(moment.start);
}

ScheduleBox::ScheduleBox(QWidget *parent, PastDay day, Fn<void(QDate)> chosen)
: LayerPanel(parent, day.title)
, _dayChosen(std::move(chosen))
, _firstDay(std::min(day.first, QDate::currentDate())) // a wrong clock
, _schedule(this, rpl::single(QString()), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	_schedule->hide();
	init(QDateTime(std::clamp(day.shown, _firstDay, QDate::currentDate()), QTime()));
}

void ScheduleBox::init(const QDateTime &start) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_date = start.date();
	_month = QDate(_date.year(), _date.month(), 1);
	_hour = start.time().hour();
	_minute = start.time().minute();
	_schedule->setClickedCallback([=] { choose(picked()); });
	_cancel->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

int ScheduleBox::layoutContent(int left, int top, int width) {
	_left = left;
	_top = top;
	_width = width;
	// A low window: without the quick choices first, then with tighter weeks.
	const auto count = [&] {
		return (timeTop() - _top) + (_dayChosen ? 0 : (Px(kTimeHeight) + Px(kSummaryHeight)));
	};
	const auto room = height()
		- 2 * st::forwardMargin
		- titleHeight()
		- (Px(kButtonsSkip) + _cancel->height() + Px(kButtonsBottom));
	_quickShown = true;
	_cellHeight = Px(kCellHeight);
	if (count() > room) {
		_quickShown = false;
	}
	if (const auto extra = count() - room; extra > 0) {
		_cellHeight = std::max(_cellHeight - (extra + 5) / 6, Px(20));
	}
	const auto content = count();
	const auto buttons = top + content + Px(kButtonsSkip);
	const auto right = left + width + st::forwardPadding.right() - 10;
	_schedule->moveToLeft(right - _schedule->width(), buttons);
	_cancel->moveToLeft((_dayChosen ? right : _schedule->x()) - _cancel->width(), buttons);
	return content + Px(kButtonsSkip) + _cancel->height() + Px(kButtonsBottom);
}

int ScheduleBox::quickCount() const {
	return _quickShown ? int(_quick.size()) : 0;
}

int ScheduleBox::calendarTop() const {
	const auto rows = (quickCount() + 1) / 2;
	if (!rows) {
		return _top + Px(4);
	}
	return _top + Px(4) + rows * Px(kQuickHeight) + (rows - 1) * Px(kQuickGap) + Px(kSectionSkip);
}

int ScheduleBox::timeTop() const {
	return calendarTop() + Px(kMonthHeight) + Px(kWeekdaysHeight) + 6 * _cellHeight + Px(kTimeSkip);
}

QRect ScheduleBox::quickRect(int index) const {
	const auto w = (_width - Px(kQuickGap)) / 2;
	const auto row = index / 2;
	const auto column = index % 2;
	return QRect(
		_left + column * (w + Px(kQuickGap)),
		_top + Px(4) + row * (Px(kQuickHeight) + Px(kQuickGap)),
		w,
		Px(kQuickHeight));
}

QRect ScheduleBox::monthArrowRect(int index) const {
	const auto size = Px(32);
	const auto top = calendarTop() + (Px(kMonthHeight) - size) / 2;
	const auto right = _left + _width;
	return QRect(right - (2 - index) * size - (index ? 0 : Px(4)), top, size, size);
}

QRect ScheduleBox::cellRect(int index) const {
	const auto top = calendarTop() + Px(kMonthHeight) + Px(kWeekdaysHeight);
	const auto x0 = _left + (index % 7) * _width / 7;
	const auto x1 = _left + (index % 7 + 1) * _width / 7;
	return QRect(x0, top + (index / 7) * _cellHeight, x1 - x0, _cellHeight);
}

QDate ScheduleBox::cellDate(int index) const {
	const auto first = int(QLocale().firstDayOfWeek());
	const auto offset = (_month.dayOfWeek() - first + 7) % 7;
	const auto date = _month.addDays(index - offset);
	return (date.month() == _month.month()) ? date : QDate();
}

QRect ScheduleBox::segmentRect(Segment segment) const {
	auto right = _left + _width;
	if (_twelveHour) {
		right -= 2 * Px(kPeriodWidth) + Px(12);
	}
	const auto top = timeTop();
	const auto minute = QRect(right - Px(kSegmentWidth), top, Px(kSegmentWidth), Px(kTimeHeight));
	if (segment == Segment::Minute) {
		return minute;
	}
	return QRect(minute.x() - Px(kColonWidth) - Px(kSegmentWidth), top, Px(kSegmentWidth), Px(kTimeHeight));
}

QRect ScheduleBox::stepRect(int index) const {
	const auto box = segmentRect((index < 2) ? Segment::Hour : Segment::Minute);
	const auto half = box.height() / 2;
	return QRect(
		box.right() + 1 - Px(kStepWidth),
		box.y() + ((index % 2) ? half : 0),
		Px(kStepWidth),
		(index % 2) ? (box.height() - half) : half);
}

QRect ScheduleBox::periodRect(int index) const {
	const auto right = _left + _width;
	return QRect(
		right - (2 - index) * Px(kPeriodWidth),
		timeTop(),
		Px(kPeriodWidth),
		Px(kTimeHeight));
}

int ScheduleBox::hitTest(QPoint point) const {
	for (auto i = 0; i != quickCount(); ++i) {
		if (quickRect(i).contains(point)) {
			return kHitQuick + i;
		}
	}
	for (auto i = 0; i != 2; ++i) {
		if (monthArrowRect(i).contains(point) && (i ? canGoForward() : canGoBack())) {
			return kHitArrow + i;
		}
	}
	for (auto i = 0; i != kCells; ++i) {
		if (cellRect(i).contains(point)) {
			return allowed(cellDate(i)) ? (kHitCell + i) : -1;
		}
	}
	if (_dayChosen) {
		return -1;
	}
	for (auto i = 0; i != 4; ++i) {
		if (stepRect(i).contains(point)) {
			return kHitStep + i;
		}
	}
	if (segmentRect(Segment::Hour).contains(point)) {
		return kHitSegment;
	} else if (segmentRect(Segment::Minute).contains(point)) {
		return kHitSegment + 1;
	}
	if (_twelveHour) {
		for (auto i = 0; i != 2; ++i) {
			if (periodRect(i).contains(point)) {
				return kHitPeriod + i;
			}
		}
	}
	return -1;
}

bool ScheduleBox::canGoBack() const {
	const auto first = _dayChosen ? _firstDay : QDate::currentDate();
	return _month > QDate(first.year(), first.month(), 1);
}

bool ScheduleBox::canGoForward() const {
	const auto today = QDate::currentDate();
	return !_dayChosen || _month < QDate(today.year(), today.month(), 1);
}

bool ScheduleBox::allowed(QDate date) const {
	const auto today = QDate::currentDate();
	return date.isValid()
		&& (_dayChosen ? (date >= _firstDay && date <= today) : (date >= today));
}

void ScheduleBox::chooseDay() {
	const auto chosen = _dayChosen;
	const auto date = _date;
	close();
	chosen(date);
}

void ScheduleBox::moveDay(int delta) {
	_date = std::clamp(_date.addDays(delta), _firstDay, QDate::currentDate());
	_month = QDate(_date.year(), _date.month(), 1);
	update();
}

QDateTime ScheduleBox::picked() const {
	return QDateTime(_date, QTime(_hour, _minute));
}

void ScheduleBox::showMonth(int delta) {
	if ((delta < 0 && !canGoBack()) || (delta > 0 && !canGoForward())) {
		return;
	}
	const auto today = QDate::currentDate();
	const auto month = [](QDate date) { return QDate(date.year(), date.month(), 1); };
	_month = std::max(_month.addMonths(delta), month(_dayChosen ? _firstDay : today));
	if (_dayChosen) {
		_month = std::min(_month, month(today));
	}
	// Keep the same day of the month selected, as far as it exists.
	const auto day = std::min(_date.day(), _month.daysInMonth());
	_date = QDate(_month.year(), _month.month(), day);
	_date = _dayChosen
		? std::clamp(_date, _firstDay, today)
		: std::max(_date, today);
	_tooSoon = false;
	update();
}

void ScheduleBox::stepHour(int delta) {
	_hour = ((_hour + delta) % 24 + 24) % 24;
	_typed.clear();
	_tooSoon = false;
	update();
}

void ScheduleBox::stepMinute(int delta) {
	_minute = ((_minute + delta) % 60 + 60) % 60;
	_typed.clear();
	_tooSoon = false;
	update();
}

void ScheduleBox::focusSegment(Segment segment) {
	_segment = segment;
	_typed.clear();
	update();
}

void ScheduleBox::typeDigit(int digit) {
	if (_segment == Segment::None) {
		focusSegment(Segment::Hour);
	}
	_tooSoon = false;
	_typed += QChar('0' + digit);
	const auto value = _typed.toInt();
	if (_segment == Segment::Hour) {
		const auto max = _twelveHour ? 12 : 23;
		const auto setHour = [&](int hour) {
			if (_twelveHour) {
				_hour = (hour % 12) + ((_hour >= 12) ? 12 : 0);
			} else {
				_hour = hour;
			}
		};
		if (_typed.size() == 1) {
			if (value > 0 || !_twelveHour) {
				setHour(value);
			}
			if (value * 10 > max) {
				focusSegment(Segment::Minute);
			}
		} else {
			if (value <= max && (value > 0 || !_twelveHour)) {
				setHour(value);
			} else if (digit > 0 || !_twelveHour) {
				setHour(digit);
			}
			focusSegment(Segment::Minute);
		}
	} else {
		if (_typed.size() == 1) {
			_minute = value;
			if (value > 5) {
				_typed.clear();
			}
		} else {
			_minute = (value <= 59) ? value : digit;
			_typed.clear();
		}
	}
	update();
}

void ScheduleBox::choose(const QDateTime &at) {
	if (at <= QDateTime::currentDateTime().addSecs(30)) {
		// Too soon or past: say so in the summary instead of sending.
		_tooSoon = true;
		update();
		return;
	}
	const auto chosen = _chosen;
	const auto secs = at.toSecsSinceEpoch();
	close();
	if (chosen) {
		chosen(secs);
	}
}

void ScheduleBox::paintContent(QPainter &p, QRect panel) {
	auto hq = PainterHighQualityEnabler(p);
	const auto accent = st::activeButtonBg->c;
	const auto full = _width + st::forwardPadding.left() + st::forwardPadding.right();

	// Quick choices, as tiles.
	for (auto i = 0; i != quickCount(); ++i) {
		const auto r = quickRect(i);
		const auto over = _hover.value(kHitQuick + i);
		auto path = QPainterPath();
		path.addRoundedRect(QRectF(r), Px(kQuickRadius), Px(kQuickRadius));
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::windowBgOver, st::windowBgRipple, over));
		p.drawPath(path);
		p.save();
		p.setClipPath(path);
		_ripple.paint(p, i, r.x(), r.y(), width());
		p.restore();
		const auto textLeft = r.x() + Px(14);
		const auto textWidth = r.right() - Px(8) - textLeft;
		const auto lineHeight = st::semiboldFont->height;
		const auto textTop = r.y() + (r.height() - lineHeight - st::scheduleSmallFont->height - 2) / 2;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(textLeft, textTop, textWidth, lineHeight),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::semiboldFont->elided(_quick[i].text, textWidth));
		p.setFont(st::scheduleSmallFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(textLeft, textTop + lineHeight + 2, textWidth, st::scheduleSmallFont->height),
			Qt::AlignLeft | Qt::AlignVCenter,
			st::scheduleSmallFont->elided(WhenText(_quick[i].at), textWidth));
	}

	// Divider between the quick choices and the calendar.
	const auto calendar = calendarTop();
	if (quickCount()) {
		p.fillRect(
			QRect(panel.x(), calendar - Px(kSectionSkip) / 2, full, st::lineWidth),
			st::shadowFg);
	}

	// Month header: name, then previous and next.
	const auto monthName = QLocale().standaloneMonthName(_month.month(), QLocale::LongFormat);
	const auto monthTitle = monthName.left(1).toUpper() + monthName.mid(1)
		+ u" "_q + QString::number(_month.year());
	p.setFont(st::scheduleMonthFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		QRect(_left + Px(4), calendar, _width, Px(kMonthHeight)),
		Qt::AlignLeft | Qt::AlignVCenter,
		monthTitle);
	for (auto i = 0; i != 2; ++i) {
		const auto r = monthArrowRect(i);
		const auto enabled = i ? canGoForward() : canGoBack();
		const auto over = _hover.value(kHitArrow + i);
		if (over > 0.) {
			p.setPen(Qt::NoPen);
			p.setBrush(anim::color(st::boxBg, st::windowBgOver, over));
			p.drawEllipse(r);
		}
		auto pen = QPen(st::windowBoldFg->c, 1.8);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setOpacity(enabled ? 1. : 0.3);
		p.setPen(pen);
		PaintChevron(p, QRectF(r).center(), Px(11), i);
		p.setOpacity(1.);
	}

	// Weekday names, starting from the locale's first day.
	const auto first = int(QLocale().firstDayOfWeek());
	const auto weekdays = calendar + Px(kMonthHeight);
	p.setFont(st::scheduleSmallFont);
	p.setPen(st::windowSubTextFg);
	for (auto c = 0; c != 7; ++c) {
		const auto day = ((first - 1 + c) % 7) + 1;
		const auto r = cellRect(c);
		p.drawText(
			QRect(r.x(), weekdays, r.width(), Px(kWeekdaysHeight)),
			Qt::AlignCenter,
			QLocale().dayName(day, QLocale::ShortFormat));
	}

	// Days.
	const auto circleSize = std::min(Px(kCellCircle), _cellHeight - Px(2));
	const auto today = QDate::currentDate();
	for (auto i = 0; i != kCells; ++i) {
		const auto date = cellDate(i);
		if (!date.isValid()) {
			continue;
		}
		const auto r = cellRect(i);
		const auto circle = QRectF(
			r.x() + (r.width() - circleSize) / 2.,
			r.y() + (r.height() - circleSize) / 2.,
			circleSize,
			circleSize);
		const auto selected = (date == _date);
		if (selected) {
			p.setPen(Qt::NoPen);
			p.setBrush(accent);
			p.drawEllipse(circle);
		} else {
			if (const auto over = _hover.value(kHitCell + i); over > 0.) {
				p.setPen(Qt::NoPen);
				p.setBrush(anim::color(st::boxBg, st::windowBgOver, over));
				p.drawEllipse(circle);
			}
			if (date == today) {
				p.setPen(QPen(accent, 1.5));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(circle.adjusted(0.75, 0.75, -0.75, -0.75));
			}
		}
		p.setFont((selected || date == today) ? st::semiboldFont : st::normalFont);
		p.setPen(selected
			? st::activeButtonFg->c
			: (date == today)
			? accent
			: st::windowBoldFg->c);
		p.setOpacity(allowed(date) ? 1. : 0.3);
		p.drawText(circle, Qt::AlignCenter, QString::number(date.day()));
		p.setOpacity(1.);
	}

	if (_dayChosen) {
		return;
	}

	// Time: label, then hour : minute and AM / PM.
	const auto time = timeTop();
	p.fillRect(
		QRect(panel.x(), time - Px(kTimeSkip) / 2 - 1, full, st::lineWidth),
		st::shadowFg);
	st::menuIconSchedule.paint(
		p,
		_left,
		time + (Px(kTimeHeight) - st::menuIconSchedule.height()) / 2,
		width());
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	// Where there is room for the word: the clock says it too.
	const auto label = u"Time"_q;
	const auto labelLeft = _left + st::menuIconSchedule.width() + Px(10);
	if (labelLeft + st::semiboldFont->width(label) <= segmentRect(Segment::Hour).x() - Px(6)) {
		p.drawText(
			QRect(labelLeft, time, _width, Px(kTimeHeight)),
			Qt::AlignLeft | Qt::AlignVCenter,
			label);
	}
	const auto paintSegment = [&](Segment segment, int value, int index) {
		const auto r = segmentRect(segment);
		const auto focused = (_segment == segment);
		const auto over = _hover.value(kHitSegment + index);
		p.setPen(focused ? QPen(accent, 2.) : Qt::NoPen);
		p.setBrush(anim::color(st::windowBgOver, st::windowBgRipple, over));
		p.drawRoundedRect(QRectF(r).adjusted(1, 1, -1, -1), 10., 10.);
		const auto number = QRect(r.x(), r.y(), r.width() - Px(kStepWidth) + Px(4), r.height());
		p.setFont(st::scheduleTimeFont);
		p.setPen(st::windowBoldFg);
		const auto text = (focused && !_typed.isEmpty() && _typed.size() < 2)
			? _typed
			: (segment == Segment::Hour && _twelveHour)
			? QString::number(value)
			: u"%1"_q.arg(value, 2, 10, QChar('0'));
		p.drawText(number, Qt::AlignCenter, text);
		for (auto k = 0; k != 2; ++k) {
			const auto step = index * 2 + k;
			const auto s = stepRect(step);
			const auto o = _hover.value(kHitStep + step);
			auto pen = QPen(anim::color(st::windowSubTextFg, st::windowBoldFg, o), 1.6);
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			const auto c = QRectF(s).center() + QPointF(-Px(3), k ? -Px(3) : Px(3));
			PaintChevron(p, c, Px(8), k ? 3 : 2);
		}
	};
	const auto hourShown = _twelveHour ? ((_hour % 12) ? (_hour % 12) : 12) : _hour;
	paintSegment(Segment::Hour, hourShown, 0);
	paintSegment(Segment::Minute, _minute, 1);
	const auto hourRect = segmentRect(Segment::Hour);
	p.setFont(st::scheduleTimeFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(hourRect.right() + 1, time, Px(kColonWidth), Px(kTimeHeight) - Px(3)),
		Qt::AlignCenter,
		u":"_q);
	if (_twelveHour) {
		const auto both = periodRect(0).united(periodRect(1));
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(QRectF(both), 10., 10.);
		const auto pm = (_hour >= 12);
		for (auto i = 0; i != 2; ++i) {
			const auto r = periodRect(i);
			const auto active = (pm == (i == 1));
			if (active) {
				p.setBrush(accent);
				p.drawRoundedRect(QRectF(r).adjusted(3, 3, -3, -3), 8., 8.);
			} else if (const auto over = _hover.value(kHitPeriod + i); over > 0.) {
				p.setBrush(anim::color(st::windowBgOver, st::windowBgRipple, over));
				p.drawRoundedRect(QRectF(r).adjusted(3, 3, -3, -3), 8., 8.);
			}
			p.setFont(st::semiboldFont);
			p.setPen(active ? st::activeButtonFg->c : st::windowSubTextFg->c);
			p.drawText(r, Qt::AlignCenter, i ? QLocale().pmText() : QLocale().amText());
			p.setPen(Qt::NoPen);
		}
	}

	// What the choice means, or that it is too soon.
	const auto soon = _tooSoon || picked() <= QDateTime::currentDateTime().addSecs(30);
	p.setFont(st::normalFont);
	p.setPen(soon ? st::attentionButtonFg : st::windowSubTextFg);
	const auto summary = soon ? u"Choose a time in the future"_q : SummaryText(_summary, picked());
	p.drawText(
		QRect(_left, time + Px(kTimeHeight), _width, Px(kSummaryHeight)),
		Qt::AlignCenter,
		st::normalFont->elided(summary, _width));
}

void ScheduleBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = hitTest(e->pos());
	setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	if (_over != over) {
		_over = over;
		_hover.setOver((over >= 0) ? std::optional{ over } : std::nullopt, [=] { update(); });
	}
}

void ScheduleBox::leaveEventHook(QEvent *e) {
	_over = -1;
	_hover.clear([=] { update(); });
}

void ScheduleBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	if (e->button() != Qt::LeftButton) {
		return;
	}
	setFocus();
	const auto hit = hitTest(e->pos());
	if (hit >= kHitQuick && hit < kHitQuick + quickCount()) {
		const auto r = quickRect(hit);
		_pressedQuick = hit;
		_ripple.start(hit, r.size(), e->pos() - r.topLeft(), [=] { update(); });
		return;
	} else if (hit >= kHitCell && hit < kHitCell + kCells) {
		_date = cellDate(hit - kHitCell);
		_tooSoon = false;
		update();
		if (_dayChosen) {
			chooseDay();
		}
	} else if (hit == kHitArrow || hit == kHitArrow + 1) {
		showMonth(hit == kHitArrow ? -1 : 1);
	} else if (hit >= kHitStep && hit < kHitStep + 4) {
		const auto step = hit - kHitStep;
		const auto up = (step % 2 == 0);
		if (step < 2) {
			_segment = Segment::Hour;
			stepHour(up ? 1 : -1);
		} else {
			_segment = Segment::Minute;
			stepMinute(up ? 5 : -5);
		}
	} else if (hit == kHitSegment || hit == kHitSegment + 1) {
		focusSegment((hit == kHitSegment) ? Segment::Hour : Segment::Minute);
	} else if (hit == kHitPeriod || hit == kHitPeriod + 1) {
		const auto pm = (hit == kHitPeriod + 1);
		if (pm != (_hour >= 12)) {
			stepHour(12);
		}
	} else if (_segment != Segment::None) {
		focusSegment(Segment::None);
	}
}

void ScheduleBox::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressedQuick, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && quickRect(pressed).contains(e->pos())) {
		choose(_quick[pressed].at);
	}
}

void ScheduleBox::wheelEvent(QWheelEvent *e) {
	const auto point = e->position().toPoint();
	const auto calendar = QRect(
		_left,
		calendarTop(),
		_width,
		Px(kMonthHeight) + Px(kWeekdaysHeight) + 6 * _cellHeight);
	const auto hour = _dayChosen ? QRect() : segmentRect(Segment::Hour);
	const auto minute = _dayChosen ? QRect() : segmentRect(Segment::Minute);
	if (!calendar.contains(point) && !hour.contains(point) && !minute.contains(point)) {
		return;
	}
	// Touchpads send small deltas: add them up to whole notches.
	_wheel += e->angleDelta().y();
	const auto steps = _wheel / 120;
	if (!steps) {
		return;
	}
	_wheel -= steps * 120;
	if (calendar.contains(point)) {
		showMonth(-steps);
	} else if (hour.contains(point)) {
		stepHour(steps);
	} else {
		stepMinute(steps);
	}
}

void ScheduleBox::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if (_dayChosen) {
		switch (key) {
		case Qt::Key_Left: moveDay(-1); return;
		case Qt::Key_Right: moveDay(1); return;
		case Qt::Key_Up: moveDay(-7); return;
		case Qt::Key_Down: moveDay(7); return;
		case Qt::Key_PageUp: showMonth(-1); return;
		case Qt::Key_PageDown: showMonth(1); return;
		case Qt::Key_Return:
		case Qt::Key_Enter: chooseDay(); return;
		}
		LayerPanel::keyPressEvent(e);
		return;
	}
	if (key >= Qt::Key_0 && key <= Qt::Key_9) {
		typeDigit(key - Qt::Key_0);
	} else if (key == Qt::Key_Up || key == Qt::Key_Down) {
		const auto delta = (key == Qt::Key_Up) ? 1 : -1;
		if (_segment == Segment::Hour) {
			stepHour(delta);
		} else if (_segment == Segment::Minute) {
			stepMinute(delta);
		} else {
			focusSegment(Segment::Hour);
		}
	} else if (key == Qt::Key_Left || key == Qt::Key_Right) {
		// Two segments: either arrow moves to the other one.
		focusSegment((_segment == Segment::Hour) ? Segment::Minute : Segment::Hour);
	} else if (key == Qt::Key_A || key == Qt::Key_P) {
		if (_twelveHour && ((key == Qt::Key_P) != (_hour >= 12))) {
			stepHour(12);
		}
	} else if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
		showMonth((key == Qt::Key_PageUp) ? -1 : 1);
	} else if (key == Qt::Key_Return || key == Qt::Key_Enter) {
		choose(picked());
	} else {
		LayerPanel::keyPressEvent(e);
	}
}

// ---- the list

ScheduledListBox::ScheduledListBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: LayerPanel(parent, u"Scheduled messages"_q)
, _core(core)
, _chat(chat) {
	setMouseTracking(true);
	_core->scheduledChanges() | rpl::on_next([=](QString changed) {
		if (changed == _chat) {
			refresh();
		}
	}, lifetime());
	refresh();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void ScheduledListBox::refresh() {
	_entries = _core->scheduled(_chat);
	if (_entries.empty() && isVisible()) {
		close();
		return;
	}
	relayout();
}

int ScheduledListBox::layoutContent(int left, int top, int width) {
	_left = left;
	_top = top;
	_width = width;
	return int(_entries.size()) * 64 + 10;
}

QRect ScheduledListBox::rowRect(int index) const {
	return QRect(_left, _top + index * 64, _width, 64);
}

QRect ScheduledListBox::sendRect(int index) const {
	const auto r = rowRect(index);
	return QRect(r.right() - 160, r.y() + 34, 80, 22);
}

QRect ScheduledListBox::cancelRect(int index) const {
	const auto r = rowRect(index);
	return QRect(r.right() - 70, r.y() + 34, 70, 22);
}

void ScheduledListBox::paintContent(QPainter &p, QRect panel) {
	for (auto i = 0; i != int(_entries.size()); ++i) {
		const auto &entry = _entries[i];
		const auto r = rowRect(i);
		const auto when = QDateTime::fromSecsSinceEpoch(entry.at);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(QRect(r.x(), r.y() + 8, r.width(), st::semiboldFont->height), Qt::AlignLeft, WhenText(when));
		auto text = Ui::Whatagram::WhatsAppPlain(entry.text).simplified();
		if (entry.files > 0) {
			const auto label = (entry.files > 1)
				? u"%1 files"_q.arg(entry.files)
				: Bridge::KindLabel(Bridge::Kind(entry.kind));
			text = text.isEmpty() ? label : (label + u", "_q + text);
		}
		p.setFont(st::normalFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(r.x(), r.y() + 34, r.width() - 170, st::normalFont->height + 4),
			Qt::AlignLeft,
			st::normalFont->elided(text, r.width() - 170));
		const auto link = [&](QRect rect, const QString &label, bool attention) {
			const auto over = rect.contains(_point);
			auto font = st::normalFont;
			if (over) {
				font = font->underline();
			}
			p.setFont(font);
			p.setPen(attention ? st::attentionButtonFg : st::windowActiveTextFg);
			p.drawText(rect, Qt::AlignRight | Qt::AlignVCenter, label);
		};
		link(sendRect(i), u"Send now"_q, false);
		link(cancelRect(i), u"Cancel"_q, true);
		if (i + 1 != int(_entries.size())) {
			p.fillRect(QRect(r.x(), r.bottom(), r.width(), st::lineWidth), st::shadowFg);
		}
	}
}

void ScheduledListBox::mouseMoveEvent(QMouseEvent *e) {
	_point = e->pos();
	auto over = false;
	for (auto i = 0; i != int(_entries.size()); ++i) {
		over = over || sendRect(i).contains(_point) || cancelRect(i).contains(_point);
	}
	setCursor(over ? style::cur_pointer : style::cur_default);
	update();
}

void ScheduledListBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	for (auto i = 0; i != int(_entries.size()); ++i) {
		if (sendRect(i).contains(e->pos())) {
			_core->sendScheduledNow(_entries[i].sid);
			return;
		} else if (cancelRect(i).contains(e->pos())) {
			_core->cancelScheduled(_entries[i].sid);
			return;
		}
	}
}

} // namespace History
