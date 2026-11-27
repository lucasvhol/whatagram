// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/dialogs_list.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtGui/QMouseEvent>

namespace Dialogs {
namespace {

constexpr auto kMaxChats = 5000;

} // namespace

List::List(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
}

void List::refresh() {
	_chats = _core->chats(0, kMaxChats);
	resizeToWidth(width());
	update();
}

int List::count() const {
	return int(_chats.size());
}

void List::setActive(const QString &chat) {
	_active = chat;
	update();
}

rpl::producer<QString> List::chosen() const {
	return _chosen.events();
}

void List::setMinHeight(int height) {
	_minHeight = height;
}

int List::resizeGetHeight(int newWidth) {
	return std::max(int(_chats.size()) * st::dialogsRowHeight, _minHeight);
}

int List::rowAt(QPoint point) const {
	const auto index = point.y() / st::dialogsRowHeight;
	return (point.y() >= 0 && index < int(_chats.size())) ? index : -1;
}

void List::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void List::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void List::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto index = rowAt(e->pos()); index >= 0) {
		const auto id = _chats[index].id;
		setActive(id);
		_chosen.fire_copy(id);
	}
}

void List::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	const auto from = std::max(clip.top() / st::dialogsRowHeight, 0);
	const auto till = std::min(
		(clip.bottom() / st::dialogsRowHeight) + 1,
		int(_chats.size()));
	for (auto i = from; i < till; ++i) {
		paintRow(
			p,
			_chats[i],
			i * st::dialogsRowHeight,
			_chats[i].id == _active,
			i == _over);
	}
}

void List::paintRow(
		QPainter &p,
		const Bridge::Chat &chat,
		int top,
		bool active,
		bool over) {
	using namespace Ui::Telezap;
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	p.fillRect(
		0, top, w, st::dialogsRowHeight,
		active ? st::dialogsBgActive : over ? st::dialogsBgOver : st::dialogsBg);

	const auto title = chat.title.isEmpty() ? FallbackTitle(chat.id) : chat.title;
	PaintInitialsUserpic(
		p,
		padding.left(),
		top + padding.top(),
		st::dialogsPhotoSize,
		chat.id,
		title);

	const auto left = st::dialogsNameLeft;
	const auto right = w - padding.right();

	// Date and send state (top right).
	const auto date = DialogDate(chat.lastTs);
	const auto dateWidth = st::dialogsDateFont->width(date);
	p.setFont(st::dialogsDateFont);
	p.setPen(active ? st::dialogsDateFgActive : over ? st::dialogsDateFgOver : st::dialogsDateFg);
	p.drawText(
		right - dateWidth,
		top + st::dialogsNameTop + st::dialogsDateFont->ascent,
		date);
	auto nameRight = right - dateWidth - st::dialogsDateSkip;
	if (chat.lastFromMe && chat.lastKind >= 0) {
		const style::icon *icon = nullptr;
		if (chat.lastStatus <= Bridge::Status::Pending) {
			icon = active ? &st::dialogsSendingIconActive : &st::dialogsSendingIcon;
		} else if (chat.lastStatus == Bridge::Status::Sent) {
			icon = active ? &st::dialogsSentIconActive : &st::dialogsSentIcon;
		} else {
			icon = active ? &st::dialogsReceivedIconActive : &st::dialogsReceivedIcon;
		}
		nameRight -= st::dialogsSendStateSkip;
		icon->paint(p, nameRight, top + st::dialogsNameTop, w);
	}

	// Name.
	p.setFont(st::dialogsNameFont);
	p.setPen(active ? st::dialogsNameFgActive : over ? st::dialogsNameFgOver : st::dialogsNameFg);
	p.drawText(
		left,
		top + st::dialogsNameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(title, std::max(nameRight - left, 0)));

	// Unread badge (bottom right).
	auto textRight = right;
	if (chat.unread > 0) {
		const auto text = QString::number(chat.unread);
		const auto font = st::dialogsUnreadFont;
		const auto h = st::dialogsUnreadHeight;
		const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, h);
		const auto rect = QRect(
			right - bw,
			top + st::dialogsTextTop + (st::dialogsDateFont->height - h) / 2,
			bw,
			h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(active
			? st::dialogsUnreadBgActive
			: chat.muted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
		p.drawRoundedRect(rect, h / 2., h / 2.);
		p.setFont(font);
		p.setPen(active ? st::dialogsUnreadFgActive : st::dialogsUnreadFg);
		p.drawText(rect, Qt::AlignCenter, text);
		textRight = rect.left() - st::dialogsUnreadPadding;
	} else if (chat.pinned) {
		const auto &icon = active ? st::dialogsPinnedIconActive : st::dialogsPinnedIcon;
		icon.paint(p, right - icon.width(), top + st::dialogsTextTop, w);
		textRight = right - icon.width() - st::dialogsUnreadPadding;
	}

	// Last message preview.
	const auto label = Bridge::KindLabel(Bridge::Kind(chat.lastKind));
	auto preview = chat.lastText;
	if (!label.isEmpty()) {
		preview = preview.isEmpty() ? label : (label + u", "_q + preview);
	}
	preview.replace(QChar('\n'), QChar(' '));
	auto x = left;
	const auto baseline = top + st::dialogsTextTop + st::dialogsDateFont->ascent;
	p.setFont(st::dialogsDateFont);
	auto sender = QString();
	if (chat.lastFromMe && chat.kind == 1) {
		sender = u"You: "_q;
	} else if (!chat.lastFromMe && chat.kind == 1 && !chat.lastSender.isEmpty()) {
		sender = chat.lastSender.section(' ', 0, 0) + u": "_q;
	}
	if (!sender.isEmpty()) {
		p.setPen(active ? st::dialogsTextFgActive : st::dialogsTextFgService);
		const auto shown = st::dialogsDateFont->elided(sender, textRight - x);
		p.drawText(x, baseline, shown);
		x += st::dialogsDateFont->width(shown);
	}
	p.setPen(active
		? st::dialogsTextFgActive
		: (!label.isEmpty() && chat.lastText.isEmpty())
		? st::dialogsTextFgService
		: over ? st::dialogsTextFgOver : st::dialogsTextFg);
	p.drawText(
		x,
		baseline,
		st::dialogsDateFont->elided(preview, std::max(textRight - x, 0)));
}

} // namespace Dialogs
