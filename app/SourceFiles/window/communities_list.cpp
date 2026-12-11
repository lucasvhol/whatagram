// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_list.h"

#include "dialogs/dialogs_list.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "window/feedback.h"
#include "window/communities_data.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSet>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kFoldDuration = crl::time(200);
constexpr auto kGroupIndent = 18;
constexpr auto kGroupPhoto = 38;
constexpr auto kChats = 5000;

[[nodiscard]] int CommunityHeight() {
	return st::dialogsRowHeight;
}

[[nodiscard]] int GroupHeight() {
	return st::forwardRowHeight + 8;
}

[[nodiscard]] int CreateHeight() {
	return st::forwardRowHeight;
}

// A chevron that points right when shut and down when open.
void PaintChevron(QPainter &p, QPointF center, double open) {
	auto hq = PainterHighQualityEnabler(p);
	p.save();
	p.translate(center);
	p.rotate(90. * open);
	auto pen = QPen(st::windowSubTextFg->c, 1.6);
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawPolyline(QPolygonF({ QPointF(-2.5, -5.), QPointF(2.5, 0.), QPointF(-2.5, 5.) }));
	p.restore();
}

} // namespace

CommunitiesList::CommunitiesList(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_core->chatsChanged() | rpl::on_next([=] {
		if (isVisible()) {
			refresh();
		}
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		if (isVisible()) {
			update();
		}
	}, lifetime());
	shownValue() | rpl::filter([](bool shown) { return shown; }) | rpl::on_next([=] {
		// SY S7: list again when stale (and retry a failure) as it opens.
		_core->refreshCommunities();
		refresh();
	}, lifetime());
}

rpl::producer<QString> CommunitiesList::opens() const {
	return _opens.events();
}

rpl::producer<> CommunitiesList::createRequests() const {
	return _createRequests.events();
}

rpl::producer<std::pair<QString, QString>> CommunitiesList::groupRequests() const {
	return _groupRequests.events();
}

rpl::producer<> CommunitiesList::closeRequests() const {
	return _closeRequests.events();
}

rpl::producer<QString> CommunitiesList::overviewRequests() const {
	return _overviewRequests.events();
}

CommunitiesList::Part CommunitiesList::partAt(int index, QPoint point) const {
	const auto &row = _rows[index];
	if (actionRect(index).contains(point)) {
		return Part::Action;
	} else if (row.type == Type::Community && point.x() >= width() - st::dialogsPadding.right() - 20) {
		return Part::Chevron;
	}
	return Part::Row;
}

