// SPDX-License-Identifier: GPL-3.0-or-later
//
// Live examples under settings whose effect is easier seen than told: each
// draws a small piece of the app as the current settings make it, with the
// app's own colors and metrics, and repaints when a setting changes.
#pragma once

#include "ui/rp_widget.h"

#include <QtCore/QString>

#include <functional>
#include <utility>

namespace Window {

// Chats > Space between messages: a short exchange at the chosen spacing.
class MessageSpacingPreview final : public Ui::RpWidget {
public:
	explicit MessageSpacingPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Chats > Status: the chat list's tabs and a chat row; with Status on, its
// tab and, when rings are on, the ring around the photo.
class StatusPreview final : public Ui::RpWidget {
public:
	explicit StatusPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Privacy > Screen privacy: a chat and its messages, covered the way the
// chosen parts are; pointing at it uncovers them, as in the app.
class ScreenPrivacyPreview final : public Ui::RpWidget {
public:
	explicit ScreenPrivacyPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	bool _over = false;
};

// A preview that plays a short scene over and over; a still of one moment
// of it (`stillMs`) when animations are off.
class LoopingPreview : public Ui::RpWidget {
public:
	LoopingPreview(QWidget *parent, int periodMs, int stillMs);

protected:
	// Where in the scene now, in milliseconds from its start.
	[[nodiscard]] int phase() const;

private:
	int _period = 0;
	int _still = 0;
	qint64 _started = 0;
};

// Chats > Messaging: a message typed and sent with the chosen key, with
// formatting shown as it is typed and the first letter capitalized when
// those are on.
class ComposerPreview final : public LoopingPreview {
public:
	explicit ComposerPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Chats > Message interactions: a message double-clicked, and what follows.
class DoubleClickPreview final : public LoopingPreview {
public:
	explicit DoubleClickPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Chat list > Communities: a group's row with its community's tag.
class CommunityTagPreview final : public Ui::RpWidget {
public:
	explicit CommunityTagPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Privacy > Messages deleted for everyone: a message deleted by its
// sender, shown as the chosen option shows it. Pointing at it (hidden) or
// clicking it (folded) reveals it, as in a chat.
class DeletedMessagePreview final : public Ui::RpWidget {
public:
	explicit DeletedMessagePreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	[[nodiscard]] QRect deletedRect() const;

	bool _over = false;
	bool _unfolded = false;
	int _shownOption = -1;
};

// Chat list > Archived chats: the top of the chat list with the archive
// where the chosen option puts it.
class ArchivePlacementPreview final : public Ui::RpWidget {
public:
	explicit ArchivePlacementPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Storage > Missing media: a photo the phone no longer has, compact or not.
class MissingMediaPreview final : public Ui::RpWidget {
public:
	explicit MissingMediaPreview(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
};

// Notifications > Badge counter: the window's title and its taskbar
// button with the count the badge settings give now. `unread` is the
// count and whether all of it is in muted chats.
class BadgeCounterPreview final : public Ui::RpWidget {
public:
	BadgeCounterPreview(QWidget *parent, std::function<std::pair<int, bool>()> unread);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	std::function<std::pair<int, bool>()> _unread;
};

} // namespace Window
