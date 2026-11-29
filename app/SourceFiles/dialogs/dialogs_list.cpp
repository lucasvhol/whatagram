// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/dialogs_list.h"

#include "ui/helpers.h"
#include "ui/wa_markup.h"
#include "ui/painter.h"
#include "window/settings_box.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

constexpr auto kMaxChats = 5000;
// tdesktop's collapsed archive row.
constexpr auto kCollapsedHeight = 36;

} // namespace

List::List(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
	const auto place = Window::ArchiveDisplay();
	_archiveCollapsed = (place == Window::ArchivePlace::Collapsed);
	_archiveInMenu = (place == Window::ArchivePlace::MainMenu)
		|| (place == Window::ArchivePlace::TopButton);
	_archiveTop = (place == Window::ArchivePlace::TopButton);
	_screenPrivacy = Window::ScreenPrivacy();
	Window::SettingsChanges() | rpl::on_next([=] {
		archiveDisplayChanged();
		if (const auto on = Window::ScreenPrivacy(); on != _screenPrivacy) {
			_screenPrivacy = on;
			update();
		}
	}, lifetime());
}

void List::archiveDisplayChanged() {
	const auto place = Window::ArchiveDisplay();
	const auto collapsed = (place == Window::ArchivePlace::Collapsed);
	const auto inMenu = (place == Window::ArchivePlace::MainMenu)
		|| (place == Window::ArchivePlace::TopButton);
	if (collapsed == _archiveCollapsed && inMenu == _archiveInMenu) {
		return;
	}
	const auto animate = (inMenu == _archiveInMenu) && hasFolderRow();
	_archiveCollapsed = collapsed;
	_archiveInMenu = inMenu;
	_archiveTop = (place == Window::ArchivePlace::TopButton);
	_over = -1;
	_ripple.reset();
	if (animate) {
		const auto from = collapsed ? 0. : 1.;
		_collapseAnimation.start([=] {
			resizeToWidth(width());
			update();
		}, from, 1. - from, 200, anim::easeOutCirc);
	}
	resizeToWidth(width());
	update();
}

int List::folderHeight() const {
	if (!hasFolderRow()) {
		return 0;
	}
	// 0: full, 1: collapsed.
	if (_narrow) {
		return st::dialogsRowHeight;
	}
	const auto collapsed = _collapseAnimation.value(_archiveCollapsed ? 1. : 0.);
	return int(std::round(st::dialogsRowHeight + (kCollapsedHeight - st::dialogsRowHeight) * collapsed));
}

int List::rowTop(int row) const {
	return hasFolderRow()
		? (row ? folderHeight() + (row - 1) * st::dialogsRowHeight : 0)
		: row * st::dialogsRowHeight;
}

int List::rowHeight(int row) const {
	return (hasFolderRow() && !row) ? folderHeight() : st::dialogsRowHeight;
}

rpl::producer<QPoint> List::archiveMenuRequests() const {
	return _archiveMenuRequests.events();
}

void List::refresh() {
	// Where each chat was, to slide the ones that moved.
	auto was = std::map<QString, int>();
	const auto sameView = (_shownMode == std::make_pair(_archiveMode, _filter)) && !_chats.empty();
	if (sameView) {
		for (auto i = 0; i != int(_chats.size()); ++i) {
			was.emplace(_chats[i].id, i);
		}
	}
	_shownMode = { _archiveMode, _filter };
	_chats = _core->chats(_archiveMode, 0, kMaxChats);
	if (!_archiveMode && _filter != Filter::All) {
		std::erase_if(_chats, [&](const Bridge::Chat &chat) {
			switch (_filter) {
			case Filter::Unread: return !(chat.unread > 0 || chat.markedUnread || chat.id == _active);
			case Filter::Personal: return chat.kind != 0;
			case Filter::Groups: return chat.kind != 1;
			case Filter::All: break;
			}
			return false;
		});
	}
	_archive = _core->archiveSummary();
	_shifts.clear();
	for (auto i = 0; i != int(_chats.size()); ++i) {
		const auto j = was.find(_chats[i].id);
		if (j != was.end() && j->second != i && std::abs(j->second - i) < 40) {
			_shifts.emplace(_chats[i].id, (j->second - i) * st::dialogsRowHeight);
		}
	}
	if (!_shifts.empty()) {
		_moveAnimation.stop();
		_moveAnimation.start([=] {
			update();
			if (!_moveAnimation.animating()) {
				_shifts.clear();
			}
		}, 0., 1., 220, anim::easeOutCirc);
	}
	resizeToWidth(width());
	update();
}

