// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include "window/seasonal.h"
#include "settings/settings_preferences.h"
#include "core/application.h"

#include <QtGui/QPainter>
#include <cmath>
#include <QtGui/QPainterPath>
#include <QtCore/QFileInfo>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QSettings>
#include <QtGui/QCursor>
#include <QtWidgets/QSystemTrayIcon>
#include <QtWidgets/QWidget>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#endif

namespace Window {
namespace {

struct BaseIconState {
	QString resource;
	QIcon icon;
};

BaseIconState &BaseIconCache() {
	static auto result = BaseIconState();
	return result;
}

const QIcon &BaseIcon() {
	auto &cache = BaseIconCache();
	if (cache.resource.isEmpty()) {
		const auto standard = QString::fromLatin1(kStandardIconResource);
		const auto chosen = AppIconResource(SelectedAppIcon());
		const auto current = CurrentIconResource();
		// A season's variant wins; without one, the chosen icon.
		cache.resource = (current == standard) ? chosen : current;
		cache.icon = QIcon(cache.resource);
		if (cache.icon.availableSizes().isEmpty()) {
			// A variant that can't be read: the standard icon.
			cache.resource = standard;
			cache.icon = QIcon(cache.resource);
		}
	}
	return cache.icon;
}

BaseIconState &TrayBaseIconCache() {
	static auto result = BaseIconState();
	return result;
}

const QIcon &TrayBaseIcon() {
	auto &cache = TrayBaseIconCache();
	if (cache.resource.isEmpty()) {
		cache.resource = QString::fromLatin1((SelectedAppIcon() == AppIconStyle::Kawaii)
			? kKawaiiTrayIconResource
			: kTrayIconResource);
		cache.icon = QIcon(cache.resource);
		if (cache.icon.availableSizes().isEmpty()) {
			// Without the tray artwork (a broken build): the app's icon.
			cache.icon = BaseIcon();
		}
	}
	return cache.icon;
}

// The plane at its full size (the icon's own frame for this size), and the
// dot apart from it.
QImage PaintTray(int size, int unread, bool muted) {
	auto image = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const auto plane = TrayBaseIcon().pixmap(QSize(size, size), 1.);
	if (!plane.isNull()) {
		p.drawPixmap(QRect(0, 0, size, size), plane);
	}
	if (unread > 0) {
		const auto d = size * kTrayBadgeDiameter;
		const auto center = QPointF(size * kTrayBadgeCenter, size * kTrayBadgeCenter);
		p.setPen(Qt::NoPen);
		p.setBrush(muted ? QColor(0x88, 0x88, 0x88) : QColor(0xF2, 0x3C, 0x34));
		p.drawEllipse(center, d / 2., d / 2.);
	}
	return image;
}

// tdesktop's taskbar counter: a red circle (gray when muted) with the
// count in white, as large as the small icons Windows draws there.
QImage TaskbarBadgeImage(int count, int size, bool muted) {
	auto image = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::TextAntialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(muted ? QColor(0x8A, 0x8A, 0x8A) : QColor(0xF2, 0x3C, 0x34));
	p.drawEllipse(QRectF(0, 0, size, size));
	const auto text = (count > 99) ? u"99+"_q : QString::number(count);
	auto font = QFont(u"Segoe UI"_q);
	font.setBold(true);
	font.setPixelSize(std::max(int(size * (text.size() == 1 ? 0.72 : text.size() == 2 ? 0.6 : 0.44)), 6));
	p.setFont(font);
	p.setPen(Qt::white);
	p.drawText(QRect(0, 0, size, size), Qt::AlignCenter, text);
	return image;
}

} // namespace

void SetTaskbarBadge(QWidget *window, int count, bool muted) {
#ifdef Q_OS_WIN
	static ITaskbarList3 *list = nullptr;
	static auto tried = false;
	static auto shown = std::pair<int, bool>{ -1, false };
	if (!tried) {
		tried = true;
		if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list)))
			&& FAILED(list->HrInit())) {
			list->Release();
			list = nullptr;
		}
	}
	if (!list || !window) {
		return;
	}
	count = std::max(count, 0);
	if (shown == std::pair{ count, muted }) {
		return;
	}
	const auto hwnd = reinterpret_cast<HWND>(window->winId());
	auto result = S_OK;
	if (!count) {
		result = list->SetOverlayIcon(hwnd, nullptr, L"");
	} else {
		const auto size = std::max(GetSystemMetrics(SM_CXSMICON), 16);
		const auto icon = TaskbarBadgeImage(count, size, muted).toHICON();
		const auto description = u"%1 unread"_q.arg(count).toStdWString();
		result = list->SetOverlayIcon(hwnd, icon, description.c_str());
		DestroyIcon(icon);
	}
	// Before Windows made the taskbar button this fails: the next refresh
	// tries again.
	shown = SUCCEEDED(result) ? std::pair{ count, muted } : std::pair{ -1, false };
#endif
}

QImage TaskbarBadge(int count, int size, bool muted) {
	return TaskbarBadgeImage(count, size, muted);
}

void RefreshAppIconSource() {
	BaseIconCache() = BaseIconState();
	TrayBaseIconCache() = BaseIconState();
}

QString AppIconResource(AppIconStyle style) {
	return QString::fromLatin1((style == AppIconStyle::Kawaii)
		? kKawaiiIconResource
		: kStandardIconResource);
}

QIcon AppIcon() {
	return BaseIcon();
}

