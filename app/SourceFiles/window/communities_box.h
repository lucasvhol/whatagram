// SPDX-License-Identifier: GPL-3.0-or-later
//
// Communities (WhatsApp's Communities tab, as a box): each community with
// its groups under it, a group we are in opens, one we are not offers
// Join. Replaces the popup menu the main menu used to open.
#pragma once

#include "ui/communities_state.h"
#include "window/group_boxes.h"

namespace Window {

class CommunitiesBox final : public LayerPanel {
public:
	CommunitiesBox(QWidget *parent, not_null<Bridge::Core*> core);

	// A group we are in, to open.
	[[nodiscard]] rpl::producer<QString> opens() const;
	// "New community" was clicked (the box has closed).
	[[nodiscard]] rpl::producer<> createRequests() const;
	// "New group" on a community (the box has closed): its id and name.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> groupRequests() const;
	// ZF11: a community's name was clicked (the box has closed).
	[[nodiscard]] rpl::producer<QString> overviewRequests() const;

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		bool header = false;
		QString community;
		QString group; // empty for a header
		QString title;
		QString status; // members, "Announcements", ...
		bool joined = false;
		bool placeholder = false; // "Loading…" / "No groups" under a header
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	[[nodiscard]] int preferredWidth() const override;
	void refresh();
	[[nodiscard]] int visibleRows() const;
	[[nodiscard]] bool failedTextContains(QPoint point) const;
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect actionRect(int index) const;

	const not_null<Bridge::Core*> _core;
	std::vector<Row> _rows;
	Ui::Whatagram::CommunitiesState _state = Ui::Whatagram::CommunitiesState::Loading;
	bool _retrying = false;
	object_ptr<Ui::RoundButton> _create;
	object_ptr<Ui::RoundButton> _done;
	rpl::event_stream<QString> _opens;
	rpl::event_stream<> _createRequests;
	rpl::event_stream<std::pair<QString, QString>> _groupRequests;
	rpl::event_stream<QString> _overviewRequests;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
};

} // namespace Window