void CommunitiesList::keyPressEvent(QKeyEvent *e) {
	// ZF11: Up/Down through the rows, Enter opens.
	const auto step = (e->key() == Qt::Key_Down) ? 1 : (e->key() == Qt::Key_Up) ? -1 : 0;
	if (step) {
		auto next = _selected;
		do {
			next += step;
		} while (next >= 0 && next < int(_rows.size()) && _rows[next].height <= 0);
		if (next >= 0 && next < int(_rows.size())) {
			_selected = next;
			update();
		}
	} else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && _selected >= 0 && _selected < int(_rows.size())) {
		activate(_selected, Part::Row);
	} else if ((e->key() == Qt::Key_Left || e->key() == Qt::Key_Right) && _selected >= 0
		&& _rows[_selected].type == Type::Community) {
		toggleCommunity(_rows[_selected].community);
	} else if (e->key() == Qt::Key_Escape) {
		_closeRequests.fire({});
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void CommunitiesList::setMinHeight(int height) {
	if (_minHeight != height) {
		_minHeight = height;
		resizeToWidth(width());
	}
}

void CommunitiesList::setActive(const QString &chat) {
	if (_active != chat) {
		_active = chat;
		update();
	}
}

void CommunitiesList::refresh() {
	using namespace Communities;
	auto chats = std::map<QString, Bridge::Chat>();
	for (auto &chat : _core->chats(false, 0, kChats)) {
		chats.emplace(chat.id, std::move(chat));
	}
	const auto all = Load(_core);
	const auto status = _core->communitiesStatus();
	if (!all.empty() || status != 0) {
		_retrying = false;
	}
	_state = Ui::Whatagram::CommunitiesViewState(status, !all.empty(), _retrying);
	auto rows = std::vector<Row>();
	for (const auto &community : all) {
		// ZF11 (ZapFast community_meta): "Community · N groups · M members".
		rows.push_back({
			.type = Type::Community,
			.community = community.id,
			.title = CommunityTitle(community.name),
			.status = community.groups.empty()
				? Ui::Whatagram::CommunityNoGroupsText(community.subgroupsKnown)
				: CommunityMeta(int(community.groups.size()), community.members),
		});
		const auto split = SplitGroups(community);
		const auto groupRow = [&](const Group &group) {
			auto row = Row{
				.type = Type::Group,
				.community = community.id,
				.group = group.id,
				.title = group.title,
				.joined = group.joined,
			};
			if (const auto i = chats.find(group.id); i != end(chats) && group.joined) {
				row.status = Dialogs::LastMessagePreview(i->second);
				row.unread = int(i->second.unread);
				row.muted = i->second.muted;
			}
			if (row.status.isEmpty()) {
				row.status = !group.joined
					? u"Not joined"_q
					: (group.members > 0)
					? MembersCount(group.members)
					: QString();
			}
			return row;
		};
		// Announcements first, then the groups we are in.
		if (split.announcements) {
			rows.push_back(groupRow(*split.announcements));
		}
		for (const auto &group : split.joined) {
			rows.push_back(groupRow(group));
		}
		// The rest fold into one row that opens the overview.
		if (const auto count = int(split.joinable.size()); count > 0) {
			rows.push_back({
				.type = Type::Joinable,
				.community = community.id,
				.title = (count == 1) ? u"1 group you can join"_q : u"%1 groups you can join"_q.arg(count),
				.status = u"Open the community to join"_q,
				.joined = true,
			});
		}
	}
	rows.push_back({ .type = Type::Create, .title = u"New community"_q });
	const auto key = [](const Row &row) { return std::tuple(int(row.type), row.community, row.group); };
	if (!ranges::equal(rows, _rows, std::equal_to<>(), key, key)) {
		_hover.reset();
		_ripple.reset();
		_pressed = -1;
		_selected = -1;
	}
	_rows = std::move(rows);
	resizeToWidth(width());
	update();
}

double CommunitiesList::openness(const QString &community) const {
	const auto shut = _collapsed.contains(community);
	const auto i = _folding.find(community);
	return (i != end(_folding))
		? i->second.value(shut ? 0. : 1.)
		: (shut ? 0. : 1.);
}

void CommunitiesList::layoutRows() {
	auto y = 0;
	for (auto &row : _rows) {
		row.top = y;
		switch (row.type) {
		case Type::Community:
			row.height = CommunityHeight();
			break;
		case Type::Group:
		case Type::Joinable:
			row.height = qRound(GroupHeight() * openness(row.community));
			break;
		case Type::Create:
			row.height = CreateHeight();
			break;
		}
		y += row.height;
	}
}

int CommunitiesList::resizeGetHeight(int newWidth) {
	layoutRows();
	const auto content = _rows.empty() ? 0 : (_rows.back().top + _rows.back().height);
	// With no communities, room for the explanation above "New community".
	const auto empty = (_rows.size() <= 1) ? 3 * st::dialogsRowHeight : 0;
	if (empty) {
		for (auto &row : _rows) {
			row.top += empty;
		}
	}
	return std::max(content + empty, _minHeight);
}

void CommunitiesList::toggleCommunity(const QString &community) {
	const auto shut = !_collapsed.contains(community);
	const auto from = openness(community);
	if (shut) {
		_collapsed.insert(community);
	} else {
		_collapsed.remove(community);
	}
	_folding[community].start([=] {
		resizeToWidth(width());
		update();
	}, from, shut ? 0. : 1., kFoldDuration, anim::easeOutCirc);
	resizeToWidth(width());
	update();
}

QRect CommunitiesList::actionRect(int index) const {
	const auto &row = _rows[index];
	const auto right = width() - st::dialogsPadding.right();
	if (row.type == Type::Community) {
		// "+" before the chevron: a new group in this community (GRP-02).
		const auto size = 28;
		return QRect(right - 20 - size, row.top + (row.height - size) / 2, size, size);
	} else if (row.type == Type::Group && !row.joined) {
		const auto w = st::semiboldFont->width(u"Join"_q) + 24;
		const auto h = st::semiboldFont->height + 10;
		return QRect(right - w, row.top + (GroupHeight() - h) / 2, w, h);
	}
	return QRect();
}

int CommunitiesList::rowAt(QPoint point) const {
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto &row = _rows[i];
		if (row.height > 0 && point.y() >= row.top && point.y() < row.top + row.height) {
			return i;
		}
	}
	return -1;
}

