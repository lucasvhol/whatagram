// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/tray.h"

#include "window/seasonal.h"
#include "settings/settings_preferences.h"
#include "core/application.h"

#include <QtGui/QFontMetrics>
#include <QtGui/QPainter>
#include <cmath>
#include <QtGui/QPainterPath>
#include <QtCore/QEvent>
#include <QtCore/QFileInfo>
#include <QtCore/QAbstractNativeEventFilter>
#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QOperatingSystemVersion>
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

const auto kUnreadColor = QColor(0xF2, 0x3C, 0x34);
const auto kMutedColor = QColor(0x8A, 0x8A, 0x8A);

// The plane at its full size (the icon's own frame for this size), and the
// dot apart from it, in the corner and on whole pixels.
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
		const auto dot = TrayBadgeRect(size);
		const auto gap = TrayBadgeGap(size);
		p.setPen(Qt::NoPen);
		p.setBrush(Qt::black);
		p.setCompositionMode(QPainter::CompositionMode_DestinationOut);
		p.drawEllipse(dot.marginsAdded({ gap, gap, gap, gap }));
		p.setCompositionMode(QPainter::CompositionMode_SourceOver);
		p.setBrush(muted ? kMutedColor : kUnreadColor);
		p.drawEllipse(dot);
	}
	return image;
}

// The taskbar counter: a red pill (gray when muted) with the count in white.
// Windows puts this square over the icon's top right corner (new builds) or its
// bottom right one, so the pill takes only the square's own top right corner:
// there it leaves the plane's face visible in both.
QImage TaskbarBadgeImage(int count, int size, bool muted) {
	auto image = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::TextAntialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(muted ? kMutedColor : kUnreadColor);
	const auto text = (count > 99) ? u"99+"_q : QString::number(count);
	const auto pill = TaskbarBadgeRect(int(text.size()), size);
	p.drawRoundedRect(pill, pill.height() / 2., pill.height() / 2.);
	auto font = QFont(u"Segoe UI"_q);
	font.setBold(true);
	font.setPixelSize(std::max(qRound(size * (text.size() < 3 ? 0.62 : 0.5)), 7));
	if (text.size() > 2) {
		font.setLetterSpacing(QFont::AbsoluteSpacing, -size / 24.);
	}
	// Windows smooths text with colored edges, which show at this size: the
	// digits are drawn apart, with room around them, and used as a plain mask.
	auto digits = QImage(3 * size, 3 * size, QImage::Format_RGB32);
	digits.fill(Qt::black);
	auto q = QPainter(&digits);
	q.setFont(font);
	q.setPen(Qt::white);
	q.drawText(size, 2 * size, text);
	q.end();
	auto mask = QImage(digits.size(), QImage::Format_ARGB32_Premultiplied);
	auto ink = QRect();
	for (auto y = 0; y != digits.height(); ++y) {
		for (auto x = 0; x != digits.width(); ++x) {
			const auto pixel = digits.pixel(x, y);
			const auto shade = (qRed(pixel) + qGreen(pixel) + qBlue(pixel)) / 3;
			mask.setPixel(x, y, qRgba(shade, shade, shade, shade));
			if (shade > 127) {
				ink |= QRect(x, y, 1, 1);
			}
		}
	}
	// Centered by what was drawn: a font's own measures may be off by
	// pixels, and here each one shows.
	p.setClipRect(pill);
	p.drawImage(
		pill.x() + qRound((pill.width() - ink.width()) / 2.) - ink.x(),
		pill.y() + qRound((pill.height() - ink.height()) / 2.) - ink.y(),
		mask);
	return image;
}

// The counter the taskbar shows, and the one it should show.
struct TaskbarBadgeState {
	std::pair<int, bool> shown = { -1, false };
	std::pair<int, bool> wanted = { 0, false };
};

TaskbarBadgeState &BadgeState() {
	static auto result = TaskbarBadgeState();
	return result;
}

void RepeatTaskbarBadge(QWidget *window) {
	auto &state = BadgeState();
	state.shown = { -1, false };
	SetTaskbarBadge(window, state.wanted.first, state.wanted.second);
}

