// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/filter_tabs.h"

#include "ui/painter.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

constexpr auto kRevealDuration = crl::time(150);

[[nodiscard]] QString MoreText() {
	return QString(QChar(0x22EF)); // ⋯
}

} // namespace

FilterTabs::FilterTabs(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
	setCategories({});
}

Filter FilterTabs::FilterForKey(const QString &key) {
	if (key == u"unread"_q) {
		return Filter::Unread;
	} else if (key == u"personal"_q) {
		return Filter::Personal;
	} else if (key == u"groups"_q) {
		return Filter::Groups;
	} else if (key == u"communities"_q) {
		return Filter::Communities;
	} else if (key == u"favorites"_q) {
		return Filter::Favorites;
	} else if (key == u"channels"_q) {
		return Filter::Channels;
	} else if (key == u"status"_q) {
		return Filter::Status;
	}
	return Filter::All;
}

void FilterTabs::setCategories(std::vector<Category> categories) {
	if (!_tabs.empty() && categories == _categories) {
		return;
	}
	// The active tab is kept by its key: a label's index may change.
	const auto activeIndex = indexOf(_active);
	const auto activeKey = (activeIndex >= 0) ? _tabs[activeIndex].key : QString();
	_categories = std::move(categories);
	_tabs.clear();
	_labelIds.clear();
	const auto add = [&](Filter filter, const QString &key, const QString &text) {
		const auto w = st::dialogsFilterFont->width(text) + 2 * st::dialogsFilterPadding;
		_tabs.push_back({ .filter = filter, .key = key, .text = text, .textWidth = w, .width = w });
	};
	add(Filter::All, QString(), u"All chats"_q);
	for (const auto &category : _categories) {
		if (category.key.startsWith(u"label:"_q)) {
			_labelIds.push_back(category.key.mid(6));
			add(Filter(int(Filter::LabelFirst) + int(_labelIds.size()) - 1), category.key, category.text);
		} else if (const auto filter = FilterForKey(category.key); filter != Filter::All) {
			add(filter, category.key, category.text);
		}
	}
	const auto kept = ranges::find(_tabs, activeKey, &Tab::key);
	const auto was = _active;
	_active = (kept != end(_tabs)) ? kept->filter : Filter::All;
	_hover.reset();
	_ripple.reset();
	_pressed = -1;
	_visibleCount = int(_tabs.size());
	refreshUnread();
	relayout();
	if (_active == Filter::All && activeKey != QString()) {
		_changes.fire_copy(Filter::All);
	} else if (_active != was) {
		// The same list moved to another index: the list shows it again.
		_changes.fire_copy(_active);
	}
	update();
}

QString FilterTabs::labelId(Filter filter) const {
	const auto index = int(filter) - int(Filter::LabelFirst);
	return (IsLabel(filter) && index < int(_labelIds.size())) ? _labelIds[index] : QString();
}

int FilterTabs::requiredWidth() const {
	auto result = 2 * st::dialogsFilterSkip;
	for (const auto &tab : _tabs) {
		result += tab.textWidth;
	}
	return _tabs.empty() ? 0 : result;
}

QString FilterTabs::CountText(int count) {
	return (count > 99) ? u"99+"_q : QString::number(count);
}

int FilterTabs::CountWidth(int count) {
	return (count > 0)
		? std::max(
			st::dialogsFilterCountFont->width(CountText(count)) + 2 * st::dialogsFilterCountPadding,
			st::dialogsFilterCountHeight)
		: 0;
}

int FilterTabs::moreWidth() const {
	return st::dialogsFilterFont->width(MoreText()) + 2 * st::dialogsFilterPadding;
}

QRect FilterTabs::moreRect() const {
	if (!_more) {
		return QRect();
	}
	auto left = st::dialogsFilterSkip;
	for (const auto &tab : _tabs) {
		if (tab.visible) {
			left = std::max(left, tab.left + tab.width);
		}
	}
	return QRect(left, 0, moreWidth(), height());
}

