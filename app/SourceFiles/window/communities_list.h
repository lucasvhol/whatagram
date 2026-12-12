// SPDX-License-Identifier: GPL-3.0-or-later
//
// Communities as a folder of the chat list, drawn like Telegram Desktop's
// forums (ZF15): each community is a forum row (its groups on a topics
// line, the latest message, the summed unread badge). Opening one drills in
// like tdesktop's opened forum: "← Name" in the header, Announcements
// pinned first, the groups we are in, then "Groups you can join" with an
// inline Join button. The overview shows in the chat area beside it.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/communities_state.h"
#include "ui/effects/animations.h"
#include "window/communities_layout.h"

#include <map>
#include <memory>

namespace Ui {
class RoundButton;
class InfiniteRadialAnimation;
} // namespace Ui

namespace Window {

class CommunityJoins;

// tdesktop's unread badge, right-aligned at `right` and centred on
// `centerY`; returns its left edge (`right` when there is nothing to draw).
int PaintCommunityUnread(QPainter &p, int right, int centerY, int count, bool muted, bool active);

class CommunitiesList final : public Ui::RpWidget {
public:
	CommunitiesList(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		std::shared_ptr<CommunityJoins> joins);
	~CommunitiesList();

	void refresh();
	void setActive(const QString &chat);
	void setMinHeight(int height);

	// Opens a community's groups in place of the list (and its overview
	// beside it); empty: back to the communities.
	void showCommunity(const QString &community);
	// Back from a community to the list; false when already there.
	bool back();
	[[nodiscard]] QString shownCommunity() const {
		return _community;
	}
	// The folder header: "Communities" or the community's name, and
	// "updating…" while a refresh runs.
	[[nodiscard]] QString headerTitle() const;
	[[nodiscard]] QString headerStatus() const;
	[[nodiscard]] rpl::producer<> headerChanges() const;

	// A group we are in, to open.
	[[nodiscard]] rpl::producer<QString> opens() const;
	// "New community" was clicked.
	[[nodiscard]] rpl::producer<> createRequests() const;
	// Esc at the top level: back to the chats.
	[[nodiscard]] rpl::producer<> closeRequests() const;
	// A community was opened (its overview) or left (empty).
	[[nodiscard]] rpl::producer<QString> overviewRequests() const;
	// A group we're not in was clicked: its preview (community, group).
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> previewRequests() const;
	// The scroll position to show: {top, bottom}, bottom -1 for "top only".
	[[nodiscard]] rpl::producer<std::pair<int, int>> scrollRequests() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	using RowKind = Communities::RowKind;
	struct Row {
		RowKind kind = RowKind::Group;
		QString community;
		QString group;
		QString title;
		QString sender; // "Ann: " before the last message
		QString status; // the last message, or "N members"
		QString date;
		std::vector<Communities::Topic> topics; // a community's groups
		int unread = 0;
		bool muted = false;
		bool joined = false;
		int64_t members = -1;
		int top = 0;
		int height = 0;
	};

	void layoutRows();
	void layoutJoinButtons();
	void refreshJoinStates();
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] int rowHeight(RowKind kind) const;
	[[nodiscard]] bool selectable(int index) const;
	[[nodiscard]] QRect joinArea(const Row &row) const;
	void activate(int index, Communities::Part part);
	void select(int index);
	void paintForum(QPainter &p, const Row &row, bool selected);
	void paintChat(QPainter &p, const Row &row, bool selected);
	void paintSection(QPainter &p, const Row &row);
	void paintCreate(QPainter &p, const Row &row, bool selected);
	void paintState(QPainter &p);
	[[nodiscard]] QRect stateLinkRect() const;
	void setRefreshing(bool refreshing);

	[[nodiscard]] bool emptyList() const;
	void retry();

	const not_null<Bridge::Core*> _core;
	const std::shared_ptr<CommunityJoins> _joins;
	std::vector<Row> _rows;
	Ui::Whatagram::CommunitiesState _state = Ui::Whatagram::CommunitiesState::Loading;
	bool _retrying = false;
	bool _refreshing = false;
	// The community drilled into, and the list's place to come back to.
	QString _community;
	QString _communityTitle;
	int _rootScroll = 0;
	QString _rootSelected;
	QString _active;
	int _minHeight = 0;
	int _pressed = -1;
	Communities::Part _pressedPart = Communities::Part::Row;
	int _selected = -1;
	bool _linkOver = false;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	std::unique_ptr<Ui::InfiniteRadialAnimation> _loading;
	std::map<QString, std::unique_ptr<Ui::RoundButton>> _joinButtons;
	std::map<QString, std::unique_ptr<Ui::InfiniteRadialAnimation>> _joining;
	rpl::event_stream<QString> _opens;
	rpl::event_stream<> _createRequests;
	rpl::event_stream<> _closeRequests;
	rpl::event_stream<QString> _overviewRequests;
	rpl::event_stream<std::pair<QString, QString>> _previewRequests;
	rpl::event_stream<std::pair<int, int>> _scrollRequests;
	rpl::event_stream<> _headerChanges;
};

} // namespace Window
