// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/community_overview.h"

#include "dialogs/dialogs_list.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/communities_state.h"
#include "ui/effects/radial_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/text/text_entity.h"
#include "window/communities_data.h"
#include "window/communities_layout.h"
#include "window/communities_list.h"
#include "window/community_joins.h"
#include "ui/qt_object_factory.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/style_layers.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

[[nodiscard]] QString Tr(const char *text) {
	return QCoreApplication::translate("Whatagram", text);
}

} // namespace

class CommunityOverview::Inner final : public Ui::RpWidget {
public:
	enum class Type {
		Divider,
		Header, // a counted subsection title with its icon
		Announcements, // action: open the Announcements group
		NewGroup, // action: a new group in this community
		Group,
		Joinable,
		Note, // "Loading groups…"
	};
	struct Row {
		Type type = Type::Group;
		QString id;
		QString title;
		QString sender;
		QString status;
		int unread = 0;
		int members = 0;
		bool muted = false;
		const style::icon *icon = nullptr;
		int top = 0;
		int height = 0;
	};

	Inner(QWidget *parent, not_null<CommunityOverview*> owner)
	: RpWidget(parent)
	, _owner(owner)
	, _description(this, st::communityDescriptionLabel) {
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
		_description->setSelectable(true);
		_description->hide();
	}

	void set(const QString &description, std::vector<Row> rows) {
		if (description.trimmed().isEmpty()) {
			_description->hide();
		} else {
			_description->setMarkedText(TextUtilities::ParseEntities(description, TextParseLinks));
			_description->show();
		}
		const auto key = [](const Row &row) { return std::pair(int(row.type), row.id); };
		if (!ranges::equal(rows, _rows, std::equal_to<>(), key, key)) {
			_selected = -1;
			_over = -1;
		}
		_rows = std::move(rows);
		refreshJoinStates();
		resizeToWidth(width());
		layoutButtons(); // the rows have their new places now
		update();
	}

	void refreshJoinStates() {
		using Communities::JoinState;
		const auto &joins = _owner->_joins;
		auto buttons = std::map<QString, std::unique_ptr<Ui::RoundButton>>();
		auto joining = std::map<QString, std::unique_ptr<Ui::InfiniteRadialAnimation>>();
		for (const auto &row : _rows) {
			if (row.type != Type::Joinable) {
				continue;
			}
			const auto state = joins->state(row.id);
			if (state == JoinState::None || state == JoinState::Failed) {
				const auto label = joins->approval(row.id) ? Tr("Request") : Tr("Join");
				auto i = _buttons.find(row.id);
				auto button = (i != end(_buttons)) ? std::move(i->second) : nullptr;
				if (!button || button->property("label").toString() != label) {
					button = std::make_unique<Ui::RoundButton>(this, rpl::single(label), st::communityJoinButton);
					button->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
					button->setProperty("label", label);
					const auto group = row.id;
					button->setClickedCallback([=] { join(group); });
					button->show();
				}
				buttons.emplace(row.id, std::move(button));
			} else if (state == JoinState::Joining) {
				auto i = _joining.find(row.id);
				auto spinner = (i != end(_joining)) ? std::move(i->second) : nullptr;
				if (!spinner) {
					spinner = std::make_unique<Ui::InfiniteRadialAnimation>([=] { update(); }, st::communityJoinSpinner);
					spinner->start();
				}
				joining.emplace(row.id, std::move(spinner));
			}
		}
		_buttons = std::move(buttons);
		_joining = std::move(joining);
		layoutButtons();
		update();
	}

