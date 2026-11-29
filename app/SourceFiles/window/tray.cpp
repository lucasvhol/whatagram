// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QSettings>
#include <QtGui/QCursor>
#include <QtWidgets/QSystemTrayIcon>

namespace Window {
namespace {

QPixmap Paint(int size, int unread) {
	auto pixmap = QPixmap(size, size);
	pixmap.fill(Qt::transparent);
	auto p = QPainter(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	// Whatagram: WhatsApp's green, a white bubble, and Telegram's paper
	// plane in it.
	auto gradient = QLinearGradient(0, 0, size, size);
	gradient.setColorAt(0., QColor(0x3d, 0xd9, 0x8c));
	gradient.setColorAt(1., QColor(0x0f, 0x9d, 0x80));
	p.setBrush(gradient);
	p.drawEllipse(QRectF(0, 0, size, size));
	const auto s = size / 64.;
	auto bubble = QPainterPath();
	bubble.addRoundedRect(QRectF(15 * s, 17 * s, 34 * s, 24 * s), 8 * s, 8 * s);
	auto tail = QPainterPath();
	tail.moveTo(22 * s, 38 * s);
	tail.lineTo(19 * s, 48 * s);
	tail.lineTo(31 * s, 40 * s);
	tail.closeSubpath();
	p.setBrush(Qt::white);
	p.drawPath(bubble.united(tail));
	if (size >= 20) {
		auto plane = QPainterPath();
		plane.moveTo(22 * s, 29.5 * s);
		plane.lineTo(42 * s, 22 * s);
		plane.lineTo(37 * s, 37 * s);
		plane.lineTo(31.5 * s, 32.5 * s);
		plane.lineTo(29 * s, 36 * s);
		plane.lineTo(28.5 * s, 31.5 * s);
		plane.closeSubpath();
		p.setBrush(QColor(0x12, 0xa5, 0x84));
		p.drawPath(plane);
	}
	if (unread > 0) {
		// Badge, bottom right (tdesktop: red, or gray when all muted).
		const auto text = (unread > 99) ? u"99+"_q : QString::number(unread);
		const auto h = size * 0.55;
		auto font = QFont();
		font.setPixelSize(int(h * 0.7));
		font.setBold(true);
		const auto w = std::max(h, QFontMetricsF(font).horizontalAdvance(text) + h * 0.45);
		const auto r = QRectF(size - w, size - h, w, h);
		p.setBrush(QColor(0xe5, 0x39, 0x35));
		p.drawRoundedRect(r, h / 2, h / 2);
		p.setFont(font);
		p.setPen(Qt::white);
		p.drawText(r, Qt::AlignCenter, text);
	}
	return pixmap;
}

} // namespace

QIcon AppIcon(int unread, bool muted) {
	auto icon = QIcon();
	for (const auto size : { 16, 20, 24, 32, 48, 64, 256 }) {
		icon.addPixmap(Paint(size, unread));
	}
	return icon;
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
	_icon->setIcon(AppIcon(count));
	_icon->setToolTip(count > 0
		? u"Whatagram \u2014 %1 unread"_q.arg(count)
		: u"Whatagram"_q);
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
		Paint(size, 0).save(folder + u"/icon_%1.png"_q.arg(size));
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