void List::setOnline(const QString &chat, bool online) {
	auto &entry = _online[chat];
	if (!entry.first) {
		entry.first = std::make_shared<Ui::Animations::Simple>();
	} else if (entry.second == online) {
		return;
	}
	entry.second = online;
	// tdesktop: the dot grows in and shrinks out.
	entry.first->start([=] { update(); }, online ? 0. : 1., online ? 1. : 0., 200, anim::easeOutCirc);
}

void List::paintOnline(QPainter &p, const QString &chat, int photoLeft, int photoTop, bool active, bool over) {
	const auto i = _online.find(chat);
	if (i == _online.end() || !i->second.first) {
		return;
	}
	const auto shown = i->second.first->value(i->second.second ? 1. : 0.);
	if (shown <= 0.) {
		return;
	}
	const auto size = st::dialogsOnlineBadgeSize * shown;
	const auto stroke = st::dialogsOnlineBadgeStroke;
	const auto photo = st::dialogsPhotoSize;
	const auto center = QPointF(
		photoLeft + photo - st::dialogsOnlineBadgeSize / 2. + 1,
		photoTop + photo - st::dialogsOnlineBadgeSize / 2. + 1);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(active ? st::dialogsBgActive : over ? st::dialogsBgOver : st::dialogsBg, stroke));
	p.setBrush(active ? st::dialogsOnlineBadgeFgActive : st::dialogsOnlineBadgeFg);
	p.drawEllipse(center, size / 2., size / 2.);
}

void List::typing(const Bridge::Typing &data) {
	if (data.active) {
		auto who = QString();
		if (data.chat.endsWith(u"@g.us"_q)) {
			const auto name = _core->chatTitle(data.sender);
			who = (name.isEmpty() ? Ui::Telezap::FallbackTitle(data.sender) : name).section(u' ', 0, 0);
		}
		_typing[data.chat] = { who, crl::now() + 6000 };
		if (!_typingAnimation.animating()) {
			_typingAnimation.init([=](crl::time now) {
				std::erase_if(_typing, [&](const auto &pair) { return pair.second.second < now; });
				update();
				return !_typing.empty();
			});
			_typingAnimation.start();
		}
	} else {
		_typing.erase(data.chat);
	}
	update();
}

QString List::typingText(const QString &chat) const {
	const auto i = _typing.find(chat);
	if (i == _typing.end()) {
		return QString();
	}
	return i->second.first.isEmpty() ? u"typing"_q : (i->second.first + u" is typing"_q);
}

QString List::neighbour(const QString &id, int delta) const {
	if (_chats.empty()) {
		return QString();
	}
	const auto i = ranges::find(_chats, id, &Bridge::Chat::id);
	if (i == _chats.end()) {
		return _chats.front().id;
	}
	const auto index = int(i - _chats.begin()) + delta;
	return (index >= 0 && index < int(_chats.size())) ? _chats[index].id : QString();
}

int List::count() const {
	return int(_chats.size()) + (hasFolderRow() ? 1 : 0);
}

void List::setArchiveMode(bool archive) {
	if (_archiveMode != archive) {
		_archiveMode = archive;
		_over = -1;
		refresh();
	}
}

void List::setFilter(Filter filter) {
	if (_filter != filter) {
		_filter = filter;
		_over = -1;
		refresh();
	}
}

bool List::archiveMode() const {
	return _archiveMode;
}