void CommunitiesList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	if (emptyList()) {
		const auto failed = (_state == Ui::Whatagram::CommunitiesState::Failed);
		p.setFont(st::normalFont);
		p.setPen(failed ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			QRect(st::dialogsPadding.left(), 0, width() - st::dialogsPadding.left() - st::dialogsPadding.right(), 3 * st::dialogsRowHeight),
			Qt::AlignCenter | Qt::TextWordWrap,
			Ui::Whatagram::CommunitiesEmptyText(_state));
	}
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto &row = _rows[i];
		if (row.height <= 0 || row.top >= clip.bottom() + 1 || row.top + row.height <= clip.top()) {
			continue;
		}
		const auto hover = _hover.value(i);
		p.save();
		p.setClipRect(QRect(0, row.top, width(), row.height), Qt::IntersectClip);
		switch (row.type) {
		case Type::Community: paintCommunity(p, row, std::max(hover, (i == _selected) ? 1. : 0.), openness(row.community)); break;
		case Type::Group:
		case Type::Joinable: paintGroup(p, row, std::max(hover, (i == _selected) ? 1. : 0.), openness(row.community)); break;
		case Type::Create: paintCreate(p, row, hover); break;
		}
		_ripple.paint(p, i, 0, row.top, width());
		p.restore();
	}
}

void CommunitiesList::paintCommunity(QPainter &p, const Row &row, double hover, double open) {
	const auto w = width();
	// The community whose overview is open shows as the active row.
	p.fillRect(0, row.top, w, row.height, (row.community == _active)
		? st::dialogsBgOver->c
		: anim::color(st::dialogsBg, st::dialogsBgOver, hover));
	const auto &padding = st::dialogsPadding;
	const auto size = st::dialogsPhotoSize;
	const auto photoTop = row.top + (row.height - size) / 2;
	// tdesktop's forum: the community's photo has rounded corners.
	Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), photoTop, size, row.community, row.title);
	const auto left = st::dialogsNameLeft;
	const auto action = actionRect(int(&row - _rows.data()));
	const auto available = std::max(action.x() - 8 - left, 1);
	p.setFont(st::dialogsNameFont);
	p.setPen(st::dialogsNameFg);
	p.drawText(left, row.top + st::dialogsNameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(row.title, available));
	p.setFont(st::dialogsDateFont);
	p.setPen(st::dialogsTextFg);
	p.drawText(left, row.top + st::dialogsTextTop + st::dialogsDateFont->ascent,
		st::dialogsDateFont->elided(row.status, available));
	{
		// "+": a new group.
		auto hq = PainterHighQualityEnabler(p);
		auto pen = QPen(st::windowActiveTextFg->c, 1.8);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto c = QRectF(action).center();
		p.drawLine(QPointF(c.x() - 6., c.y()), QPointF(c.x() + 6., c.y()));
		p.drawLine(QPointF(c.x(), c.y() - 6.), QPointF(c.x(), c.y() + 6.));
	}
	PaintChevron(p, QPointF(w - padding.right() - 8., row.top + row.height / 2.), open);
}

void CommunitiesList::paintGroup(QPainter &p, const Row &row, double hover, double open) {
	const auto w = width();
	const auto active = !row.group.isEmpty() && (row.group == _active);
	const auto bg = active
		? st::dialogsBgActive->c
		: anim::color(st::dialogsBg, st::dialogsBgOver, hover);
	p.fillRect(0, row.top, w, row.height, bg);
	// Groups slide down from under their community as it opens.
	const auto shift = qRound((1. - open) * -GroupHeight() / 2.);
	p.setOpacity(open);
	const auto top = row.top + shift;
	const auto h = GroupHeight();
	const auto &padding = st::dialogsPadding;
	const auto photoLeft = padding.left() + kGroupIndent;
	Ui::Whatagram::PaintInitialsUserpic(p, photoLeft, top + (h - kGroupPhoto) / 2, kGroupPhoto, row.group, row.title);
	const auto left = photoLeft + kGroupPhoto + 12;
	auto right = w - padding.right();
	if (!row.joined) {
		const auto action = actionRect(int(&row - _rows.data())).translated(0, shift);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(active ? st::dialogsUnreadBgActive : st::windowBgActive);
		p.drawRoundedRect(action, action.height() / 2., action.height() / 2.);
		p.setFont(st::semiboldFont);
		p.setPen(active ? st::dialogsUnreadFgActive : st::windowFgActive);
		p.drawText(action, Qt::AlignCenter, u"Join"_q);
		right = action.x() - 8;
	} else if (row.unread > 0) {
		const auto text = QString::number(row.unread);
		const auto font = st::dialogsUnreadFont;
		const auto bh = st::dialogsUnreadHeight;
		const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, bh);
		const auto rect = QRect(right - bw, top + (h - bh) / 2, bw, bh);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(active
			? st::dialogsUnreadBgActive
			: row.muted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
		p.drawRoundedRect(rect, bh / 2., bh / 2.);
		p.setFont(font);
		p.setPen(active ? st::dialogsUnreadFgActive : st::dialogsUnreadFg);
		p.drawText(rect, Qt::AlignCenter, text);
		right = rect.x() - 8;
	}
	const auto available = std::max(right - left, 1);
	const auto twoLines = !row.status.isEmpty();
	const auto nameTop = twoLines
		? top + h / 2 - st::semiboldFont->height + 1
		: top + (h - st::semiboldFont->height) / 2;
	p.setFont(st::semiboldFont);
	p.setPen(active ? st::dialogsNameFgActive : st::dialogsNameFg);
	p.drawText(left, nameTop + st::semiboldFont->ascent, st::semiboldFont->elided(row.title, available));
	if (twoLines) {
		p.setFont(st::normalFont);
		p.setPen(active ? st::dialogsTextFgActive : st::dialogsTextFg);
		p.drawText(left, top + h / 2 + 2 + st::normalFont->ascent, st::normalFont->elided(row.status, available));
	}
	p.setOpacity(1.);
}