QImage TrayIconImage(int size, int unread, bool muted) {
	return PaintTray(size, unread, muted);
}

QString TrayTooltipText(int unread, TrayTooltipStyle style) {
	return (unread <= 0 || style == TrayTooltipStyle::NameOnly)
		? u"Whatagram"_q
		: (style == TrayTooltipStyle::Count)
		? u"Whatagram (%1)"_q.arg(unread)
		: u"Whatagram \u2014 %1 unread"_q.arg(unread);
}

QIcon TrayIcon(int unread, bool muted) {
	// The sizes Windows asks for at 100% to 200% scale.
	auto icon = QIcon();
	for (const auto size : { 16, 20, 24, 32, 40, 48, 64 }) {
		icon.addPixmap(QPixmap::fromImage(PaintTray(size, unread, muted)));
	}
	return icon;
}

void ForgetTrayIconStyle() {
	auto settings = Core::SettingsFile();
	if (settings.contains(u"tray/icon_style"_q)) {
		settings.remove(u"tray/icon_style"_q);
	}
}

Tray::Tray(std::function<void()> open, std::function<void(QPoint)> menu)
: _icon(std::make_unique<QSystemTrayIcon>())
, _open(std::move(open)) {
	ForgetTrayIconStyle();
	_icon->setToolTip(u"Whatagram"_q);
	connect(_icon.get(), &QSystemTrayIcon::activated, this, [=](QSystemTrayIcon::ActivationReason reason) {
		if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
			_open();
		} else if (reason == QSystemTrayIcon::Context && menu) {
			menu(QCursor::pos());
		}
	});
	connect(_icon.get(), &QSystemTrayIcon::messageClicked, this, [=] {
		if (const auto clicked = std::exchange(_clicked, nullptr)) {
			clicked();
		} else {
			_open();
		}
	});
	setUnread(0);
	_icon->show();
}

Tray::~Tray() = default;

bool Tray::Available() {
	return QSystemTrayIcon::isSystemTrayAvailable();
}

void Tray::setUnread(int count, bool muted) {
	const auto style = TrayTooltip();
	if (_unread == count && _muted == muted && _tooltipStyle == int(style)) {
		return;
	}
	if (_unread != count || _muted != muted) {
		_icon->setIcon(TrayIcon(count, muted));
	}
	_unread = count;
	_muted = muted;
	_tooltipStyle = int(style);
	_icon->setToolTip(TrayTooltipText(count, style));
}

void Tray::refreshIcon() {
	_icon->setIcon(TrayIcon(unread(), _muted));
}

void Tray::notify(const QString &title, const QString &text, std::function<void()> clicked) {
	_clicked = std::move(clicked);
	_icon->showMessage(title, text, TrayIcon(), 6000);
}

namespace {

// The current user's startup list; no admin rights, removable from Task
// Manager's Startup tab as well.
QSettings RunKey() {
	return QSettings(
		u"HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"_q,
		QSettings::NativeFormat);
}

QString AutostartCommand() {
	return u"\""_q
		+ QDir::toNativeSeparators(QCoreApplication::applicationFilePath())
		+ u"\" --autostart"_q;
}

} // namespace

bool Tray::AutostartEnabled() {
	return RunKey().contains(u"Whatagram"_q);
}

void Tray::SetAutostart(bool enabled) {
	auto key = RunKey();
	if (enabled) {
		key.setValue(u"Whatagram"_q, AutostartCommand());
	} else {
		key.remove(u"Whatagram"_q);
	}
}

void Tray::showHint(const QString &title, const QString &text) {
	_clicked = nullptr;
	_icon->showMessage(title, text, TrayIcon(), 4000);
}

void Tray::WriteIconPngs(const QString &folder) {
	QDir().mkpath(folder);
	for (const auto size : { 16, 24, 32, 48, 64, 128, 256 }) {
		BaseIcon().pixmap(QSize(size, size), 1.).save(folder + u"/icon_%1.png"_q.arg(size));
		PaintTray(size, 0, false).save(folder + u"/tray_%1.png"_q.arg(size));
		PaintTray(size, 3, false).save(folder + u"/tray_%1_unread.png"_q.arg(size));
		PaintTray(size, 3, true).save(folder + u"/tray_%1_muted.png"_q.arg(size));
		for (const auto count : { 3, 42, 120 }) {
			TaskbarBadgeImage(count, size, false).save(folder + u"/taskbar_%1_%2.png"_q.arg(size).arg(count));
		}
	}
}

void Tray::RefreshAutostart() {
	auto key = RunKey();
	const auto legacy = key.value(u"Telezap"_q).toString();
	const auto current = key.value(u"Whatagram"_q).toString();
	if (legacy.isEmpty() && current.isEmpty()) {
		return;
	}
	// The entry follows this exe only when the one it names is gone (moved
	// or uninstalled): running another copy (an old build, a portable zip)
	// must not take over autostart.
	const auto entry = current.isEmpty() ? legacy : current;
	const auto quoted = entry.startsWith(u'"');
	const auto end = quoted ? entry.indexOf(u'"', 1) : entry.indexOf(u' ');
	const auto target = quoted
		? entry.mid(1, std::max(int(end) - 1, 0))
		: (end < 0 ? entry : entry.left(end));
	key.remove(u"Telezap"_q);
	key.setValue(u"Whatagram"_q, QFileInfo::exists(target) ? entry : AutostartCommand());
}

} // namespace Window