rpl::producer<> List::archiveChosen() const {
	return _archiveChosen.events();
}

rpl::producer<ChatContextRequest> List::contextRequests() const {
	return _contextRequests.events();
}

bool List::hasFolderRow() const {
	const auto placed = !_archiveInMenu || (_narrow && _archiveTop);
	return !_archiveMode && placed && _filter == Filter::All && _archive.count > 0;
}

int List::chatIndex(int row) const {
	return hasFolderRow() ? (row - 1) : row;
}

int List::rowCount() const {
	return int(_chats.size()) + (hasFolderRow() ? 1 : 0);
}

void List::setActive(const QString &chat) {
	_active = chat;
	update();
}

rpl::producer<QString> List::chosen() const {
	return _chosen.events();
}

void List::setNarrow(bool narrow) {
	if (_narrow != narrow) {
		_narrow = narrow;
		setToolTip(QString());
		update();
	}
}

void List::setMinHeight(int height) {
	_minHeight = height;
}

int List::resizeGetHeight(int newWidth) {
	return std::max(rowCount() ? rowTop(rowCount() - 1) + rowHeight(rowCount() - 1) : 0, _minHeight);
}

int List::rowAt(QPoint point) const {
	if (point.y() < 0) {
		return -1;
	}
	const auto folder = folderHeight();
	const auto index = hasFolderRow()
		? ((point.y() < folder) ? 0 : 1 + (point.y() - folder) / st::dialogsRowHeight)
		: point.y() / st::dialogsRowHeight;
	return (index < rowCount()) ? index : -1;
}

void List::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		if (_narrow) {
			// Only photos: the name when pointed at.
			const auto index = (over >= 0) ? chatIndex(over) : -2;
			setToolTip((index >= 0)
				? (_chats[index].title.isEmpty() ? Ui::Telezap::FallbackTitle(_chats[index].id) : _chats[index].title)
				: (index == -1) ? u"Archived chats"_q : QString());
		}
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
	const auto row = rowAt(e->pos());
	if (row < 0) {
		return;
	}
	if (_rippleRow != row) {
		_ripple.reset();
	}
	_rippleRow = row;
	if (!_ripple) {
		_ripple = std::make_unique<Ui::RippleAnimation>(
			st::defaultRippleAnimation,
			Ui::RippleAnimation::RectMask(QSize(width(), rowHeight(row))),
			[=] { update(0, rowTop(_rippleRow), width(), rowHeight(_rippleRow)); });
	}
	_ripple->add(e->pos() - QPoint(0, rowTop(row)));
	const auto index = chatIndex(row);
	if (index < 0) {
		_archiveChosen.fire({});
		return;
	}
	const auto id = _chats[index].id;
	setActive(id);
	_chosen.fire_copy(id);
}

void List::mouseReleaseEvent(QMouseEvent *e) {
	if (_ripple) {
		_ripple->lastStop();
	}
}

void List::contextMenuEvent(QContextMenuEvent *e) {
	const auto row = rowAt(e->pos());
	if (row < 0) {
		return;
	} else if (const auto index = chatIndex(row); index >= 0) {
		_contextRequests.fire({ _chats[index], e->globalPos() });
	} else {
		_archiveMenuRequests.fire_copy(e->globalPos());
	}
}