	void previewGroup(const QString &group) {
		for (const auto &row : _rows) {
			if (row.type == Type::Joinable && row.id == group) {
				_owner->_previewRequests.fire_copy(group);
				return;
			}
		}
	}

protected:
	int resizeGetHeight(int newWidth) override {
		// tdesktop's Info cover: photo, name and counts.
		auto y = st::infoCoverHeight;
		_descriptionTop = -1;
		if (!_description->isHidden()) {
			// A divider, then the description block with its icon.
			y += st::infoDividerHeight + st::infoSectionPadding;
			_descriptionTop = y;
			const auto padding = st::infoLabeledPadding;
			_description->resizeToWidth(std::max(newWidth - padding.left() - padding.right(), 1));
			_description->moveToLeft(padding.left(), y + padding.top());
			y += padding.top() + _description->height() + st::infoLabelSkip
				+ st::infoLabelFont->height + padding.bottom() + st::infoSectionPadding;
		}
		for (auto &row : _rows) {
			row.top = y;
			row.height = [&] {
				switch (row.type) {
				case Type::Divider: return st::infoDividerHeight + 2 * st::infoSectionPadding;
				case Type::Header: return st::infoMembersHeader;
				case Type::Announcements:
				case Type::NewGroup: return st::infoActionHeight;
				case Type::Group:
				case Type::Joinable: return st::infoMemberHeight + 6;
				case Type::Note: return st::infoActionHeight;
				}
				return st::infoActionHeight;
			}();
			y += row.height;
		}
		return y + st::infoSectionPadding;
	}

