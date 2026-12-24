// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_list.h"

#include "dialogs/dialogs_list.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/effects/radial_animation.h"
#include "ui/widgets/buttons.h"
#include "window/communities_data.h"
#include "window/community_joins.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtGui/QtEvents>

namespace Window {
namespace {

using namespace Communities;

constexpr auto kChats = 5000;

[[nodiscard]] QString Tr(const char *text) {
	return QCoreApplication::translate("Whatagram", text);
}

// "Ann: " before a group's last message, as the chat list shows it.
[[nodiscard]] QString SenderPrefix(const Bridge::Chat &chat) {
	if (chat.lastKind < 0) {
		return QString();
	} else if (!chat.reactionEmoji.isEmpty()) {
		return chat.reactionSender.isEmpty()
			? QString()
			: (chat.reactionSender.section(' ', 0, 0) + u": "_q);
	} else if (chat.lastFromMe) {
		return Tr("You") + u": "_q;
	} else if (!chat.lastSender.isEmpty()) {
		return chat.lastSender.section(' ', 0, 0) + u": "_q;
	}
	return QString();
}

} // namespace

int PaintCommunityUnread(QPainter &p, int right, int centerY, int count, bool muted, bool active) {
	if (count <= 0) {
		return right;
	}
	const auto text = QString::number(count);
	const auto font = st::dialogsUnreadFont;
	const auto h = st::dialogsUnreadHeight;
	const auto w = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, h);
	const auto rect = QRect(right - w, centerY - h / 2, w, h);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(active
		? st::dialogsUnreadBgActive
		: muted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
	p.drawRoundedRect(rect, h / 2., h / 2.);
	p.setFont(font);
	p.setPen(active ? st::dialogsUnreadFgActive : st::dialogsUnreadFg);
	p.drawText(rect, Qt::AlignCenter, text);
	return rect.x();
}

CommunitiesList::CommunitiesList(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	std::shared_ptr<CommunityJoins> joins)
: RpWidget(parent)
, _core(core)
, _joins(std::move(joins)) {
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
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"communities"_q) {
			// tdesktop's "updating…" under the title while a refresh runs.
			setRefreshing(status.active);
		}
	}, lifetime());
	_joins->changes() | rpl::on_next([=] {
		refreshJoinStates();
	}, lifetime());
	shownValue() | rpl::filter([](bool shown) { return shown; }) | rpl::on_next([=] {
		// SY S7: list again when stale (and retry a failure) as it opens.
		_core->refreshCommunities();
		refresh();
	}, lifetime());
}

CommunitiesList::~CommunitiesList() = default;

rpl::producer<QString> CommunitiesList::opens() const {
	return _opens.events();
}

rpl::producer<> CommunitiesList::createRequests() const {
	return _createRequests.events();
}

rpl::producer<> CommunitiesList::closeRequests() const {
	return _closeRequests.events();
}

rpl::producer<QString> CommunitiesList::overviewRequests() const {
	return _overviewRequests.events();
}

rpl::producer<std::pair<QString, QString>> CommunitiesList::previewRequests() const {
	return _previewRequests.events();
}

rpl::producer<std::pair<int, int>> CommunitiesList::scrollRequests() const {
	return _scrollRequests.events();
}

rpl::producer<> CommunitiesList::headerChanges() const {
	return _headerChanges.events();
}

QString CommunitiesList::headerTitle() const {
	return _community.isEmpty() ? Tr("Communities") : _communityTitle;
}

QString CommunitiesList::headerStatus() const {
	return StateView(_state, _refreshing).headerStatus;
}

void CommunitiesList::setRefreshing(bool refreshing) {
	if (_refreshing != refreshing) {
		_refreshing = refreshing;
		_headerChanges.fire({});
	}
}

void CommunitiesList::showCommunity(const QString &community) {
	if (community == _community) {
		return;
	}
	if (_community.isEmpty()) {
		// Where to come back to (tdesktop keeps the list's place).
		_rootScroll = std::max(visibleRegion().boundingRect().top(), 0);
		_rootSelected = (_selected >= 0 && _selected < int(_rows.size()))
			? _rows[_selected].community
			: QString();
	}
	_community = community;
	refresh();
	if (_community.isEmpty()) {
		return; // it went away: refresh() fell back to the list
	}
	_scrollRequests.fire({ 0, -1 });
	_overviewRequests.fire_copy(_community);
}