void List::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	const auto from = std::max(rowAt(QPoint(0, std::max(clip.top(), 0))), 0);
	const auto lastRow = rowAt(QPoint(0, clip.bottom()));
	const auto till = (lastRow < 0) ? rowCount() : std::min(lastRow + 1, rowCount());
	if (!rowCount()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(0, 0, width(), 3 * st::dialogsRowHeight), Qt::AlignCenter, u"No chats here."_q);
	}
	const auto moving = !_shifts.empty();
	const auto progress = moving ? _moveAnimation.value(1.) : 1.;
	const auto shiftOf = [&](int index) {
		if (!moving || index < 0) {
			return 0;
		}
		const auto i = _shifts.find(_chats[index].id);
		return (i == _shifts.end()) ? 0 : int(std::round(i->second * (1. - progress)));
	};
	// While rows slide, any of them may cross the visible part.
	const auto first = moving ? 0 : from;
	const auto last = moving ? rowCount() : till;
	auto movers = std::vector<int>();
	for (auto row = first; row < last; ++row) {
		const auto index = chatIndex(row);
		if (index < 0 && _narrow) {
			paintArchiveRow(p, 0, row == _over);
			continue;
		} else if (index < 0) {
			const auto h = folderHeight();
			if (h >= st::dialogsRowHeight) {
				paintArchiveRow(p, 0, row == _over);
			} else {
				paintArchiveCollapsed(p, 0, h, row == _over);
			}
			continue;
		}
		if (shiftOf(index)) {
			movers.push_back(row); // drawn last, above the others
			continue;
		}
		const auto top = rowTop(row);
		if (top > clip.bottom() || top + st::dialogsRowHeight < clip.top()) {
			continue;
		}
		if (_screenPrivacy && row != _over) {
			paintCover(p, top, _chats[index].id == _active, false);
		} else {
			paintRow(p, _chats[index], top, _chats[index].id == _active, row == _over);
		}
	}
	for (const auto row : movers) {
		const auto index = chatIndex(row);
		const auto top = rowTop(row) + shiftOf(index);
		if (top > clip.bottom() || top + st::dialogsRowHeight < clip.top()) {
			continue;
		}
		if (_screenPrivacy && row != _over) {
			paintCover(p, top, _chats[index].id == _active, false);
		} else {
			paintRow(p, _chats[index], top, _chats[index].id == _active, row == _over);
		}
	}
	if (_ripple && _rippleRow >= from && _rippleRow < till) {
		const auto index = chatIndex(_rippleRow);
		const auto active = (index >= 0) && (_chats[index].id == _active);
		const auto color = (active ? st::dialogsRippleBgActive : st::dialogsRippleBg)->c;
		_ripple->paint(p, 0, rowTop(_rippleRow), width(), &color);
		if (_ripple->empty()) {
			_ripple.reset();
		}
	}
}

void List::paintArchiveBadge(QPainter &p, int right, int centerY) {
	const auto text = QString::number(_archive.unread);
	const auto font = st::dialogsUnreadFont;
	const auto h = st::dialogsUnreadHeight;
	const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, h);
	const auto rect = QRect(right - bw, centerY - h / 2, bw, h);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::dialogsUnreadBgMuted);
	p.drawRoundedRect(rect, h / 2., h / 2.);
	p.setFont(font);
	p.setPen(st::dialogsUnreadFg);
	p.drawText(rect, Qt::AlignCenter, text);
}

void List::paintArchiveCollapsed(QPainter &p, int top, int height, bool over) {
	// tdesktop's collapsed archive: one slim line, the icon and the title.
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	p.fillRect(0, top, w, height, over ? st::dialogsBgOver : st::dialogsBg);
	p.save();
	p.setClipRect(0, top, w, height);
	// Between the two sizes the full row's content fades out.
	const auto full = (height - kCollapsedHeight) / double(st::dialogsRowHeight - kCollapsedHeight);
	if (full > 0.) {
		p.setOpacity(full);
		paintArchiveRow(p, top + (height - st::dialogsRowHeight) / 2, over);
		p.setOpacity(1. - full);
		p.fillRect(0, top, w, height, over ? st::dialogsBgOver : st::dialogsBg);
	}
	const auto center = top + height / 2;
	const auto &icon = st::dialogsArchiveCollapsedIcon;
	icon.paint(p, padding.left() + (st::dialogsPhotoSize - icon.width()) / 2, center - icon.height() / 2, w);
	p.setFont(st::dialogsNameFont);
	p.setPen(over ? st::dialogsArchiveFgOver : st::dialogsArchiveFg);
	const auto left = st::dialogsNameLeft;
	p.drawText(
		QRect(left, top, w - left - padding.right(), height),
		Qt::AlignVCenter | Qt::AlignLeft,
		u"Archived chats"_q);
	if (_archive.unread > 0) {
		paintArchiveBadge(p, w - padding.right(), center);
	}
	p.restore();
}

