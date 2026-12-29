// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/dialogs_list.h"
#include "ui/official_avatar.h"
#include "window/status_box.h"

#include "ui/helpers.h"
#include "ui/system_emoji.h"
#include "window/communities_model.h"
#include "window/communities_layout.h"
#include "ui/wa_markup.h"
#include "ui/painter.h"
#include "window/settings_box.h"
#include "window/theme.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSet>
#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

constexpr auto kMaxChats = 5000;
// tdesktop's collapsed archive row.
constexpr auto kCollapsedHeight = 36;

} // namespace

Fn<bool(const Bridge::Chat&)> FilterMatcher(
		not_null<Bridge::Core*> core,
		Filter filter,
		const QString &labelId,
		const QString &active) {
	const auto labeled = IsLabel(filter)
		? core->labelChats(labelId)
		: (filter == Filter::Favorites)
		? core->favoriteChats()
		: QStringList();
	// The groups (and announcement groups) of the communities you're in.
	auto community = QSet<QString>();
	if (filter == Filter::Communities) {
		for (const auto &group : core->communityGroups()) {
			if (group.joined) {
				community.insert(group.group);
			}
		}
	}
	return [=](const Bridge::Chat &chat) {
		if (IsLabel(filter) || filter == Filter::Favorites) {
			return labeled.contains(chat.id);
		}
		if (filter == Filter::Communities) {
			return community.contains(chat.id);
		}
		// WhatsApp keeps channels out of the chats: they have a tab.
		if ((chat.kind == 3) != (filter == Filter::Channels)) {
			return false;
		}
		switch (filter) {
		case Filter::Unread: return chat.unread > 0 || chat.markedUnread || chat.id == active;
		case Filter::Personal: return chat.kind == 0;
		case Filter::Groups: return chat.kind == 1;
		case Filter::Channels:
		case Filter::Communities:
		case Filter::Favorites:
		case Filter::All:
		case Filter::Status: break;
		}
		return true;
	};
}

std::vector<int> UnreadChatsIn(
		not_null<Bridge::Core*> core,
		const std::vector<Bridge::Chat> &unread,
		const std::vector<std::pair<Filter, QString>> &filters) {
	auto result = std::vector<int>(filters.size(), 0);
	if (unread.empty()) {
		return result;
	}
	for (auto i = 0; i != int(filters.size()); ++i) {
		const auto &[filter, labelId] = filters[i];
		if (filter != Filter::Status) {
			result[i] = int(ranges::count_if(unread, FilterMatcher(core, filter, labelId, QString())));
		}
	}
	return result;
}

// Kinds the preview line marks with a glyph instead of the word.
[[nodiscard]] bool HasMediaGlyph(Bridge::Kind kind) {
	return kind == Bridge::Kind::Image
		|| kind == Bridge::Kind::Video
		|| kind == Bridge::Kind::Document;
}

// A small photo, video or file mark for the preview line, drawn in `color`
// so it follows the theme: a framed landscape, a camera with its lens, or a
// page with a folded corner.
void PaintMediaGlyph(QPainter &p, Bridge::Kind kind, QRectF rect, QColor color) {
	auto hq = PainterHighQualityEnabler(p);
	const auto stroke = std::max(rect.height() / 9., 1.);
	auto pen = QPen(color, stroke);
	pen.setJoinStyle(Qt::RoundJoin);
	pen.setCapStyle(Qt::RoundCap);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const auto inner = rect.adjusted(stroke / 2., stroke / 2., -stroke / 2., -stroke / 2.);
	const auto radius = inner.height() / 5.;
	if (kind == Bridge::Kind::Video) {
		const auto body = QRectF(inner.left(), inner.top() + inner.height() * 0.12, inner.width() * 0.66, inner.height() * 0.76);
		p.drawRoundedRect(body, radius, radius);
		auto lens = QPainterPath();
		lens.moveTo(body.right() + stroke, inner.center().y());
		lens.lineTo(inner.right(), inner.top() + inner.height() * 0.22);
		lens.lineTo(inner.right(), inner.bottom() - inner.height() * 0.22);
		lens.closeSubpath();
		p.setBrush(color);
		p.drawPath(lens);
	} else if (kind == Bridge::Kind::Document) {
		// Narrower than the others, centered so the text after it lines up.
		const auto width = inner.height() * 0.78;
		const auto page = QRectF(inner.center().x() - width / 2., inner.top(), width, inner.height());
		const auto fold = width * 0.42;
		auto outline = QPainterPath();
		outline.moveTo(page.right() - fold, page.top());
		outline.lineTo(page.left() + radius, page.top());
		outline.quadTo(page.topLeft(), QPointF(page.left(), page.top() + radius));
		outline.lineTo(page.left(), page.bottom() - radius);
		outline.quadTo(page.bottomLeft(), QPointF(page.left() + radius, page.bottom()));
		outline.lineTo(page.right() - radius, page.bottom());
		outline.quadTo(page.bottomRight(), QPointF(page.right(), page.bottom() - radius));
		outline.lineTo(page.right(), page.top() + fold);
		outline.closeSubpath();
		p.drawPath(outline);
		auto corner = QPainterPath();
		corner.moveTo(page.right() - fold, page.top());
		corner.lineTo(page.right() - fold, page.top() + fold);
		corner.lineTo(page.right(), page.top() + fold);
		corner.closeSubpath();
		p.setBrush(color);
		p.drawPath(corner);
	} else {
		p.drawRoundedRect(inner, radius, radius);
		auto hills = QPainterPath();
		hills.moveTo(inner.left() + inner.width() * 0.12, inner.bottom() - inner.height() * 0.18);
		hills.lineTo(inner.left() + inner.width() * 0.40, inner.top() + inner.height() * 0.48);
		hills.lineTo(inner.left() + inner.width() * 0.58, inner.bottom() - inner.height() * 0.30);
		hills.lineTo(inner.left() + inner.width() * 0.70, inner.top() + inner.height() * 0.58);
		hills.lineTo(inner.right() - inner.width() * 0.12, inner.bottom() - inner.height() * 0.18);
		p.drawPath(hills);
		p.setBrush(color);
		p.setPen(Qt::NoPen);
		const auto sun = inner.height() * 0.11;
		p.drawEllipse(QPointF(inner.right() - inner.width() * 0.27, inner.top() + inner.height() * 0.30), sun, sun);
	}
}

