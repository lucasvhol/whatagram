// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/schedule_box.h"

#include "ui/helpers.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/wa_markup.h"
#include "ui/widgets/buttons.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/style_layers.h"
#include "styles/palette.h"

#include <QtCore/QLocale>
#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kRowHeight = 40;
constexpr auto kChipHeight = 32;
constexpr auto kSection = 30;
constexpr auto kButtonsSkip = 14;
constexpr auto kButtonsBottom = 14;
constexpr auto kDays = 7;

QString DayName(int day) {
	if (day == 0) {
		return u"Today"_q;
	} else if (day == 1) {
		return u"Tomorrow"_q;
	}
	return QLocale().dayName(QDate::currentDate().addDays(day).dayOfWeek(), QLocale::ShortFormat);
}

QString WhenText(const QDateTime &at) {
	const auto days = QDate::currentDate().daysTo(at.date());
	const auto time = QLocale().toString(at.time(), QLocale::ShortFormat);
	if (days == 0) {
		return u"Today at "_q + time;
	} else if (days == 1) {
		return u"Tomorrow at "_q + time;
	}
	return QLocale().toString(at.date(), u"ddd d MMM"_q) + u" at "_q + time;
}

} // namespace

ScheduleBox::ScheduleBox(QWidget *parent, Fn<void(int64_t at)> chosen)
: LayerPanel(parent, u"Schedule message"_q)
, _chosen(std::move(chosen))
, _schedule(this, rpl::single(u"Schedule"_q), st::defaultActiveButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	const auto now = QDateTime::currentDateTime();
	const auto at = [&](int days, int hour) {
		return QDateTime(now.date().addDays(days), QTime(hour, 0));
	};
	_quick.push_back({ u"In 1 hour"_q, now.addSecs(3600) });
	_quick.push_back({ u"In 3 hours"_q, now.addSecs(3 * 3600) });
	if (now.time().hour() < 19) {
		_quick.push_back({ u"This evening"_q, at(0, 20) });
	}
	_quick.push_back({ u"Tomorrow morning"_q, at(1, 9) });
	// The custom choice starts an hour from now, on a quarter hour.
	const auto start = now.addSecs(3600);
	_day = int(now.date().daysTo(start.date()));
	_hour = start.time().hour();
	_minute = (start.time().minute() / 15) * 15;
	_schedule->setClickedCallback([=] { choose(picked()); });
	_cancel->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

int ScheduleBox::layoutContent(int left, int top, int width) {
	_left = left;
	_top = top;
	_width = width;
	const auto quick = int(_quick.size()) * kRowHeight;
	const auto custom = kSection + kChipHeight * 2 + 8 + kSection + 56;
	const auto buttons = top + quick + custom + kButtonsSkip;
	const auto right = left + width + st::forwardPadding.right();
	_schedule->moveToLeft(right - 10 - _schedule->width(), buttons);
	_cancel->moveToLeft(_schedule->x() - _cancel->width(), buttons);
	return quick + custom + kButtonsSkip + _schedule->height() + kButtonsBottom;
}

QRect ScheduleBox::quickRect(int index) const {
	return QRect(_left - st::forwardPadding.left(), _top + index * kRowHeight, _width + st::forwardPadding.left() + st::forwardPadding.right(), kRowHeight);
}

QRect ScheduleBox::dayRect(int index) const {
	// Two rows of chips: four, then three.
	const auto row = index / 4;
	const auto column = index % 4;
	const auto gap = 8;
	const auto w = (_width - 3 * gap) / 4;
	const auto top = _top + int(_quick.size()) * kRowHeight + kSection;
	return QRect(_left + column * (w + gap), top + row * (kChipHeight + 8), w, kChipHeight);
}

QRect ScheduleBox::stepRect(int index) const {
	// [-] HH [+]  :  [-] MM [+], centered.
	const auto top = _top + int(_quick.size()) * kRowHeight + kSection + kChipHeight * 2 + 8 + kSection + 10;
	const auto size = 36;
	const auto center = _left + _width / 2;
	const auto offsets = std::array{ -150, -50, 14, 114 };
	return QRect(center + offsets[index], top, size, size);
}

QDateTime ScheduleBox::picked() const {
	return QDateTime(QDate::currentDate().addDays(_day), QTime(_hour, _minute));
}

void ScheduleBox::choose(const QDateTime &at) {
	if (at <= QDateTime::currentDateTime().addSecs(30)) {
		// Too soon or past: say so in the title row instead of sending.
		_over = -2;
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
	const auto full = _width + st::forwardPadding.left() + st::forwardPadding.right();
	// Quick choices, as tdesktop's menu rows.
	for (auto i = 0; i != int(_quick.size()); ++i) {
		const auto r = quickRect(i);
		if (const auto over = _hover.value(i); over > 0.) {
			p.fillRect(r, anim::color(st::boxBg, st::windowBgOver, over));
		}
		_ripple.paint(p, i, r.x(), r.y(), width());
		st::menuIconTimer.paint(p, _left, r.y() + (r.height() - st::menuIconTimer.height()) / 2, width());
		p.setFont(st::normalFont);
		p.setPen(st::windowBoldFg);
		p.drawText(QRect(_left + 40, r.y(), _width - 40, r.height()), Qt::AlignVCenter | Qt::AlignLeft, _quick[i].text);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(_left, r.y(), _width, r.height()), Qt::AlignVCenter | Qt::AlignRight, WhenText(_quick[i].at));
	}
	auto y = _top + int(_quick.size()) * kRowHeight;
	p.fillRect(QRect(panel.x(), y, full, st::lineWidth), st::shadowFg);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(QRect(_left, y, _width, kSection), Qt::AlignVCenter | Qt::AlignLeft, u"Or pick a day"_q);
	for (auto i = 0; i != kDays; ++i) {
		const auto r = dayRect(i);
		const auto chosen = (i == _day);
		p.setPen(chosen ? Qt::NoPen : QPen(st::windowSubTextFg, 1.));
		p.setBrush(chosen
			? st::windowActiveTextFg->c
			: anim::color(st::boxBg, st::windowBgOver, _hover.value(100 + i)));
		p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), kChipHeight / 2., kChipHeight / 2.);
		p.setFont(st::normalFont);
		p.setPen(chosen ? st::windowFgActive : st::windowBoldFg);
		p.drawText(r, Qt::AlignCenter, DayName(i));
	}
	y = dayRect(4).bottom() + 1;
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(QRect(_left, y, _width, kSection), Qt::AlignVCenter | Qt::AlignLeft, u"At"_q);
	// The time with steppers.
	for (auto i = 0; i != 4; ++i) {
		const auto r = stepRect(i);
		const auto over = _hover.value(200 + i);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::windowBgOver, st::windowBgActive, over));
		p.drawEllipse(r);
		p.setPen(QPen(anim::color(st::windowBoldFg, st::windowFgActive, over), 2.));
		const auto c = QRectF(r).center();
		p.drawLine(QPointF(c.x() - 6, c.y()), QPointF(c.x() + 6, c.y()));
		if (i % 2) {
			p.drawLine(QPointF(c.x(), c.y() - 6), QPointF(c.x(), c.y() + 6));
		}
	}
	p.setFont(st::callNameFont);
	p.setPen(st::windowBoldFg);
	const auto hours = QRect(stepRect(0).right() + 1, stepRect(0).y(), stepRect(1).x() - stepRect(0).right() - 1, 36);
	const auto minutes = QRect(stepRect(2).right() + 1, stepRect(2).y(), stepRect(3).x() - stepRect(2).right() - 1, 36);
	p.drawText(hours, Qt::AlignCenter, u"%1"_q.arg(_hour, 2, 10, QChar('0')));
	p.drawText(minutes, Qt::AlignCenter, u"%1"_q.arg(_minute, 2, 10, QChar('0')));
	p.drawText(QRect(hours.right(), hours.y(), minutes.x() - hours.right(), 36), Qt::AlignCenter, u":"_q);
	// What the choice means, or that it is too soon.
	p.setFont(st::normalFont);
	const auto soon = (_over == -2) || picked() <= QDateTime::currentDateTime().addSecs(30);
	p.setPen(soon ? st::attentionButtonFg : st::windowSubTextFg);
	p.drawText(
		QRect(_left, stepRect(0).bottom() + 4, _width, st::normalFont->height + 4),
		Qt::AlignCenter,
		soon ? u"Choose a time in the future"_q : WhenText(picked()));
}