void List::paintArchiveRow(QPainter &p, int top, bool over) {
	// tdesktop's archive folder row: gray userpic with the archive icon.
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	p.fillRect(0, top, w, st::dialogsRowHeight, over ? st::dialogsBgOver : st::dialogsBg);
	const auto size = st::dialogsPhotoSize;
	const auto photoLeft = _narrow ? (w - size) / 2 : padding.left();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::historyPeerArchiveUserpicBg);
		p.drawEllipse(photoLeft, top + padding.top(), size, size);
	}
	const auto &icon = st::dialogsArchiveUserpic;
	icon.paint(
		p,
		photoLeft + (size - icon.width()) / 2,
		top + padding.top() + (size - icon.height()) / 2,
		w);
	if (_narrow) {
		return;
	}
	const auto left = st::dialogsNameLeft;
	const auto right = w - padding.right();
	p.setFont(st::dialogsNameFont);
	p.setPen(over ? st::dialogsArchiveFgOver : st::dialogsArchiveFg);
	p.drawText(left, top + st::dialogsNameTop + st::dialogsNameFont->ascent, u"Archived chats"_q);
	auto textRight = right;
	if (_archive.unread > 0) {
		const auto text = QString::number(_archive.unread);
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
		p.setBrush(st::dialogsUnreadBgMuted);
		p.drawRoundedRect(rect, h / 2., h / 2.);
		p.setFont(font);
		p.setPen(st::dialogsUnreadFg);
		p.drawText(rect, Qt::AlignCenter, text);
		textRight = rect.left() - st::dialogsUnreadPadding;
	}
	p.setFont(st::dialogsDateFont);
	p.setPen(st::dialogsTextFg);
	const auto summary = (_archive.count == 1)
		? u"1 chat"_q
		: u"%1 chats"_q.arg(_archive.count);
	p.drawText(
		left,
		top + st::dialogsTextTop + st::dialogsDateFont->ascent,
		st::dialogsDateFont->elided(summary, std::max(textRight - left, 0)));
}

void List::paintCover(QPainter &p, int top, bool active, bool over) {
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	p.fillRect(0, top, w, st::dialogsRowHeight, active ? st::dialogsBgActive : over ? st::dialogsBgOver : st::dialogsBg);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	auto shape = (active ? st::dialogsTextFgActive : st::dialogsTextFg)->c;
	shape.setAlphaF(0.25);
	p.setBrush(shape);
	const auto size = st::dialogsPhotoSize;
	const auto photoLeft = _narrow ? (w - size) / 2 : padding.left();
	p.drawEllipse(photoLeft, top + padding.top(), size, size);
	if (_narrow) {
		return;
	}
	const auto left = st::dialogsNameLeft;
	const auto available = w - left - padding.right();
	p.drawRoundedRect(QRectF(left, top + st::dialogsNameTop + 3, available * 0.45, 10), 5, 5);
	p.drawRoundedRect(QRectF(left, top + st::dialogsTextTop + 3, available * 0.8, 9), 4.5, 4.5);
}