bool CommunitiesList::back() {
	if (_community.isEmpty()) {
		return false;
	}
	_community.clear();
	refresh();
	for (auto i = 0; i != int(_rows.size()); ++i) {
		if (!_rootSelected.isEmpty() && _rows[i].community == _rootSelected) {
			_selected = i;
		}
	}
	_scrollRequests.fire({ _rootScroll, -1 });
	_overviewRequests.fire(QString());
	update();
	return true;
}

void CommunitiesList::keyPressEvent(QKeyEvent *e) {
	// Up/Down through the rows, Enter opens, Esc (or Left) goes back.
	const auto step = (e->key() == Qt::Key_Down) ? 1 : (e->key() == Qt::Key_Up) ? -1 : 0;
	if (step) {
		auto next = _selected;
		do {
			next += step;
		} while (next >= 0 && next < int(_rows.size()) && !selectable(next));
		if (next >= 0 && next < int(_rows.size())) {
			select(next);
		}
	} else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Right)
		&& _selected >= 0 && _selected < int(_rows.size())) {
		if (e->key() != Qt::Key_Right || _rows[_selected].kind == RowKind::Community) {
			activate(_selected, Part::Row);
		}
	} else if (e->key() == Qt::Key_Escape || (e->key() == Qt::Key_Left && !_community.isEmpty())) {
		if (!back() && e->key() == Qt::Key_Escape) {
			_closeRequests.fire({});
		}
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void CommunitiesList::select(int index) {
	_selected = index;
	if (index >= 0 && index < int(_rows.size())) {
		const auto &row = _rows[index];
		_scrollRequests.fire({ row.top, row.top + row.height });
	}
	update();
}

bool CommunitiesList::selectable(int index) const {
	return _rows[index].height > 0 && _rows[index].kind != RowKind::Section;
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
	// One read of the chats (both lists: the switcher's visibility rule)
	// and one of the communities, on events only, never in paint.
	auto chats = std::map<QString, Bridge::Chat>();
	auto visible = std::map<QString, int>();
	for (const auto archived : { false, true }) {
		for (auto &chat : _core->chats(archived, 0, kChats)) {
			visible.emplace(chat.id, int(chat.unread));
			chats.emplace(chat.id, std::move(chat));
		}
	}
	const auto all = Load(_core);
	_joins->update(all);
	const auto status = _core->communitiesStatus();
	if (!all.empty() || status != 0) {
		_retrying = false;
	}
	_state = Ui::Whatagram::CommunitiesViewState(status, !all.empty(), _retrying);
	const auto drilled = _community.isEmpty() ? nullptr : Find(all, _community);
	if (!_community.isEmpty() && !drilled) {
		// The community went away while open: back to the list.
		_community.clear();
		_overviewRequests.fire(QString());
		_scrollRequests.fire({ 0, -1 });
	}
	const auto fill = [&](Row &row) {
		if (const auto i = chats.find(row.group); i != end(chats)) {
			row.sender = SenderPrefix(i->second);
			row.status = Dialogs::LastMessagePreview(i->second);
			row.date = (i->second.lastTs > 0) ? Ui::Whatagram::DialogDate(i->second.lastTs) : QString();
			row.unread = int(i->second.unread);
			row.muted = i->second.muted;
		}
		if (row.status.isEmpty()) {
			row.sender.clear();
			row.status = (row.members > 0) ? MembersCount(row.members) : QString();
		}
	};
	auto rows = std::vector<Row>();
	if (drilled) {
		_communityTitle = CommunityTitle(drilled->name);
		for (const auto &entry : DrillRows(*drilled, visible)) {
			auto row = Row{
				.kind = entry.kind,
				.community = drilled->id,
				.group = entry.id,
				.title = entry.title,
				.joined = (entry.kind == RowKind::Announcements || entry.kind == RowKind::Group),
				.members = entry.members,
			};
			if (row.joined) {
				fill(row);
			} else if (row.kind == RowKind::Joinable) {
				row.status = (row.members > 0) ? MembersCount(row.members) : QString();
			}
			rows.push_back(std::move(row));
		}
	} else {
		for (const auto &community : all) {
			// A forum row: the groups on the topics line, the latest
			// message under it, the unread of every group summed.
			auto row = Row{
				.kind = RowKind::Community,
				.community = community.id,
				.title = CommunityTitle(community.name),
				.topics = Topics(community, visible),
				.muted = true,
			};
			auto latest = int64_t(0);
			auto any = false;
			for (const auto &entry : SwitcherEntries(community, visible)) {
				const auto i = chats.find(entry.id);
				if (i == end(chats)) {
					continue;
				}
				const auto &chat = i->second;
				row.unread += int(chat.unread);
				if (chat.unread > 0 && !chat.muted) {
					row.muted = false;
				}
				if (!any || chat.lastTs > latest) {
					any = true;
					latest = chat.lastTs;
					row.sender = SenderPrefix(chat);
					row.status = Dialogs::LastMessagePreview(chat);
				}
			}
			row.date = (latest > 0) ? Ui::Whatagram::DialogDate(latest) : QString();
			if (row.status.isEmpty()) {
				row.sender.clear();
				row.status = community.groups.empty()
					? Ui::Whatagram::CommunityNoGroupsText(community.subgroupsKnown)
					: GroupsCount(int(community.groups.size()));
			}
			rows.push_back(std::move(row));
		}
		if (_state != Ui::Whatagram::CommunitiesState::Empty) {
			rows.push_back({ .kind = RowKind::Create, .title = Tr("New community") });
		}
	}
	const auto key = [](const Row &row) { return std::tuple(int(row.kind), row.community, row.group); };
	if (!ranges::equal(rows, _rows, std::equal_to<>(), key, key)) {
		_hover.reset();
		_ripple.reset();
		_pressed = -1;
		_selected = -1;
	}
	_rows = std::move(rows);
	// The spinner runs only while it shows.
	const auto loading = emptyList() && (_state == Ui::Whatagram::CommunitiesState::Loading);
	if (loading && !_loading) {
		_loading = std::make_unique<Ui::InfiniteRadialAnimation>([=] { update(); }, st::communityListSpinner);
		_loading->start();
	} else if (!loading) {
		_loading = nullptr;
	}
	refreshJoinStates();
	resizeToWidth(width());
	layoutJoinButtons(); // the rows have their new places now
	_headerChanges.fire({});
	update();
}

void CommunitiesList::refreshJoinStates() {
	// A Join button per group we can join while nothing is running for it;
	// a spinner while it joins; the result as the row's status line.
	auto buttons = std::map<QString, std::unique_ptr<Ui::RoundButton>>();
	auto joining = std::map<QString, std::unique_ptr<Ui::InfiniteRadialAnimation>>();
	for (const auto &row : _rows) {
		if (row.kind != RowKind::Joinable) {
			continue;
		}
		const auto state = _joins->state(row.group);
		if (state == JoinState::None || state == JoinState::Failed) {
			const auto label = _joins->approval(row.group) ? Tr("Request") : Tr("Join");
			auto i = _joinButtons.find(row.group);
			auto button = (i != end(_joinButtons)) ? std::move(i->second) : nullptr;
			if (!button || button->property("label").toString() != label) {
				button = std::make_unique<Ui::RoundButton>(this, rpl::single(label), st::communityJoinButton);
				button->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
				button->setProperty("label", label);
				const auto community = row.community;
				const auto group = row.group;
				button->setClickedCallback([=] {
					// The click contract: only this button joins.
					if (ActionFor(RowKind::Joinable, Part::JoinButton, false) == Action::Join) {
						_joins->join(community, group);
					}
				});
				button->show();
			}
			buttons.emplace(row.group, std::move(button));
		} else if (state == JoinState::Joining) {
			auto i = _joining.find(row.group);
			auto spinner = (i != end(_joining)) ? std::move(i->second) : nullptr;
			if (!spinner) {
				spinner = std::make_unique<Ui::InfiniteRadialAnimation>([=] { update(); }, st::communityJoinSpinner);
				spinner->start();
			}
			joining.emplace(row.group, std::move(spinner));
		}
	}
	_joinButtons = std::move(buttons);
	_joining = std::move(joining);
	layoutJoinButtons();
	update();
}

int CommunitiesList::rowHeight(RowKind kind) const {
	switch (kind) {
	case RowKind::Community: return st::communityForumRowHeight;
	case RowKind::Announcements: return st::communityTopicRowHeight;
	case RowKind::Group:
	case RowKind::Joinable: return st::dialogsRowHeight;
	case RowKind::Section: return st::communitySectionHeight;
	case RowKind::Create: return st::communityTopicRowHeight;
	}
	return st::dialogsRowHeight;
}

void CommunitiesList::layoutRows() {
	// With no rows, room for the state (spinner, text) above the rest.
	auto y = emptyList() ? 3 * st::dialogsRowHeight : 0;
	for (auto &row : _rows) {
		row.top = y;
		row.height = rowHeight(row.kind);
		y += row.height;
	}
}

QRect CommunitiesList::joinArea(const Row &row) const {
	const auto right = width() - st::dialogsPadding.right();
	if (const auto i = _joinButtons.find(row.group); i != end(_joinButtons)) {
		const auto &button = i->second;
		return QRect(right - button->width(), row.top + (row.height - button->height()) / 2, button->width(), button->height());
	} else if (_joining.contains(row.group)) {
		const auto size = st::communityJoinSpinner.size;
		return QRect(right - size.width() - 8, row.top + (row.height - size.height()) / 2, size.width(), size.height());
	}
	return QRect();
}

void CommunitiesList::layoutJoinButtons() {
	for (const auto &row : _rows) {
		if (const auto i = _joinButtons.find(row.group); i != end(_joinButtons)) {
			const auto area = joinArea(row);
			i->second->moveToLeft(area.x(), area.y());
		}
	}
}

int CommunitiesList::resizeGetHeight(int newWidth) {
	layoutRows();
	const auto content = _rows.empty()
		? (emptyList() ? 3 * st::dialogsRowHeight : 0)
		: (_rows.back().top + _rows.back().height);
	return std::max(content, _minHeight);
}

void CommunitiesList::resizeEvent(QResizeEvent *e) {
	// The buttons follow the new width (resizeGetHeight runs before it).
	layoutJoinButtons();
	RpWidget::resizeEvent(e);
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

bool CommunitiesList::emptyList() const {
	// At the top level the list is "empty" with no community (the create
	// row aside); a drilled community with no row shows its note instead.
	if (!_community.isEmpty()) {
		return _rows.empty();
	}
	for (const auto &row : _rows) {
		if (row.kind == RowKind::Community) {
			return false;
		}
	}
	return true;
}

QRect CommunitiesList::stateLinkRect() const {
	const auto view = StateView(_state, _refreshing);
	if (!_community.isEmpty() || view.link.isEmpty()) {
		return QRect();
	}
	const auto area = 3 * st::dialogsRowHeight;
	const auto w = st::normalFont->width(view.link);
	const auto top = area / 2 + 4;
	return QRect((width() - w) / 2, top, w, st::normalFont->height);
}

void CommunitiesList::paintState(QPainter &p) {
	const auto area = 3 * st::dialogsRowHeight;
	if (!_community.isEmpty()) {
		// A community with no group we can see.
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(0, 0, width(), area), Qt::AlignCenter, Ui::Whatagram::CommunityNoGroupsText(_state != Ui::Whatagram::CommunitiesState::Loading));
		return;
	}
	const auto view = StateView(_state, _refreshing);
	if (view.spinner && _loading) {
		// tdesktop's loading state: a spinner, no text.
		const auto size = st::communityListSpinner.size;
		_loading->draw(p, QPoint((width() - size.width()) / 2, (area - size.height()) / 2), width());
		return;
	}
	const auto padding = st::dialogsPadding;
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(padding.left(), 0, width() - padding.left() - padding.right(), area / 2 - 4 + st::normalFont->height / 2),
		Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap,
		view.label);
	if (const auto link = stateLinkRect(); !link.isEmpty()) {
		auto font = st::normalFont->f;
		font.setUnderline(_linkOver);
		p.setFont(font);
		p.setPen(st::windowActiveTextFg);
		p.drawText(link.x(), link.y() + st::normalFont->ascent, view.link);
	}
}

