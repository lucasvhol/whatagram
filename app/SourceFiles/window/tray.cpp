// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include "window/seasonal.h"
#include "core/application.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QSettings>
#include <QtGui/QCursor>
#include <QtWidgets/QSystemTrayIcon>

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

QPixmap Paint(const QIcon &baseIcon, int size, int unread, bool muted = false) {
	auto pixmap = QPixmap(size, size);
	pixmap.fill(Qt::transparent);
	auto p = QPainter(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const auto base = baseIcon.pixmap(size, size);
	if (!base.isNull()) {
		p.drawPixmap(0, 0, size, size, base);
	} else {
		p.setPen(Qt::NoPen);
		auto gradient = QLinearGradient(0, 0, size, size);
		gradient.setColorAt(0., QColor(0x3d, 0xd9, 0x8c));
		gradient.setColorAt(1., QColor(0x0f, 0x9d, 0x80));
		p.setBrush(gradient);
		p.drawEllipse(QRectF(0, 0, size, size));
	}
	p.setPen(Qt::NoPen);
	if (unread > 0) {
		// Telegram's style: a small dot at the bottom, not a count (green,
		// or gray when everything unread is muted), with a ring that keeps
		// it apart from the icon on any taskbar.
		const auto d = std::max(size * 0.34, 5.);
		const auto ring = std::max(size * 0.06, 1.);
		const auto r = QRectF(size - d - ring, size - d - ring, d, d);
		p.setBrush(QColor(0x18, 0x18, 0x18));
		p.drawEllipse(r.adjusted(-ring, -ring, ring, ring));
		p.setBrush(muted ? QColor(0x8A, 0x8A, 0x8A) : QColor(0x2B, 0xC4, 0x6A));
		p.drawEllipse(r);
	}
	return pixmap;
}

} // namespace

void RefreshAppIconSource() {
	BaseIconCache() = BaseIconState();
}

QIcon WithBadge(const QIcon &base, int unread, bool muted) {
	if (unread <= 0 && !base.availableSizes().isEmpty()) {
		return base;
	}
	auto icon = QIcon();
	for (const auto size : { 16, 20, 24, 32, 48, 64, 256 }) {
		icon.addPixmap(Paint(base, size, unread, muted));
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
	case TrayIconStyle::Default: return u"App icon"_q;
	case TrayIconStyle::GradientBadge: return u"Gradient badge"_q;
	case TrayIconStyle::GradientPlane: return u"Gradient"_q;
	case TrayIconStyle::WhitePlane: return u"White"_q;
	case TrayIconStyle::Monochrome: return u"Monochrome"_q;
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
	return WithBadge(TrayStyleIcon(CurrentTrayIconStyle()), unread, muted);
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

void Tray::setUnread(int count) {
	if (_unread == count) {
		return;
	}
	_unread = count;
	_icon->setIcon(TrayIcon(count));
	_icon->setToolTip(count > 0
		? u"Whatagram \u2014 %1 unread"_q.arg(count)
		: u"Whatagram"_q);
}

void Tray::refreshIcon() {
	_icon->setIcon(TrayIcon(_unread));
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
	}
}

void Tray::RefreshAutostart() {
	auto key = RunKey();
	if (key.contains(u"Telezap"_q) || key.contains(u"Whatagram"_q)) {
		// The former name's entry moves; either points at this exe.
		key.remove(u"Telezap"_q);
		key.setValue(u"Whatagram"_q, AutostartCommand());
	}
}

} // namespace Window