	void resizeEvent(QResizeEvent *e) override {
		layoutButtons();
		RpWidget::resizeEvent(e);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::windowBg);
		paintCover(p);
		if (_descriptionTop >= 0) {
			p.fillRect(0, _descriptionTop - st::infoDividerHeight - st::infoSectionPadding, width(), st::infoDividerHeight, st::boxDividerBg);
			const auto padding = st::infoLabeledPadding;
			st::infoIconInformation.paint(p, st::infoIconLeft, _descriptionTop + st::infoIconTop, width());
			p.setFont(st::infoLabelFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(padding.left(), _description->y() + _description->height() + st::infoLabelSkip + st::infoLabelFont->ascent, Tr("Description"));
		}
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (row.top >= e->rect().bottom() + 1 || row.top + row.height <= e->rect().top()) {
				continue;
			}
			const auto selectable = isSelectable(row);
			if (selectable && (i == _over || i == _selected)) {
				p.fillRect(0, row.top, width(), row.height, st::windowBgOver);
			}
			switch (row.type) {
			case Type::Divider:
				p.fillRect(0, row.top + st::infoSectionPadding, width(), st::infoDividerHeight, st::boxDividerBg);
				break;
			case Type::Header: paintHeader(p, row); break;
			case Type::Announcements:
			case Type::NewGroup: paintAction(p, row); break;
			case Type::Group:
			case Type::Joinable: paintGroup(p, row); break;
			case Type::Note:
				p.setFont(st::infoActionFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(st::infoRowLeft, row.top + (row.height - st::infoActionFont->height) / 2 + st::infoActionFont->ascent, row.title);
				break;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = rowAt(e->pos());
		if (_over != over) {
			_over = over;
			update();
		}
		setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			if (const auto index = rowAt(e->pos()); index >= 0) {
				activate(index);
			}
		}
	}

	void keyPressEvent(QKeyEvent *e) override {
		const auto step = (e->key() == Qt::Key_Down) ? 1 : (e->key() == Qt::Key_Up) ? -1 : 0;
		if (step) {
			auto next = _selected;
			do {
				next += step;
			} while (next >= 0 && next < int(_rows.size()) && !isSelectable(_rows[next]));
			if (next >= 0 && next < int(_rows.size())) {
				_selected = next;
				update();
			}
		} else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && _selected >= 0) {
			// Enter on a group you can join previews it, never joins.
			activate(_selected);
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

private:
	[[nodiscard]] static bool isSelectable(const Row &row) {
		return row.type == Type::Announcements
			|| row.type == Type::NewGroup
			|| row.type == Type::Group
			|| row.type == Type::Joinable;
	}

	[[nodiscard]] int rowAt(QPoint point) const {
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (isSelectable(row) && point.y() >= row.top && point.y() < row.top + row.height) {
				return i;
			}
		}
		return -1;
	}

	void activate(int index) {
		using namespace Communities;
		const auto row = _rows[index];
		switch (row.type) {
		case Type::Announcements:
		case Type::Group:
			_owner->_opens.fire_copy(row.id);
			break;
		case Type::NewGroup:
			_owner->_groupRequests.fire({ _owner->_community, CommunityTitle(_owner->_data.name) });
			break;
		case Type::Joinable:
			// The click contract: the row previews, only the button joins.
			if (ActionFor(RowKind::Joinable, Part::Row, false) == Action::Preview) {
				_owner->_previewRequests.fire_copy(row.id);
			}
			break;
		case Type::Divider:
		case Type::Header:
		case Type::Note:
			break;
		}
	}

	void join(const QString &group) {
		_owner->_joins->join(_owner->_community, group);
	}

	[[nodiscard]] QRect joinArea(const Row &row) const {
		const auto right = width() - st::infoRowRight;
		if (const auto i = _buttons.find(row.id); i != end(_buttons)) {
			const auto &button = i->second;
			return QRect(right - button->width(), row.top + (row.height - button->height()) / 2, button->width(), button->height());
		} else if (_joining.contains(row.id)) {
			const auto size = st::communityJoinSpinner.size;
			return QRect(right - size.width() - 8, row.top + (row.height - size.height()) / 2, size.width(), size.height());
		}
		return QRect();
	}

	void layoutButtons() {
		for (const auto &row : _rows) {
			if (const auto i = _buttons.find(row.id); i != end(_buttons) && row.type == Type::Joinable) {
				const auto area = joinArea(row);
				i->second->moveToLeft(area.x(), area.y());
			}
		}
	}

	void paintCover(QPainter &p) {
		const auto title = Communities::CommunityTitle(_owner->_data.name);
		Ui::Whatagram::PaintInitialsUserpic(p, st::infoCoverPhotoLeft, st::infoCoverPhotoTop, st::infoCoverPhotoSize, _owner->_community, title);
		const auto left = st::infoCoverNameLeft;
		const auto available = std::max(width() - left - st::infoRowRight, 1);
		p.setFont(st::infoNameFont);
		p.setPen(st::windowBoldFg);
		p.drawText(left, st::infoCoverNameTop + st::infoNameFont->ascent, st::infoNameFont->elided(title, available));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto meta = Communities::CommunityMeta(int(_owner->_data.groups.size()), _owner->_data.members);
		p.drawText(left, st::infoCoverStatusTop + st::normalFont->ascent, st::normalFont->elided(meta, available));
	}

	void paintHeader(QPainter &p, const Row &row) {
		if (row.icon) {
			row.icon->paint(p, st::infoIconLeft, row.top + (row.height - row.icon->height()) / 2, width());
		}
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(st::infoRowLeft, row.top + (row.height - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, row.title);
	}

	void paintAction(QPainter &p, const Row &row) {
		if (row.icon) {
			row.icon->paint(p, st::infoIconLeft, row.top + (row.height - row.icon->height()) / 2, width());
		}
		p.setFont(st::infoActionFont);
		p.setPen(st::windowBoldFg);
		p.drawText(st::infoRowLeft, row.top + (row.height - st::infoActionFont->height) / 2 + st::infoActionFont->ascent,
			st::infoActionFont->elided(row.title, std::max(width() - st::infoRowLeft - st::infoRowRight, 1)));
	}

	void paintGroup(QPainter &p, const Row &row) {
		using Communities::JoinState;
		const auto w = width();
		const auto size = st::infoMemberPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(p, st::infoMemberPhotoLeft, row.top + (row.height - size) / 2, size, row.id, row.title);
		const auto left = st::infoMemberPhotoLeft + size + st::infoMemberPhotoLeft;
		auto right = w - st::infoRowRight;
		auto status = row.status;
		auto attention = false;
		if (row.type == Type::Joinable) {
			if (const auto area = joinArea(row); !area.isEmpty()) {
				right = area.x() - st::dialogsDateSkip;
				if (const auto i = _joining.find(row.id); i != end(_joining)) {
					i->second->draw(p, area.topLeft(), w);
				}
			}
			const auto state = _owner->_joins->state(row.id);
			if (state != JoinState::None) {
				status = _owner->_joins->text(row.id);
				attention = (state == JoinState::Failed);
			}
		} else {
			const auto badge = PaintCommunityUnread(p, right, row.top + row.height / 2, row.unread, row.muted, false);
			if (badge < right) {
				right = badge - st::dialogsUnreadPadding;
			}
		}
		const auto available = std::max(right - left, 1);
		const auto nameTop = row.top + row.height / 2 - st::semiboldFont->height;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(left, nameTop + st::semiboldFont->ascent, st::semiboldFont->elided(row.title, available));
		const auto baseline = row.top + row.height / 2 + 2 + st::normalFont->ascent;
		auto x = left;
		p.setFont(st::normalFont);
		if (!row.sender.isEmpty() && row.type == Type::Group) {
			p.setPen(st::dialogsTextFgService);
			const auto shown = st::normalFont->elided(row.sender, available);
			p.drawText(x, baseline, shown);
			x += st::normalFont->width(shown);
		}
		p.setPen(attention ? st::attentionButtonFg : st::windowSubTextFg);
		p.drawText(x, baseline, st::normalFont->elided(status, std::max(left + available - x, 0)));
	}

	const not_null<CommunityOverview*> _owner;
	object_ptr<Ui::FlatLabel> _description;
	int _descriptionTop = -1;
	std::vector<Row> _rows;
	std::map<QString, std::unique_ptr<Ui::RoundButton>> _buttons;
	std::map<QString, std::unique_ptr<Ui::InfiniteRadialAnimation>> _joining;
	int _over = -1;
	int _selected = -1;
};

CommunityOverview::CommunityOverview(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	std::shared_ptr<CommunityJoins> joins)
: RpWidget(parent)
, _core(core)
, _joins(std::move(joins))
, _back(this, st::dialogsBack)
, _more(this, st::historyTopBarMore)
, _scroll(this, st::dialogsScrollArea) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_inner = _scroll->setOwnedWidget(object_ptr<Inner>(_scroll.data(), this));
	_back->hide();
	_back->setAccessibleName(Tr("Back to chats"));
	_back->setClickedCallback([=] { _closeRequests.fire({}); });
	_more->setClickedCallback([=] { showMenu(); });
	// Survives every change while open: it re-reads and keeps its place.
	_core->chatsChanged() | rpl::on_next([=] {
		if (!_community.isEmpty()) {
			reload();
		}
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		update();
		if (_inner) {
			_inner->update();
		}
	}, lifetime());
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"communities"_q) {
			// tdesktop's top bar: "updating…" in the status line.
			_refreshing = status.active;
			if (!status.active) {
				_retrying = false;
				if (!_known && !_community.isEmpty()) {
					reload();
				}
			}
			update();
		}
	}, lifetime());
	_joins->changes() | rpl::on_next([=] {
		if (_inner) {
			_inner->refreshJoinStates();
		}
	}, lifetime());
}

