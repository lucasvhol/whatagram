// SPDX-License-Identifier: GPL-3.0-or-later
//
// Over the chat list's header while several chats are selected: how many,
// and what can be done to all of them at once.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

namespace Ui {
class IconButton;
} // namespace Ui

namespace Dialogs {

class SelectionBar final : public Ui::RpWidget {
public:
	enum class Action {
		Cancel,
		Read, // or unread, when they are all read
		Mute, // or unmute, when they are all muted
		Archive, // or back, inside the archive
		Delete,
	};
	explicit SelectionBar(QWidget *parent);

	// `archive`: whether these can be archived (they do in the main list) or
	// taken back; none for the locked chats.
	void setChats(const std::vector<Bridge::Chat> &chats, std::optional<bool> archived);
	[[nodiscard]] rpl::producer<Action> actions() const;

	// Any of them has something unread, any of them makes a sound.
	[[nodiscard]] static bool AnyUnread(const std::vector<Bridge::Chat> &chats);
	[[nodiscard]] static bool AnyUnmuted(const std::vector<Bridge::Chat> &chats);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void layoutButtons();

	object_ptr<Ui::IconButton> _cancel;
	object_ptr<Ui::IconButton> _read;
	object_ptr<Ui::IconButton> _mute;
	object_ptr<Ui::IconButton> _archive;
	object_ptr<Ui::IconButton> _delete;
	int _count = 0;
	int _textRight = 0;
	rpl::event_stream<Action> _actions;
};

} // namespace Dialogs
