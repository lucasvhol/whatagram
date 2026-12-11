// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF11: a community's overview in the chat area (ZapFast v0.22.0's
// Communities page, drawn like Whatagram's chat header): its photo, name and
// counts, the description, Announcements, the groups we are in and those we
// can join, and Refresh.
#pragma once

#include "bridge/bridge.h"
#include "base/object_ptr.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "window/communities_model.h"

namespace Ui {
class ScrollArea;
class FlatLabel;
} // namespace Ui

namespace Window {

class CommunityOverview final : public Ui::RpWidget {
public:
	CommunityOverview(QWidget *parent, not_null<Bridge::Core*> core);

	void showCommunity(const QString &community);
	// Test hook: the preview of a group you can join.
	void debugPreview(const QString &group);
	[[nodiscard]] QString community() const {
		return _community;
	}

	// A group to open in the chat area.
	[[nodiscard]] rpl::producer<QString> opens() const;
	// "New group" in this community: its id and name.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> groupRequests() const;
	// Esc, or the community went away.
	[[nodiscard]] rpl::producer<> closeRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	class Inner;

	void reload();
	void refreshNow();
	[[nodiscard]] QRect refreshRect() const;

	const not_null<Bridge::Core*> _core;
	QString _community;
	Communities::Community _data;
	bool _known = false;
	bool _refreshing = false;
	bool _refreshOver = false;
	Communities::JoinTracker _joins;
	object_ptr<Ui::ScrollArea> _scroll;
	QPointer<Inner> _inner;
	rpl::event_stream<QString> _opens;
	rpl::event_stream<std::pair<QString, QString>> _groupRequests;
	rpl::event_stream<> _closeRequests;
};

} // namespace Window