void CommunitiesList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	if (emptyList()) {
		paintState(p);
	}
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto &row = _rows[i];
		if (row.height <= 0 || row.top >= clip.bottom() + 1 || row.top + row.height <= clip.top()) {
			continue;
		}
		const auto selected = (i == _selected) || (_hover.value(i) > 0.5);
		p.save();
		p.setClipRect(QRect(0, row.top, width(), row.height), Qt::IntersectClip);
		switch (row.kind) {
		case RowKind::Community: paintForum(p, row, selected); break;
		case RowKind::Announcements:
		case RowKind::Group:
		case RowKind::Joinable: paintChat(p, row, selected); break;
		case RowKind::Section: paintSection(p, row); break;
		case RowKind::Create: paintCreate(p, row, selected); break;
		}
		if (row.kind != RowKind::Section) {
			_ripple.paint(p, i, 0, row.top, width());
		}
		p.restore();
	}
}

void CommunitiesList::paintForum(QPainter &p, const Row &row, bool selected) {
	const auto w = width();
	const auto active = (row.community == _active);
	p.fillRect(0, row.top, w, row.height, active
		? st::dialogsBgActive
		: selected ? st::dialogsBgOver : st::dialogsBg);
	const auto &padding = st::dialogsPadding;
	Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), row.top + padding.top(), st::dialogsPhotoSize, row.community, row.title);
	const auto left = st::dialogsNameLeft;
	const auto right = w - padding.right();
	// Name line: tdesktop's forum glyph, the name, the latest time.
	auto nameRight = right;
	if (!row.date.isEmpty()) {
		p.setFont(st::dialogsDateFont);
		p.setPen(active ? st::dialogsDateFgActive : selected ? st::dialogsDateFgOver : st::dialogsDateFg);
		const auto dateWidth = st::dialogsDateFont->width(row.date);
		p.drawText(right - dateWidth, row.top + st::dialogsNameTop + st::dialogsDateFont->ascent, row.date);
		nameRight -= dateWidth + st::dialogsDateSkip;
	}
	const auto &icon = active
		? st::dialogsForumIconActive
		: selected
		? st::dialogsForumIconOver
		: st::dialogsForumIcon;
	icon.paint(p, left, row.top + st::dialogsNameTop + st::dialogsChatIconTop, w);
	const auto nameLeft = left + icon.width() + st::dialogsChatIconSkip;
	p.setFont(st::dialogsNameFont);
	p.setPen(active ? st::dialogsNameFgActive : selected ? st::dialogsNameFgOver : st::dialogsNameFg);
	p.drawText(nameLeft, row.top + st::dialogsNameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(row.title, std::max(nameRight - nameLeft, 1)));
	// Topics line: the groups, unread ones bold (tdesktop's TopicsView).
	const auto parts = TopicsLine(
		row.topics,
		right - left,
		[](const QString &text) { return st::normalFont->width(text); },
		[](const QString &text) { return st::semiboldFont->width(text); },
		[](const QString &text, int width) { return st::normalFont->elided(text, width); },
		[](const QString &text, int width) { return st::semiboldFont->elided(text, width); });
	auto x = left;
	const auto topicsBaseline = row.top + st::communityForumTopicsTop + st::normalFont->ascent;
	for (const auto &part : parts) {
		const auto &font = part.unread ? st::semiboldFont : st::normalFont;
		p.setFont(font);
		p.setPen(active
			? (part.unread ? st::dialogsNameFgActive : st::dialogsTextFgActive)
			: (part.unread ? st::dialogsNameFg : st::dialogsTextFg));
		p.drawText(x, topicsBaseline, part.text);
		x += font->width(part.text);
	}
	// Message line: the latest group's sender and message, the summed badge.
	const auto textTop = row.top + st::communityForumTextTop;
	const auto textRight = std::min(
		PaintCommunityUnread(p, right, textTop + st::dialogsDateFont->height / 2, row.unread, row.muted, active),
		right) - ((row.unread > 0) ? st::dialogsUnreadPadding : 0);
	x = left;
	const auto baseline = textTop + st::dialogsDateFont->ascent;
	p.setFont(st::dialogsDateFont);
	if (!row.sender.isEmpty()) {
		p.setPen(active ? st::dialogsTextFgActive : st::dialogsTextFgService);
		const auto shown = st::dialogsDateFont->elided(row.sender, std::max(textRight - x, 1));
		p.drawText(x, baseline, shown);
		x += st::dialogsDateFont->width(shown);
	}
	p.setPen(active ? st::dialogsTextFgActive : st::dialogsTextFg);
	p.drawText(x, baseline, st::dialogsDateFont->elided(row.status, std::max(textRight - x, 0)));
}

