// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include "window/seasonal.h"
#include "core/application.h"

#include <QtGui/QPainter>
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
		cache.resource = CurrentIconResource();
		cache.icon = QIcon(cache.resource);
		if (cache.icon.availableSizes().isEmpty()) {
			// A seasonal variant that can't be read: the standard icon.
			cache.resource = QString::fromLatin1(kStandardIconResource);
			cache.icon = QIcon(cache.resource);
		}
	}
	return cache.icon;
}

// `shrink`: the icon's share of the square while the dot shows. A bare
// plane keeps its full size and the dot is cut into it, as Telegram's.
QPixmap Paint(const QIcon &baseIcon, int size, int unread, bool muted = false, double shrink = 0.8) {
	auto pixmap = QPixmap(size, size);
	pixmap.fill(Qt::transparent);
	auto p = QPainter(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	// Telegram's tray: a small dot below the plane's wing, tdesktop's
	// counter red, or gray when everything unread is muted.
	const auto badge = (unread > 0);
	const auto inner = badge ? int(std::lround(size * shrink)) : size;
	const auto origin = QPoint(size - inner, 0);
	const auto base = baseIcon.pixmap(inner, inner);
	if (!base.isNull()) {
		p.drawPixmap(origin.x(), origin.y(), inner, inner, base);
	} else {
		p.setPen(Qt::NoPen);
		auto gradient = QLinearGradient(0, 0, size, size);
		gradient.setColorAt(0., QColor(0x3d, 0xd9, 0x8c));
		gradient.setColorAt(1., QColor(0x0f, 0x9d, 0x80));
		p.setBrush(gradient);
		p.drawEllipse(QRectF(origin, QSizeF(inner, inner)));
	}
	if (badge) {
		const auto d = std::max(size * 0.27, 4.);
		const auto dot = QRectF(size * 0.1, size - d - size * 0.06, d, d);
		const auto gap = std::max(size * 0.07, 1.);
		p.setPen(Qt::NoPen);
		// A transparent ring cut into the icon keeps the dot apart from it.
		p.setCompositionMode(QPainter::CompositionMode_Clear);
		p.setBrush(Qt::black);
		p.drawEllipse(dot.adjusted(-gap, -gap, gap, gap));
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		p.setBrush(muted ? QColor(0x88, 0x88, 0x88) : QColor(0xF2, 0x3C, 0x34));
		p.drawEllipse(dot);
	}
	return pixmap;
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

void RefreshAppIconSource() {
	BaseIconCache() = BaseIconState();
}

[[nodiscard]] double TrayShrink(TrayIconStyle style) {
	switch (style) {
	case TrayIconStyle::GradientPlane:
	case TrayIconStyle::WhitePlane:
	case TrayIconStyle::Monochrome: return 1.;
	default: return 0.8;
	}
}

QIcon WithBadge(const QIcon &base, int unread, bool muted, double shrink = 0.8) {
	if (unread <= 0 && !base.availableSizes().isEmpty()) {
		return base;
	}
	auto icon = QIcon();
	for (const auto size : { 16, 20, 24, 32, 48, 64, 256 }) {
		icon.addPixmap(Paint(base, size, unread, muted, shrink));
	}
	return icon;
}

QIcon AppIcon(int unread, bool muted) {
	return WithBadge(BaseIcon(), unread, muted);
}

TrayIconStyle CurrentTrayIconStyle() {
	const auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	const auto value = settings.value(u"tray/icon_style"_q, 0).toInt();
	return TrayIconStyle(std::clamp(value, 0, int(TrayIconStyle::Monochrome)));
}

void SetTrayIconStyle(TrayIconStyle style) {
	auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	settings.setValue(u"tray/icon_style"_q, int(style));
}

QString TrayIconStyleName(TrayIconStyle style) {
	switch (style) {
	case TrayIconStyle::Default: return u"Default"_q;
	case TrayIconStyle::GradientBadge: return u"Badge"_q;
	case TrayIconStyle::GradientPlane: return u"Gradient"_q;
	case TrayIconStyle::WhitePlane: return u"White"_q;
	case TrayIconStyle::Monochrome: return u"Mono"_q;
	}
	return QString();
}

QIcon TrayStyleIcon(TrayIconStyle style) {
	const auto resource = [&] {
		switch (style) {
		case TrayIconStyle::Default: return QString();
		case TrayIconStyle::GradientBadge: return u":/app/tray/whatagram_tray_gradient_badge.ico"_q;
		case TrayIconStyle::GradientPlane: return u":/app/tray/whatagram_tray_gradient_plane.ico"_q;
		case TrayIconStyle::WhitePlane: return u":/app/tray/whatagram_tray_white_plane.ico"_q;
		case TrayIconStyle::Monochrome: return u":/app/tray/whatagram_tray_monochrome.ico"_q;
		}
		return QString();
	}();
	if (resource.isEmpty()) {
		return BaseIcon();
	}
	auto icon = QIcon(resource);
	return icon.availableSizes().isEmpty() ? BaseIcon() : icon;
}

QIcon TrayIcon(int unread, bool muted) {
	const auto style = CurrentTrayIconStyle();
	return WithBadge(TrayStyleIcon(style), unread, muted, TrayShrink(style));
}

Tray::Tray(std::function<void()> open, std::function<void(QPoint)> menu)
: _icon(std::make_unique<QSystemTrayIcon>())
, _open(std::move(open)) {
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
	if (_unread == count && _muted == muted) {
		return;
	}
	_unread = count;
	_muted = muted;
	_icon->setIcon(TrayIcon(count, muted));
	_icon->setToolTip(count > 0
		? u"Whatagram \u2014 %1 unread"_q.arg(count)
		: u"Whatagram"_q);
}

void Tray::refreshIcon() {
	_icon->setIcon(TrayIcon(_unread, _muted));
}

void Tray::notify(const QString &title, const QString &text, std::function<void()> clicked) {
	_clicked = std::move(clicked);
	_icon->showMessage(title, text, AppIcon(), 6000);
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
	_icon->showMessage(title, text, AppIcon(), 4000);
}

void Tray::WriteIconPngs(const QString &folder) {
	QDir().mkpath(folder);
	for (const auto size : { 16, 24, 32, 48, 64, 128, 256 }) {
		Paint(BaseIcon(), size, 0).save(folder + u"/icon_%1.png"_q.arg(size));
		Paint(BaseIcon(), size, 3).save(folder + u"/icon_%1_unread.png"_q.arg(size));
		for (auto style = 0; style <= int(TrayIconStyle::Monochrome); ++style) {
			Paint(TrayStyleIcon(TrayIconStyle(style)), size, 3, false, TrayShrink(TrayIconStyle(style)))
				.save(folder + u"/tray_%1_%2_unread.png"_q.arg(style).arg(size));
		}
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