void List::paintNarrowRow(QPainter &p, const Bridge::Chat &chat, int top, bool active, bool over) {
	using namespace Ui::Telezap;
	const auto w = width();
	const auto size = st::dialogsPhotoSize;
	p.fillRect(0, top, w, st::dialogsRowHeight, active ? st::dialogsBgActive : over ? st::dialogsBgOver : st::dialogsBg);
	const auto left = (w - size) / 2;
	const auto photoTop = top + st::dialogsPadding.top();
	const auto title = chat.title.isEmpty() ? FallbackTitle(chat.id) : chat.title;
	PaintInitialsUserpic(p, left, photoTop, size, chat.id, title);
	paintOnline(p, chat.id, left, photoTop, active, over);
	if (chat.unread > 0 || chat.markedUnread) {
		// tdesktop: the badge on the photo's corner, cut out by a ring.
		const auto text = (chat.unread > 0) ? QString::number(chat.unread) : QString();
		const auto font = st::dialogsUnreadFont;
		const auto h = st::dialogsUnreadHeight;
		const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, h);
		const auto rect = QRect(std::min(left + size - bw + 4, w - bw - 2), photoTop + size - h + 2, bw, h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(QPen(active ? st::dialogsBgActive : over ? st::dialogsBgOver : st::dialogsBg, 2.));
		p.setBrush(chat.muted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
		p.drawRoundedRect(QRectF(rect).adjusted(-1, -1, 1, 1), h / 2. + 1, h / 2. + 1);
		p.setFont(font);
		p.setPen(st::dialogsUnreadFg);
		p.drawText(rect, Qt::AlignCenter, text);
	}
}

void List::paintRow(
		QPainter &p,
		const Bridge::Chat &chat,
		int top,
		bool active,
		bool over) {
	using namespace Ui::Telezap;
	if (_narrow) {
		paintNarrowRow(p, chat, top, active, over);
		return;
	}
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
	PaintTtlBadge(
		p,
		QRect(padding.left(), top + padding.top(), st::dialogsPhotoSize, st::dialogsPhotoSize),
		chat.ephemeral);
	if (!chat.ephemeral) {
		paintOnline(p, chat.id, padding.left(), top + padding.top(), active, over);
	}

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
	if (chat.lastFromMe && chat.lastKind >= 0 && chat.lastStatus == Bridge::Status::Failed) {
		const auto size = st::dialogsDateFont->height;
		nameRight -= size + st::dialogsDateSkip;
		Ui::Telezap::PaintSendFailed(p, nameRight, top + st::dialogsNameTop, size);
	} else if (chat.lastFromMe && chat.lastKind >= 0) {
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

	// Name: a group icon before it, a mute icon after it (tdesktop).
	auto nameLeft = left;
	if (chat.kind == 1) {
		const auto &icon = active
			? st::dialogsChatIconActive
			: over
			? st::dialogsChatIconOver
			: st::dialogsChatIcon;
		icon.paint(p, nameLeft, top + st::dialogsNameTop + st::dialogsChatIconTop, w);
		nameLeft += icon.width() + st::dialogsChatIconSkip;
	}
	// WhatsApp's verified badge after an official business's name.
	const auto badge = chat.verified ? (st::dialogsVerifiedBadge.width() + st::dialogsVerifiedSkip) : 0;
	const auto shownName = st::dialogsNameFont->elided(title, std::max(nameRight - nameLeft - badge, 0));
	p.setFont(st::dialogsNameFont);
	p.setPen(active ? st::dialogsNameFgActive : over ? st::dialogsNameFgOver : st::dialogsNameFg);
	p.drawText(
		nameLeft,
		top + st::dialogsNameTop + st::dialogsNameFont->ascent,
		shownName);
	if (chat.verified) {
		const auto x = nameLeft + st::dialogsNameFont->width(shownName) + st::dialogsVerifiedSkip;
		const auto y = top + st::dialogsNameTop + (st::dialogsNameFont->height - st::dialogsVerifiedBadge.height()) / 2;
		(active ? st::dialogsVerifiedBadgeBgActive : st::dialogsVerifiedBadgeBg).paint(p, x, y, w);
		(active ? st::dialogsVerifiedBadgeActive : st::dialogsVerifiedBadge).paint(p, x, y, w);
	}


	// Unread badge (bottom right).
	auto textRight = right;
	if (chat.unread > 0 || chat.markedUnread) {
		// Marked unread: tdesktop's badge without a number.
		const auto text = (chat.unread > 0) ? QString::number(chat.unread) : QString();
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
	} else if (chat.pinned || chat.localPinned) {
		const auto &icon = active ? st::dialogsPinnedIconActive : st::dialogsPinnedIcon;
		icon.paint(p, right - icon.width(), top + st::dialogsTextTop, w);
		textRight = right - icon.width() - st::dialogsUnreadPadding;
	}
	if (chat.muted) {
		// WhatsApp: a muted speaker before the badge.
		const auto &icon = active
			? st::dialogsMuteIconActive
			: over
			? st::dialogsMuteIconOver
			: st::dialogsMuteIcon;
		const auto x = textRight - icon.width() - ((textRight == right) ? 0 : st::dialogsMuteIconSkip);
		icon.paint(p, x, top + st::dialogsTextTop + (st::dialogsDateFont->height - icon.height()) / 2, w);
		textRight = x - st::dialogsUnreadPadding;
	}

	// Typing (tdesktop): in the active color, with running dots.
	if (const auto typing = typingText(chat.id); !typing.isEmpty()) {
		const auto baseline = top + st::dialogsTextTop + st::dialogsDateFont->ascent;
		p.setFont(st::dialogsDateFont);
		p.setPen(active ? st::dialogsTextFgActive : st::windowActiveTextFg);
		const auto shown = st::dialogsDateFont->elided(typing, textRight - left - 18);
		p.drawText(left, baseline, shown);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		const auto color = (active ? st::dialogsTextFgActive : st::windowActiveTextFg)->c;
		const auto phase = (crl::now() % 1200) / 1200.;
		const auto x = left + st::dialogsDateFont->width(shown) + 4;
		const auto y = baseline - st::dialogsDateFont->ascent / 3.;
		for (auto i = 0; i != 3; ++i) {
			const auto t = phase - i * 0.15;
			const auto wave = std::max(0., std::sin((t - std::floor(t)) * M_PI * 2));
			auto c = color;
			c.setAlphaF(0.3 + 0.7 * wave);
			p.setBrush(c);
			p.drawEllipse(QPointF(x + i * 5., y - wave * 1.5), 1.6, 1.6);
		}
		return;
	}

	// Last message preview.
	const auto label = Bridge::KindLabel(Bridge::Kind(chat.lastKind));
	auto preview = (Bridge::Kind(chat.lastKind) == Bridge::Kind::Call)
		? Bridge::ParseCallEntry(chat.lastText).title
		: Ui::Telezap::WhatsAppPlain(chat.lastText);
	if (!label.isEmpty()) {
		preview = preview.isEmpty() ? label : (label + u", "_q + preview);
	}
	preview.replace(QChar('\n'), QChar(' '));
	auto x = left;
	const auto baseline = top + st::dialogsTextTop + st::dialogsDateFont->ascent;
	p.setFont(st::dialogsDateFont);
	auto sender = QString();
	const auto draft = !active && !chat.draft.trimmed().isEmpty();
	if (draft) {
		sender = u"Draft: "_q;
		preview = Ui::Telezap::WhatsAppPlain(chat.draft).simplified();
	} else if (chat.lastFromMe && chat.kind == 1) {
		sender = u"You: "_q;
	} else if (!chat.lastFromMe && chat.kind == 1 && !chat.lastSender.isEmpty()) {
		sender = chat.lastSender.section(' ', 0, 0) + u": "_q;
	}
	if (!sender.isEmpty()) {
		p.setPen(draft
			? st::dialogsDraftFg
			: active ? st::dialogsTextFgActive : st::dialogsTextFgService);
		const auto shown = st::dialogsDateFont->elided(sender, textRight - x);
		p.drawText(x, baseline, shown);
		x += st::dialogsDateFont->width(shown);
	}
	p.setPen(active
		? st::dialogsTextFgActive
		: (!draft && !label.isEmpty() && chat.lastText.isEmpty())
		? st::dialogsTextFgService
		: over ? st::dialogsTextFgOver : st::dialogsTextFg);
	p.drawText(
		x,
		baseline,
		st::dialogsDateFont->elided(preview, std::max(textRight - x, 0)));
}

} // namespace Dialogs