QString LastMessagePreview(const Bridge::Chat &chat) {
	if (!chat.reactionEmoji.isEmpty()) {
		return Bridge::ReactionText(
			chat.reactionEmoji,
			Bridge::Kind(chat.reactionKind),
			Ui::Whatagram::WhatsAppPlain(chat.reactionText));
	}
	const auto kind = Bridge::Kind(chat.lastKind);
	const auto label = Bridge::KindLabel(kind);
	if (kind == Bridge::Kind::ViewOnce && chat.lastFromMe) {
		return Bridge::OwnViewOnceLabel(chat.lastText);
	}
	auto result = (kind == Bridge::Kind::Call)
		? Bridge::ParseCallEntry(chat.lastText).title
		: Ui::Whatagram::WhatsAppPlain(chat.lastText);
	if (!label.isEmpty()) {
		result = result.isEmpty() ? label : (label + u", "_q + result);
	}
	result.replace(QChar('\n'), QChar(' '));
	return result;
}

List::List(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
	setAcceptDrops(true);
	const auto refreshStatus = [=] {
		_communityTags = Window::CommunityTagsShown();
		_statusRings = Window::StatusRingsShown()
			? Window::StatusRings(_core)
			: decltype(_statusRings)();
		update();
	};
	_core->statusesChanged() | rpl::on_next(refreshStatus, lifetime());
	Window::SettingsChanges() | rpl::on_next(refreshStatus, lifetime());
	refreshStatus();
	const auto place = Window::ArchiveDisplay();
	_archiveCollapsed = (place == Window::ArchivePlace::Collapsed)
		|| (place == Window::ArchivePlace::Compact);
	_archiveIcon = (place == Window::ArchivePlace::Compact);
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
	const auto collapsed = (place == Window::ArchivePlace::Collapsed)
		|| (place == Window::ArchivePlace::Compact);
	const auto inMenu = (place == Window::ArchivePlace::MainMenu)
		|| (place == Window::ArchivePlace::TopButton);
	if (const auto icon = (place == Window::ArchivePlace::Compact); icon != _archiveIcon) {
		_archiveIcon = icon;
		update();
	}
	if (collapsed == _archiveCollapsed && inMenu == _archiveInMenu) {
		return;
	}
	const auto animate = (inMenu == _archiveInMenu) && hasFolderRow();
	_archiveCollapsed = collapsed;
	_archiveInMenu = inMenu;
	_archiveTop = (place == Window::ArchivePlace::TopButton);
	if (animate) {
		const auto from = _collapseAnimation.value(collapsed ? 0. : 1.);
		_collapseAnimation.start([=] {
			resizeToWidth(width());
			updateHover();
			update();
		}, from, collapsed ? 1. : 0., 200, anim::easeOutCirc);
	}
	resizeToWidth(width());
	updateHover();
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

int List::rowOffset(int row) const {
	if (anim::Disabled()) {
		return 0;
	}
	const auto shift = _shifts.find(chatIndex(row));
	return shift == _shifts.end()
		? 0
		: int(std::round(shift->second * (1. - _moveAnimation.value(1.))));
}

rpl::producer<QPoint> List::archiveMenuRequests() const {
	return _archiveMenuRequests.events();
}

rpl::producer<std::pair<QString, std::vector<History::PendingFile>>> List::fileDrops() const {
	return _fileDrops.events();
}

void List::refresh() {
	const auto sameView = (_shownMode == std::make_pair(_folder, _filter)) && !_chats.empty();
	if (!sameView) {
		_ripple.reset();
	}
	_shownMode = { _folder, _filter };
	const auto oldFolderHeight = folderHeight();
	auto next = (_folder == Folder::Locked)
		? _core->lockedChats()
		: _core->chats(_folder == Folder::Archive, 0, kMaxChats);
	if (_folder == Folder::None) {
		_unread = next | ranges::views::filter([](const Bridge::Chat &chat) {
			return !chat.muted && (chat.unread > 0 || chat.markedUnread);
		}) | ranges::to_vector;
		const auto matcher = FilterMatcher(_core, _filter, _labelId, _active);
		std::erase_if(next, [&](const Bridge::Chat &chat) {
			return !matcher(chat);
		});
	}
	_archive = _core->archiveSummary();
	_communityBadges = _core->communityBadges();
	{
		auto announcements = QStringList();
		for (const auto &[group, badge] : _communityBadges) {
			if (badge.announcements) {
				announcements.push_back(group);
			}
		}
		Ui::Whatagram::SetAnnouncementGroups(announcements);
	}
	const auto newFolderHeight = folderHeight();
	const auto id = &Bridge::Chat::id;
	// Chats that left the list (another view, archived, deleted) are not
	// selected any more.
	const auto wasSelecting = !_selected.empty();
	std::erase_if(_selected, [&](const QString &chat) {
		return !ranges::contains(next, chat, &Bridge::Chat::id);
	});
	const auto selectionGuard = gsl::finally([&] {
		if (wasSelecting) {
			_selectionChanges.fire({});
		}
	});
	if (sameView && oldFolderHeight == newFolderHeight && ranges::equal(_chats, next, std::equal_to<>(), id, id)) {
		_chats = std::move(next);
		updateHover();
		update();
		return;
	}
	// Capture the displayed positions so a refresh can interrupt a reorder.
	auto was = std::map<QString, int>();
	const auto firstChat = hasFolderRow() ? 1 : 0;
	if (sameView && !anim::Disabled()) {
		for (auto i = 0; i != int(_chats.size()); ++i) {
			const auto top = oldFolderHeight + i * st::dialogsRowHeight;
			was.emplace(_chats[i].id, top + rowOffset(i + firstChat));
		}
	}
	_chats = std::move(next);
	_moveAnimation.stop();
	_shifts.clear();
	if (!was.empty()) {
		for (auto i = 0; i != int(_chats.size()); ++i) {
			const auto top = rowTop(i + firstChat);
			const auto j = was.find(_chats[i].id);
			if (j != was.end() && j->second != top) {
				_shifts.emplace(i, j->second - top);
			}
		}
	}
	if (!_shifts.empty()) {
		_moveAnimation.start([=] {
			if (!_moveAnimation.animating()) {
				_shifts.clear();
			}
			updateHover();
			update();
		}, 0., 1., 220, anim::easeOutCirc);
	}
	if (_ripple && (_rippleId.isEmpty()
		? !hasFolderRow()
		: !ranges::contains(_chats, _rippleId, &Bridge::Chat::id))) {
		_ripple.reset();
	}
	resizeToWidth(width());
	updateHover();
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

void List::paintOnline(QPainter &p, const QString &chat, int photoLeft, int photoTop, const QColor &rowBg, bool active) {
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
	p.setPen(QPen(rowBg, stroke));
	p.setBrush(active ? st::dialogsOnlineBadgeFgActive : st::dialogsOnlineBadgeFg);
	p.drawEllipse(center, size / 2., size / 2.);
}

void List::toggleSelected(const QString &chat) {
	if (!_selected.erase(chat) && ranges::contains(_chats, chat, &Bridge::Chat::id)) {
		_selected.insert(chat);
	}
	update();
	_selectionChanges.fire({});
}

void List::clearSelection() {
	if (!_selected.empty()) {
		_selected.clear();
		update();
		_selectionChanges.fire({});
	}
}

bool List::selecting() const {
	return !_selected.empty();
}

std::vector<Bridge::Chat> List::selected() const {
	return _chats | ranges::views::filter([&](const Bridge::Chat &chat) {
		return _selected.contains(chat.id);
	}) | ranges::to_vector;
}

rpl::producer<> List::selectionChanges() const {
	return _selectionChanges.events();
}

void List::paintSelected(QPainter &p, int photoLeft, int photoTop, const QColor &rowBg) {
	const auto size = double(style::ConvertScale(20));
	const auto photo = st::dialogsPhotoSize;
	const auto circle = QRectF(photoLeft + photo - size + 2, photoTop + photo - size + 2, size, size);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(rowBg, 2.));
	p.setBrush(st::windowBgActive);
	p.drawEllipse(circle);
	auto pen = QPen(st::windowFgActive->c, size / 10.);
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	const auto at = [&](double x, double y) {
		return circle.topLeft() + QPointF(x * size, y * size);
	};
	p.drawPolyline(QPolygonF({ at(0.29, 0.52), at(0.44, 0.67), at(0.72, 0.36) }));
}

void List::typing(const Bridge::Typing &data) {
	if (data.active) {
		auto who = QString();
		if (data.chat.endsWith(u"@g.us"_q)) {
			const auto name = _core->chatTitle(data.sender);
			who = (name.isEmpty() ? Ui::Whatagram::FallbackTitle(data.sender) : name).section(u' ', 0, 0);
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
	setFolder(archive ? Folder::Archive : Folder::None);
}

void List::setFolder(Folder folder) {
	if (_folder != folder) {
		clearSelection();
		_folder = folder;
		refresh();
	}
}

Folder List::folder() const {
	return _folder;
}

void List::setFilter(Filter filter, const QString &labelId) {
	if (_filter != filter || _labelId != labelId) {
		clearSelection();
		_filter = filter;
		_labelId = labelId;
		refresh();
	}
}

const std::vector<Bridge::Chat> &List::unreadChats() const {
	return _unread;
}

bool List::archiveMode() const {
	return _folder != Folder::None;
}

rpl::producer<> List::archiveChosen() const {
	return _archiveChosen.events();
}

rpl::producer<ChatContextRequest> List::contextRequests() const {
	return _contextRequests.events();
}

bool List::hasFolderRow() const {
	const auto placed = !_archiveInMenu || (_narrow && _archiveTop);
	return (_folder == Folder::None) && placed && _filter == Filter::All && _archive.count > 0;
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
		clearSelection();
		_narrow = narrow;
		setToolTip(QString());
		_over.reset();
		updateHover();
		update();
	}
}

void List::setMinHeight(int height) {
	_minHeight = height;
}

int List::resizeGetHeight(int newWidth) {
	return std::max(rowCount() ? rowTop(rowCount() - 1) + rowHeight(rowCount() - 1) : 0, _minHeight);
}

int List::layoutRowAt(int y) const {
	if (y < 0) {
		return -1;
	}
	const auto folder = folderHeight();
	const auto index = hasFolderRow()
		? ((y < folder) ? 0 : 1 + (y - folder) / st::dialogsRowHeight)
		: y / st::dialogsRowHeight;
	return (index < rowCount()) ? index : -1;
}

int List::rowAt(QPoint point) const {
	if (!rect().contains(point)) {
		return -1;
	}
	const auto y = point.y();
	if (y < folderHeight()) {
		return 0;
	}
	const auto firstChat = hasFolderRow() ? 1 : 0;
	// Moved rows are drawn above stationary rows, in ascending list order.
	for (auto i = _shifts.rbegin(); i != _shifts.rend(); ++i) {
		const auto row = i->first + firstChat;
		const auto offset = rowOffset(row);
		const auto top = rowTop(row) + offset;
		if (offset && y >= top && y < top + rowHeight(row)) {
			return row;
		}
	}
	const auto row = layoutRowAt(y);
	return (row >= 0 && !rowOffset(row)) ? row : -1;
}

QString List::rowId(int row) const {
	const auto index = chatIndex(row);
	return (index < 0) ? QString() : _chats[index].id;
}

void List::updateHover() {
	const auto position = _pointer ? mapFromGlobal(*_pointer) : QPoint(-1, -1);
	const auto row = visibleRegion().contains(position) ? rowAt(position) : -1;
	const auto over = (row >= 0) ? std::optional{ rowId(row) } : std::nullopt;
	if (_over == over) {
		return;
	}
	_over = over;
	_hover.setOver(over, [=] { update(); });
	if (_narrow) {
		const auto index = (row >= 0) ? chatIndex(row) : -2;
		setToolTip((index >= 0)
			? (_chats[index].title.isEmpty() ? Ui::Whatagram::FallbackTitle(_chats[index].id) : _chats[index].title)
			: (index == -1) ? u"Archived chats"_q : QString());
	}
	setCursor(over ? style::cur_pointer : style::cur_default);
	update();
}

void List::mouseMoveEvent(QMouseEvent *e) {
	_pointer = e->globalPosition().toPoint();
	updateHover();
}

void List::leaveEventHook(QEvent *e) {
	_pointer.reset();
	updateHover();
}

void List::dragEnterEvent(QDragEnterEvent *e) {
	if (!History::PendingFromMime(e->mimeData()).empty()) {
		e->acceptProposedAction();
		const auto row = rowAt(e->position().toPoint());
		const auto id = (row >= 0) ? rowId(row) : QString();
		_dropTarget = id.isEmpty() ? std::nullopt : std::optional(id);
		update();
	}
}

void List::dragMoveEvent(QDragMoveEvent *e) {
	if (!History::PendingFromMime(e->mimeData()).empty()) {
		e->acceptProposedAction();
		const auto row = rowAt(e->position().toPoint());
		const auto id = (row >= 0) ? rowId(row) : QString();
		const auto next = id.isEmpty() ? std::nullopt : std::optional(id);
		if (_dropTarget != next) {
			_dropTarget = next;
			update();
		}
	}
}

void List::dragLeaveEvent(QDragLeaveEvent *e) {
	if (_dropTarget) {
		_dropTarget.reset();
		update();
	}
}

void List::dropEvent(QDropEvent *e) {
	const auto row = rowAt(e->position().toPoint());
	const auto id = (row >= 0) ? rowId(row) : _dropTarget.value_or(QString());
	_dropTarget.reset();
	update();
	auto files = History::PendingFromMime(e->mimeData());
	if (!id.isEmpty() && !files.empty()) {
		e->acceptProposedAction();
		_fileDrops.fire({ id, std::move(files) });
	}
}

void List::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto row = rowAt(e->pos());
	if (row < 0) {
		return;
	}
	const auto id = rowId(row);
	// No press ripple: the row turns active at once, and repainting the
	// whole list for every ripple frame made clicks feel slow.
	if (!id.isEmpty()
		&& !_narrow
		&& (selecting() || (e->modifiers() & Qt::ControlModifier))) {
		toggleSelected(id);
		return;
	}
	if (id.isEmpty()) {
		clearSelection();
		_archiveChosen.fire({});
		return;
	}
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
	if (row < 0 || selecting()) {
		return;
	} else if (const auto index = chatIndex(row); index >= 0) {
		_contextRequests.fire({ _chats[index].id, e->globalPos() });
	} else {
		_archiveMenuRequests.fire_copy(e->globalPos());
	}
}

void List::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	if (!rowCount()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(0, 0, width(), 3 * st::dialogsRowHeight), Qt::AlignCenter, u"No chats here."_q);
		return;
	}
	if (_ripple && _ripple->empty()) {
		_ripple.reset();
	}
	const auto paintRipple = [&](const QString &id, int top, bool active) {
		if (_ripple && _rippleId == id) {
			const auto color = (active ? st::dialogsRippleBgActive : st::dialogsRippleBg)->c;
			_ripple->paint(p, 0, top, width(), &color);
		}
	};
	const auto paintChat = [&](int row, int top) {
		if (top > clip.bottom() || top + rowHeight(row) <= clip.top()) {
			return;
		}
		const auto &chat = _chats[chatIndex(row)];
		const auto hover = _hover.value(chat.id);
		const auto active = (chat.id == _active);
		paintRow(p, chat, top, active, hover);
		paintRipple(chat.id, top, active);
	};
	const auto firstChat = hasFolderRow() ? 1 : 0;
	const auto from = layoutRowAt(std::max(clip.top(), 0));
	const auto last = layoutRowAt(clip.bottom());
	if (from >= 0) {
		for (auto row = std::max(from, firstChat); row < (last < 0 ? rowCount() : last + 1); ++row) {
			if (!rowOffset(row)) {
				paintChat(row, rowTop(row));
			}
		}
	}
	for (const auto &shift : _shifts) {
		const auto row = shift.first + firstChat;
		if (const auto offset = rowOffset(row)) {
			paintChat(row, rowTop(row) + offset);
		}
	}
	if (firstChat && clip.top() < folderHeight()) {
		const auto hover = _hover.value(QString());
		const auto h = folderHeight();
		if (h >= st::dialogsRowHeight) {
			paintArchiveRow(p, 0, hover);
		} else {
			paintArchiveCollapsed(p, 0, h, hover);
		}
		paintRipple(QString(), 0, false);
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

void List::paintArchiveCollapsed(QPainter &p, int top, int height, double hover) {
	// tdesktop's collapsed archive: one slim line, the icon and the title.
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	const auto rowBg = anim::color(st::dialogsBg, st::dialogsBgOver, hover);
	p.fillRect(0, top, w, height, rowBg);
	p.save();
	p.setClipRect(0, top, w, height);
	// Between the two sizes the full row's content fades out.
	const auto full = (height - kCollapsedHeight) / double(st::dialogsRowHeight - kCollapsedHeight);
	if (full > 0.) {
		p.setOpacity(full);
		paintArchiveRow(p, top + (height - st::dialogsRowHeight) / 2, hover);
		p.setOpacity(1. - full);
		p.fillRect(0, top, w, height, rowBg);
	}
	const auto center = top + height / 2;
	// Telegram's line has only the title, at the list's left edge; the
	// compact choice keeps an icon and lines the title up with the names.
	if (_archiveIcon) {
		const auto &icon = st::dialogsArchiveCollapsedIcon;
		icon.paint(p, padding.left() + (st::dialogsPhotoSize - icon.width()) / 2, center - icon.height() / 2, w);
	}
	p.setFont(st::dialogsNameFont);
	p.setPen(anim::color(st::dialogsArchiveFg, st::dialogsArchiveFgOver, hover));
	const auto left = _archiveIcon
		? st::dialogsNameLeft
		: (padding.left() + style::ConvertScale(12));
	p.drawText(
		QRect(left, top, w - left - padding.right(), height),
		Qt::AlignVCenter | Qt::AlignLeft,
		u"Archived chats"_q);
	if (_archive.unread > 0) {
		paintArchiveBadge(p, w - padding.right(), center);
	}
	p.restore();
}

void List::paintArchiveRow(QPainter &p, int top, double hover) {
	// tdesktop's archive folder row: gray userpic with the archive icon.
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	p.fillRect(0, top, w, st::dialogsRowHeight, anim::color(st::dialogsBg, st::dialogsBgOver, hover));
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
	p.setPen(anim::color(st::dialogsArchiveFg, st::dialogsArchiveFgOver, hover));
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

void List::paintNarrowRow(QPainter &p, const Bridge::Chat &chat, int top, bool active, double hover) {
	using namespace Ui::Whatagram;
	const auto w = width();
	const auto size = st::dialogsPhotoSize;
	const auto rowBg = active ? st::dialogsBgActive->c : anim::color(st::dialogsBg, st::dialogsBgOver, hover);
	p.fillRect(0, top, w, st::dialogsRowHeight, rowBg);
	const auto left = (w - size) / 2;
	const auto photoTop = top + st::dialogsPadding.top();
	const auto title = chat.title.isEmpty() ? FallbackTitle(chat.id) : chat.title;
	if (_screenPrivacy && hover < 0.5 && Window::ScreenPrivacyHides(Window::PrivacyPart::Avatars)) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::dialogsBg, st::dialogsTextFg, .28));
		p.drawEllipse(left, photoTop, size, size);
	} else {
		PaintInitialsUserpic(p, left, photoTop, size, chat.id, title);
		if (const auto ring = _statusRings.find(chat.id); ring != _statusRings.end()) {
			Window::PaintStatusRing(p, QRectF(left - 2., photoTop - 2., size + 4., size + 4.), ring->second);
		}
		paintOnline(p, chat.id, left, photoTop, rowBg, active);
	}
	if (chat.unread > 0 || chat.markedUnread) {
		// tdesktop: the badge on the photo's corner, cut out by a ring.
		const auto text = (chat.unread > 0) ? QString::number(chat.unread) : QString();
		const auto font = st::dialogsUnreadFont;
		const auto h = st::dialogsUnreadHeight;
		const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, h);
		const auto rect = QRect(std::min(left + size - bw + 4, w - bw - 2), photoTop + size - h + 2, bw, h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(QPen(rowBg, 2.));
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
		double hover) {
	using namespace Ui::Whatagram;
	if (_narrow) {
		paintNarrowRow(p, chat, top, active, hover);
		return;
	}
	const auto w = width();
	const auto &padding = st::dialogsPadding;
	const auto dropTarget = (_dropTarget && *_dropTarget == chat.id);
	const auto selected = _selected.contains(chat.id);
	const auto rowBg = (active || dropTarget)
		? st::dialogsBgActive->c
		: anim::color(st::dialogsBg, st::dialogsBgOver, selected ? 1. : hover);
	p.fillRect(0, top, w, st::dialogsRowHeight, rowBg);
	if (dropTarget) {
		auto border = st::windowActiveTextFg->c;
		border.setAlphaF(0.85);
		p.save();
		p.setPen(QPen(border, 2., Qt::DashLine));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(QRectF(2., top + 2., std::max(w - 4., 1.), st::dialogsRowHeight - 4.), 6., 6.);
		p.restore();
	}

	const auto title = chat.title.isEmpty() ? FallbackTitle(chat.id) : chat.title;
	const auto hide = [&](Window::PrivacyPart part) {
		return _screenPrivacy && hover < 0.5 && Window::ScreenPrivacyHides(part);
	};
	const auto placeholder = [&](QRectF bounds, bool avatar = false) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::dialogsBg, st::dialogsTextFg, .28));
		if (avatar) p.drawEllipse(bounds);
		else p.drawRoundedRect(bounds, 4., 4.);
	};
	if (hide(Window::PrivacyPart::Avatars)) {
		placeholder(QRectF(padding.left(), top + padding.top(), st::dialogsPhotoSize, st::dialogsPhotoSize), true);
	} else {
		PaintInitialsUserpic(
			p,
			padding.left(),
			top + padding.top(),
			st::dialogsPhotoSize,
			chat.id,
			title);
		if (const auto ring = _statusRings.find(chat.id); ring != _statusRings.end()) {
			Window::PaintStatusRing(p, QRectF(padding.left() - 2., top + padding.top() - 2., st::dialogsPhotoSize + 4., st::dialogsPhotoSize + 4.), ring->second);
		}
		PaintTtlBadge(
			p,
			QRect(padding.left(), top + padding.top(), st::dialogsPhotoSize, st::dialogsPhotoSize),
			chat.ephemeral);
		if (!chat.ephemeral) {
			paintOnline(p, chat.id, padding.left(), top + padding.top(), rowBg, active);
		}
	}

	if (selected) {
		paintSelected(p, padding.left(), top + padding.top(), rowBg);
	}

	const auto left = st::dialogsNameLeft;
	const auto right = w - padding.right();
	const auto over = (hover > 0.5);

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
		Ui::Whatagram::PaintSendFailed(p, nameRight, top + st::dialogsNameTop, size);
		nameRight -= st::dialogsDateSkip;
	} else if (chat.lastFromMe && chat.lastKind >= 0 && chat.reactionEmoji.isEmpty()) {
		const style::icon *icon = nullptr;
		if (chat.lastStatus <= Bridge::Status::Pending) {
			icon = active ? &st::dialogsSendingIconActive : &st::dialogsSendingIcon;
		} else if (chat.lastStatus == Bridge::Status::Sent) {
			icon = active ? &st::dialogsSentIconActive : &st::dialogsSentIcon;
		} else if (chat.lastStatus == Bridge::Status::Read && Window::Theme::IsForest()) {
			icon = active ? &st::dialogsReadIconActive : &st::dialogsReadIcon;
		} else {
			icon = active ? &st::dialogsReceivedIconActive : &st::dialogsReceivedIcon;
		}
		nameRight -= st::dialogsSendStateSkip;
		icon->paint(p, nameRight, top + st::dialogsNameTop, w);
	}

	// Name: a group icon before it, a mute icon after it (tdesktop).
	auto nameLeft = left;
	const auto community = _communityBadges.find(chat.id);
	if (chat.kind == 1) {
		// ZF15: an Announcements group shows tdesktop's channel glyph.
		const auto announcements = (community != _communityBadges.end())
			&& community->second.announcements;
		const auto &icon = announcements
			? (active
				? st::dialogsChannelIconActive
				: over
				? st::dialogsChannelIconOver
				: st::dialogsChannelIcon)
			: active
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
	if (hide(Window::PrivacyPart::Names)) {
		placeholder(QRectF(nameLeft, top + st::dialogsNameTop + 4, std::max(0, nameRight - nameLeft) * .6, 9));
	} else {
		p.setFont(st::dialogsNameFont);
		p.setPen(active ? st::dialogsNameFgActive : over ? st::dialogsNameFgOver : st::dialogsNameFg);
		Ui::Whatagram::PaintTextLine(
			p,
			nameLeft,
			top + st::dialogsNameTop + st::dialogsNameFont->ascent,
			st::dialogsNameFont,
			shownName);
		if (chat.verified) {
			const auto x = nameLeft + st::dialogsNameFont->width(shownName) + st::dialogsVerifiedSkip;
			const auto y = top + st::dialogsNameTop + (st::dialogsNameFont->height - st::dialogsVerifiedBadge.height()) / 2;
			(active ? st::dialogsVerifiedBadgeBgActive : st::dialogsVerifiedBadgeBg).paint(p, x, y, w);
			(active ? st::dialogsVerifiedBadgeActive : st::dialogsVerifiedBadge).paint(p, x, y, w);
		}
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

	// ZF15 (tdesktop's chats filter tag): a subgroup's community, or
	// Announcements, as a small tag on the message line, right-aligned before
	// the unread, mute and pin badges. Hidden when there is no room.
	if (community != _communityBadges.end() && _communityTags && !hide(Window::PrivacyPart::Names)) {
		const auto &font = st::dialogsCommunityTagFont;
		const auto tag = Window::Communities::PlaceTag(
			Window::Communities::BadgeText(community->second.communityName, community->second.announcements),
			left,
			textRight,
			st::dialogsUnreadPadding,
			st::dialogsCommunityTagPadding,
			st::dialogsCommunityTagMinText,
			[&](const QString &text) { return font->width(text); },
			[&](const QString &text, int width) { return font->elided(text, width); });
		if (tag.width > 0) {
			const auto h = font->height + 2;
			const auto rect = QRect(tag.x, top + st::dialogsTextTop + (st::dialogsDateFont->height - h) / 2, tag.width, h);
			// The selected row outlines it in the name colour: its text then
			// reads exactly as well as the row's own name.
			const auto color = active ? st::dialogsNameFgActive->c : st::dialogsCommunityTagFg->c;
			auto hq = PainterHighQualityEnabler(p);
			if (active) {
				p.setPen(QPen(anim::with_alpha(color, .6), st::lineWidth));
				p.setBrush(Qt::NoBrush);
			} else {
				p.setPen(Qt::NoPen);
				p.setBrush(anim::with_alpha(color, .15));
			}
			p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), h / 3., h / 3.);
			p.setFont(font);
			p.setPen(color);
			p.drawText(rect, Qt::AlignCenter, tag.text);
			textRight = tag.textRight;
		}
	}

	// Typing (tdesktop): in the active color, with running dots.
	if (hide(Window::PrivacyPart::Previews)) {
		placeholder(QRectF(left, top + st::dialogsTextTop + 4, std::max(0, textRight - left) * .8, 9));
		return;
	}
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
	auto preview = LastMessagePreview(chat);
	auto x = left;
	const auto baseline = top + st::dialogsTextTop + st::dialogsDateFont->ascent;
	p.setFont(st::dialogsDateFont);
	auto sender = QString();
	const auto draft = !active && !chat.draft.trimmed().isEmpty();
	const auto reaction = !draft && !chat.reactionEmoji.isEmpty();
	if (draft) {
		sender = u"Draft: "_q;
		preview = Ui::Whatagram::WhatsAppPlain(chat.draft).simplified();
	} else if (reaction) {
		if (chat.kind == 1 && !chat.reactionSender.isEmpty()) {
			sender = chat.reactionSender.section(' ', 0, 0) + u": "_q;
		}
	} else if (chat.lastFromMe
		&& chat.lastKind >= 0
		&& Bridge::Kind(chat.lastKind) != Bridge::Kind::Call
		&& Bridge::Kind(chat.lastKind) != Bridge::Kind::Notice) {
		// In every chat, not only groups: without it a 1:1 preview reads
		// the same whoever wrote last (the send-state ticks are too subtle).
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
	// A photo, video or file shows as a small mark before its caption (or
	// file name), not as the word; without one the word follows the mark.
	const auto lastKind = Bridge::Kind(chat.lastKind);
	if (!draft && !reaction && HasMediaGlyph(lastKind)) {
		const auto size = st::dialogsDateFont->ascent * 0.92;
		const auto width = size * 1.2;
		if (textRight - x > width + 6) {
			const auto color = (active ? st::dialogsTextFgActive : st::dialogsTextFgService)->c;
			PaintMediaGlyph(p, lastKind, QRectF(x, baseline - size + 1, width, size), color);
			x += int(std::ceil(width)) + 5;
			p.setFont(st::dialogsDateFont);
		}
		auto caption = Ui::Whatagram::WhatsAppPlain(chat.lastText);
		caption.replace(QChar('\n'), QChar(' '));
		preview = caption.trimmed().isEmpty() ? label : caption;
	}
	p.setPen(active
		? st::dialogsTextFgActive
		: (!draft && !reaction && !label.isEmpty() && chat.lastText.isEmpty())
		? st::dialogsTextFgService
		: over ? st::dialogsTextFgOver : st::dialogsTextFg);
	Ui::Whatagram::PaintTextLine(
		p,
		x,
		baseline,
		st::dialogsDateFont,
		st::dialogsDateFont->elided(preview, std::max(textRight - x, 0)));
}

} // namespace Dialogs