void CommunitiesList::paintChat(QPainter &p, const Row &row, bool selected) {
	const auto w = width();
	const auto active = !row.group.isEmpty() && (row.group == _active);
	p.fillRect(0, row.top, w, row.height, active
		? st::dialogsBgActive
		: selected ? st::dialogsBgOver : st::dialogsBg);
	const auto &padding = st::dialogsPadding;
	const auto topic = (row.kind == RowKind::Announcements);
	if (topic) {
		// tdesktop's pinned topic: a small icon (the megaphone userpic).
		const auto size = st::communityTopicPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(p, st::communityTopicPhotoLeft, row.top + (row.height - size) / 2, size, row.group, row.title);
	} else {
		Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), row.top + padding.top(), st::dialogsPhotoSize, row.group, row.title);
	}
	const auto left = st::dialogsNameLeft;
	const auto right = w - padding.right();
	// Name and text lines: a topic row's are closer together.
	const auto nameTop = row.top + (topic ? (row.height / 2 - st::dialogsNameFont->height - 1) : st::dialogsNameTop);
	const auto textTop = row.top + (topic ? (row.height / 2 + 2) : st::dialogsTextTop);
	auto nameRight = right;
	auto textRight = right;
	if (row.kind == RowKind::Joinable) {
		if (const auto area = joinArea(row); !area.isEmpty()) {
			nameRight = textRight = area.x() - st::dialogsDateSkip;
			if (const auto i = _joining.find(row.group); i != end(_joining)) {
				i->second->draw(p, area.topLeft(), w);
			}
		}
	} else {
		if (!row.date.isEmpty()) {
			p.setFont(st::dialogsDateFont);
			p.setPen(active ? st::dialogsDateFgActive : selected ? st::dialogsDateFgOver : st::dialogsDateFg);
			const auto dateWidth = st::dialogsDateFont->width(row.date);
			p.drawText(right - dateWidth, nameTop + st::dialogsDateFont->ascent, row.date);
			nameRight -= dateWidth + st::dialogsDateSkip;
		}
		const auto badge = PaintCommunityUnread(p, right, textTop + st::dialogsDateFont->height / 2, row.unread, row.muted, active);
		if (badge < right) {
			textRight = badge - st::dialogsUnreadPadding;
		}
	}
	auto nameLeft = left;
	const auto &icon = topic
		? (active ? st::dialogsChannelIconActive : selected ? st::dialogsChannelIconOver : st::dialogsChannelIcon)
		: (active ? st::dialogsChatIconActive : selected ? st::dialogsChatIconOver : st::dialogsChatIcon);
	icon.paint(p, nameLeft, nameTop + st::dialogsChatIconTop, w);
	nameLeft += icon.width() + st::dialogsChatIconSkip;
	p.setFont(st::dialogsNameFont);
	p.setPen(active ? st::dialogsNameFgActive : selected ? st::dialogsNameFgOver : st::dialogsNameFg);
	p.drawText(nameLeft, nameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(row.title, std::max(nameRight - nameLeft, 1)));
	// Text line: the last message, or the join result in its place.
	auto status = row.status;
	auto attention = false;
	if (row.kind == RowKind::Joinable) {
		const auto state = _joins->state(row.group);
		if (state != JoinState::None) {
			status = _joins->text(row.group);
			attention = (state == JoinState::Failed);
		}
	}
	const auto baseline = textTop + st::dialogsDateFont->ascent;
	auto x = left;
	p.setFont(st::dialogsDateFont);
	if (!row.sender.isEmpty()) {
		p.setPen(active ? st::dialogsTextFgActive : st::dialogsTextFgService);
		const auto shown = st::dialogsDateFont->elided(row.sender, std::max(textRight - x, 1));
		p.drawText(x, baseline, shown);
		x += st::dialogsDateFont->width(shown);
	}
	p.setPen(active
		? st::dialogsTextFgActive
		: attention ? st::attentionButtonFg : st::dialogsTextFg);
	p.drawText(x, baseline, st::dialogsDateFont->elided(status, std::max(textRight - x, 0)));
}