void FilterTabs::relayout() {
	const auto wasVisible = _visibleCount;
	const auto available = width() - 2 * st::dialogsFilterSkip;
	_more = (requiredWidth() > width()) && (_tabs.size() > 1);
	auto withCounts = requiredWidth();
	for (const auto &tab : _tabs) {
		withCounts += tab.unread ? (st::dialogsFilterCountSkip + CountWidth(tab.unread)) : 0;
	}
	_counts = (withCounts <= width());
	for (auto &tab : _tabs) {
		tab.visible = !_more;
		tab.width = tab.textWidth + ((_counts && tab.unread)
			? (st::dialogsFilterCountSkip + CountWidth(tab.unread))
			: 0);
	}
	if (_more) {
		// Tabs in order while they fit next to the "more" chip; the active
		// one always takes the last place if it would be left out.
		const auto room = available - moreWidth();
		const auto active = std::max(indexOf(_active), 0);
		auto used = 0;
		auto count = 0;
		for (; count != int(_tabs.size()); ++count) {
			if (used + _tabs[count].width > room && count > 0) {
				break;
			}
			used += _tabs[count].width;
		}
		if (active >= count) {
			while (count > 1 && used + _tabs[active].width > room) {
				used -= _tabs[--count].width;
			}
			for (auto i = 0; i != count; ++i) {
				_tabs[i].visible = true;
			}
			_tabs[active].visible = true;
		} else {
			for (auto i = 0; i != count; ++i) {
				_tabs[i].visible = true;
			}
		}
	}
	auto left = st::dialogsFilterSkip;
	_visibleCount = 0;
	for (auto &tab : _tabs) {
		if (tab.visible) {
			tab.left = left;
			left += tab.width;
			++_visibleCount;
		}
	}
	if (_visibleCount > wasVisible && !anim::Disabled()) {
		// The sidebar grew: the tabs coming back fade in.
		_revealFrom = wasVisible;
		_reveal.stop();
		_reveal.start([=] { update(); }, 0., 1., kRevealDuration, anim::linear);
	}
	if (_menu && !_more) {
		_menu = nullptr;
	}
}

int FilterTabs::indexOf(Filter filter) const {
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		if (_tabs[i].filter == filter) {
			return i;
		}
	}
	return -1;
}

std::pair<double, double> FilterTabs::barOf(Filter filter) const {
	const auto index = indexOf(filter);
	if (index < 0 || !_tabs[index].visible) {
		const auto more = moreRect();
		return { more.x() + st::dialogsFilterPadding - 2., more.width() - 2. * st::dialogsFilterPadding + 4. };
	}
	const auto &tab = _tabs[index];
	return {
		tab.left + st::dialogsFilterPadding - 2.,
		tab.width - 2. * st::dialogsFilterPadding + 4.,
	};
}

void FilterTabs::setStatusUnseen(bool unseen) {
	if (_statusUnseen != unseen) {
		_statusUnseen = unseen;
		update();
	}
}

void FilterTabs::setUnreadCounter(UnreadCounter counter) {
	_unreadCounter = std::move(counter);
	refreshUnread();
}

void FilterTabs::refreshUnread() {
	if (!_unreadCounter || _tabs.empty()) {
		return;
	}
	auto asked = std::vector<std::pair<Filter, QString>>();
	asked.reserve(_tabs.size());
	for (const auto &tab : _tabs) {
		asked.push_back({ tab.filter, labelId(tab.filter) });
	}
	const auto counts = _unreadCounter(asked);
	// All chats would repeat the number of Unread beside it.
	const auto repeated = (indexOf(Filter::Unread) >= 0);
	auto changed = false;
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto count = (i >= int(counts.size()) || (repeated && _tabs[i].filter == Filter::All))
			? 0
			: counts[i];
		changed = changed || (_tabs[i].unread != count);
		_tabs[i].unread = count;
	}
	if (changed) {
		relayout();
		update();
	}
}

void FilterTabs::setActive(Filter filter) {
	if (_active != filter) {
		_barFrom = barOf(_active);
		_active = filter;
		relayout();
		_barAnimation.stop();
		_barAnimation.start([=] { update(); }, 0., 1., 220, anim::easeOutCirc);
		update();
		_changes.fire_copy(filter);
	}
}

Filter FilterTabs::active() const {
	return _active;
}

std::optional<Filter> FilterTabs::tabInPlace(int place) const {
	return (place >= 0 && place < int(_tabs.size()))
		? std::make_optional(_tabs[place].filter)
		: std::nullopt;
}

rpl::producer<Filter> FilterTabs::changes() const {
	return _changes.events();
}

int FilterTabs::tabAt(QPoint point) const {
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto &tab = _tabs[i];
		if (tab.visible && point.x() >= tab.left && point.x() < tab.left + tab.width) {
			return i;
		}
	}
	if (moreRect().contains(point)) {
		return kMore;
	}
	return -1;
}

void FilterTabs::showMore() {
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	for (const auto &tab : _tabs) {
		if (tab.visible) {
			continue;
		}
		const auto filter = tab.filter;
		auto text = tab.text;
		if (filter == Filter::Status && _statusUnseen) {
			text += QString::fromUtf8(" \xE2\x80\xA2"); // •
		} else if (tab.unread > 0) {
			text += u"  (%1)"_q.arg(tab.unread);
		}
		_menu->addAction(text, [=] { setActive(filter); });
	}
	const auto more = moreRect();
	_menu->popup(mapToGlobal(QPoint(more.x(), height())));
}

void FilterTabs::resizeEvent(QResizeEvent *e) {
	relayout();
}

