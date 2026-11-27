// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/history_inner.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

namespace History {
namespace {

// Consecutive messages from one sender within this window share a group
// (smaller gaps, one tail, one name), as in tdesktop.
constexpr auto kAttachWindow = 15 * 60;
constexpr auto kHighlightDuration = 1500;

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

int QuoteHeight() {
	const auto &padding = st::msgReplyPadding;
	return padding.top()
		+ st::msgReplyNameFont->height
		+ st::msgReplyTextFont->height
		+ padding.bottom();
}

int EmojiShownSize() {
	return Ui::Emoji::GetSizeNormal() / style::DevicePixelRatio();
}

int PillWidth(const QString &count) {
	const auto &padding = st::msgReactionPadding;
	return padding.left()
		+ EmojiShownSize()
		+ st::msgReactionEmojiSkip
		+ st::msgReactionFont->width(count)
		+ padding.right();
}

} // namespace

Inner::Inner(QWidget *parent, bool group)
: RpWidget(parent)
, _group(group) {
	setMouseTracking(true);
	_highlightTimer.setSingleShot(true);
	connect(&_highlightTimer, &QTimer::timeout, [=] {
		_highlighted.clear();
		update();
	});
}

rpl::producer<ContextRequest> Inner::contextRequests() const {
	return _contextRequests.events();
}

rpl::producer<ReactionClick> Inner::reactionClicks() const {
	return _reactionClicks.events();
}

rpl::producer<QString> Inner::quoteClicks() const {
	return _quoteClicks.events();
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
	if (const auto &quote = message.reply) {
		item.quoteName = quote->fromMe
			? u"You"_q
			: !quote->senderName.isEmpty()
			? quote->senderName
			: !quote->sender.isEmpty()
			? Ui::Telezap::FallbackTitle(quote->sender)
			: u"Message"_q;
		const auto label = Bridge::KindLabel(quote->kind);
		item.quoteText = quote->text.isEmpty()
			? (label.isEmpty() ? u"Message"_q : label)
			: (quote->kind == Bridge::Kind::Text)
			? quote->text
			: (label + u", "_q + quote->text);
		item.quoteText.replace(u'\n', u' ');
		item.quoteColor = Ui::Telezap::ColorIndex(quote->sender);
	}
	for (const auto &reaction : message.reactions) {
		item.pills.push_back(Pill{
			.emojiText = reaction.emoji,
			.emoji = Ui::Emoji::Find(reaction.emoji),
			.count = QString::number(reaction.count),
			.mine = reaction.mine,
		});
	}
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

void Inner::remove(const QStringList &ids) {
	const auto removed = std::remove_if(begin(_items), end(_items), [&](const Item &item) {
		return ids.contains(item.message.id);
	});
	if (removed == end(_items)) {
		return;
	}
	_items.erase(removed, end(_items));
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

const Bridge::Message *Inner::find(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) {
		return item.message.id;
	});
	return (i != end(_items)) ? &i->message : nullptr;
}

std::optional<int> Inner::bubbleTop(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) {
		return item.message.id;
	});
	return (i != end(_items))
		? std::make_optional(i->top + i->bubbleTop)
		: std::nullopt;
}

