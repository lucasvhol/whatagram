// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/history_inner.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtGui/QPainterPath>

namespace History {
namespace {

// Consecutive messages from one sender within this window share a group
// (smaller gaps, one tail, one name), as in tdesktop.
constexpr auto kAttachWindow = 15 * 60;

QPainterPath BubblePath(QRectF r, qreal tl, qreal tr, qreal br, qreal bl) {
	auto path = QPainterPath();
	path.moveTo(r.left() + tl, r.top());
	path.lineTo(r.right() - tr, r.top());
	path.arcTo(r.right() - 2 * tr, r.top(), 2 * tr, 2 * tr, 90, -90);
	path.lineTo(r.right(), r.bottom() - br);
	path.arcTo(r.right() - 2 * br, r.bottom() - 2 * br, 2 * br, 2 * br, 0, -90);
	path.lineTo(r.left() + bl, r.bottom());
	path.arcTo(r.left(), r.bottom() - 2 * bl, 2 * bl, 2 * bl, -90, -90);
	path.lineTo(r.left(), r.top() + tl);
	path.arcTo(r.left(), r.top(), 2 * tl, 2 * tl, 180, -90);
	path.closeSubpath();
	return path;
}

bool SameAuthorGroup(const Bridge::Message &a, const Bridge::Message &b) {
	return (a.fromMe == b.fromMe)
		&& (a.sender == b.sender)
		&& (std::abs(b.ts - a.ts) < kAttachWindow)
		&& (Ui::Telezap::DayKey(a.ts) == Ui::Telezap::DayKey(b.ts));
}

} // namespace

Inner::Inner(QWidget *parent, bool group)
: RpWidget(parent)
, _group(group) {
}

Inner::Item Inner::makeItem(Bridge::Message &&message) const {
	auto item = Item();
	item.label = Bridge::KindLabel(message.kind);
	item.text = Ui::Text::String(
		st::msgTextStyle,
		message.text,
		kMarkupTextOptions,
		st::msgMinWidth);
	item.time = (message.edited ? u"edited "_q : QString())
		+ Ui::Telezap::MessageTime(message.ts);
	item.name = message.senderName.isEmpty()
		? Ui::Telezap::FallbackTitle(message.sender)
		: message.senderName;
	item.nameColor = Ui::Telezap::ColorIndex(message.sender);
	item.message = std::move(message);
	return item;
}

void Inner::setMessages(std::vector<Bridge::Message> messages) {
	_items.clear();
	_items.reserve(messages.size());
	for (auto &m : messages) {
		_items.push_back(makeItem(std::move(m)));
	}
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

void Inner::prepend(std::vector<Bridge::Message> messages) {
	if (messages.empty()) {
		return;
	}
	auto items = std::vector<Item>();
	items.reserve(messages.size() + _items.size());
	for (auto &m : messages) {
		items.push_back(makeItem(std::move(m)));
	}
	for (auto &item : _items) {
		items.push_back(std::move(item));
	}
	_items = std::move(items);
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

void Inner::upsert(std::vector<Bridge::Message> messages) {
	for (auto &m : messages) {
		const auto i = ranges::find(_items, m.id, [](const Item &item) {
			return item.message.id;
		});
		if (i != end(_items)) {
			*i = makeItem(std::move(m));
			continue;
		}
		const auto key = std::make_pair(m.ts, m.seq);
		const auto where = ranges::upper_bound(_items, key, std::less<>(), [](const Item &item) {
			return std::make_pair(item.message.ts, item.message.seq);
		});
		_items.insert(where, makeItem(std::move(m)));
	}
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

bool Inner::empty() const {
	return _items.empty();
}

int Inner::itemCount() const {
	return int(_items.size());
}

std::optional<Bridge::Anchor> Inner::firstAnchor() const {
	if (_items.empty()) {
		return std::nullopt;
	}
	return Bridge::Anchor{ _items.front().message.ts, _items.front().message.seq };
}

std::optional<Bridge::Anchor> Inner::lastAnchor() const {
	if (_items.empty()) {
		return std::nullopt;
	}
	return Bridge::Anchor{ _items.back().message.ts, _items.back().message.seq };
}

void Inner::refreshNeighbours() {
	for (auto i = 0; i != int(_items.size()); ++i) {
		auto &item = _items[i];
		const auto prev = (i > 0) ? &_items[i - 1].message : nullptr;
		const auto next = (i + 1 < int(_items.size())) ? &_items[i + 1].message : nullptr;
		item.showDate = !prev
			|| Ui::Telezap::DayKey(prev->ts) != Ui::Telezap::DayKey(item.message.ts);
		item.attachedTop = prev && !item.showDate && SameAuthorGroup(*prev, item.message);
		item.attachedBottom = next && SameAuthorGroup(item.message, *next);
		item.showName = _group && !item.message.fromMe && !item.attachedTop;
	}
}

int Inner::dateHeight() const {
	return st::msgServiceMargin.top()
		+ st::msgServicePadding.top()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.bottom()
		+ st::msgServiceMargin.bottom();
}

int Inner::infoWidth(const Item &item) const {
	auto result = st::msgDateSpace + st::msgDateFont->width(item.time);
	if (item.message.fromMe) {
		result += st::historyReceivedIcon.width() + st::msgDateDelta.x();
	}
	return result;
}

void Inner::layoutItem(Item &item, int width) const {
	const auto &padding = st::msgPadding;
	const auto maxBubble = std::min(
		st::msgMaxWidth,
		width - st::msgMargin.left() - st::msgMargin.right());
	const auto maxContent = std::max(maxBubble - padding.left() - padding.right(), 1);
	const auto info = infoWidth(item);
	const auto nameWidth = item.showName ? st::msgNameFont->width(item.name) : 0;
	const auto labelWidth = item.label.isEmpty() ? 0 : st::msgServiceFont->width(item.label);
	const auto hasText = !item.text.isEmpty();
	const auto textWidth = hasText ? item.text.maxWidth() : 0;
	const auto lineHeight = st::msgTextStyle.font->height;

	auto content = 0;
	item.infoOwnLine = false;
	if (!hasText) {
		content = std::max({ labelWidth + info, nameWidth });
		item.textHeight = 0;
	} else if (textWidth + info <= maxContent && item.text.countHeight(maxContent) <= lineHeight) {
		content = std::max({ textWidth + info, nameWidth, labelWidth });
		item.textHeight = lineHeight;
	} else {
		content = std::min(maxContent, std::max({ textWidth, nameWidth, labelWidth }));
		item.textHeight = item.text.countHeight(content);
		const auto lines = item.text.countLineWidths(content);
		if (!lines.empty() && lines.back() + info > content) {
			item.infoOwnLine = true;
		}
	}
	item.contentWidth = std::min(content, maxContent);
	item.bubbleWidth = item.contentWidth + padding.left() + padding.right();
	item.bubbleHeight = padding.top()
		+ (item.showName ? st::msgNameFont->height : 0)
		+ (item.label.isEmpty() ? 0 : st::msgServiceFont->height)
		+ item.textHeight
		+ ((!hasText || item.infoOwnLine) ? st::msgDateFont->height : 0)
		+ padding.bottom();
	const auto topMargin = item.attachedTop ? st::msgMarginTopAttached : st::msgMargin.top();
	item.bubbleTop = (item.showDate ? dateHeight() : 0) + topMargin;
	item.height = item.bubbleTop + item.bubbleHeight + st::msgMargin.bottom();
}

void Inner::setMinHeight(int height) {
	_minHeight = height;
}

int Inner::resizeGetHeight(int newWidth) {
	auto top = st::historyPaddingTop;
	for (auto &item : _items) {
		layoutItem(item, newWidth);
		item.top = top;
		top += item.height;
	}
	const auto content = top + st::historyPaddingBottom;
	if (const auto shift = _minHeight - content; shift > 0) {
		for (auto &item : _items) {
			item.top += shift;
		}
	}
	return std::max(content, _minHeight);
}

void Inner::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::historyBg);
	const auto from = ranges::upper_bound(_items, clip.top(), std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	for (auto i = from; i != end(_items) && i->top < clip.bottom() + 1; ++i) {
		if (i->showDate) {
			paintDate(p, *i);
		}
		paintItem(p, *i);
	}
}

void Inner::paintDate(QPainter &p, const Item &item) const {
	const auto text = Ui::Telezap::DayTitle(item.message.ts);
	const auto font = st::msgServiceFont;
	const auto &padding = st::msgServicePadding;
	const auto w = font->width(text) + padding.left() + padding.right();
	const auto h = font->height + padding.top() + padding.bottom();
	const auto rect = QRect(
		(width() - w) / 2,
		item.top + st::msgServiceMargin.top(),
		w,
		h);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::msgServiceBg);
	p.drawRoundedRect(rect, h / 2., h / 2.);
	p.setFont(font);
	p.setPen(st::msgServiceFg);
	p.drawText(rect, Qt::AlignCenter, text);
}

void Inner::paintItem(QPainter &p, const Item &item) const {
	const auto out = item.message.fromMe;
	const auto &padding = st::msgPadding;
	const auto left = out
		? (width() - st::msgMargin.left() - item.bubbleWidth)
		: st::msgMargin.left();
	const auto top = item.top + item.bubbleTop;
	const auto rect = QRect(left, top, item.bubbleWidth, item.bubbleHeight);

	// Bubble with shadow; the last bubble of a group gets a tail.
	const auto large = qreal(st::msgRadius);
	const auto small = qreal(st::msgRadiusSmall);
	const auto tail = !item.attachedBottom;
	const auto tl = (!out && item.attachedTop) ? small : large;
	const auto tr = (out && item.attachedTop) ? small : large;
	const auto bl = !out ? (tail ? 0. : small) : large;
	const auto br = out ? (tail ? 0. : small) : large;
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutShadow : st::msgInShadow);
		p.drawPath(BubblePath(QRectF(rect).translated(0, st::msgShadow), tl, tr, br, bl));
		p.setBrush(out ? st::msgOutBg : st::msgInBg);
		p.drawPath(BubblePath(QRectF(rect), tl, tr, br, bl));
	}
	if (tail) {
		if (out) {
			const auto &shadow = st::historyBubbleTailOutRightShadow;
			const auto &icon = st::historyBubbleTailOutRight;
			shadow.paint(p, rect.right() + 1, rect.bottom() + 1 + st::msgShadow - icon.height(), width());
			icon.paint(p, rect.right() + 1, rect.bottom() + 1 - icon.height(), width());
		} else {
			const auto &shadow = st::historyBubbleTailInLeftShadow;
			const auto &icon = st::historyBubbleTailInLeft;
			shadow.paint(p, rect.left() - icon.width(), rect.bottom() + 1 + st::msgShadow - icon.height(), width());
			icon.paint(p, rect.left() - icon.width(), rect.bottom() + 1 - icon.height(), width());
		}
	}

