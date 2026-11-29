// SPDX-License-Identifier: GPL-3.0-or-later
//
// tdesktop's media player panel, reduced: a thin bar under the chat header
// while a voice note or audio plays. Play/pause, who sent it and when, the
// speed (1x / 1.5x / 2x), close, and a seekable progress line. Clicking the
// title shows the message.
#pragma once

#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include "base/unique_qptr.h"

#include <QtCore/QTimer>

namespace Ui {
class IconButton;
class PopupMenu;
} // namespace Ui

namespace Media {

class AudioPlayer;

class PlayerBar final : public Ui::RpWidget {
public:
	PlayerBar(QWidget *parent, not_null<AudioPlayer*> player);

	// The title was clicked: (chat, message id).
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> showRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	[[nodiscard]] QRect speedRect() const;
	[[nodiscard]] QRect titleRect() const;
	[[nodiscard]] QString speedText() const;
	// Telegram's: pointing at the speed opens the list of speeds.
	void showSpeedMenu();

	const not_null<AudioPlayer*> _player;
	object_ptr<Ui::IconButton> _play;
	object_ptr<Ui::IconButton> _close;
	bool _overSpeed = false;
	base::unique_qptr<Ui::PopupMenu> _speedMenu;
	QTimer _speedMenuTimer;
	bool _overTitle = false;
	rpl::event_stream<std::pair<QString, QString>> _showRequests;
};

} // namespace Media
