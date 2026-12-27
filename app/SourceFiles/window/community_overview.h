// SPDX-License-Identifier: GPL-3.0-or-later
//
// A community's overview in the chat area, drawn as Telegram Desktop's Info
// profile (ZF15): the top bar with "N groups · M members" (or "updating…")
// and a ⋮ menu, then Info blocks: the cover, the description, actions,
// the groups we are in, and the groups we can join with an inline Join.
// Data and behaviour are ZF11's (ZapFast v0.22.0's Communities page).
#pragma once

#include "bridge/bridge.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "window/communities_model.h"

#include <memory>

namespace Ui {
class ScrollArea;
class FlatLabel;
class IconButton;
class PopupMenu;
} // namespace Ui

namespace Window {

class CommunityJoins;

class CommunityOverview final : public Ui::RpWidget {
public:
	CommunityOverview(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		std::shared_ptr<CommunityJoins> joins);
	~CommunityOverview();

	void showCommunity(const QString &community);
	// A window too narrow for the chat list: the header starts with a
	// button back to it.
	void setBackShown(bool shown);
	// Test hook: the preview of a group you can join.
	void debugPreview(const QString &group);
	[[nodiscard]] QString community() const {
		return _community;
	}

	// A group to open in the chat area.
	[[nodiscard]] rpl::producer<QString> opens() const;
	// "New group" in this community: its id and name.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> groupRequests() const;
	// Esc, the Back button, or the community went away.
	[[nodiscard]] rpl::producer<> closeRequests() const;
	// A group we're not in was clicked: show its preview.
	[[nodiscard]] rpl::producer<QString> previewRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	class Inner;

	void reload();
	void refreshNow();
	void showMenu();
	[[nodiscard]] QString status() const;

	const not_null<Bridge::Core*> _core;
	const std::shared_ptr<CommunityJoins> _joins;
	QString _community;
	Communities::Community _data;
	bool _known = false;
	bool _refreshing = false;
	bool _retrying = false;
	object_ptr<Ui::IconButton> _back;
	bool _backShown = false;
	object_ptr<Ui::IconButton> _more;
	base::unique_qptr<Ui::PopupMenu> _menu;
	object_ptr<Ui::ScrollArea> _scroll;
	QPointer<Inner> _inner;
	rpl::event_stream<QString> _opens;
	rpl::event_stream<std::pair<QString, QString>> _groupRequests;
	rpl::event_stream<> _closeRequests;
	rpl::event_stream<QString> _previewRequests;
};

} // namespace Window