void CommunitiesList::paintCreate(QPainter &p, const Row &row, double hover) {
	p.fillRect(0, row.top, width(), row.height, anim::color(st::dialogsBg, st::dialogsBgOver, hover));
	if (row.top > 0) {
		p.fillRect(0, row.top, width(), st::lineWidth, st::shadowFg);
	}
	const auto &padding = st::dialogsPadding;
	{
		auto hq = PainterHighQualityEnabler(p);
		auto pen = QPen(st::windowActiveTextFg->c, 1.8);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto c = QPointF(padding.left() + st::dialogsPhotoSize / 2., row.top + row.height / 2.);
		p.drawLine(QPointF(c.x() - 7., c.y()), QPointF(c.x() + 7., c.y()));
		p.drawLine(QPointF(c.x(), c.y() - 7.), QPointF(c.x(), c.y() + 7.));
	}
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	const auto left = st::dialogsNameLeft;
	p.drawText(
		QRect(left, row.top, width() - left - padding.right(), row.height),
		Qt::AlignVCenter | Qt::AlignLeft,
		row.title);
}

bool CommunitiesList::emptyList() const {
	return _rows.size() <= 1;
}

void CommunitiesList::retry() {
	_retrying = true;
	_state = Ui::Whatagram::CommunitiesState::Loading;
	_core->refreshCommunities();
	update();
}

void CommunitiesList::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (over < 0 && emptyList() && _state == Ui::Whatagram::CommunitiesState::Failed
		&& e->pos().y() < 3 * st::dialogsRowHeight) {
		setCursor(style::cur_pointer);
		return;
	}
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
	}
	setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
}

void CommunitiesList::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void CommunitiesList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto index = rowAt(e->pos());
	if (index < 0) {
		if (emptyList() && _state == Ui::Whatagram::CommunitiesState::Failed
			&& e->pos().y() < 3 * st::dialogsRowHeight) {
			retry();
		}
		return;
	}
	_pressed = index;
	_pressedPart = partAt(index, e->pos());
	const auto &row = _rows[index];
	_ripple.start(
		index,
		QSize(width(), row.height),
		e->pos() - QPoint(0, row.top),
		[=] { update(); });
}

void CommunitiesList::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() != Qt::LeftButton || pressed < 0 || pressed != rowAt(e->pos())) {
		return;
	}
	const auto part = partAt(pressed, e->pos());
	if (part == _pressedPart) {
		activate(pressed, part);
	}
}

void CommunitiesList::activate(int index, Part part) {
	const auto row = _rows[index];
	switch (row.type) {
	case Type::Community:
		if (part == Part::Action) {
			_groupRequests.fire({ row.community, row.title });
		} else if (part == Part::Chevron) {
			toggleCommunity(row.community);
		} else {
			// ZF11: the community itself opens its overview.
			_overviewRequests.fire_copy(row.community);
		}
		break;
	case Type::Joinable:
		_overviewRequests.fire_copy(row.community);
		break;
	case Type::Group:
		if (row.joined) {
			_opens.fire_copy(row.group);
		} else if (part == Part::Action) {
			_core->joinCommunityGroup(row.community, row.group);
			ShowFeedbackToast(window(), u"Joining “%1”…"_q.arg(row.title));
		} else {
			// Only the Join button joins; the row shows the community,
			// where the group can be previewed first.
			_overviewRequests.fire_copy(row.community);
		}
		break;
	case Type::Create:
		_createRequests.fire({});
		break;
	}
}

} // namespace Window