void CommunitiesList::paintSection(QPainter &p, const Row &row) {
	// tdesktop's searchedBar: a strip with a quiet label.
	p.fillRect(0, row.top, width(), row.height, st::searchedBarBg);
	p.setFont(st::normalFont);
	p.setPen(st::windowFg); // searchedBarFg reads under 3:1 in some themes
	const auto position = st::communitySectionPosition;
	p.drawText(position.x(), row.top + position.y() + st::normalFont->ascent,
		st::normalFont->elided(row.title, std::max(width() - 2 * position.x(), 1)));
}

void CommunitiesList::paintCreate(QPainter &p, const Row &row, bool selected) {
	p.fillRect(0, row.top, width(), row.height, selected ? st::dialogsBgOver : st::dialogsBg);
	if (row.top > 0) {
		p.fillRect(0, row.top, width(), st::lineWidth, st::shadowFg);
	}
	// tdesktop's create row: the icon in the photo column, an active label.
	const auto &icon = st::communityCreateIcon;
	const auto &padding = st::dialogsPadding;
	icon.paint(
		p,
		padding.left() + (st::dialogsPhotoSize - icon.width()) / 2,
		row.top + (row.height - icon.height()) / 2,
		width());
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	const auto left = st::dialogsNameLeft;
	p.drawText(
		QRect(left, row.top, width() - left - padding.right(), row.height),
		Qt::AlignVCenter | Qt::AlignLeft,
		row.title);
}