void Inner::highlight(const QString &id) {
	_highlighted = id;
	_highlightTimer.start(kHighlightDuration);
	update();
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
	const auto forwardedText = u"Forwarded message"_q;
	const auto forwardedWidth = item.message.forwarded
		? st::msgForwardedFont->width(forwardedText)
		: 0;
	const auto hasQuote = item.message.reply.has_value();
	const auto quoteWidth = hasQuote
		? (st::msgReplyPadding.left()
			+ std::max(
				st::msgReplyNameFont->width(item.quoteName),
				st::msgReplyTextFont->width(item.quoteText))
			+ st::msgReplyPadding.right())
		: 0;
	auto pillsWidth = 0;
	for (const auto &pill : item.pills) {
		pillsWidth += (pillsWidth ? st::msgReactionSkip : 0) + PillWidth(pill.count);
	}
	const auto hasText = !item.text.isEmpty();
	const auto textWidth = hasText ? item.text.maxWidth() : 0;
	const auto lineHeight = st::msgTextStyle.font->height;
	// Header parts (name, forwarded, quote, label) only widen the bubble.
	const auto headerWidth = std::max({
		nameWidth,
		forwardedWidth,
		std::min(quoteWidth, maxContent),
		labelWidth,
		std::min(pillsWidth, maxContent),
	});

	auto content = 0;
	item.infoOwnLine = false;
	const auto hasPills = !item.pills.empty();
	if (!hasText) {
		content = std::max(labelWidth + info, headerWidth);
		item.textHeight = 0;
	} else if (textWidth + info <= maxContent && item.text.countHeight(maxContent) <= lineHeight) {
		content = std::max(textWidth + info, headerWidth);
		item.textHeight = lineHeight;
	} else {
		content = std::min(maxContent, std::max(textWidth, headerWidth));
		item.textHeight = item.text.countHeight(content);
		const auto lines = item.text.countLineWidths(content);
		if (!lines.empty() && lines.back() + info > content) {
			item.infoOwnLine = true;
		}
	}
	item.contentWidth = std::min(std::max(content, 1), maxContent);

	// Reaction pills wrap inside the content width; the time goes on the
	// last row when it fits, else on its own line.
	auto pillsBottom = 0;
	item.reactionsHeight = 0;
	if (hasPills) {
		auto x = 0;
		auto y = st::msgReactionTop;
		for (auto &pill : item.pills) {
			const auto w = PillWidth(pill.count);
			if (x > 0 && x + w > item.contentWidth) {
				x = 0;
				y += st::msgReactionHeight + st::msgReactionSkip;
			}
			pill.rect = QRect(x, y, w, st::msgReactionHeight); // offset later
			x += w + st::msgReactionSkip;
		}
		pillsBottom = y + st::msgReactionHeight;
		item.reactionsHeight = pillsBottom;
		item.infoOwnLine = (x - st::msgReactionSkip + info > item.contentWidth);
	}

	item.bubbleWidth = item.contentWidth + padding.left() + padding.right();
	auto y = padding.top();
	if (item.showName) {
		y += st::msgNameFont->height;
	}
	if (item.message.forwarded) {
		y += st::msgForwardedFont->height;
	}
	if (hasQuote) {
		item.quoteRect = QRect(padding.left(), y + st::msgReplySkip / 2, item.contentWidth, QuoteHeight());
		y += QuoteHeight() + st::msgReplySkip;
	}
	if (!item.label.isEmpty()) {
		y += st::msgServiceFont->height;
	}
	y += item.textHeight;
	if (hasPills) {
		for (auto &pill : item.pills) {
			pill.rect.translate(padding.left(), y);
		}
		y += item.reactionsHeight;
	}
	const auto needsInfoLine = hasPills
		? item.infoOwnLine
		: (!hasText || item.infoOwnLine);
	if (needsInfoLine) {
		y += st::msgDateFont->height;
	}
	item.bubbleHeight = y + padding.bottom();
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

QRect Inner::bubbleRect(const Item &item) const {
	const auto left = item.message.fromMe
		? (width() - st::msgMargin.left() - item.bubbleWidth)
		: st::msgMargin.left();
	return QRect(left, item.top + item.bubbleTop, item.bubbleWidth, item.bubbleHeight);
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

void Inner::paintQuote(QPainter &p, const Item &item, QRect bubble) const {
	const auto out = item.message.fromMe;
	const auto rect = item.quoteRect.translated(bubble.topLeft());
	const auto color = out
		? st::msgOutReplyBarColor->c
		: Ui::Telezap::NameFg(item.quoteColor);
	{
		// tdesktop: tinted background with a colored left bar.
		auto hq = PainterHighQualityEnabler(p);
		auto bg = color;
		bg.setAlphaF(0.12);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		auto clip = QPainterPath();
		clip.addRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		p.setClipPath(clip);
		p.fillRect(rect.x(), rect.y(), st::msgReplyBarWidth, rect.height(), color);
		p.setClipping(false);
	}
	const auto &padding = st::msgReplyPadding;
	const auto x = rect.x() + padding.left();
	const auto available = rect.width() - padding.left() - padding.right();
	auto y = rect.y() + padding.top();
	p.setFont(st::msgReplyNameFont);
	p.setPen(color);
	p.drawText(x, y + st::msgReplyNameFont->ascent, st::msgReplyNameFont->elided(item.quoteName, available));
	y += st::msgReplyNameFont->height;
	p.setFont(st::msgReplyTextFont);
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	p.drawText(x, y + st::msgReplyTextFont->ascent, st::msgReplyTextFont->elided(item.quoteText, available));
}

void Inner::paintReactions(QPainter &p, const Item &item, QRect bubble) const {
	const auto out = item.message.fromMe;
	const auto size = Ui::Emoji::GetSizeNormal();
	const auto shown = EmojiShownSize();
	for (const auto &pill : item.pills) {
		const auto rect = pill.rect.translated(bubble.topLeft());
		const auto accent = out ? st::msgOutReplyBarColor->c : st::msgInReplyBarColor->c;
		auto bg = accent;
		bg.setAlphaF(pill.mine ? 1. : 0.12);
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			const auto radius = rect.height() / 2.;
			p.drawRoundedRect(rect, radius, radius);
		}
		auto x = rect.x() + st::msgReactionPadding.left();
		const auto emojiTop = rect.y() + (rect.height() - shown) / 2;
		if (pill.emoji) {
			Ui::Emoji::Draw(p, pill.emoji, size, x, emojiTop);
		} else {
			p.setFont(st::msgReactionFont);
			p.drawText(QRect(x, rect.y(), shown, rect.height()), Qt::AlignCenter, pill.emojiText);
		}
		x += shown + st::msgReactionEmojiSkip;
		p.setFont(st::msgReactionFont);
		p.setPen(pill.mine ? st::windowFgActive->c : accent);
		p.drawText(
			x,
			rect.y() + (rect.height() - st::msgReactionFont->height) / 2 + st::msgReactionFont->ascent,
			pill.count);
	}
}

void Inner::paintItem(QPainter &p, const Item &item) const {
	const auto out = item.message.fromMe;
	const auto &padding = st::msgPadding;
	const auto rect = bubbleRect(item);
	const auto left = rect.x();
	const auto top = rect.y();

	// Bubble with shadow; the last bubble of a group gets a tail.
	const auto large = qreal(st::msgRadius);
	const auto small = qreal(st::msgRadiusSmall);
	const auto tail = !item.attachedBottom;
	const auto tl = (!out && item.attachedTop) ? small : large;
	const auto tr = (out && item.attachedTop) ? small : large;
	const auto bl = !out ? (tail ? 0. : small) : large;
	const auto br = out ? (tail ? 0. : small) : large;
	const auto highlighted = (item.message.id == _highlighted);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutShadow : st::msgInShadow);
		p.drawPath(BubblePath(QRectF(rect).translated(0, st::msgShadow), tl, tr, br, bl));
		p.setBrush(highlighted
			? (out ? st::msgOutBgSelected : st::msgInBgSelected)
			: (out ? st::msgOutBg : st::msgInBg));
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
	if (item.message.forwarded) {
		p.setFont(st::msgForwardedFont);
		p.setPen(out ? st::msgOutServiceFg : st::msgInServiceFg);
		p.drawText(x, y + st::msgForwardedFont->ascent, u"Forwarded message"_q);
		y += st::msgForwardedFont->height;
	}
	if (item.message.reply) {
		paintQuote(p, item, rect);
		y += QuoteHeight() + st::msgReplySkip;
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
	if (!item.pills.empty()) {
		paintReactions(p, item, rect);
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

int Inner::itemIndexAt(int y) const {
	const auto i = ranges::upper_bound(_items, y, std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	return (i != end(_items) && i->top <= y) ? int(i - begin(_items)) : -1;
}

Inner::Target Inner::targetAt(QPoint point) const {
	const auto index = itemIndexAt(point.y());
	if (index < 0) {
		return {};
	}
	const auto &item = _items[index];
	const auto bubble = bubbleRect(item);
	if (!bubble.contains(point)) {
		return {};
	}
	const auto local = point - bubble.topLeft();
	auto result = Target{ .item = index };
	if (item.message.reply && item.quoteRect.contains(local)) {
		result.quote = true;
	}
	for (auto i = 0; i != int(item.pills.size()); ++i) {
		if (item.pills[i].rect.contains(local)) {
			result.pill = i;
		}
	}
	return result;
}

void Inner::mouseMoveEvent(QMouseEvent *e) {
	const auto target = targetAt(e->pos());
	setCursor((target.quote || target.pill >= 0) ? style::cur_pointer : style::cur_default);
}

void Inner::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = targetAt(e->pos());
	}
}

void Inner::mouseReleaseEvent(QMouseEvent *e) {
	const auto pressed = std::exchange(_pressed, Target());
	if (e->button() != Qt::LeftButton || !pressed || !(targetAt(e->pos()) == pressed)) {
		return;
	}
	const auto &item = _items[pressed.item];
	if (pressed.pill >= 0) {
		const auto &pill = item.pills[pressed.pill];
		_reactionClicks.fire({ item.message.id, pill.emojiText, pill.mine });
	} else if (pressed.quote) {
		_quoteClicks.fire_copy(item.message.reply->id);
	}
}

void Inner::contextMenuEvent(QContextMenuEvent *e) {
	if (const auto target = targetAt(e->pos())) {
		_contextRequests.fire({ _items[target.item].message, e->globalPos() });
	}
}

void Inner::leaveEventHook(QEvent *e) {
	setCursor(style::cur_default);
}

} // namespace History
