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
	setCategories({});
}

void FilterTabs::setCategories(CategoryOptions options) {
	_options = options;
	_tabs.clear();
	auto left = st::dialogsFilterSkip;
	auto list = std::vector<std::pair<Filter, QString>>{
		{ Filter::All, u"All chats"_q },
	};
	if (options.unread) {
		list.push_back({ Filter::Unread, u"Unread"_q });
	}
	if (options.personal) {
		list.push_back({ Filter::Personal, u"Personal"_q });
	}
	if (options.groups) {
		list.push_back({ Filter::Groups, u"Groups"_q });
	}
	if (_favorites && options.favorites) {
		list.push_back({ Filter::Favorites, u"Favorites"_q });
	}
	if (options.channels) {
		list.push_back({ Filter::Channels, u"Channels"_q });
	}
	for (auto i = 0; options.labels && i != int(_labels.size()); ++i) {
		list.push_back({ Filter(int(Filter::LabelFirst) + i), _labels[i].second });
	}
	if (options.status) {
		list.push_back({ Filter::Status, u"Status"_q });
	}
	for (const auto &[filter, text] : list) {
		const auto w = st::dialogsFilterFont->width(text) + 2 * st::dialogsFilterPadding;
		_tabs.push_back({ filter, text, left, w });
		left += w;
	}
	const auto activeVisible = ranges::any_of(_tabs, [&](const Tab &tab) {
		return tab.filter == _active;
	});
	if (!activeVisible) {
		setActive(Filter::All);
	}
	_hover.reset();
	_ripple.reset();
	_pressed = -1;
	_scrollOffset = std::clamp(_scrollOffset, 0, maxScroll());
	update();
}

void FilterTabs::setStatusTab(bool shown) {
	auto options = _options;
	options.status = shown;
	setCategories(options);
}

void FilterTabs::setLabels(std::vector<std::pair<QString, QString>> labels) {
	if (labels == _labels) {
		return;
	}
	const auto activeId = labelId(_active);
	_labels = std::move(labels);
	if (IsLabel(_active)) {
		// Keep the same label selected if it is still there.
		const auto i = ranges::find(_labels, activeId, &std::pair<QString, QString>::first);
		_active = (i != end(_labels))
			? Filter(int(Filter::LabelFirst) + int(i - begin(_labels)))
			: Filter::All;
		if (_active == Filter::All) {
			_changes.fire_copy(Filter::All);
		}
	}
	setCategories(_options);
}

void FilterTabs::setFavorites(bool any) {
	if (_favorites != any) {
		_favorites = any;
		if (!any && _active == Filter::Favorites) {
			_changes.fire_copy(Filter::All);
		}
		setCategories(_options);
	}
}

QString FilterTabs::labelId(Filter filter) const {
	const auto index = int(filter) - int(Filter::LabelFirst);
	return (IsLabel(filter) && index < int(_labels.size())) ? _labels[index].first : QString();
}

int FilterTabs::requiredWidth() const {
	if (_tabs.empty()) {
		return 0;
	}
	return _tabs.back().left + _tabs.back().width + st::dialogsFilterSkip;
}

void FilterTabs::setStatusUnseen(bool unseen) {
	if (_statusUnseen != unseen) {
		_statusUnseen = unseen;
		update();
	}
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
		scrollToActive();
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

int FilterTabs::maxScroll() const {
	if (_tabs.empty()) {
		return 0;
	}
	const auto total = _tabs.back().left + _tabs.back().width + st::dialogsFilterSkip;
	return std::max(total - width(), 0);
}

void FilterTabs::scrollToActive() {
	const auto max = maxScroll();
	if (max <= 0) {
		_scrollOffset = 0;
		return;
	}
	for (const auto &tab : _tabs) {
		if (tab.filter != _active) {
			continue;
		}
		const auto margin = 24;
		auto target = _scrollOffset;
		if (tab.left - target < margin) {
			target = std::max(tab.left - margin, 0);
		} else if (tab.left + tab.width - target > width() - margin) {
			target = std::min(tab.left + tab.width - width() + margin, max);
		}
		if (target != _scrollOffset) {
			_scrollFrom = _scrollOffset;
			_scrollTarget = target;
			_scrollAnimation.start([=] {
				_scrollOffset = int(std::round(_scrollFrom + (_scrollTarget - _scrollFrom) * _scrollAnimation.value(1.)));
				update();
			}, 0., 1., 180, anim::easeOutCirc);
		}
		break;
	}
}

int FilterTabs::tabAt(QPoint point) const {
	const auto x = point.x() + _scrollOffset;
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		if (x >= _tabs[i].left && x < _tabs[i].left + _tabs[i].width) {
			return i;
		}
	}
	return -1;
}

void FilterTabs::resizeEvent(QResizeEvent *e) {
	_scrollOffset = std::clamp(_scrollOffset, 0, maxScroll());
}

void FilterTabs::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::dialogsBg);
	p.setFont(st::dialogsFilterFont);
	p.save();
	p.translate(-_scrollOffset, 0);
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto &tab = _tabs[i];
		const auto active = (tab.filter == _active);
		const auto pill = QRect(tab.left + 2, 4, tab.width - 4, height() - st::lineWidth - 8);
		if (const auto over = _hover.value(i); over > 0. && !active) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(anim::color(st::dialogsBg, st::windowBgOver, over));
			p.drawRoundedRect(pill, 6, 6);
		}
		_ripple.paint(p, i, tab.left, 0, width() + _scrollOffset);
		p.setPen(active ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(QRect(tab.left, 0, tab.width, height()), Qt::AlignCenter, tab.text);
		if (tab.filter == Filter::Status && _statusUnseen) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(QPointF(tab.left + tab.width - 7., 8.), 3., 3.);
		}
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
	p.restore();
	// Soft edge fades when tabs overflow horizontally.
	const auto max = maxScroll();
	if (max > 0) {
		const auto bg = st::dialogsBg->c;
		auto transparent = bg;
		transparent.setAlpha(0);
		if (_scrollOffset > 0) {
			auto g = QLinearGradient(0, 0, 20, 0);
			g.setColorAt(0., bg);
			g.setColorAt(1., transparent);
			p.fillRect(0, 0, 20, height() - st::lineWidth, g);
		}
		if (_scrollOffset < max) {
			auto g = QLinearGradient(width() - 20, 0, width(), 0);
			g.setColorAt(0., transparent);
			g.setColorAt(1., bg);
			p.fillRect(width() - 20, 0, 20, height() - st::lineWidth, g);
		}
	}
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
}

void FilterTabs::mouseMoveEvent(QMouseEvent *e) {
	const auto over = tabAt(e->pos());
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	}
}

void FilterTabs::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void FilterTabs::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		if (const auto index = tabAt(e->pos()); index >= 0) {
			_pressed = index;
			const auto &tab = _tabs[index];
			_ripple.start(
				index,
				QSize(tab.width, height() - st::lineWidth),
				e->pos() + QPoint(_scrollOffset - tab.left, 0),
				[=] { update(); });
		}
	}
}

void FilterTabs::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == tabAt(e->pos())) {
		setActive(_tabs[pressed].filter);
	}
}

void FilterTabs::wheelEvent(QWheelEvent *e) {
	const auto max = maxScroll();
	if (max <= 0) {
		return;
	}
	const auto delta = e->angleDelta().x() ? e->angleDelta().x() : e->angleDelta().y();
	if (delta) {
		_scrollAnimation.stop();
		_scrollOffset = std::clamp(_scrollOffset - delta / 3, 0, max);
		update();
		e->accept();
	}
}

} // namespace Dialogs
