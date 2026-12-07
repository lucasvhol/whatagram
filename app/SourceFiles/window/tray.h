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
class QWidget;
class QMenu;

namespace Window {

// The Whatagram icon, optionally with an unread badge. Its base is the
// season's variant when seasonal icons are on and it is bundled (Phase 10G),
// else the standard icon; the badge is drawn over either.
[[nodiscard]] QIcon AppIcon(int unread = 0, bool muted = false);
// Picks the base again (the season or its preference changed).
void RefreshAppIconSource();
// tdesktop: the unread count over the window's taskbar button (Windows'
// overlay icon); 0 removes it.
void SetTaskbarBadge(QWidget *window, int count, bool muted = false);

// The tray's own look (Settings > Advanced): the app icon, or one of the
// dedicated tray icons, cleaner at tray size. Stored in settings.ini.
enum class TrayIconStyle {
	Default, // the app icon (seasonal when that is on)
	GradientBadge,
	GradientPlane,
	WhitePlane,
	Monochrome,
};
[[nodiscard]] TrayIconStyle CurrentTrayIconStyle();
void SetTrayIconStyle(TrayIconStyle style);
[[nodiscard]] QString TrayIconStyleName(TrayIconStyle style);
// The style's plain icon (previews), and the tray's icon with its badge.
[[nodiscard]] QIcon TrayStyleIcon(TrayIconStyle style);
[[nodiscard]] QIcon TrayIcon(int unread = 0, bool muted = false);

class Tray final : public QObject {
public:
	// `menu`: a right click, at this global position (tdesktop draws its
	// own menu there).
	Tray(std::function<void()> open, std::function<void(QPoint)> menu);
	~Tray();

	[[nodiscard]] static bool Available();
	// `muted`: everything unread is in muted chats (a gray dot).
	void setUnread(int count, bool muted = false);
	// The same count over a new base icon (a seasonal or style change).
	void refreshIcon();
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
	bool _muted = false;
};

} // namespace Window