CommunityOverview::~CommunityOverview() = default;

rpl::producer<QString> CommunityOverview::opens() const {
	return _opens.events();
}

rpl::producer<std::pair<QString, QString>> CommunityOverview::groupRequests() const {
	return _groupRequests.events();
}

rpl::producer<> CommunityOverview::closeRequests() const {
	return _closeRequests.events();
}

rpl::producer<QString> CommunityOverview::previewRequests() const {
	return _previewRequests.events();
}

void CommunityOverview::showCommunity(const QString &community) {
	if (_community != community) {
		_community = community;
		_scroll->scrollToY(0);
	}
	reload();
	// Fresh counts when the list is stale (the core skips a fresh one).
	_core->refreshCommunities();
	setFocus();
}

void CommunityOverview::reload() {
	using namespace Communities;
	using Type = Inner::Type;
	const auto all = Load(_core);
	_joins->update(all);
	const auto found = Find(all, _community);
	_known = (found != nullptr);
	_scroll->setVisible(_known);
	if (!found) {
		_data = Community{ .id = _community };
		if (_inner) {
			_inner->set(QString(), {});
		}
		update();
		return;
	}
	_data = *found;
	auto chats = std::map<QString, Bridge::Chat>();
	for (auto &chat : _core->chats(false, 0, 5000)) {
		chats.emplace(chat.id, std::move(chat));
	}
	const auto split = SplitGroups(_data);
	auto rows = std::vector<Inner::Row>();
	// Actions with icons (tdesktop's info_profile_actions).
	rows.push_back({ .type = Type::Divider });
	if (split.announcements && split.announcements->joined) {
		rows.push_back({ .type = Type::Announcements, .id = split.announcements->id, .title = Tr("Announcements"), .icon = &st::communityInfoIconChannel });
	}
	rows.push_back({ .type = Type::NewGroup, .title = Tr("New group in this community"), .icon = &st::communityInfoIconAddMember });
	const auto groupRow = [&](const Group &group) {
		auto row = Inner::Row{ .type = Type::Group, .id = group.id, .title = group.title };
		if (const auto i = chats.find(group.id); i != end(chats)) {
			const auto &chat = i->second;
			row.status = Dialogs::LastMessagePreview(chat);
			row.unread = int(chat.unread);
			row.muted = chat.muted;
			if (!row.status.isEmpty() && chat.lastKind >= 0) {
				const auto reaction = !chat.reactionEmoji.isEmpty();
				const auto &sender = reaction ? chat.reactionSender : chat.lastSender;
				row.sender = (!reaction && chat.lastFromMe)
					? Tr("You") + u": "_q
					: sender.isEmpty()
					? QString()
					: sender.section(' ', 0, 0) + u": "_q;
			}
		}
		if (row.status.isEmpty() && group.members > 0) {
			row.status = MembersCount(group.members);
		}
		return row;
	};
	auto joined = std::vector<Inner::Row>();
	if (split.announcements && split.announcements->joined) {
		joined.push_back(groupRow(*split.announcements));
	}
	for (const auto &group : split.joined) {
		joined.push_back(groupRow(group));
	}
	if (!joined.empty()) {
		// tdesktop's members block: a counted header, then the rows.
		rows.push_back({ .type = Type::Divider });
		rows.push_back({ .type = Type::Header, .title = GroupsCount(int(joined.size())), .icon = &st::infoIconCommonGroups });
		rows.insert(end(rows), begin(joined), end(joined));
	}
	auto joinable = split.joinable;
	if (split.announcements && !split.announcements->joined) {
		joinable.insert(begin(joinable), *split.announcements);
	}
	if (!joinable.empty()) {
		rows.push_back({ .type = Type::Divider });
		rows.push_back({ .type = Type::Header, .title = Tr("Groups you can join"), .icon = &st::infoIconMembers });
		for (const auto &group : joinable) {
			rows.push_back({
				.type = Type::Joinable,
				.id = group.id,
				.title = group.title,
				.status = (group.members > 0) ? MembersCount(group.members) : QString(),
				.members = int(group.members),
			});
		}
	}
	if (!_data.subgroupsKnown && _data.groups.empty()) {
		rows.push_back({ .type = Type::Note, .title = Tr("Loading groups…") });
	}
	if (_inner) {
		_inner->set(_data.description, std::move(rows));
	}
	update();
}

