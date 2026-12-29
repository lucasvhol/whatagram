// SPDX-License-Identifier: GPL-3.0-or-later
//
// System tray: an icon with the unread count, Open/Quit menu, and desktop
// notifications for new messages (shown through the tray, which Windows
// renders as toasts). tdesktop: platform/win/tray_win + notifications.
#pragma once

#include "settings/settings_preferences.h"

#include <QtCore/QObject>
#include <QtGui/QIcon>
#include <QtGui/QImage>

#include <algorithm>
#include <functional>
#include <memory>

class QSystemTrayIcon;
class QWidget;
class QMenu;

namespace Window {

// The Whatagram icon: the app's identity (window, taskbar, launcher). The
// season's variant when seasonal icons are on and it is bundled (Phase 10G),
// else the one chosen in Settings. Unread counts go on the taskbar's overlay.
[[nodiscard]] QIcon AppIcon();
// The icon of a style, whatever the season and the choice.
[[nodiscard]] QString AppIconResource(AppIconStyle style);
// Picks the base again (the season, its preference or the choice changed).
void RefreshAppIconSource();
// tdesktop: the unread count over the window's taskbar button (Windows'
// overlay icon); 0 removes it.
void SetTaskbarBadge(QWidget *window, int count, bool muted = false);
// That overlay, `size` pixels square (Settings previews it).
[[nodiscard]] QImage TaskbarBadge(int count, int size, bool muted = false);

// The tray's own icon: the plane alone on a transparent canvas, made for
// tray sizes. With unread messages a dot sits apart from it in the bottom
// right corner, red, or gray when everything unread is muted; the plane
// keeps its size and shape either way.
inline constexpr auto kTrayIconResource = ":/app/tray/whatagram_tray.ico";
inline constexpr auto kKawaiiIconResource = ":/app/kawaii/whatagram.ico";
inline constexpr auto kKawaiiTrayIconResource = ":/app/kawaii/whatagram_tray.ico";
// The dot's diameter and center, as fractions of the canvas: in the empty
// corner under the plane's right edge, about 8% of the canvas from it at
// every size (1.3px at 16px), the plane at its full size.
inline constexpr auto kTrayBadgeDiameter = 0.23;
inline constexpr auto kTrayBadgeCenter = 0.88;
[[nodiscard]] QIcon TrayIcon(int unread = 0, bool muted = false);
// One size of it, as the tray shows it.
[[nodiscard]] QImage TrayIconImage(int size, int unread = 0, bool muted = false);
// What hovering the tray icon says, in the chosen style; with nothing
// unread, the name alone. Settings previews it with the same words.
[[nodiscard]] QString TrayTooltipText(int unread, TrayTooltipStyle style);
// Builds before this one let the tray's look be chosen (tray/icon_style):
// that setting is dropped.
void ForgetTrayIconStyle();

class Tray final : public QObject {
public:
	// `menu`: a right click, at this global position (tdesktop draws its
	// own menu there).
	Tray(std::function<void()> open, std::function<void(QPoint)> menu);
	~Tray();

	[[nodiscard]] static bool Available();
	// `muted`: everything unread is in muted chats (a gray dot).
	void setUnread(int count, bool muted = false);
	// Shows the chosen icon again, after RefreshAppIconSource().
	void refreshIcon();
	[[nodiscard]] int unread() const { return std::max(_unread, 0); }
	[[nodiscard]] bool muted() const { return _muted; }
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
	int _tooltipStyle = -1;
};

} // namespace Window