	auto y = top + padding.top();
	const auto x = left + padding.left();
	if (item.showName) {
		p.setFont(st::msgNameFont);
		p.setPen(Ui::Telezap::NameFg(item.nameColor));
		p.drawText(x, y + st::msgNameFont->ascent, st::msgNameFont->elided(item.name, item.contentWidth));
		y += st::msgNameFont->height;
	}
	if (!item.label.isEmpty()) {
		p.setFont(st::msgServiceFont);
		p.setPen(out ? st::msgOutServiceFg : st::msgInServiceFg);
		p.drawText(x, y + st::msgServiceFont->ascent, item.label);
		y += st::msgServiceFont->height;
	}
	if (!item.text.isEmpty()) {
		p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
		item.text.draw(p, {
			.position = { x, y },
			.outerWidth = width(),
			.availableWidth = item.contentWidth,
		});
	}

	// Time and delivery ticks, bottom right.
	const auto right = rect.right() + 1 - padding.right();
	const auto infoBaseline = rect.bottom() + 1 - padding.bottom() - st::msgDateFont->descent;
	auto timeRight = right;
	if (out) {
		const auto status = item.message.status;
		const style::icon &icon = (status <= Bridge::Status::Pending)
			? st::historySendingIcon
			: (status == Bridge::Status::Sent)
			? st::historySentIcon
			: (status == Bridge::Status::Read)
			? st::historyReadIcon
			: st::historyReceivedIcon;
		const auto iconLeft = right - st::historyReceivedIcon.width();
		icon.paint(p, iconLeft, infoBaseline - st::msgDateFont->ascent, width());
		timeRight = iconLeft - st::msgDateDelta.x();
	}
	p.setFont(st::msgDateFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(timeRight - st::msgDateFont->width(item.time), infoBaseline, item.time);
}

} // namespace History