void ScheduleBox::mouseMoveEvent(QMouseEvent *e) {
	auto over = -1;
	for (auto i = 0; i != int(_quick.size()); ++i) {
		if (quickRect(i).contains(e->pos())) {
			over = i;
		}
	}
	for (auto i = 0; i != kDays; ++i) {
		if (dayRect(i).contains(e->pos())) {
			over = 100 + i;
		}
	}
	for (auto i = 0; i != 4; ++i) {
		if (stepRect(i).contains(e->pos())) {
			over = 200 + i;
		}
	}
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
	for (auto i = 0; i != int(_quick.size()); ++i) {
		const auto r = quickRect(i);
		if (r.contains(e->pos())) {
			_pressedQuick = i;
			_ripple.start(i, r.size(), e->pos() - r.topLeft(), [=] { update(); });
			return;
		}
	}
	for (auto i = 0; i != kDays; ++i) {
		if (dayRect(i).contains(e->pos())) {
			_day = i;
			update();
			return;
		}
	}
	for (auto i = 0; i != 4; ++i) {
		if (stepRect(i).contains(e->pos())) {
			switch (i) {
			case 0: _hour = (_hour + 23) % 24; break;
			case 1: _hour = (_hour + 1) % 24; break;
			case 2: _minute = (_minute + 55) % 60; break;
			case 3: _minute = (_minute + 5) % 60; break;
			}
			if (_over == -2) {
				_over = 200 + i;
			}
			update();
			return;
		}
	}
}

void ScheduleBox::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressedQuick, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && quickRect(pressed).contains(e->pos())) {
		choose(_quick[pressed].at);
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
	Ui::Telezap::FadeInLayer(this);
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
		auto text = Ui::Telezap::WhatsAppPlain(entry.text).simplified();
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