void CommunityOverview::debugPreview(const QString &group) {
	if (_inner) {
		_inner->previewGroup(group);
	}
}

void CommunityOverview::refreshNow() {
	_refreshing = true;
	_core->refreshCommunities();
	update();
}

void CommunityOverview::showMenu() {
	// tdesktop's top bar ⋮ menu.
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	_menu->addAction(Tr("Refresh"), [=] { refreshNow(); });
	const auto split = Communities::SplitGroups(_data);
	if (split.announcements && split.announcements->joined) {
		const auto id = split.announcements->id;
		_menu->addAction(Tr("Open Announcements"), [=] { _opens.fire_copy(id); }, &st::communityInfoIconChannel);
	}
	if (_known) {
		_menu->addAction(Tr("New group in this community"), [=] {
			_groupRequests.fire({ _community, Communities::CommunityTitle(_data.name) });
		}, &st::communityMenuIconGroupCreate);
	}
	_menu->popup(_more->mapToGlobal(QPoint(_more->width(), _more->height())) - QPoint(_menu->width(), 0));
}

QString CommunityOverview::status() const {
	using namespace Communities;
	if (_refreshing) {
		return Tr("updating…");
	} else if (!_known) {
		return QString();
	}
	auto parts = QStringList();
	if (!_data.groups.empty()) {
		parts.push_back(GroupsCount(int(_data.groups.size())));
	}
	if (_data.members > 0) {
		parts.push_back(MembersCount(_data.members));
	}
	return parts.join(u" · "_q);
}

