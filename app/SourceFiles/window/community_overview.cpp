// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/community_overview.h"

#include "dialogs/dialogs_list.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/scroll_area.h"
#include "ui/text/text_entity.h"
#include "window/communities_data.h"
#include "window/community_group_preview.h"
#include "ui/qt_object_factory.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kGroupPhoto = 42;
constexpr auto kSidePadding = 24;

[[nodiscard]] int RowHeight() {
	return st::dialogsRowHeight;
}

[[nodiscard]] int SectionHeight() {
	return st::semiboldFont->height + 20;
}

[[nodiscard]] int ActionHeight() {
	return st::normalFont->height + 22;
}

} // namespace

class CommunityOverview::Inner final : public Ui::RpWidget {
public:
	enum class Type {
		Section,
		OpenAnnouncements,
		NewGroup,
		Group,
		Joinable,
	};
	struct Row {
		Type type = Type::Group;
		QString id;
		QString title;
		QString status;
		int unread = 0;
		int members = 0;
		bool muted = false;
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
		}
		_rows = std::move(rows);
		resizeToWidth(width());
		update();
	}

	[[nodiscard]] const std::vector<Row> &rows() const {
		return _rows;
	}

	void previewGroup(const QString &group) {
		for (const auto &row : _rows) {
			if (row.type == Type::Joinable && row.id == group) {
				preview(row);
				return;
			}
		}
	}

