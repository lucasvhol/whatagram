// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/filter_tabs.h"

#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {

FilterTabs::FilterTabs(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
	setStatusTab(false);
}

void FilterTabs::setStatusTab(bool shown) {
	_tabs.clear();
	auto left = st::dialogsFilterSkip;
	auto list = std::vector<std::pair<Filter, QString>>{
		{ Filter::All, u"All chats"_q },
		{ Filter::Unread, u"Unread"_q },
		{ Filter::Personal, u"Personal"_q },
		{ Filter::Groups, u"Groups"_q },
	};
	if (shown) {
		list.push_back({ Filter::Status, u"Status"_q });
	}
	for (const auto &[filter, text] : list) {
		const auto w = st::dialogsFilterFont->width(text) + 2 * st::dialogsFilterPadding;
		_tabs.push_back({ filter, text, left, w });
		left += w;
	}
	if (!shown && _active == Filter::Status) {
		setActive(Filter::All);
	}
	_over = -1;
	update();
}

void FilterTabs::setActive(Filter filter) {
	if (_active != filter) {
		const auto was = _active;
		_barFrom = 0;
		for (auto i = 0; i != int(_tabs.size()); ++i) {
			if (_tabs[i].filter == was) {
				_barFrom = i;
			}
		}
		_active = filter;
		_barAnimation.stop();
		_barAnimation.start([=] { update(); }, 0., 1., 220, anim::easeOutCirc);
		update();
		_changes.fire_copy(filter);
	}
}

Filter FilterTabs::active() const {
	return _active;
}

rpl::producer<Filter> FilterTabs::changes() const {
	return _changes.events();
}

int FilterTabs::tabAt(QPoint point) const {
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		if (point.x() >= _tabs[i].left && point.x() < _tabs[i].left + _tabs[i].width) {
			return i;
		}
	}
	return -1;
}

void FilterTabs::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::dialogsBg);
	p.setFont(st::dialogsFilterFont);
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto &tab = _tabs[i];
		const auto active = (tab.filter == _active);
		if (i == _over && !active) {
			p.fillRect(tab.left, 0, tab.width, height() - st::lineWidth, st::windowBgOver);
		}
		p.setPen(active ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(QRect(tab.left, 0, tab.width, height()), Qt::AlignCenter, tab.text);
		if (active) {
			// tdesktop: a rounded bar under the active tab's text,
			// sliding over from the previous tab.
			const auto barOf = [&](const Tab &t) {
				return std::pair<double, double>(
					t.left + st::dialogsFilterPadding - 2,
					t.width - 2 * st::dialogsFilterPadding + 4);
			};
			const auto progress = _barAnimation.value(1.);
			const auto [toLeft, toWidth] = barOf(tab);
			const auto [fromLeft, fromWidth] = barOf(_tabs[std::clamp(_barFrom, 0, int(_tabs.size()) - 1)]);
			const auto left = fromLeft + (toLeft - fromLeft) * progress;
			const auto w = fromWidth + (toWidth - fromWidth) * progress;
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			const auto bar = QRectF(left, height() - st::dialogsFilterBar, w, st::dialogsFilterBar * 2);
			p.drawRoundedRect(bar, st::dialogsFilterBar, st::dialogsFilterBar);
		}
	}
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
}

void FilterTabs::mouseMoveEvent(QMouseEvent *e) {
	const auto over = tabAt(e->pos());
	if (_over != over) {
		_over = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void FilterTabs::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void FilterTabs::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		if (const auto index = tabAt(e->pos()); index >= 0) {
			setActive(_tabs[index].filter);
		}
	}
}

} // namespace Dialogs
