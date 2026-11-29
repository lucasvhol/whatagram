// SPDX-License-Identifier: GPL-3.0-or-later
//
// System tray: an icon with the unread count, Open/Quit menu, and desktop
// notifications for new messages (shown through the tray, which Windows
// renders as toasts). tdesktop: platform/win/tray_win + notifications.
#pragma once

#include <QtCore/QObject>
#include <QtGui/QIcon>

#include <functional>
#include <memory>

class QSystemTrayIcon;
class QMenu;

namespace Window {

// Telezap's own icon (no Telegram or WhatsApp branding): a chat bubble on
// a blue circle, optionally with an unread badge.
[[nodiscard]] QIcon AppIcon(int unread = 0, bool muted = false);

class Tray final : public QObject {
public:
	// `menu`: a right click, at this global position (tdesktop draws its
	// own menu there).
	Tray(std::function<void()> open, std::function<void(QPoint)> menu);
	~Tray();

	[[nodiscard]] static bool Available();
	void setUnread(int count);
	// `clicked` runs when the notification is clicked.
	void notify(const QString &title, const QString &text, std::function<void()> clicked);
	void showHint(const QString &title, const QString &text);

	[[nodiscard]] static bool AutostartEnabled();
	static void SetAutostart(bool enabled);
	// At start: the entry points at this exe, under the current name.
	static void RefreshAutostart();
	// Screenshots and the build: the icon as PNGs (16 to 256 px).
	static void WriteIconPngs(const QString &folder);

private:
	std::unique_ptr<QSystemTrayIcon> _icon;
	std::function<void()> _open;
	std::function<void()> _clicked;
	int _unread = -1;
};

} // namespace Window