protected:
	int resizeGetHeight(int newWidth) override {
		auto y = 12;
		if (!_description->isHidden()) {
			_description->resizeToWidth(std::max(newWidth - 2 * kSidePadding, 1));
			_description->moveToLeft(kSidePadding, y);
			y += _description->height() + 16;
		}
		for (auto &row : _rows) {
			row.top = y;
			row.height = (row.type == Type::Section)
				? SectionHeight()
				: (row.type == Type::Group || row.type == Type::Joinable)
				? RowHeight()
				: ActionHeight();
			y += row.height;
		}
		return y + 12;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::dialogsBg);
		const auto w = width();
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (row.top >= e->rect().bottom() + 1 || row.top + row.height <= e->rect().top()) {
				continue;
			}
			const auto over = (i == _over || i == _selected) && row.type != Type::Section;
			if (over) {
				p.fillRect(0, row.top, w, row.height, st::dialogsBgOver);
			}
			switch (row.type) {
			case Type::Section:
				p.setFont(st::semiboldFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(kSidePadding, row.top + row.height - 8 - st::semiboldFont->descent, row.title);
				break;
			case Type::OpenAnnouncements:
			case Type::NewGroup:
				p.setFont(st::normalFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(kSidePadding, row.top + (row.height - st::normalFont->height) / 2 + st::normalFont->ascent, row.title);
				break;
			case Type::Group:
			case Type::Joinable:
				paintGroup(p, row);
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
				// A group you can join: only its Join button joins; the
				// rest of the row previews it first.
				const auto &row = _rows[index];
				if (row.type == Type::Joinable && !joinRect(row).contains(e->pos())) {
					preview(row);
				} else {
					activate(index);
				}
			}
		}
	}

	void keyPressEvent(QKeyEvent *e) override {
		const auto step = (e->key() == Qt::Key_Down) ? 1 : (e->key() == Qt::Key_Up) ? -1 : 0;
		if (step) {
			auto next = _selected;
			do {
				next += step;
			} while (next >= 0 && next < int(_rows.size()) && _rows[next].type == Type::Section);
			if (next >= 0 && next < int(_rows.size())) {
				_selected = next;
				update();
			}
		} else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && _selected >= 0) {
			// Enter on a group you can join previews it, never joins.
			if (_rows[_selected].type == Type::Joinable) {
				preview(_rows[_selected]);
			} else {
				activate(_selected);
			}
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

private:
	[[nodiscard]] int rowAt(QPoint point) const {
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (row.type != Type::Section && point.y() >= row.top && point.y() < row.top + row.height) {
				return i;
			}
		}
		return -1;
	}

	void activate(int index) {
		const auto row = _rows[index];
		switch (row.type) {
		case Type::OpenAnnouncements:
		case Type::Group:
			_owner->_opens.fire_copy(row.id);
			break;
		case Type::NewGroup:
			_owner->_groupRequests.fire({ _owner->_community, Communities::CommunityTitle(_owner->_data.name) });
			break;
		case Type::Joinable:
			join(row.id);
			break;
		case Type::Section:
			break;
		}
	}

	void join(const QString &group) {
		using Communities::JoinState;
		const auto state = _owner->_joins.state(group);
		if (state == JoinState::None || state == JoinState::Failed) {
			_owner->_joins.start(group);
			_owner->_core->joinCommunityGroup(_owner->_community, group);
			_owner->reload();
		}
	}

	void preview(const Row &row) {
		const auto group = row.id;
		const auto weak = QPointer<Inner>(this);
		Ui::CreateChild<CommunityGroupPreview>(
			window(),
			_owner->_core,
			_owner->_community,
			_owner->_data.name,
			group,
			row.title,
			row.members,
			[=] {
				if (weak) {
					weak->join(group);
				}
			});
	}

	// The Join pill (or the state text that replaces it) of a joinable row.
	[[nodiscard]] QRect joinRect(const Row &row) const {
		const auto state = _owner->_joins.state(row.id);
		const auto label = (state == Communities::JoinState::None)
			? QCoreApplication::translate("Whatagram", "Join")
			: _owner->_joins.text(row.id);
		const auto w = width();
		const auto textWidth = std::min(st::semiboldFont->width(label), w / 3);
		const auto right = w - kSidePadding;
		return QRect(right - textWidth - 24, row.top + (row.height - st::semiboldFont->height - 10) / 2, textWidth + 24, st::semiboldFont->height + 10);
	}

	void paintGroup(QPainter &p, const Row &row) {
		const auto w = width();
		const auto photoTop = row.top + (row.height - kGroupPhoto) / 2;
		Ui::Whatagram::PaintInitialsUserpic(p, kSidePadding, photoTop, kGroupPhoto, row.id, row.title);
		const auto left = kSidePadding + kGroupPhoto + 12;
		auto right = w - kSidePadding;
		if (row.type == Type::Joinable) {
			const auto state = _owner->_joins.state(row.id);
			const auto label = (state == Communities::JoinState::None)
				? QCoreApplication::translate("Whatagram", "Join")
				: _owner->_joins.text(row.id);
			const auto failed = (state == Communities::JoinState::Failed);
			p.setFont(st::semiboldFont);
			const auto rect = joinRect(row);
			const auto textWidth = rect.width() - 24;
			if (state == Communities::JoinState::None) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgActive);
				p.drawRoundedRect(rect, rect.height() / 2., rect.height() / 2.);
				p.setPen(st::windowFgActive);
			} else {
				p.setPen(failed ? st::attentionButtonFg : st::windowSubTextFg);
			}
			p.drawText(rect, Qt::AlignCenter, st::semiboldFont->elided(label, textWidth));
			right = rect.x() - 8;
		} else if (row.unread > 0) {
			const auto text = QString::number(row.unread);
			const auto font = st::dialogsUnreadFont;
			const auto bh = st::dialogsUnreadHeight;
			const auto bw = std::max(font->width(text) + 2 * st::dialogsUnreadPadding, bh);
			const auto rect = QRect(right - bw, row.top + (row.height - bh) / 2, bw, bh);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(row.muted ? st::dialogsUnreadBgMuted : st::dialogsUnreadBg);
			p.drawRoundedRect(rect, bh / 2., bh / 2.);
			p.setFont(font);
			p.setPen(st::dialogsUnreadFg);
			p.drawText(rect, Qt::AlignCenter, text);
			right = rect.x() - 8;
		}
		const auto available = std::max(right - left, 1);
		p.setFont(st::dialogsNameFont);
		p.setPen(st::dialogsNameFg);
		p.drawText(left, row.top + st::dialogsNameTop + st::dialogsNameFont->ascent,
			st::dialogsNameFont->elided(row.title, available));
		p.setFont(st::dialogsDateFont);
		p.setPen(st::dialogsTextFg);
		p.drawText(left, row.top + st::dialogsTextTop + st::dialogsDateFont->ascent,
			st::dialogsDateFont->elided(row.status, available));
	}

	const not_null<CommunityOverview*> _owner;
	object_ptr<Ui::FlatLabel> _description;
	std::vector<Row> _rows;
	int _over = -1;
	int _selected = -1;
};

CommunityOverview::CommunityOverview(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core)
, _scroll(this, st::dialogsScrollArea) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_inner = _scroll->setOwnedWidget(object_ptr<Inner>(_scroll.data(), this));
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
		if (status.kind == u"community_join"_q) {
			const auto parts = status.text.split(QChar('\t'));
			_joins.finish(parts.value(0), status.ok, parts.value(1));
			reload();
		} else if (status.kind == u"communities"_q && !status.active && _refreshing) {
			_refreshing = false;
			update();
		}
	}, lifetime());
}

rpl::producer<QString> CommunityOverview::opens() const {
	return _opens.events();
}

rpl::producer<std::pair<QString, QString>> CommunityOverview::groupRequests() const {
	return _groupRequests.events();
}

rpl::producer<> CommunityOverview::closeRequests() const {
	return _closeRequests.events();
}

void CommunityOverview::showCommunity(const QString &community) {
	if (_community != community) {
		_community = community;
		_joins = {};
		_refreshing = false;
		_scroll->scrollToY(0);
	}
	reload();
	// Fresh counts when the list is stale (the core skips a fresh one).
	_core->refreshCommunities();
	setFocus();
}

