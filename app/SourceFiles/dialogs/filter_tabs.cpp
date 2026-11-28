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
	auto left = st::dialogsFilterSkip;
	for (const auto &[filter, text] : {
		std::pair{ Filter::All, u"All chats"_q },
		std::pair{ Filter::Unread, u"Unread"_q },
		std::pair{ Filter::Personal, u"Personal"_q },
		std::pair{ Filter::Groups, u"Groups"_q },
	}) {
		const auto w = st::dialogsFilterFont->width(text) + 2 * st::dialogsFilterPadding;
		_tabs.push_back({ filter, text, left, w });
		left += w;
	}
}

void FilterTabs::setActive(Filter filter) {
	if (_active != filter) {
		_active = filter;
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
			// tdesktop: a rounded bar under the active tab's text.
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			const auto bar = QRect(
				tab.left + st::dialogsFilterPadding - 2,
				height() - st::dialogsFilterBar,
				tab.width - 2 * st::dialogsFilterPadding + 4,
				st::dialogsFilterBar * 2);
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