void FilterTabs::paintDot(QPainter &p, int right) const {
	const auto size = st::dialogsFilterDot;
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowActiveTextFg);
	p.drawEllipse(
		right - st::dialogsFilterDotRight - size / 2,
		st::dialogsFilterDotTop - size / 2,
		size,
		size);
}

void FilterTabs::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::dialogsBg);
	p.setFont(st::dialogsFilterFont);
	const auto pillOf = [&](int left, int width) {
		return QRect(left + 2, 4, width - 4, height() - st::lineWidth - 8);
	};
	const auto paintHover = [&](int key, QRect pill) {
		if (const auto over = _hover.value(key); over > 0.) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(anim::color(st::dialogsBg, st::windowBgOver, over));
			p.drawRoundedRect(pill, 6, 6);
		}
	};
	const auto reveal = _reveal.value(1.);
	auto shown = 0;
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto &tab = _tabs[i];
		if (!tab.visible) {
			continue;
		}
		const auto fresh = (shown++ >= _revealFrom) && (reveal < 1.);
		p.setOpacity(fresh ? reveal : 1.);
		const auto active = (tab.filter == _active);
		if (!active) {
			paintHover(i, pillOf(tab.left, tab.width));
		}
		_ripple.paint(p, i, tab.left, 0, width());
		p.setFont(st::dialogsFilterFont);
		p.setPen(active ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(QRect(tab.left, 0, tab.textWidth, height()), Qt::AlignCenter, tab.text);
		if (tab.unread > 0 && _counts) {
			const auto h = st::dialogsFilterCountHeight;
			const auto w = CountWidth(tab.unread);
			const auto rect = QRect(
				tab.left + tab.width - st::dialogsFilterPadding - w,
				(height() - h) / 2,
				w,
				h);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::dialogsUnreadBg);
			p.drawRoundedRect(rect, h / 2., h / 2.);
			p.setFont(st::dialogsFilterCountFont);
			p.setPen(st::dialogsUnreadFg);
			p.drawText(rect, Qt::AlignCenter, CountText(tab.unread));
		} else if ((tab.unread > 0 && !active)
			|| (tab.filter == Filter::Status && _statusUnseen)) {
			paintDot(p, tab.left + tab.width);
		}
	}
	p.setOpacity(1.);
	if (_more) {
		const auto more = moreRect();
		paintHover(kMore, pillOf(more.x(), more.width()));
		_ripple.paint(p, kMore, more.x(), 0, width());
		{
			// Drawn rather than typed: not every font has this sign.
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowSubTextFg);
			const auto center = QRectF(more).center();
			const auto radius = style::ConvertScale(15) / 10.;
			for (const auto i : { -1, 0, 1 }) {
				p.drawEllipse(center + QPointF(i * radius * 3.2, 0.), radius, radius);
			}
		}
		const auto hiddenNews = ranges::any_of(_tabs, [&](const Tab &tab) {
			return !tab.visible
				&& (tab.unread > 0 || (tab.filter == Filter::Status && _statusUnseen));
		});
		if (hiddenNews) {
			paintDot(p, more.x() + more.width());
		}
	}
	{
		// tdesktop: a rounded bar under the active tab's text, sliding
		// over from the previous tab.
		const auto progress = _barAnimation.value(1.);
		const auto [toLeft, toWidth] = barOf(_active);
		const auto [fromLeft, fromWidth] = (progress < 1.) ? _barFrom : barOf(_active);
		const auto left = fromLeft + (toLeft - fromLeft) * progress;
		const auto w = fromWidth + (toWidth - fromWidth) * progress;
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		const auto bar = QRectF(left, height() - st::dialogsFilterBar, w, st::dialogsFilterBar * 2);
		p.drawRoundedRect(bar, st::dialogsFilterBar, st::dialogsFilterBar);
	}
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
}

void FilterTabs::mouseMoveEvent(QMouseEvent *e) {
	const auto over = tabAt(e->pos());
	const auto key = (over != -1) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(over != -1 ? style::cur_pointer : style::cur_default);
	}
}

void FilterTabs::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void FilterTabs::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto index = tabAt(e->pos());
	if (index == -1) {
		return;
	}
	_pressed = index;
	const auto area = (index == kMore)
		? moreRect()
		: QRect(_tabs[index].left, 0, _tabs[index].width, height());
	_ripple.start(
		index,
		QSize(area.width(), height() - st::lineWidth),
		e->pos() - QPoint(area.x(), 0),
		[=] { update(); });
}

void FilterTabs::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() != Qt::LeftButton || pressed == -1 || pressed != tabAt(e->pos())) {
		return;
	}
	if (pressed == kMore) {
		showMore();
	} else {
		setActive(_tabs[pressed].filter);
	}
}

} // namespace Dialogs
