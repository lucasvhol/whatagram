// SPDX-License-Identifier: GPL-3.0-or-later
//
// Communities as a folder of the chat list (Telegram's forum topics list):
// each community with its groups under it, folding open and shut. A group
// we are in opens in the chat area beside it; one we are not offers Join.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/communities_state.h"
#include "ui/effects/animations.h"

#include <map>

namespace Window {

class CommunitiesList final : public Ui::RpWidget {
public:
	CommunitiesList(QWidget *parent, not_null<Bridge::Core*> core);

	void refresh();
	void setActive(const QString &chat);
	void setMinHeight(int height);

	// A group we are in, to open.
	[[nodiscard]] rpl::producer<QString> opens() const;
	// "New community" was clicked.
	[[nodiscard]] rpl::producer<> createRequests() const;
	// "New group" on a community: its id and name.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> groupRequests() const;
	// Esc: back to the chats.
	[[nodiscard]] rpl::producer<> closeRequests() const;
	// ZF11: a community row was opened: show its overview.
	[[nodiscard]] rpl::producer<QString> overviewRequests() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	enum class Type {
		Community,
		Group,
		Joinable, // "N groups you can join": opens the overview
		Create, // "New community" at the end
	};
	struct Row {
		Type type = Type::Group;
		QString community;
		QString group; // a group's id
		QString title;
		QString status; // a community's group count, a group's last message
		int unread = 0;
		bool muted = false;
		bool joined = false;
		int top = 0;
		int height = 0;
	};
	enum class Part {
		Row,
		Action, // a community's "New group", a group's "Join"
		Chevron, // a community's fold
	};
	[[nodiscard]] Part partAt(int index, QPoint point) const;

	void layoutRows();
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect actionRect(int index) const;
	[[nodiscard]] double openness(const QString &community) const;
	void toggleCommunity(const QString &community);
	void activate(int index, Part part);
	void paintCommunity(QPainter &p, const Row &row, double hover, double open);
	void paintGroup(QPainter &p, const Row &row, double hover, double open);
	void paintCreate(QPainter &p, const Row &row, double hover);

	[[nodiscard]] bool emptyList() const;
	void retry();

	const not_null<Bridge::Core*> _core;
	std::vector<Row> _rows;
	Ui::Whatagram::CommunitiesState _state = Ui::Whatagram::CommunitiesState::Loading;
	bool _retrying = false;
	// Communities folded shut, and their folding animations.
	QSet<QString> _collapsed;
	std::map<QString, Ui::Animations::Simple> _folding;
	QString _active;
	int _minHeight = 0;
	int _pressed = -1;
	Part _pressedPart = Part::Row;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	rpl::event_stream<QString> _opens;
	rpl::event_stream<> _createRequests;
	rpl::event_stream<std::pair<QString, QString>> _groupRequests;
	rpl::event_stream<> _closeRequests;
	rpl::event_stream<QString> _overviewRequests;
	int _selected = -1;
};

} // namespace Window