#ifdef Q_OS_WIN
class TaskbarIconKeeper final : public QObject, public QAbstractNativeEventFilter {
public:
	explicit TaskbarIconKeeper(QWidget *window)
	: QObject(window)
	, _window(window)
	, _buttonCreated(RegisterWindowMessageW(L"TaskbarButtonCreated")) {
		window->installEventFilter(this);
		qApp->installNativeEventFilter(this);
		schedule();
	}
	~TaskbarIconKeeper() {
		qApp->removeNativeEventFilter(this);
		if (_icon) {
			DestroyIcon(_icon);
		}
	}

	bool eventFilter(QObject *object, QEvent *e) override {
		const auto type = e->type();
		if (type == QEvent::WindowIconChange
			|| type == QEvent::DevicePixelRatioChange
			|| type == QEvent::WinIdChange) {
			schedule();
		} else if (type == QEvent::Show) {
			// Still hidden: Windows takes the icon when it makes the button.
			apply();
		}
		return QObject::eventFilter(object, e);
	}

	// The taskbar has made the window's button, at first or after Explorer
	// restarted: only now it takes the counter.
	bool nativeEventFilter(const QByteArray &, void *message, qintptr *) override {
		const auto msg = static_cast<MSG*>(message);
		if (_buttonCreated
			&& msg->message == _buttonCreated
			&& _window->testAttribute(Qt::WA_WState_Created)
			&& msg->hwnd == reinterpret_cast<HWND>(_window->winId())) {
			schedule();
			QMetaObject::invokeMethod(this, [=] { RepeatTaskbarBadge(_window); }, Qt::QueuedConnection);
		}
		return false;
	}

private:
	void schedule() { // after Qt has set its own
		if (!std::exchange(_scheduled, true)) {
			QMetaObject::invokeMethod(this, [=] { apply(); }, Qt::QueuedConnection);
		}
	}
	void apply() {
		_scheduled = false;
		if (!_window->testAttribute(Qt::WA_WState_Created)) {
			return; // shown later
		}
		const auto hwnd = reinterpret_cast<HWND>(_window->winId());
		const auto side = TaskbarIconSize(int(GetDpiForWindow(hwnd)));
		const auto icon = AppIcon().pixmap(QSize(side, side), 1.).toImage().toHICON();
		if (!icon) {
			return;
		}
		SendMessage(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
		if (const auto old = std::exchange(_icon, icon)) {
			DestroyIcon(old);
		}
	}

	QWidget *_window = nullptr;
	const UINT _buttonCreated = 0;
	HICON _icon = nullptr;
	bool _scheduled = false;
};
#endif

} // namespace

int TaskbarIconSize(int dpi) {
	return qRound(24 * std::max(dpi, 96) / 96.);
}

void KeepTaskbarIconSharp(QWidget *window) {
#ifdef Q_OS_WIN
	new TaskbarIconKeeper(window);
#endif
}

void SetTaskbarBadge(QWidget *window, int count, bool muted) {
#ifdef Q_OS_WIN
	static ITaskbarList3 *list = nullptr;
	static auto tried = false;
	if (!tried) {
		tried = true;
		if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&list)))
			&& FAILED(list->HrInit())) {
			list->Release();
			list = nullptr;
		}
	}
	count = std::max(count, 0);
	auto &shown = BadgeState().shown;
	BadgeState().wanted = { count, muted };
	if (!list || !window) {
		return;
	}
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

QRect TrayBadgeRect(int size) {
	// Rounded down: a pixel more is a third of a small icon, near its smile.
	const auto side = std::max(int(size * 0.32), 5);
	return QRect(size - side, size - side, side, side);
}

int TrayBadgeGap(int size) {
	return std::max(qRound(size * 0.06), 1);
}

QRect TaskbarBadgeRect(int length, int size) {
	const auto height = qRound(size * 0.6875); // 11 of 16 pixels
	const auto width = (length <= 1) ? height : (length == 2) ? qRound(size * 0.875) : size;
	return QRect(size - width, 0, width, height);
}

bool TaskbarBadgeOnTop() {
	return QOperatingSystemVersion::current().microVersion() >= 26300;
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
	for (const auto size : { 16, 20, 24, 28, 32, 40, 48, 64 }) {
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