void CommunitiesList::retry() {
	_retrying = true;
	_state = Ui::Whatagram::CommunitiesState::Loading;
	_core->refreshCommunities();
	refresh();
}

void CommunitiesList::mouseMoveEvent(QMouseEvent *e) {
	const auto linkOver = stateLinkRect().contains(e->pos()) && emptyList();
	if (_linkOver != linkOver) {
		_linkOver = linkOver;
		update(stateLinkRect());
	}
	const auto over = rowAt(e->pos());
	const auto key = (over >= 0 && _rows[over].kind != RowKind::Section)
		? std::optional{ over }
		: std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
	}
	setCursor((key || linkOver) ? style::cur_pointer : style::cur_default);
}

void CommunitiesList::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
	if (_linkOver) {
		_linkOver = false;
		update();
	}
}

void CommunitiesList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	setFocus();
	const auto index = rowAt(e->pos());
	if (index < 0 || _rows[index].kind == RowKind::Section) {
		if (emptyList() && stateLinkRect().contains(e->pos())) {
			if (_state == Ui::Whatagram::CommunitiesState::Failed) {
				retry();
			} else {
				_createRequests.fire({});
			}
		}
		return;
	}
	_pressed = index;
	_pressedPart = Part::Row;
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
	activate(pressed, Part::Row);
}

void CommunitiesList::activate(int index, Part part) {
	const auto row = _rows[index];
	switch (ActionFor(row.kind, part, row.joined)) {
	case Action::Overview:
		// tdesktop's forum: the community opens in place of the list.
		showCommunity(row.community);
		break;
	case Action::Open:
		_opens.fire_copy(row.group);
		break;
	case Action::Preview:
		// Never joins: the preview shows the group, its button joins.
		_previewRequests.fire({ row.community, row.group });
		break;
	case Action::Join:
		_joins->join(row.community, row.group);
		break;
	case Action::Create:
		_createRequests.fire({});
		break;
	case Action::None:
		break;
	}
}

} // namespace Window
