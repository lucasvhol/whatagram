// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QSettings>
#include <QtWidgets/QMenu>
#include <QtWidgets/QSystemTrayIcon>

namespace Window {
namespace {

QPixmap Paint(int size, int unread) {
	auto pixmap = QPixmap(size, size);
	pixmap.fill(Qt::transparent);
	auto p = QPainter(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x40, 0xa7, 0xe3)); // windowBgActive
	p.drawEllipse(QRectF(0, 0, size, size));
	// A white speech bubble.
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

Tray::Tray(std::function<void()> open, std::function<void()> quit, std::function<void()> settings)
: _icon(std::make_unique<QSystemTrayIcon>())
, _menu(std::make_unique<QMenu>())
, _open(std::move(open)) {
	_menu->addAction(u"Open Telezap"_q, [=] { _open(); });
	_menu->addAction(u"Settings..."_q, std::move(settings));
	_menu->addSeparator();
	_menu->addAction(u"Quit Telezap"_q, std::move(quit));
	_icon->setContextMenu(_menu.get());
	_icon->setToolTip(u"Telezap"_q);
	connect(_icon.get(), &QSystemTrayIcon::activated, this, [=](QSystemTrayIcon::ActivationReason reason) {
		if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
			_open();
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
		? u"Telezap — %1 unread"_q.arg(count)
		: u"Telezap"_q);
}

void Tray::notify(const QString &title, const QString &text, std::function<void()> clicked) {
	_clicked = std::move(clicked);
	_icon->showMessage(title, text, AppIcon(), 6000);
}

void Tray::setNativeToggle(bool checked, std::function<void(bool)> changed) {
	const auto separator = _menu->actions().value(1);
	auto action = new QAction(u"Use Windows notifications"_q, _menu.get());
	action->setCheckable(true);
	action->setChecked(checked);
	connect(action, &QAction::toggled, this, [=](bool on) { changed(on); });
	_menu->insertAction(separator, action);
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
	return RunKey().value(u"Telezap"_q).toString() == AutostartCommand();
}

void Tray::SetAutostart(bool enabled) {
	auto key = RunKey();
	if (enabled) {
		key.setValue(u"Telezap"_q, AutostartCommand());
	} else {
		key.remove(u"Telezap"_q);
	}
}

void Tray::addAutostartToggle() {
	const auto separator = _menu->actions().value(_menu->actions().size() - 2);
	auto action = new QAction(u"Launch when Windows starts"_q, _menu.get());
	action->setCheckable(true);
	action->setChecked(AutostartEnabled());
	connect(action, &QAction::toggled, this, [](bool on) { SetAutostart(on); });
	_menu->insertAction(separator, action);
}

void Tray::showHint(const QString &title, const QString &text) {
	_clicked = nullptr;
	_icon->showMessage(title, text, AppIcon(), 4000);
}

} // namespace Window
