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
	Tray(std::function<void()> open, std::function<void()> quit, std::function<void()> settings);
	~Tray();

	[[nodiscard]] static bool Available();
	void setUnread(int count);
	// `clicked` runs when the notification is clicked.
	void notify(const QString &title, const QString &text, std::function<void()> clicked);
	void showHint(const QString &title, const QString &text);
	// A checkable "Use Windows notifications" menu item.
	void setNativeToggle(bool checked, std::function<void(bool)> changed);
	// "Launch when Windows starts" (per-user Run key).
	void addAutostartToggle();

	[[nodiscard]] static bool AutostartEnabled();
	static void SetAutostart(bool enabled);

private:
	std::unique_ptr<QSystemTrayIcon> _icon;
	std::unique_ptr<QMenu> _menu;
	std::function<void()> _open;
	std::function<void()> _clicked;
	int _unread = -1;
};

} // namespace Window