void CommunityOverview::setBackShown(bool shown) {
	if (_backShown != shown) {
		_backShown = shown;
		_back->moveToLeft(0, 0);
		_back->setVisible(shown);
		update();
	}
}

void CommunityOverview::resizeEvent(QResizeEvent *e) {
	_more->moveToRight(st::historyTopBarRight, (st::historyTopBarHeight - _more->height()) / 2);
	_scroll->setGeometry(0, st::historyTopBarHeight, width(), std::max(height() - st::historyTopBarHeight, 0));
	if (_inner) {
		_inner->resizeToWidth(width());
	}
}

void CommunityOverview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto &padding = st::historyTopBarPadding;
	p.fillRect(0, 0, width(), st::historyTopBarHeight, st::windowBg);
	p.fillRect(0, st::historyTopBarHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	const auto photo = st::historyTopBarPhotoSize;
	const auto title = Communities::CommunityTitle(_data.name);
	const auto photoLeft = _backShown ? _back->width() : padding.left();
	Ui::Whatagram::PaintInitialsUserpic(p, photoLeft, (st::historyTopBarHeight - photo) / 2, photo, _community, title);
	const auto left = photoLeft + photo + st::historyTopBarPhotoSkip;
	const auto available = std::max(_more->x() - 8 - left, 1);
	const auto shown = status();
	p.setFont(st::historyTopBarNameFont);
	p.setPen(st::windowBoldFg);
	p.drawText(left, shown.isEmpty()
		? (st::historyTopBarHeight - st::historyTopBarNameFont->height) / 2 + st::historyTopBarNameFont->ascent
		: padding.top() + st::historyTopBarNameFont->ascent,
		st::historyTopBarNameFont->elided(title, available));
	if (!shown.isEmpty()) {
		p.setFont(st::historyTopBarStatusFont);
		p.setPen(_refreshing ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(left, st::historyTopBarHeight - padding.bottom() - st::historyTopBarStatusFont->descent,
			st::historyTopBarStatusFont->elided(shown, available));
	}
	// The pane is opaque: the chat wallpaper never shows under short lists.
	const auto body = QRect(0, st::historyTopBarHeight, width(), std::max(height() - st::historyTopBarHeight, 0));
	p.fillRect(body, st::windowBg);
	if (!_known && !_community.isEmpty()) {
		// The four states, drawn as an Info block in the middle.
		const auto state = Ui::Whatagram::CommunitiesViewState(_core->communitiesStatus(), false, _retrying || _refreshing);
		const auto view = Communities::StateView(state, _refreshing);
		const auto text = view.label.isEmpty()
			? (view.spinner ? Tr("Loading…") : Tr("You are no longer in this community"))
			: view.label;
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(body.adjusted(0, 0, 0, -st::normalFont->height * 2), Qt::AlignCenter, text);
		if (view.link == Tr("Retry")) {
			p.setPen(st::windowActiveTextFg);
			p.drawText(body.adjusted(0, st::normalFont->height * 2, 0, 0), Qt::AlignCenter, view.link);
		}
	}
}

void CommunityOverview::mousePressEvent(QMouseEvent *e) {
	// The failed state's Retry (the same refresh as the folder's).
	if (e->button() == Qt::LeftButton
		&& !_known
		&& !_community.isEmpty()
		&& e->pos().y() > st::historyTopBarHeight
		&& _core->communitiesStatus() == 2
		&& !_retrying) {
		_retrying = true;
		_core->refreshCommunities();
		update();
	}
}

void CommunityOverview::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		_closeRequests.fire({});
	} else if (_inner && (e->key() == Qt::Key_Down || e->key() == Qt::Key_Up
		|| e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)) {
		_inner->setFocus();
		QCoreApplication::sendEvent(_inner, e);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

} // namespace Window