void CommunityOverview::reload() {
	using namespace Communities;
	const auto all = Load(_core);
	const auto found = Find(all, _community);
	_known = (found != nullptr);
	if (!found) {
		_data = Community{ .id = _community };
		if (_inner) {
			_inner->set(QString(), {});
		}
		update();
		return;
	}
	_data = *found;
	_joins.update(all);
	auto chats = std::map<QString, Bridge::Chat>();
	for (auto &chat : _core->chats(false, 0, 5000)) {
		chats.emplace(chat.id, std::move(chat));
	}
	const auto tr = [](const char *text) { return QCoreApplication::translate("Whatagram", text); };
	const auto split = SplitGroups(_data);
	auto rows = std::vector<Inner::Row>();
	if (split.announcements && split.announcements->joined) {
		rows.push_back({ .type = Inner::Type::OpenAnnouncements, .id = split.announcements->id, .title = tr("Open Announcements") });
	}
	rows.push_back({ .type = Inner::Type::NewGroup, .title = tr("New group in this community") });
	const auto groupRow = [&](const Group &group) {
		auto row = Inner::Row{ .type = Inner::Type::Group, .id = group.id, .title = group.title };
		if (const auto i = chats.find(group.id); i != end(chats)) {
			row.status = Dialogs::LastMessagePreview(i->second);
			row.unread = int(i->second.unread);
			row.muted = i->second.muted;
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
		rows.push_back({ .type = Inner::Type::Section, .title = tr("Groups you're in (%1)").arg(joined.size()) });
		rows.insert(end(rows), begin(joined), end(joined));
	}
	auto joinable = split.joinable;
	if (split.announcements && !split.announcements->joined) {
		joinable.insert(begin(joinable), *split.announcements);
	}
	if (!joinable.empty()) {
		rows.push_back({ .type = Inner::Type::Section, .title = tr("Groups you can join (%1)").arg(joinable.size()) });
		for (const auto &group : joinable) {
			rows.push_back({
				.type = Inner::Type::Joinable,
				.id = group.id,
				.title = group.title,
				.status = (group.members > 0) ? MembersCount(group.members) : QString(),
				.members = int(group.members),
			});
		}
	}
	if (!_data.subgroupsKnown && _data.groups.empty()) {
		rows.push_back({ .type = Inner::Type::Section, .title = tr("Loading groups…") });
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

QRect CommunityOverview::refreshRect() const {
	const auto text = _refreshing
		? QCoreApplication::translate("Whatagram", "Refreshing…")
		: QCoreApplication::translate("Whatagram", "Refresh");
	const auto w = st::semiboldFont->width(text) + 24;
	return QRect(width() - st::historyTopBarPadding.right() - w, (st::historyTopBarHeight - 30) / 2, w, 30);
}

void CommunityOverview::resizeEvent(QResizeEvent *e) {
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
	Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), (st::historyTopBarHeight - photo) / 2, photo, _community, title);
	const auto left = padding.left() + photo + st::historyTopBarPhotoSkip;
	const auto refresh = refreshRect();
	const auto available = std::max(refresh.x() - 12 - left, 1);
	p.setFont(st::historyTopBarNameFont);
	p.setPen(st::windowBoldFg);
	p.drawText(left, padding.top() + st::historyTopBarNameFont->ascent, st::historyTopBarNameFont->elided(title, available));
	const auto meta = _known
		? Communities::CommunityMeta(int(_data.groups.size()), _data.members)
		: QCoreApplication::translate("Whatagram", "You are no longer in this community");
	p.setFont(st::historyTopBarStatusFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(left, st::historyTopBarHeight - padding.bottom() - st::historyTopBarStatusFont->descent,
		st::historyTopBarStatusFont->elided(meta, available));
	p.setFont(st::semiboldFont);
	p.setPen(_refreshing ? st::windowSubTextFg : st::windowActiveTextFg);
	if (_refreshOver && !_refreshing) {
		p.fillRect(refresh, st::windowBgOver);
	}
	p.drawText(refresh, Qt::AlignCenter, _refreshing
		? QCoreApplication::translate("Whatagram", "Refreshing…")
		: QCoreApplication::translate("Whatagram", "Refresh"));
	// The pane is opaque: the chat wallpaper never shows under short lists.
	if (height() > st::historyTopBarHeight) {
		p.fillRect(0, st::historyTopBarHeight, width(), height() - st::historyTopBarHeight, st::dialogsBg);
	}
}

void CommunityOverview::mouseMoveEvent(QMouseEvent *e) {
	const auto over = refreshRect().contains(e->pos());
	if (_refreshOver != over) {
		_refreshOver = over;
		update(refreshRect());
	}
	setCursor((over && !_refreshing) ? style::cur_pointer : style::cur_default);
}

void CommunityOverview::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton && refreshRect().contains(e->pos()) && !_refreshing) {
		refreshNow();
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
