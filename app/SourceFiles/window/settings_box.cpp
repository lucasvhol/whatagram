// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"
#include "dialogs/category_editor.h"
#include "window/feedback.h"
#include "window/sound.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "core/application.h"
#include "window/theme.h"
#include "window/tray.h"
#include "window/background.h"
#include "window/auto_download.h"
#include "window/confirm_box.h"
#include "window/link_preview.h"
#include "window/group_boxes.h"
#include "window/seasonal.h"
#include "window/window_slide_animation.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/qt_object_factory.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/slide_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QProcess>
#include <QtCore/QStandardPaths>
#include <QtCore/QRegularExpression>
#include <QtCore/QLocale>
#include <QtGui/QCursor>
#include <QtGui/QDesktopServices>
#include <QtWidgets/QToolTip>
#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QAudioFormat>
#include <QtMultimedia/QAudioSource>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QCameraDevice>
#include <QtMultimedia/QMediaCaptureSession>
#include <QtMultimedia/QMediaDevices>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtCore/QSettings>
#include <QtCore/QScopedValueRollback>
#include <QtCore/QTimer>
#include <QtGui/QAccessibilityHints>
#include <QtGui/QPainterPath>
#include <QtGui/QStyleHints>
#include <QtGui/QtEvents>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QGraphicsEffect>
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Window {
namespace {

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

constexpr auto kScales = std::array{ 100, 125, 150, 175, 200 };
constexpr auto kSlideDuration = crl::time(240);

// Telegram style uses tdesktop's own Settings metrics (settings.style,
// info.style): a 392px layer (infoDesiredWidth), 40px rows (settingsButton
// padding 10/10 around a 20px line) and the 96px horizontal cover.
bool TelegramLook() {
	return Ui::Whatagram::TelegramAnimationProfile();
}

int SettingsPanelWidth() {
	return TelegramLook() ? style::ConvertScale(392) : st::settingsWidth;
}

int SettingsRowHeight() {
	return TelegramLook() ? style::ConvertScale(40) : st::settingsRowHeight;
}

int SettingsCoverHeight() {
	// settingsPhotoTop + infoProfilePhotoSize + settingsPhotoBottom.
	return TelegramLook() ? style::ConvertScale(8 + 72 + 16) : st::settingsCoverHeight;
}

// tdesktop's ToggleView and RadioView run for st::universalDuration (120).
crl::time ToggleDuration() {
	return Ui::Whatagram::TelegramAnimationProfile() ? 120 : 150;
}
QWidget *CapturingSettingsPage = nullptr;

class SettingsSlide final : public Ui::RpWidget {
public:
	SettingsSlide(QWidget *parent, QPixmap from, QPixmap to, bool forward, Fn<void()> done)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _forward(forward)
	, _done(std::move(done)) {
		setGeometry(parent->rect());
		setFocusPolicy(Qt::StrongFocus);
		parent->installEventFilter(this);
		style::PaletteChanged() | rpl::on_next([=] { finish(); }, lifetime());
		show();
		raise();
		setFocus();
		if (Ui::Whatagram::TelegramAnimationProfile()) {
			// Info::LayerWidget: the layer's height follows the new
			// section's over slideDuration (linear) while it slides.
			_height.start([=] { update(); }, 0., 1., kSlideDuration, anim::linear);
			_telegram = std::make_unique<Window::SlideAnimation>();
			_telegram->setDirection(forward ? Window::SlideDirection::FromRight : Window::SlideDirection::FromLeft);
			_telegram->setPixmaps(_from, _to);
			_telegram->setRepaintCallback([=] { update(); });
			_telegram->setFinishedCallback([=] { finish(); });
			_telegram->start();
			return;
		}
		_slide.setSnapshots(_from, _to);
		_slide.start(!forward, [=] {
			if (_slide.animating()) {
				update();
			} else {
				finish();
			}
		}, kSlideDuration);
	}

protected:
	bool eventFilter(QObject *object, QEvent *event) override {
		if (object == parentWidget()
			&& (event->type() == QEvent::Resize
				|| event->type() == QEvent::Hide
				|| event->type() == QEvent::DevicePixelRatioChange
				|| event->type() == QEvent::ScreenChangeInternal)) {
			finish();
		}
		return false;
	}

	void mousePressEvent(QMouseEvent *event) override { event->accept(); }
	void mouseReleaseEvent(QMouseEvent *event) override { event->accept(); }
	void wheelEvent(QWheelEvent *event) override { event->accept(); }
	void keyPressEvent(QKeyEvent *event) override { event->accept(); }

	void paintEvent(QPaintEvent *) override {
		const auto state = _slide.state();
		const auto progress = _telegram
			? _height.value(1.)
			: (_forward ? state.rightProgress : state.leftProgress);
		const auto from = _from.deviceIndependentSize();
		const auto to = _to.deviceIndependentSize();
		const auto w = anim::interpolate(qRound(from.width()), qRound(to.width()), progress);
		const auto h = anim::interpolate(qRound(from.height()), qRound(to.height()), progress);
		const auto panel = QRect(
			(width() - w) / 2,
			_telegram ? TelegramLayerTop(height()) : (height() - h) / 2,
			w,
			h);
		auto p = QPainter(this);
		Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(panel), st::forwardRadius, st::forwardRadius);
		p.setClipPath(clip);
		if (_telegram) {
			// Telegram Desktop's own Window::SlideAnimation paints the pages.
			p.translate(panel.topLeft());
			_telegram->paintContents(p);
			return;
		}
		const auto direction = _forward ? 1 : -1;
		const auto entering = direction * qRound(w * (1. - progress));
		const auto departing = -direction * qRound(w * progress / 3.);
		const auto seam = panel.x() + (_forward ? entering : w + entering);
		const auto left = QRect(panel.x(), panel.y(), seam - panel.x(), h);
		const auto right = QRect(seam, panel.y(), panel.x() + w - seam, h);
		const auto paintPage = [&](const QPixmap &frame, int offset, QRect area) {
			p.save();
			p.setClipRect(area, Qt::IntersectClip);
			p.drawPixmap(
				QRect(panel.x() + offset, panel.y(), w, qRound(frame.deviceIndependentSize().height())),
				frame,
				frame.rect());
			p.restore();
		};
		paintPage(_from, departing, _forward ? left : right);
		paintPage(_to, entering, _forward ? right : left);
	}

private:
	void finish() {
		if (auto done = std::exchange(_done, {})) {
			parentWidget()->removeEventFilter(this);
			parentWidget()->update(); // no stale slide pixels left behind
			hide();
			deleteLater();
			done();
		}
	}

	std::unique_ptr<Window::SlideAnimation> _telegram;
	Ui::Animations::Simple _height;
	QPixmap _from;
	QPixmap _to;
	bool _forward;
	Fn<void()> _done;
	Ui::SlideAnimation _slide;
};

// Telegram style: tdesktop's SlideWrap. When a page is rebuilt in place
// (a toggle shows or hides rows), the rows that changed open or close over
// slideWrapDuration (150ms, linear) and everything under them moves with
// them, the panel growing or shrinking to fit.
class SettingsReveal final : public Ui::RpWidget {
public:
	// The rows that open (or close) and everything under them, painted
	// over the page while the box's panel grows or shrinks; the rows
	// above stay live.
	SettingsReveal(
		QWidget *parent,
		QPixmap from,
		QPixmap to,
		Fn<QRect()> body,
		Fn<int()> scrollTop,
		Fn<float64()> progress)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _body(std::move(body))
	, _scrollTop(std::move(scrollTop))
	, _progress(std::move(progress)) {
		measure();
		setAttribute(Qt::WA_TransparentForMouseEvents);
		refresh();
		show();
		raise();
	}

	[[nodiscard]] bool changed() const {
		return _fromMiddle != _toMiddle;
	}

	void refresh() {
		const auto body = _body();
		const auto cut = body.y() + std::max(_top - _scrollTop(), 0);
		setGeometry(body.x(), cut, body.width(), std::max(body.y() + body.height() - cut, 0));
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override {
		const auto t = _progress();
		const auto middle = anim::interpolate(_fromMiddle, _toMiddle, t);
		auto p = QPainter(this);
		p.fillRect(rect(), st::boxBg);
		const auto y0 = (_body().y() - y()) - _scrollTop();
		const auto part = [&](const QPixmap &frame, int sourceY, int targetY, int height) {
			if (height > 0) {
				const auto r = frame.devicePixelRatio();
				p.drawPixmap(
					QRect(0, y0 + targetY, width(), height),
					frame,
					QRect(0, qRound(sourceY * r), frame.width(), qRound(height * r)));
			}
		};
		const auto &inner = (_toMiddle >= _fromMiddle) ? _to : _from;
		part(inner, _top, _top, middle);
		part(_to, _top + _toMiddle, _top + middle, _bottom);
	}

private:
	void measure() {
		const auto a = _from.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
		const auto b = _to.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
		const auto ratio = _to.devicePixelRatio();
		const auto fromH = qRound(a.height() / ratio);
		const auto toH = qRound(b.height() / ratio);
		if (a.width() != b.width() || a.isNull() || b.isNull()) {
			_fromMiddle = fromH;
			_toMiddle = toH;
			return;
		}
		const auto bytes = size_t(a.width()) * 4;
		const auto same = [&](int ya, int yb) {
			return !memcmp(a.constScanLine(ya), b.constScanLine(yb), bytes);
		};
		auto top = 0;
		const auto common = std::min(a.height(), b.height());
		const auto kSettle = int(8 * ratio);
		while (true) {
			while (top < common && same(top, top)) {
				++top;
			}
			if (top >= common) {
				break;
			}
			// A band that changed in place (the clicked row's switch)
			// with matching lines under it stays live, above the reveal.
			auto end = top;
			while (end < common && !same(end, end)) {
				++end;
			}
			auto settled = 0;
			while (end + settled < common
				&& settled < kSettle
				&& same(end + settled, end + settled)) {
				++settled;
			}
			if (settled < kSettle) {
				break;
			}
			top = end + settled;
		}
		auto bottom = 0;
		while (bottom < common - top
			&& same(a.height() - 1 - bottom, b.height() - 1 - bottom)) {
			++bottom;
		}
		_top = int(top / ratio);
		_bottom = int(bottom / ratio);
		_fromMiddle = std::max(fromH - _top - _bottom, 0);
		_toMiddle = std::max(toH - _top - _bottom, 0);
	}

	QPixmap _from;
	QPixmap _to;
	Fn<QRect()> _body;
	Fn<int()> _scrollTop;
	Fn<float64()> _progress;
	int _top = 0;
	int _bottom = 0;
	int _fromMiddle = 0;
	int _toMiddle = 0;
};

rpl::event_stream<> &Changes() {
	static auto result = rpl::event_stream<>();
	return result;
}

void SetBool(const QString &key, bool value) {
	auto settings = Settings();
	settings.setValue(key, value);
	Changes().fire({});
}

void RepaintAll() {
	for (const auto widget : QApplication::allWidgets()) {
		widget->update();
	}
}

} // namespace

void PaintToggle(QPainter &p, QRectF track, double on) {
	auto hq = PainterHighQualityEnabler(p);
	auto color = anim::color(st::windowSubTextFg, st::windowActiveTextFg, on);
	color.setAlphaF(0.45);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawRoundedRect(track, track.height() / 2., track.height() / 2.);
	const auto knob = 20.;
	const auto x = track.x() - 2 + (track.width() - knob + 4) * on;
	p.setBrush(anim::color(st::windowBg, st::windowActiveTextFg, on));
	p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 1.5));
	p.drawEllipse(QRectF(x, track.center().y() - knob / 2., knob, knob));
}

QString PrivacyValueName(const QString &value) {
	if (value == u"all"_q) return u"Everybody"_q;
	if (value == u"contacts"_q) return u"My Contacts"_q;
	if (value == u"contact_blacklist"_q) return u"My Contacts Except\u2026"_q;
	if (value == u"none"_q) return u"Nobody"_q;
	if (value == u"match_last_seen"_q) return u"Same as Last Seen"_q;
	return value;
}

bool NotificationPreview() {
	return Settings().value(u"notifications/preview"_q, true).toBool();
}

int SavedScale() {
	return Settings().value(u"ui/scale"_q, 0).toInt();
}

bool SendWithEnter() {
	return Settings().value(u"chats/send_enter"_q, true).toBool();
}

bool SendTypingStatus() {
	return Settings().value(u"chats/send_typing"_q, true).toBool();
}

QString MessageSound() {
	return Settings().value(u"notifications/message_sound"_q, u"telegram"_q).toString();
}

QString MentionSound() {
	return Settings().value(u"notifications/mention_sound"_q, u"pidgin-alert"_q).toString();
}

QString AudioSound() {
	return Settings().value(u"notifications/audio_sound"_q, u"telegram"_q).toString();
}

QString VideoSound() {
	return Settings().value(u"notifications/video_sound"_q, u"telegram"_q).toString();
}

bool GroupSounds() {
	return Settings().value(u"notifications/group_sounds"_q, true).toBool();
}

bool NotificationSound() {
	return Settings().value(u"notifications/sound"_q, true).toBool();
}

rpl::producer<> SettingsChanges() {
	return Changes().events();
}

void NotifySettingsChanged() {
	Changes().fire({});
}

ArchivePlace ArchiveDisplay() {
	const auto value = Settings().value(u"dialogs/archive"_q, 0).toInt();
	return (value == 1) ? ArchivePlace::Collapsed
		: (value == 2) ? ArchivePlace::MainMenu
		: (value == 3) ? ArchivePlace::TopButton
		: ArchivePlace::List;
}

int SavedDialogsWidth() {
	return Settings().value(u"ui/dialogs_width"_q, 0).toInt();
}

void SaveDialogsWidth(int width) {
	auto settings = Settings();
	settings.setValue(u"ui/dialogs_width"_q, width);
}

bool Flag(const QString &key, bool fallback) {
	return Settings().value(key, fallback).toBool();
}

bool DesktopNotifications() { return Flag(u"notifications/desktop"_q, true); }
bool NotifyAllAccounts() { return Flag(u"notifications/all_accounts"_q, true); }
bool NotifyPrivateChats() { return Flag(u"notifications/private"_q, true); }
bool NotifyGroups() { return Flag(u"notifications/groups"_q, true); }
bool NotifyShowName() { return Flag(u"notifications/show_name"_q, true); }
bool FlashTaskbar() { return Flag(u"notifications/flash"_q, true); }
bool AcceptCallsHere() { return Flag(u"calls/accept"_q, true); }
int NotifyCorner() { return std::clamp(Settings().value(u"notifications/corner"_q, 0).toInt(), 0, 3); }
int NotifyMaxShown() { return std::clamp(Settings().value(u"notifications/count"_q, 3).toInt(), 1, 5); }
bool BadgeIncludesMuted() { return Flag(u"badge/muted"_q, false); }
bool BadgeCountsMessages() { return Flag(u"badge/messages"_q, true); }
bool TitleCounter() { return Flag(u"badge/title"_q, true); }
bool TaskbarCounter() { return Flag(u"badge/taskbar"_q, false); }
bool StartMinimized() { return Flag(u"advanced/start_minimized"_q, false); }
bool CloseToTray() { return Flag(u"advanced/close_to_tray"_q, true); }
bool AnimationsEnabled() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
	const auto systemEnabled = QGuiApplication::styleHints()->accessibility()->motionPreference()
		!= Qt::MotionPreference::ReducedMotion;
#else
	const auto systemEnabled = true;
#endif
	return Flag(u"advanced/animations"_q, systemEnabled);
}
int DoubleClickAction() { return std::clamp(Settings().value(u"chats/double_click"_q, 1).toInt(), 0, 2); }

bool SendStatusViewReceipts() { return Flag(u"privacy/status_view_receipts"_q, true); }
bool GhostMode() { return Flag(u"privacy/ghost"_q, false); }
bool ScreenPrivacy() { return Flag(u"privacy/screen"_q, false); }
bool CleanOldMedia() { return Flag(u"data/clean_old"_q, false); }
bool PrivateGroupReads() { return Flag(u"privacy/private_group_reads"_q, false); }
bool ModernLook() { return Flag(u"appearance/modern"_q, false); }
bool NativeWindowFrame() { return Flag(u"advanced/native_window_frame"_q, false); }
bool CategoryBarShown() { return Flag(u"dialogs/category_bar"_q, true); }
bool CallEchoSuppression() { return Flag(u"calls/echo_suppression"_q, true); }
bool TelegramAnimationStyle() { return Flag(u"advanced/telegram_animations"_q, false); }
namespace {

// The built-in categories in their default order; the phone's lists
// ("label:<id>") go before Status.
const auto kBuiltinCategories = std::array{
	u"unread"_q,
	u"personal"_q,
	u"groups"_q,
	u"communities"_q,
	u"favorites"_q,
	u"channels"_q,
	u"status"_q,
};

// Before the order and hidden lists, each tab had its own switch
// ("dialogs/category_<name>"), and the phone's lists one between them.
void MigrateCategories(QSettings &s) {
	if (s.contains(u"dialogs/category_hidden"_q)) {
		return;
	}
	auto hidden = QStringList();
	for (const auto &name : kBuiltinCategories) {
		auto key = u"dialogs/category_"_q + name;
		if (name == u"status"_q
			&& !s.contains(key)
			&& s.contains(u"dialogs/status_tab"_q)) {
			key = u"dialogs/status_tab"_q;
		}
		if (!s.value(key, true).toBool()) {
			hidden.push_back(name);
		}
	}
	if (!s.value(u"dialogs/category_labels"_q, true).toBool()) {
		s.setValue(u"dialogs/category_new_labels_hidden"_q, true);
	}
	s.setValue(u"dialogs/category_hidden"_q, hidden);
}

} // namespace

QStringList CategoryOrder(const QStringList &labels) {
	auto s = Settings();
	auto order = s.value(u"dialogs/category_order"_q).toStringList();
	// Built-ins added after the order was saved go to their default place.
	for (auto i = 0; i != int(kBuiltinCategories.size()); ++i) {
		const auto &name = kBuiltinCategories[i];
		if (order.contains(name)) {
			continue;
		}
		auto at = int(order.size());
		for (auto j = i + 1; j != int(kBuiltinCategories.size()); ++j) {
			if (const auto next = order.indexOf(kBuiltinCategories[j]); next >= 0) {
				at = next;
				break;
			}
		}
		order.insert(at, name);
	}
	// New lists from the phone go before Status (or at the end).
	for (const auto &label : labels) {
		const auto key = u"label:"_q + label;
		if (!order.contains(key)) {
			const auto status = order.indexOf(u"status"_q);
			order.insert((status == order.size() - 1) ? status : order.size(), key);
		}
	}
	return order;
}

void SetCategoryOrder(const QStringList &order) {
	auto s = Settings();
	s.setValue(u"dialogs/category_order"_q, order);
	Changes().fire({});
}

bool CategoryShown(const QString &key) {
	auto s = Settings();
	MigrateCategories(s);
	if (key == u"status"_q && !StatusEnabled()) {
		return false;
	}
	if (s.value(u"dialogs/category_hidden"_q).toStringList().contains(key)) {
		return false;
	}
	if (key.startsWith(u"label:"_q)
		&& s.value(u"dialogs/category_new_labels_hidden"_q, false).toBool()) {
		// The phone's lists were hidden as a whole: only those shown
		// one by one since then.
		return s.value(u"dialogs/category_shown_labels"_q).toStringList().contains(key);
	}
	return true;
}

void SetCategoryShown(const QString &key, bool shown) {
	auto s = Settings();
	MigrateCategories(s);
	auto hidden = s.value(u"dialogs/category_hidden"_q).toStringList();
	hidden.removeAll(key);
	if (!shown) {
		hidden.push_back(key);
	}
	s.setValue(u"dialogs/category_hidden"_q, hidden);
	if (key.startsWith(u"label:"_q)) {
		auto labels = s.value(u"dialogs/category_shown_labels"_q).toStringList();
		labels.removeAll(key);
		if (shown) {
			labels.push_back(key);
		}
		s.setValue(u"dialogs/category_shown_labels"_q, labels);
	}
	Changes().fire({});
}

std::vector<CategoryInfo> Categories(
		const std::vector<std::pair<QString, QString>> &labels,
		bool favorites) {
	auto ids = QStringList();
	for (const auto &[id, name] : labels) {
		ids.push_back(id);
	}
	auto result = std::vector<CategoryInfo>();
	for (const auto &key : CategoryOrder(ids)) {
		auto info = CategoryInfo{ .key = key, .shown = CategoryShown(key) };
		if (key.startsWith(u"label:"_q)) {
			const auto id = key.mid(6);
			const auto i = ranges::find(labels, id, &std::pair<QString, QString>::first);
			if (i == end(labels)) {
				continue; // deleted on the phone
			}
			info.title = i->second;
		} else if (key == u"unread"_q) {
			info.title = u"Unread"_q;
		} else if (key == u"personal"_q) {
			info.title = u"Personal"_q;
		} else if (key == u"groups"_q) {
			info.title = u"Groups"_q;
		} else if (key == u"communities"_q) {
			info.title = u"Communities"_q;
		} else if (key == u"favorites"_q) {
			info.title = u"Favorites"_q;
			info.available = favorites;
		} else if (key == u"channels"_q) {
			info.title = u"Channels"_q;
		} else if (key == u"status"_q) {
			info.title = u"Status"_q;
			info.available = StatusEnabled();
		} else {
			continue;
		}
		result.push_back(std::move(info));
	}
	return result;
}

bool StatusEnabled() { return Flag(u"status/enabled"_q, true); }
bool StatusRingsShown() {
	return StatusEnabled() && Flag(u"dialogs/status_rings"_q, true);
}
bool StatusTabShown() {
	return CategoryShown(u"status"_q);
}
bool AutoSidebarResize() { return Flag(u"dialogs/auto_sidebar_resize"_q, true); }
bool StickerSounds() { return Flag(u"stickers/sounds"_q, true); }
bool MainMenuItemShown(const QString &key) {
	if (key == u"status"_q && !StatusEnabled()) {
		return false;
	}
	return Flag(u"menu/show_"_q + key, true);
}
void SetMainMenuItemShown(const QString &key, bool shown) {
	SetBool(u"menu/show_"_q + key, shown);
}
bool NotificationsPaused() {
	const auto s = Settings();
	const auto paused = s.value(u"notifications/paused"_q, false).toBool();
	if (!paused) {
		return false;
	}
	const auto until = s.value(u"notifications/paused_until"_q, 0).toLongLong();
	if (until > 0 && QDateTime::currentSecsSinceEpoch() >= until) {
		auto mutableSettings = Settings();
		mutableSettings.setValue(u"notifications/paused"_q, false);
		mutableSettings.remove(u"notifications/paused_until"_q);
		Changes().fire({});
		return false;
	}
	return true;
}

int64_t NotificationsPausedUntil() {
	return NotificationsPaused()
		? Settings().value(u"notifications/paused_until"_q, 0).toLongLong()
		: 0;
}

void SetNotificationsPaused(bool paused) {
	auto s = Settings();
	s.setValue(u"notifications/paused"_q, paused);
	if (!paused) {
		s.remove(u"notifications/paused_until"_q);
	}
	Changes().fire({});
}

void SetNotificationsPausedUntil(int64_t untilSecs) {
	auto s = Settings();
	s.setValue(u"notifications/paused"_q, true);
	if (untilSecs > 0) {
		s.setValue(u"notifications/paused_until"_q, qlonglong(untilSecs));
	} else {
		s.remove(u"notifications/paused_until"_q);
	}
	Changes().fire({});
}

void SetScreenPrivacy(bool on) {
	SetBool(u"privacy/screen"_q, on);
}

namespace {
constexpr auto kPrivacyParts = std::array{ "previews", "messages", "media", "names", "avatars" };

QString PrivacyPartKey(PrivacyPart part) {
	return u"privacy/screen_"_q + QString::fromLatin1(kPrivacyParts[int(part)]);
}

auto &PrivacyParts() {
	static auto value = [] {
		auto settings = Settings();
		auto result = std::array<bool, kPrivacyParts.size()>();
		for (auto i = 0; i != int(result.size()); ++i) {
			result[i] = settings.value(PrivacyPartKey(PrivacyPart(i)), true).toBool();
		}
		return result;
	}();
	return value;
}
} // namespace

bool ScreenPrivacyHides(PrivacyPart part) {
	return PrivacyParts()[int(part)];
}

bool CapitalizeFirstLetter() {
	return Flag(u"chats/capitalize_first"_q, false);
}

bool FormatAsYouType() {
	return Flag(u"chats/format_as_you_type"_q, false);
}

bool SyncGroupReadsWithoutReceipts() {
	return Flag(u"privacy/sync_group_reads_without_receipts"_q, false);
}

int KeepDeleted() { return std::clamp(Settings().value(u"chats/keep_deleted"_q, 0).toInt(), 0, 2); }

int MessageSpacing() {
	return std::clamp(Settings().value(u"chats/message_spacing"_q, 0).toInt(), 0, 16);
}

bool MessagesOnLeft() {
	return Settings().value(u"chats/all_left"_q, false).toBool();
}

void SetArchiveDisplay(ArchivePlace place) {
	auto settings = Settings();
	settings.setValue(u"dialogs/archive"_q, int(place));
	Changes().fire({});
}

int NotificationVolume() {
	return std::clamp(Settings().value(u"notifications/volume"_q, 100).toInt(), 0, 100);
}

QString DownloadPath() {
	const auto saved = Settings().value(u"data/download_path"_q).toString().trimmed();
	if (!saved.isEmpty()) {
		return saved;
	}
	return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

bool AskDownloadPath() {
	return Settings().value(u"data/ask_download_path"_q, true).toBool();
}

bool StickerAnimationsEnabled() {
	return Settings().value(u"animations/stickers"_q, true).toBool();
}

bool GifAnimationsEnabled() {
	return Settings().value(u"animations/gifs"_q, true).toBool();
}

bool ChatEffectsAnimationsEnabled() {
	return Settings().value(u"animations/chat_effects"_q, true).toBool();
}

bool ReduceAnimationsOnBattery() {
	return Settings().value(u"advanced/reduce_on_battery"_q, true).toBool();
}

namespace {

struct PowerStatus {
	bool onBattery = false;
	bool batterySaver = false;
	int percent = -1;
};

PowerStatus ReadPowerStatus() {
	auto result = PowerStatus{};
#ifdef Q_OS_WIN
	SYSTEM_POWER_STATUS sps{};
	if (GetSystemPowerStatus(&sps)) {
		result.onBattery = (sps.ACLineStatus == 0);
		result.batterySaver = (sps.SystemStatusFlag & 1) != 0;
		if (sps.BatteryLifePercent <= 100) {
			result.percent = int(sps.BatteryLifePercent);
		}
	}
#endif
	return result;
}

} // namespace

bool EffectiveAnimationsEnabled() {
	if (!AnimationsEnabled()) {
		return false;
	}
	if (ReduceAnimationsOnBattery() && ReadPowerStatus().batterySaver) {
		return false;
	}
	return true;
}

QByteArray SelectedAudioOutputId() {
	return QByteArray::fromHex(Settings().value(u"audio/output_device_id"_q).toByteArray());
}

QByteArray SelectedAudioInputId() {
	return QByteArray::fromHex(Settings().value(u"audio/input_device_id"_q).toByteArray());
}

QByteArray SelectedCameraId() {
	return QByteArray::fromHex(Settings().value(u"video/camera_id"_q).toByteArray());
}

namespace {

constexpr auto kSearchBarHeight = 40;

class MicTestWidget final : public Ui::RpWidget {
public:
	MicTestWidget(QWidget *parent, const QAudioDevice &device)
	: RpWidget(parent) {
		resize(280, 24);
		if (device.isNull()) {
			_unavailable = true;
			return;
		}
		auto fmt = device.preferredFormat();
		fmt.setSampleFormat(QAudioFormat::Int16);
		if (!device.isFormatSupported(fmt)) {
			fmt = device.preferredFormat();
		}
		_format = fmt;
		_source = std::make_unique<QAudioSource>(device, fmt);
		_io = _source->start();
		if (!_io) {
			_unavailable = true;
			return;
		}
		connect(_io, &QIODevice::readyRead, this, [=] {
			if (!_io) {
				return;
			}
			const auto data = _io->readAll();
			if (data.size() < 2) {
				return;
			}
			auto peak = 0.;
			if (_format.sampleFormat() == QAudioFormat::Int16) {
				const auto count = int(data.size() / sizeof(qint16));
				const auto *samples = reinterpret_cast<const qint16*>(data.constData());
				for (auto i = 0; i < count; ++i) {
					peak = std::max(peak, std::abs(samples[i]) / 32768.);
				}
			} else if (_format.sampleFormat() == QAudioFormat::Float) {
				const auto count = int(data.size() / sizeof(float));
				const auto *samples = reinterpret_cast<const float*>(data.constData());
				for (auto i = 0; i < count; ++i) {
					peak = std::max(peak, double(std::abs(samples[i])));
				}
			}
			_level = std::clamp(std::max(peak, _level * 0.72), 0., 1.);
			update();
		});
	}

	~MicTestWidget() override {
		if (_source) {
			_source->stop();
			_source.reset();
		}
	}

protected:
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		if (_unavailable) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, u"No microphone available"_q);
			return;
		}
		const auto track = QRectF(0, (height() - 8) / 2., width(), 8);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(track, 4, 4);
		if (_level > 0.01) {
			p.setBrush(st::activeButtonBg);
			p.drawRoundedRect(QRectF(track.x(), track.y(), std::max(8., track.width() * _level), track.height()), 4, 4);
		}
	}

private:
	QAudioFormat _format;
	std::unique_ptr<QAudioSource> _source;
	QIODevice *_io = nullptr;
	double _level = 0.;
	bool _unavailable = false;
};

class CameraPreviewWidget final : public Ui::RpWidget {
public:
	CameraPreviewWidget(QWidget *parent, const QCameraDevice &device)
	: RpWidget(parent) {
		resize(280, 158);
		if (device.isNull()) {
			return;
		}
		_camera = std::make_unique<QCamera>(device);
		_sink = std::make_unique<QVideoSink>();
		_session.setCamera(_camera.get());
		_session.setVideoSink(_sink.get());
		connect(_sink.get(), &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
			auto copy = frame;
			const auto img = copy.toImage();
			if (!img.isNull()) {
				_frame = img.mirrored(true, false);
				update();
			}
		});
		_camera->start();
	}

	~CameraPreviewWidget() override {
		if (_camera) {
			_camera->stop();
			_session.setCamera(nullptr);
			_session.setVideoSink(nullptr);
			_camera.reset();
			_sink.reset();
		}
	}

protected:
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRoundedRect(rect(), 8, 8);
		p.setClipPath(path);
		p.fillRect(rect(), st::windowBgOver);
		if (_frame.isNull()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect(), Qt::AlignCenter, _camera ? u"Starting camera\u2026"_q : u"No camera available"_q);
			return;
		}
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(rect(), _frame, Ui::Whatagram::CoverSourceRect(_frame.size(), size()));
	}

private:
	std::unique_ptr<QCamera> _camera;
	std::unique_ptr<QVideoSink> _sink;
	QMediaCaptureSession _session;
	QImage _frame;
};

class SettingsFooterWidget final : public Ui::RpWidget {
public:
	explicit SettingsFooterWidget(QWidget *parent)
	: RpWidget(parent) {
		setMouseTracking(true);
		resize(340, 8 + Ui::Whatagram::AppFooterHeight() + 8);
	}

protected:
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
		Ui::Whatagram::PaintAppFooter(p, bounds, st::boxBg->c, _hover, 1.);
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
		const auto over = Ui::Whatagram::AppFooterHitTest(bounds, e->pos());
		if (_hover != over) {
			_hover = over;
			setCursor(over != Ui::Whatagram::FooterLink::None ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *) override {
		if (_hover != Ui::Whatagram::FooterLink::None) {
			_hover = Ui::Whatagram::FooterLink::None;
			update();
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
		const auto hit = Ui::Whatagram::AppFooterHitTest(bounds, e->pos());
		Ui::Whatagram::OpenAppFooterLink(hit);
	}

private:
	Ui::Whatagram::FooterLink _hover = Ui::Whatagram::FooterLink::None;
};

} // namespace

// One settings page: a cover, section headers, icon rows (tdesktop's
// Settings buttons, with a ripple) and rows of option widgets.
class SettingsPage final : public Ui::RpWidget {
public:
	explicit SettingsPage(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
	}

	void addCover(Fn<Bridge::Profile()> profile, Fn<QByteArray()> picture, Fn<void()> click) {
		_entries.push_back({ .type = Type::Cover, .click = std::move(click) });
		_profile = std::move(profile);
		_coverPicture = std::move(picture);
	}
	void addHeader(const QString &text) {
		_entries.push_back({ .type = Type::Header, .text = text });
	}
	void addRow(const style::icon *icon, const QString &text, Fn<QString()> value, Fn<void()> click) {
		_entries.push_back({
			.type = Type::Row,
			.text = text,
			.icon = icon,
			.value = std::move(value),
			.click = std::move(click),
		});
	}
	// Widgets created with this page as their parent, side by side.
	void addWidgets(std::vector<QWidget*> widgets, int columnWidth = 0, int indent = 0) {
		auto entry = Entry{ .type = Type::Widgets, .columnWidth = columnWidth, .indent = indent };
		for (const auto widget : widgets) {
			entry.widgets.push_back(widget);
			widget->show();
		}
		_entries.push_back(std::move(entry));
	}
	void addDivider() {
		_entries.push_back({ .type = Type::Divider });
	}
	// tdesktop's settings rows: the whole row toggles a switch on its right.
	void addToggle(const style::icon *icon, const QString &text, Fn<bool()> value, Fn<void(bool)> set, bool enabled = true) {
		auto entry = Entry{
			.type = Type::Toggle,
			.text = text,
			.icon = icon,
			.checked = std::move(value),
			.toggled = std::move(set),
			.enabled = enabled,
		};
		entry.animation = std::make_shared<Ui::Animations::Simple>();
		_entries.push_back(std::move(entry));
	}
	// One of several choices: a radio circle on the left.
	void addRadio(const QString &text, Fn<bool()> checked, Fn<void()> choose) {
		auto entry = Entry{ .type = Type::Radio, .text = text, .click = std::move(choose), .checked = std::move(checked) };
		entry.animation = std::make_shared<Ui::Animations::Simple>();
		_entries.push_back(std::move(entry));
	}
	// An action in the accent color ("Choose from file").
	void addButton(const style::icon *icon, const QString &text, Fn<void()> click, bool attention = false) {
		auto entry = Entry{ .type = Type::Button, .text = text, .icon = icon, .click = std::move(click) };
		entry.attention = attention;
		_entries.push_back(std::move(entry));
	}
	// Gray explanation under a group of rows.
	void addDescription(const QString &text) {
		_entries.push_back({ .type = Type::Description, .text = text });
	}
	// tdesktop's discrete slider (interface scale).
	void addSlider(std::vector<int> values, Fn<int()> current, Fn<void(int)> set, bool percent = true) {
		_entries.push_back({
			.type = Type::Slider,
			.enabled = percent, // labels in percent
			.values = std::move(values),
			.sliderValue = std::move(current),
			.sliderSet = std::move(set),
		});
		_entries.back().animation = std::make_shared<Ui::Animations::Simple>();
	}
	// tdesktop's notification position: a screen with its four corners.
	void addCorners(Fn<int()> current, Fn<void(int)> set) {
		_entries.push_back({
			.type = Type::Corners,
			.sliderValue = std::move(current),
			.sliderSet = std::move(set),
		});
	}
	struct Tile {
		QString label;
		Fn<void(QPainter&, QRect)> paint;
		Fn<bool()> selected;
		Fn<void()> choose;
	};
	// Previews to pick from (chat backgrounds).
	void addTiles(std::vector<Tile> tiles) {
		_entries.push_back({ .type = Type::Tiles, .tiles = std::move(tiles) });
	}
	void addFooter(const QString &text) {
		_entries.push_back({ .type = Type::Footer, .text = text });
	}
	void relayout() {
		resizeToWidth(width());
		update();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		const auto &padding = st::settingsPadding;
		auto y = 0;
		for (auto &entry : _entries) {
			entry.top = y;
			switch (entry.type) {
			case Type::Cover: entry.height = SettingsCoverHeight(); break;
			case Type::Corners: entry.height = st::settingsCornersHeight; break;
			case Type::Header: entry.height = st::settingsSectionHeight + 4; break;
			case Type::Row: entry.height = SettingsRowHeight(); break;
			case Type::Divider: entry.height = st::infoDividerHeight + 2 * 6; break;
			case Type::Footer: entry.height = 44; break;
			case Type::Toggle:
			case Type::Radio:
			case Type::Button: entry.height = SettingsRowHeight(); break;
			case Type::Description: {
				const auto w = newWidth - padding.left() - padding.right();
				entry.height = QFontMetrics(st::normalFont->f).boundingRect(
					QRect(0, 0, std::max(w, 1), 10000),
					Qt::TextWordWrap,
					entry.text).height() + 8 + 14;
			} break;
			case Type::Slider: entry.height = st::settingsSliderHeight; break;
			case Type::Tiles: {
				const auto grid = TileGrid(int(entry.tiles.size()), newWidth);
				const auto rows = (int(entry.tiles.size()) + grid.cols - 1) / grid.cols;
				entry.height = rows * (grid.size + 32) + 8;
			} break;
			case Type::Widgets: {
				auto x = padding.left() + entry.indent;
				auto height = 0;
				auto fullWidthEntry = false;
				for (const auto &widget : entry.widgets) {
					if (!widget || widget->isHidden()) {
						continue;
					}
					if (const auto preview = dynamic_cast<Ui::SeasonalPreview*>(widget.data())) {
						// The seasonal preview card spans the row.
						const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
						preview->resize(w, preview->height());
						preview->moveToLeft(padding.left(), y + 4, newWidth);
						entry.height = preview->height() + 14;
						fullWidthEntry = true;
						break;
					}
					if (const auto footer = dynamic_cast<SettingsFooterWidget*>(widget.data())) {
						// Centered on the whole page, whatever its width.
						footer->resize(std::max(newWidth, 1), footer->height());
						footer->moveToLeft(0, y, newWidth);
						entry.height = footer->height();
						fullWidthEntry = true;
						break;
					}
					if (const auto cards = dynamic_cast<Ui::Whatagram::MessageLayoutCards*>(widget.data())) {
						// The two layout cards span the row, like the tiles above.
						const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
						cards->resize(w, cards->height()); // its height follows the width
						cards->moveToLeft(padding.left(), y + 4, newWidth);
						entry.height = cards->height() + 14;
						fullWidthEntry = true;
						break;
					}
					if (const auto editor = dynamic_cast<Dialogs::CategoryEditor*>(widget.data())) {
						editor->resizeToWidth(newWidth);
						editor->moveToLeft(0, y, newWidth);
						entry.height = editor->height();
						fullWidthEntry = true;
						break;
					}
					if (const auto packs = dynamic_cast<SoundPackSelector*>(widget.data())) {
						packs->resizeToWidth(newWidth);
						packs->moveToLeft(0, y, newWidth);
						entry.height = packs->height();
						fullWidthEntry = true;
						break;
					}
					const auto rp = static_cast<Ui::RpWidget*>(widget.data());
					if (const auto checkbox = dynamic_cast<Ui::Checkbox*>(widget.data()); checkbox && !entry.columnWidth) {
						checkbox->resizeToNaturalWidth(newWidth - padding.left() - padding.right());
					}
					const auto margins = rp->getMargins();
					rp->moveToLeft(x, y + 4, newWidth); // margins are its own
					height = std::max(height, rp->heightNoMargins());
					x += entry.columnWidth ? entry.columnWidth : (rp->width() - margins.left() - margins.right() + 16);
				}
				if (!fullWidthEntry) {
					entry.height = height ? (height + 14) : 0;
				}
			} break;
			}
			y += entry.height;
		}
		return y + 6;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		const auto &padding = st::settingsPadding;
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			const auto rect = QRect(0, entry.top, width(), entry.height);
			if (!rect.intersects(e->rect())) {
				continue;
			}
			const auto clickable = (entry.type == Type::Row)
				|| (entry.type == Type::Cover)
				|| (entry.type == Type::Radio)
				|| (entry.type == Type::Button)
				|| (entry.type == Type::Toggle && entry.enabled);
			if (clickable) {
				if (const auto over = _hover.value(i); over > 0.) {
					p.fillRect(rect, anim::color(st::boxBg, st::windowBgOver, over));
				}
			}
			if (clickable && _ripple && i == _rippleIndex) {
				_ripple->paint(p, 0, entry.top, width());
				if (_ripple->empty()) {
					_ripple.reset();
				}
			}
			switch (entry.type) {
			case Type::Cover: {
				// tdesktop's settings cover: the photo centered, the name
				// and the number under it.
				const auto profile = _profile ? _profile() : Bridge::Profile();
				const auto telegram = TelegramLook();
				// Telegram style: Settings::Cover, the 72px photo at the
				// left, name / phone / username to its right.
				const auto size = telegram ? style::ConvertScale(72) : st::settingsCoverPhoto;
				const auto top = entry.top + (telegram ? style::ConvertScale(8) : st::settingsCoverPhotoTop);
				const auto x = telegram ? style::ConvertScale(22) : (width() - size) / 2;
				const auto name = profile.name.isEmpty() ? u"My profile"_q : profile.name;
				const auto picBytes = _coverPicture ? _coverPicture() : QByteArray();
				auto pic = QImage();
				if (!picBytes.isEmpty()) {
					pic.loadFromData(picBytes);
				}
				if (!pic.isNull()) {
					auto clip = QPainterPath();
					clip.addEllipse(QRectF(x, top, size, size));
					p.save();
					p.setClipPath(clip);
					auto hq = PainterHighQualityEnabler(p);
					p.drawImage(QRect(x, top, size, size), pic);
					p.restore();
				} else {
					Ui::Whatagram::PaintInitialsUserpic(
						p,
						x,
						top,
						size,
						profile.jid.isEmpty() ? u"me"_q : profile.jid,
						name);
				}
				if (telegram) {
					const auto left = style::ConvertScale(112); // settingsNameLeft
					const auto available = std::max(width() - left - padding.right(), 1);
					const auto &nameFont = st::settingsTelegramCoverNameFont;
					p.setFont(nameFont);
					p.setPen(st::windowBoldFg);
					p.drawText(left, entry.top + style::ConvertScale(12) + nameFont->ascent, nameFont->elided(name, available));
					p.setFont(st::normalFont);
					p.setPen(st::windowFg);
					const auto phone = profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(profile.jid);
					p.drawText(left, entry.top + style::ConvertScale(37) + st::normalFont->ascent, st::normalFont->elided(phone, available));
					p.setPen(st::windowSubTextFg);
					const auto about = profile.about.isEmpty() ? u"Add about"_q : profile.about;
					p.drawText(left, entry.top + style::ConvertScale(58) + st::normalFont->ascent, st::normalFont->elided(about, available));
					break;
				}
				const auto available = width() - padding.left() - padding.right();
				const auto nameTop = top + size + st::settingsCoverNameSkip;
				p.setFont(st::settingsCoverNameFont);
				p.setPen(st::windowBoldFg);
				p.drawText(
					QRect(padding.left(), nameTop, available, st::settingsCoverNameFont->height),
					Qt::AlignHCenter | Qt::AlignTop,
					st::settingsCoverNameFont->elided(name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				const auto phone = profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(profile.jid);
				p.drawText(
					QRect(padding.left(), nameTop + st::settingsCoverNameFont->height + 2, available, st::normalFont->height),
					Qt::AlignHCenter | Qt::AlignTop,
					phone);
			} break;
			case Type::Corners: paintCorners(p, entry); break;
			case Type::Header:
				p.setFont(st::semiboldFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(
					padding.left(),
					entry.top + entry.height - 6 - st::semiboldFont->descent,
					entry.text);
				break;
			case Type::Row: {
				if (entry.icon) {
					entry.icon->paint(
						p,
						padding.left() - 2,
						entry.top + (entry.height - entry.icon->height()) / 2,
						width());
				}
				const auto left = padding.left() + (entry.icon ? st::settingsRowTextLeft : 0);
				const auto value = entry.value ? entry.value() : QString();
				const auto valueWidth = st::normalFont->width(value);
				p.setFont(st::normalFont);
				p.setPen(st::windowActiveTextFg);
				const auto baseline = entry.top + (entry.height - st::normalFont->height) / 2 + st::normalFont->ascent;
				p.drawText(width() - padding.right() - valueWidth, baseline, value);
				p.setPen(st::windowBoldFg);
				p.setFont(st::settingsRowFont);
				p.drawText(
					left,
					entry.top + (entry.height - st::settingsRowFont->height) / 2 + st::settingsRowFont->ascent,
					st::settingsRowFont->elided(entry.text, width() - left - padding.right() - valueWidth - 12));
			} break;
			case Type::Divider: {
				const auto bandTop = entry.top + 6;
				const auto bandH = std::max(entry.height - 12, st::infoDividerHeight);
				p.fillRect(0, bandTop, width(), bandH, st::boxDividerBg);
				p.fillRect(0, bandTop, width(), st::lineWidth, st::shadowFg);
				p.fillRect(0, bandTop + bandH - st::lineWidth, width(), st::lineWidth, st::shadowFg);
			} break;
			case Type::Toggle: {
				const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
				auto left = padding.left();
				if (entry.icon) {
					entry.icon->paint(p, padding.left() - 2, entry.top + (entry.height - entry.icon->height()) / 2, width());
					left += st::settingsRowTextLeft;
				}
				p.setOpacity(entry.enabled ? 1. : 0.5);
				p.setFont(st::settingsRowFont);
				p.setPen(st::windowBoldFg);
				const auto switchLeft = width() - padding.right() - st::settingsToggleWidth;
				p.drawText(
					QRect(left, entry.top, switchLeft - 12 - left, entry.height),
					Qt::AlignVCenter | Qt::AlignLeft,
					st::settingsRowFont->elided(entry.text, switchLeft - 12 - left));
				PaintToggle(p, QRectF(switchLeft, entry.top + (entry.height - 14) / 2., st::settingsToggleWidth, 14), on);
				p.setOpacity(1.);
			} break;
			case Type::Radio: {
				const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
				auto hq = PainterHighQualityEnabler(p);
				const auto r = 9.;
				const auto c = QPointF(padding.left() + r, entry.top + entry.height / 2.);
				p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 2.));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(c, r, r);
				if (on > 0.) {
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowActiveTextFg);
					p.drawEllipse(c, 5. * on, 5. * on);
				}
				p.setFont(st::settingsRowFont);
				p.setPen(st::windowBoldFg);
				p.drawText(
					QRect(padding.left() + 2 * int(r) + 16, entry.top, width(), entry.height),
					Qt::AlignVCenter | Qt::AlignLeft,
					entry.text);
			} break;
			case Type::Button: {
				auto left = padding.left();
				if (entry.icon) {
					entry.icon->paint(p, padding.left() - 2, entry.top + (entry.height - entry.icon->height()) / 2, width());
					left += st::settingsRowTextLeft;
				}
				p.setFont(st::settingsRowFont);
				p.setPen(entry.attention ? st::attentionButtonFg : st::windowActiveTextFg);
				p.drawText(QRect(left, entry.top, width(), entry.height), Qt::AlignVCenter | Qt::AlignLeft, entry.text);
			} break;
			case Type::Description: {
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(padding.left(), entry.top + 8, width() - padding.left() - padding.right(), entry.height - 8),
					Qt::TextWordWrap,
					entry.text);
			} break;
			case Type::Slider: paintSlider(p, entry); break;
			case Type::Tiles: paintTiles(p, entry); break;
			case Type::Footer:
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(rect, Qt::AlignCenter, entry.text);
				break;
			case Type::Widgets:
				break;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		if (_sliding >= 0) {
			slideTo(_sliding, e->pos().x());
			return;
		}
		if (tileAt(e->pos()).first >= 0) {
			setCursor(style::cur_pointer);
			if (_over != -1) {
				_over = -1;
				update();
			}
			return;
		}
		if (sliderAt(e->pos()) >= 0 || cornerAt(e->pos()).first >= 0) {
			setCursor(style::cur_pointer);
			return;
		}
		const auto over = entryAt(e->pos());
		if (_over != over) {
			_over = over;
			_hover.setOver((over >= 0) ? std::optional{ over } : std::nullopt, [=] { update(); });
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		_hover.clear([=] { update(); });
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (const auto slider = sliderAt(e->pos()); slider >= 0) {
			_sliding = slider;
			slideTo(slider, e->pos().x(), true);
			return;
		}
		if (const auto [entry, corner] = cornerAt(e->pos()); entry >= 0) {
			const auto prev = _entries[entry].sliderValue();
			if (prev != corner) {
				_cornerFrom = prev;
				_entries[entry].sliderSet(corner);
				_cornerAnim.start([=] { update(); }, 0., 1., 140, anim::easeOutCirc);
				update();
			}
			return;
		}
		if (const auto [entry, tile] = tileAt(e->pos()); entry >= 0) {
			_pressedTile = { entry, tile };
			return;
		}
		const auto index = entryAt(e->pos());
		if (index < 0) {
			return;
		}
		const auto &entry = _entries[index];
		_rippleIndex = index;
		_ripple = std::make_unique<Ui::RippleAnimation>(
			st::defaultRippleAnimation,
			Ui::RippleAnimation::RectMask(QSize(width(), entry.height)),
			[=] { update(); });
		_ripple->add(e->pos() - QPoint(0, entry.top));
		_pressed = index;
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (std::exchange(_sliding, -1) >= 0) {
			return;
		}
		if (const auto pressed = std::exchange(_pressedTile, { -1, -1 }); pressed.first >= 0) {
			if (tileAt(e->pos()) == pressed) {
				const auto choose = _entries[pressed.first].tiles[pressed.second].choose;
				const auto weak = QPointer<SettingsPage>(this);
				QTimer::singleShot(0, this, [=] {
					choose();
					if (weak) {
						weak->update();
					}
				});
			}
			return;
		}
		if (_ripple) {
			_ripple->lastStop();
		}
		const auto pressed = std::exchange(_pressed, -1);
		if (pressed >= 0 && pressed == entryAt(e->pos())) {
			auto &entry = _entries[pressed];
			if (entry.type == Type::Toggle) {
				const auto on = !entry.checked();
				entry.animation->start([=] { update(); }, on ? 0. : 1., on ? 1. : 0., ToggleDuration());
				entry.toggled(on);
				return;
			} else if (entry.type == Type::Radio) {
				// Only its own group: the radios next to it.
				const auto fade = [&](int i) {
					auto &other = _entries[i];
					if (other.checked()) {
						other.animation->start([=] { update(); }, 1., 0., ToggleDuration());
					}
				};
				for (auto i = pressed - 1; i >= 0 && _entries[i].type == Type::Radio; --i) {
					fade(i);
				}
				for (auto i = pressed + 1; i < int(_entries.size()) && _entries[i].type == Type::Radio; ++i) {
					fade(i);
				}
				entry.animation->start([=] { update(); }, 0., 1., ToggleDuration());
			}
			// After the release finishes: the callback may replace us.
			const auto click = entry.click;
			if (click) {
				// The click may replace this page (a sub-page): touch
				// nothing of it afterwards.
				const auto weak = QPointer<SettingsPage>(this);
				QTimer::singleShot(0, this, [=] {
					click();
					if (weak) {
						weak->update();
					}
				});
			}
		}
	}

private:
	enum class Type {
		Cover,
		Header,
		Row,
		Widgets,
		Divider,
		Footer,
		Toggle,
		Radio,
		Button,
		Description,
		Slider,
		Tiles,
		Corners,
	};
	struct Entry {
		Type type = Type::Row;
		QString text;
		const style::icon *icon = nullptr;
		Fn<QString()> value;
		Fn<void()> click;
		std::vector<QPointer<QWidget>> widgets;
		int columnWidth = 0;
		int indent = 0;
		int top = 0;
		int height = 0;
		Fn<bool()> checked;
		Fn<void(bool)> toggled;
		bool enabled = true;
		bool attention = false; // a destructive action, in red
		std::shared_ptr<Ui::Animations::Simple> animation;
		std::vector<int> values;
		Fn<int()> sliderValue;
		Fn<void(int)> sliderSet;
		std::vector<Tile> tiles;
	};

	[[nodiscard]] QRect sliderTrack(const Entry &entry) const {
		const auto &padding = st::settingsPadding;
		return QRect(padding.left() + 6, entry.top + st::settingsSliderHeight - 22, width() - padding.left() - padding.right() - 12, 4);
	}
	[[nodiscard]] int sliderAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			if (entry.type == Type::Slider
				&& sliderTrack(entry).adjusted(-10, -14, 10, 14).contains(point)) {
				return i;
			}
		}
		return -1;
	}
	void slideTo(int index, int x, bool animated = false) {
		const auto &entry = _entries[index];
		const auto track = sliderTrack(entry);
		const auto count = int(entry.values.size());
		if (count < 2) {
			return;
		}
		const auto step = track.width() / double(count - 1);
		const auto k = std::clamp(int(std::round((x - track.x()) / step)), 0, count - 1);
		const auto current = entry.sliderValue();
		if (current != entry.values[k]) {
			auto oldIdx = 0;
			for (auto i = 0; i != count; ++i) {
				if (entry.values[i] == current) {
					oldIdx = i;
				}
			}
			// Each slider moves on its own; one shared animation made the
			// other sliders on the page jump while one was moving.
			const auto &animation = entry.animation;
			const auto from = animation->animating() ? animation->value(double(k)) : double(oldIdx);
			entry.sliderSet(entry.values[k]);
			if (animated && !anim::Disabled()) {
				animation->start([=] { update(); }, from, double(k), 140, anim::easeOutCirc);
			} else {
				animation->stop();
			}
			update();
		}
	}
	void paintSlider(QPainter &p, const Entry &entry) {
		const auto track = sliderTrack(entry);
		const auto count = int(entry.values.size());
		const auto current = entry.sliderValue();
		auto index = 0;
		for (auto k = 0; k != count; ++k) {
			if (entry.values[k] == current) {
				index = k;
			}
		}
		const auto step = (count > 1) ? track.width() / double(count - 1) : 0.;
		const auto pos = (entry.animation && entry.animation->animating())
			? entry.animation->value(double(index))
			: double(index);
		const auto x = track.x() + step * pos;
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(track, 2, 2);
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(track.x(), track.y(), x - track.x(), track.height()), 2, 2);
		p.setFont(st::normalFont);
		for (auto k = 0; k != count; ++k) {
			const auto cx = track.x() + step * k;
			p.setPen(Qt::NoPen);
			p.setBrush(double(k) <= pos + 0.05 ? st::windowActiveTextFg : st::windowBgOver);
			p.drawEllipse(QPointF(cx, track.center().y() + 0.5), 4., 4.);
			const auto label = entry.enabled
				? u"%1%"_q.arg(entry.values[k])
				: QString::number(entry.values[k]);
			const auto w = st::normalFont->width(label);
			p.setPen(k == index ? st::windowActiveTextFg : st::windowSubTextFg);
			const auto lx = std::clamp(int(cx - w / 2.), 0, width() - w);
			p.drawText(lx, track.y() - 14, label);
		}
		p.setPen(QPen(st::windowActiveTextFg, 2.));
		p.setBrush(st::windowBg);
		p.drawEllipse(QPointF(x, track.center().y() + 0.5), 8., 8.);
	}
	[[nodiscard]] QRect screenRect(const Entry &entry) const {
		const auto w = st::settingsCornersScreen.width();
		const auto h = st::settingsCornersScreen.height();
		return QRect((width() - w) / 2, entry.top + (entry.height - h) / 2 - 6, w, h);
	}
	[[nodiscard]] QRect cornerRect(const Entry &entry, int corner) const {
		const auto screen = screenRect(entry).marginsRemoved(QMargins(8, 8, 8, 8));
		const auto size = QSize(screen.width() * 2 / 5, screen.height() / 4);
		const auto left = (corner == 1 || corner == 3);
		const auto top = (corner >= 2);
		return QRect(
			left ? screen.x() : screen.right() + 1 - size.width(),
			top ? screen.y() : screen.bottom() + 1 - size.height(),
			size.width(),
			size.height());
	}
	[[nodiscard]] std::pair<int, int> cornerAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			if (_entries[i].type != Type::Corners) {
				continue;
			}
			for (auto corner = 0; corner != 4; ++corner) {
				if (cornerRect(_entries[i], corner).adjusted(-6, -6, 6, 6).contains(point)) {
					return { i, corner };
				}
			}
		}
		return { -1, -1 };
	}
	void paintCorners(QPainter &p, const Entry &entry) {
		auto hq = PainterHighQualityEnabler(p);
		const auto screen = screenRect(entry);
		// The monitor: a frame and a stand.
		p.setPen(QPen(st::windowSubTextFg, 2.));
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(QRectF(screen).adjusted(1, 1, -1, -1), 8, 8);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowSubTextFg);
		p.drawRoundedRect(QRectF(screen.center().x() - 24, screen.bottom() + 4, 48, 5), 2, 2);
		const auto current = entry.sliderValue();
		const auto anim = _cornerAnim.value(1.);
		for (auto corner = 0; corner != 4; ++corner) {
			const auto r = cornerRect(entry, corner);
			const auto t = (corner == current) ? anim : (corner == _cornerFrom) ? (1. - anim) : 0.;
			p.setBrush(anim::color(st::boxBg, st::windowActiveTextFg, t));
			if (t < 1.) {
				p.setPen(QPen(st::windowSubTextFg, 1.));
			} else {
				p.setPen(Qt::NoPen);
			}
			p.drawRoundedRect(QRectF(r), 4, 4);
			if (t > 0.05) {
				// Two lines of a notification.
				auto line = st::boxBg->c;
				line.setAlphaF(t);
				p.setBrush(line);
				p.setPen(Qt::NoPen);
				p.drawRoundedRect(QRectF(r.x() + 6, r.y() + r.height() / 3. - 1.5, r.width() * 0.6, 3), 1.5, 1.5);
				p.drawRoundedRect(QRectF(r.x() + 6, r.y() + r.height() * 2 / 3. - 1.5, r.width() * 0.4, 3), 1.5, 1.5);
			}
		}
	}
	// One grid for every row: up to four columns (the four patterns fit
	// one row), starting at the left padding like the headers and rows, and
	// spread to the right padding. A shorter last row keeps the columns.
	struct Grid {
		int cols = 1;
		int size = 0;
		float64 step = 0.;
	};
	[[nodiscard]] static Grid TileGrid(int count, int width) {
		const auto &padding = st::settingsPadding;
		const auto avail = std::max(width - padding.left() - padding.right(), 1);
		constexpr auto kMinGap = 12;
		// Four or five choices fit one row (patterns).
		const auto cols = (count == 4 || count == 5) ? count : std::clamp(count, 1, 3);
		const auto size = std::max(std::min(st::settingsTileSize, (avail - (cols - 1) * kMinGap) / cols), 1);
		const auto step = (cols > 1) ? (avail - size) / float64(cols - 1) : 0.;
		return { cols, size, step };
	}
	[[nodiscard]] QRect tileRect(const Entry &entry, int k) const {
		const auto grid = TileGrid(int(entry.tiles.size()), width());
		const auto row = k / grid.cols;
		const auto col = k % grid.cols;
		const auto x = st::settingsPadding.left() + int(std::round(col * grid.step));
		return QRect(x, entry.top + 6 + row * (grid.size + 32), grid.size, grid.size);
	}
	[[nodiscard]] std::pair<int, int> tileAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			if (entry.type != Type::Tiles) {
				continue;
			}
			for (auto k = 0; k != int(entry.tiles.size()); ++k) {
				if (tileRect(entry, k).adjusted(0, 0, 0, 24).contains(point)) {
					return { i, k };
				}
			}
		}
		return { -1, -1 };
	}
	void paintTiles(QPainter &p, const Entry &entry) {
		auto hq = PainterHighQualityEnabler(p);
		for (auto k = 0; k != int(entry.tiles.size()); ++k) {
			const auto &tile = entry.tiles[k];
			const auto r = tileRect(entry, k);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(r), 10, 10);
			p.save();
			p.setClipPath(path);
			tile.paint(p, r);
			p.restore();
			if (tile.selected()) {
				// tdesktop marks the chosen background with an accent ring and check badge.
				p.setPen(QPen(st::windowActiveTextFg, 2.5));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(QRectF(r).adjusted(1.25, 1.25, -1.25, -1.25), 9, 9);
				const auto badge = QRectF(r.right() - 20, r.top() + 6, 15, 15);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowActiveTextFg);
				p.drawEllipse(badge);
				p.setPen(QPen(st::windowFgActive->c, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
				const auto c = badge.center();
				p.drawLine(c + QPointF(-3.2, 0.2), c + QPointF(-0.8, 2.5));
				p.drawLine(c + QPointF(-0.8, 2.5), c + QPointF(3.4, -2.2));
			} else {
				p.setPen(QPen(st::shadowFg, 1.));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
			}
			p.setFont(st::normalFont);
			p.setPen(tile.selected() ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(
				QRect(r.x() - 6, r.bottom() + 6, r.width() + 12, st::normalFont->height),
				Qt::AlignHCenter | Qt::AlignVCenter,
				st::normalFont->elided(tile.label, r.width() + 10));
		}
	}

	[[nodiscard]] int entryAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			const auto clickable = (entry.type == Type::Row)
				|| (entry.type == Type::Cover)
				|| (entry.type == Type::Radio)
				|| (entry.type == Type::Button)
				|| (entry.type == Type::Toggle && entry.enabled);
			if (clickable && point.y() >= entry.top && point.y() < entry.top + entry.height) {
				return i;
			}
		}
		return -1;
	}

	std::vector<Entry> _entries;
	Fn<Bridge::Profile()> _profile;
	Fn<QByteArray()> _coverPicture;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Animations::Simple _cornerAnim;
	int _cornerFrom = -1;
	int _rippleIndex = -1;
	int _over = -1;
	int _pressed = -1;
	int _sliding = -1;
	std::pair<int, int> _pressedTile = { -1, -1 };
};

SoundPackSelector::SoundPackSelector(
	QWidget *parent,
	bool includeCustom,
	Fn<void()> onChanged)
: RpWidget(parent)
, _onChanged(std::move(onChanged)) {
	setMouseTracking(true);
	_items = {
		{ SoundPack::WhatagramDay, u"Ocean"_q, true },
		{ SoundPack::WhatagramNight, u"Ethereal"_q, true },
		{ SoundPack::Telegram, u"Telegram"_q, true },
	};
	if (includeCustom) {
		_items.push_back({ SoundPack::Custom, u"Custom"_q, false });
	}
	resize(width(), naturalHeight());
}

SoundPackSelector::~SoundPackSelector() {
	StopSoundPreview();
}

int SoundPackSelector::naturalHeight() const {
	return int(_items.size()) * st::settingsRowHeight;
}

int SoundPackSelector::resizeGetHeight(int newWidth) {
	return naturalHeight();
}

QRect SoundPackSelector::rowRect(int index) const {
	return QRect(0, index * st::settingsRowHeight, width(), st::settingsRowHeight);
}

QRect SoundPackSelector::previewRect(int index) const {
	if (index < 0 || index >= int(_items.size()) || !_items[index].previewable) {
		return {};
	}
	const auto r = rowRect(index);
	const auto side = 34;
	return QRect(
		r.right() + 1 - st::settingsPadding.right() - side,
		r.y() + (r.height() - side) / 2,
		side,
		side);
}

int SoundPackSelector::rowAt(QPoint pos) const {
	for (auto i = 0; i != int(_items.size()); ++i) {
		if (rowRect(i).contains(pos)) {
			return i;
		}
	}
	return -1;
}

bool SoundPackSelector::overPreviewAt(int index, QPoint pos) const {
	const auto pr = previewRect(index);
	return !pr.isEmpty() && pr.contains(pos);
}

void SoundPackSelector::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto &padding = st::settingsPadding;
	const auto activePack = CurrentSoundPack();
	for (auto i = 0; i != int(_items.size()); ++i) {
		const auto &item = _items[i];
		const auto rr = rowRect(i);
		const auto rowHovered = (_overRow == i && !_overPreview);
		if (rowHovered) {
			p.fillRect(rr, st::windowBgOver);
		}
		const auto selected = (item.pack == activePack);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = 9.;
		const auto c = QPointF(padding.left() + r, rr.y() + rr.height() / 2.);
		p.setPen(QPen(selected ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 2.));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(c, r, r);
		if (selected) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(c, 5., 5.);
		}
		const auto pr = previewRect(i);
		const auto textLeft = padding.left() + 2 * int(r) + 16;
		const auto textRight = pr.isEmpty() ? (width() - padding.right()) : (pr.left() - 8);
		p.setFont(st::settingsRowFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(textLeft, rr.y(), std::max(textRight - textLeft, 0), rr.height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::settingsRowFont->elided(item.title, std::max(textRight - textLeft, 0)));
		if (!pr.isEmpty()) {
			const auto isPreviewing = (_previewing && *_previewing == item.pack);
			const auto overBtn = (_overRow == i && _overPreview);
			const auto downBtn = (_pressedRow == i && _pressedPreview && overBtn);
			if (overBtn || downBtn || isPreviewing) {
				p.setPen(Qt::NoPen);
				auto bg = st::windowBgOver->c;
				if (downBtn) {
					bg = st::windowBgRipple->c;
				}
				p.setBrush(bg);
				p.drawEllipse(pr.adjusted(2, 2, -2, -2));
			}
			const auto fg = (isPreviewing || overBtn)
				? st::windowActiveTextFg->c
				: st::menuIconFg->c;
			p.setPen(Qt::NoPen);
			p.setBrush(fg);
			const auto pc = pr.center();
			if (isPreviewing) {
				p.drawRoundedRect(QRect(pc.x() - 5, pc.y() - 5, 10, 10), 1.5, 1.5);
			} else {
				p.drawPolygon(QPolygon({
					QPoint(pc.x() - 4, pc.y() - 6),
					QPoint(pc.x() + 6, pc.y()),
					QPoint(pc.x() - 4, pc.y() + 6),
				}));
			}
		}
	}
}

void SoundPackSelector::mouseMoveEvent(QMouseEvent *e) {
	const auto idx = rowAt(e->pos());
	const auto overBtn = (idx >= 0) && overPreviewAt(idx, e->pos());
	if (_overRow != idx || _overPreview != overBtn) {
		_overRow = idx;
		_overPreview = overBtn;
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
		if (overBtn) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Preview sound"_q, this);
		} else {
			QToolTip::hideText();
		}
		update();
	}
}

void SoundPackSelector::leaveEventHook(QEvent *e) {
	_overRow = -1;
	_overPreview = false;
	setCursor(style::cur_default);
	QToolTip::hideText();
	update();
}

void SoundPackSelector::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressedRow = rowAt(e->pos());
	_pressedPreview = (_pressedRow >= 0) && overPreviewAt(_pressedRow, e->pos());
	update();
}

void SoundPackSelector::mouseReleaseEvent(QMouseEvent *e) {
	const auto row = std::exchange(_pressedRow, -1);
	const auto btn = std::exchange(_pressedPreview, false);
	if (e->button() != Qt::LeftButton || row < 0 || row >= int(_items.size()) || row != _overRow || btn != _overPreview) {
		update();
		return;
	}
	const auto pack = _items[row].pack;
	if (btn && _items[row].previewable) {
		if (_previewing && *_previewing == pack) {
			_previewing.reset();
			StopSoundPreview();
		} else {
			_previewing = pack;
			const auto guard = QPointer<SoundPackSelector>(this);
			PreviewSound(PackSoundChoice(pack, SoundCategory::IncomingMessage), [guard, pack] {
				if (guard && guard->_previewing && *guard->_previewing == pack) {
					guard->_previewing.reset();
					guard->update();
				}
			});
		}
		update();
		return;
	}
	if (CurrentSoundPack() != pack) {
		SetCurrentSoundPack(pack);
		NotifySettingsChanged();
		if (_onChanged) {
			_onChanged();
		}
	}
	update();
}

SettingsBox::SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks)
: RpWidget(parent)
, _core(core)
, _callbacks(std::move(callbacks))
, _scroll(this)
, _search(this, st::settingsSearchField, Ui::InputField::Mode::SingleLine, rpl::single(u"Search settings\u2026"_q))
, _searchClear(this, st::dialogsSearchClear)
, _back(this, st::settingsBack)
, _searchToggle(this, st::settingsSearch)
, _close(this, st::infoBoxClose)
, _more(this, st::settingsMore)
, _scaleGroup(std::make_shared<Ui::RadiobuttonGroup>(SavedScale() ? SavedScale() : 100))
, _backgroundGroup(std::make_shared<Ui::RadiobuttonGroup>(int(Background::CurrentMode()))) {
	_searchToggle->setAccessibleName(u"Search settings"_q);
	_searchToggle->setToolTip(u"Search settings (Ctrl+F)"_q);
	_searchToggle->setClickedCallback([=] {
		setSearchExpanded(!_searchExpanded);
	});
	_searchClear->setAccessibleName(u"Clear search"_q);
	_searchClear->setClickedCallback([=] {
		_search->setText(QString());
		_search->setFocus();
	});
	_searchClear->hide();
	_search->hide();
	// Its surface follows the pointer and the caret (120ms, as tdesktop's
	// fields).
	_search->installEventFilter(this);
	_search->focusedChanges() | rpl::on_next([=](bool focused) {
		if (_searchFocused != focused) {
			_searchFocused = focused;
			_searchFocusAnimation.start(
				[=] { update(_searchBand); },
				focused ? 0. : 1.,
				focused ? 1. : 0.,
				120,
				anim::easeOutCirc);
		}
	}, lifetime());
	_search->changes() | rpl::on_next([=] {
		_searchClear->setVisible(_searchExpanded && !_search->getLastText().isEmpty());
		if (_page == Page::Main) {
			rebuild();
		}
	}, lifetime());
	_scaleAtStart = _scaleGroup->current();
	_back->setClickedCallback([=] { showPage(parentPage(), false); });
	_core->privacy() | rpl::on_next([=](std::map<QString, QString> values) {
		const auto timer = _privacy[u"timer"_q];
		_privacy = std::move(values);
		if (!timer.isEmpty()) {
			_privacy[u"timer"_q] = timer;
		}
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	_more->setClickedCallback([=] { showMoreMenu(); });
	_scaleGroup->setChangedCallback([=](int scale) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, scale);
		// lib_ui scales once at start (as tdesktop asks to restart).
		if (_content) {
			rebuild();
		}
	});
	const auto chooseImage = [=] {
		// The file dialog is modal: open it after the click finishes.
		QTimer::singleShot(0, this, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				RepaintAll();
			}
			_backgroundGroup->setValue(int(Background::CurrentMode()));
		});
	};
	_backgroundGroup->setChangedCallback([=](int value) {
		const auto mode = Background::Mode(value);
		if (mode == Background::CurrentMode()) {
			return;
		} else if (mode == Background::Mode::Image) {
			chooseImage();
		} else {
			Background::SetMode(mode);
			RepaintAll();
		}
	});
	_profile = _core->cachedProfile();
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		_profile = profile;
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->fetchProfile();

	setGeometry(parent->rect());
	showPage(Page::Main, true);
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

QString SettingsBox::PageTitle(Page page) {
	switch (page) {
	case Page::Main: return u"Settings"_q;
	case Page::Notifications: return u"Notifications and Sounds"_q;
	case Page::Chats: return u"Chat Settings"_q;
	case Page::Data: return u"Data and Storage"_q;
	case Page::Advanced: return u"Advanced"_q;
	case Page::Privacy: return u"Privacy and Security"_q;
	case Page::PrivacyChoice: return QString();
	case Page::SoundChoice: return QString();
	case Page::SpeakersAndCamera: return u"Speakers and Camera"_q;
	case Page::BatteryAndAnimations: return u"Battery and Animations"_q;
	case Page::MainMenu: return u"Main Menu"_q;
	case Page::Categories: return u"Chat Categories"_q;
	}
	return QString();
}

object_ptr<SettingsPage> SettingsBox::buildPage(Page page) {
	auto result = object_ptr<SettingsPage>(_scroll.data());
	const auto raw = result.data();
	switch (page) {
	case Page::Main: {
		const auto query = (_searchExpanded && _search) ? _search->getLastText().trimmed() : QString();
		if (!query.isEmpty()) {
			struct SearchItem {
				QString title;
				QString section;
				QString keywords;
				const style::icon *icon;
				Fn<void()> action;
			};
			const auto items = std::vector<SearchItem>{
				{ u"My Account"_q, u"Account"_q, u"profile name bio photo account number"_q, &st::menuIconProfile, _callbacks.showProfile },
				{ u"Notifications and Sounds"_q, u"Notifications"_q, u"sound volume ringtone pack preview badge corner desktop"_q, &st::menuIconNotifications, [=] { showPage(Page::Notifications, true); } },
				{ u"Sound Pack & Previews"_q, u"Notifications"_q, u"ocean ethereal telegram custom sound pack preview tone ringtone"_q, &st::menuIconUnmute, [=] { showPage(Page::Notifications, true); } },
				{ u"Sticker Sounds"_q, u"Notifications"_q, u"sticker sounds audio mute"_q, &st::menuIconSoundOn, [=] { showPage(Page::Notifications, true); } },
				{ u"Privacy and Security"_q, u"Privacy"_q, u"ghost mode screen privacy read receipts blocked last seen online auto-delete disappearing timer groups calls about profile photo"_q, &st::menuIconLock, [=] { _core->fetchPrivacy(); showPage(Page::Privacy, true); } },
				{ u"Ghost Mode & Screen Privacy"_q, u"Privacy"_q, u"ghost mode hide online read receipts blur screen privacy"_q, &st::menuIconLock, [=] { _core->fetchPrivacy(); showPage(Page::Privacy, true); } },
				{ u"Chat Settings"_q, u"Chats"_q, u"theme background modern look format as you type deleted messages archive double-click enter ctrl+enter message layout link previews typing shortcuts"_q, &st::menuIconChatBubble, [=] { showPage(Page::Chats, true); } },
				{ u"Chat List & Categories"_q, u"Chats"_q, u"category bar unread personal groups status sidebar auto resize"_q, &st::menuIconStatus, [=] { showPage(Page::Chats, true); } },
				{ u"Themes & Wallpapers"_q, u"Chats"_q, u"forest ocean day dusk night theme wallpaper background pattern doodle"_q, &st::menuIconChatBubble, [=] { showPage(Page::Chats, true); } },
				{ u"Data and Storage"_q, u"Storage"_q, u"auto download cache media storage download folder path"_q, &st::menuIconDownload, [=] { showPage(Page::Data, true); } },
				{ u"Speakers and Camera"_q, u"Audio & Video"_q, u"microphone audio input output speaker video webcam call device"_q, &st::menuIconVideoCall, [=] { showPage(Page::SpeakersAndCamera, true); } },
				{ u"Battery and Animations"_q, u"Performance"_q, u"performance power saver stickers gifs chat effects animations"_q, &st::menuIconPowerUsage, [=] { showPage(Page::BatteryAndAnimations, true); } },
				{ u"Chat categories"_q, u"Chat Settings"_q, u"category tabs order reorder unread personal groups communities favorites channels lists labels status"_q, &st::menuIconTagFilter, [=] { showPage(Page::Categories, true); } },
				{ u"Main menu"_q, u"Chat Settings"_q, u"main menu side menu shortcuts hide communities status favorites locked chats accounts add account new group join keyboard"_q, &st::menuIconCustomize, [=] { showPage(Page::MainMenu, true); } },
				{ u"Advanced"_q, u"System"_q, u"sync phone tray autostart minimized updates window title bar frame"_q, &st::menuIconManage, [=] { showPage(Page::Advanced, true); } },
				{ u"Interface Scale"_q, u"Main"_q, u"scale dpi zoom 100% 125% 150%"_q, &st::menuIconShowInChat, [=] { setSearchExpanded(false); } },
				{ u"Keyboard Shortcuts"_q, u"Help"_q, u"hotkeys keys shortcuts"_q, &st::menuIconShortcut, [=] { closeAnd(_callbacks.showShortcuts); } },
			};
			auto matches = 0;
			for (const auto &item : items) {
				if (item.title.contains(query, Qt::CaseInsensitive)
					|| item.section.contains(query, Qt::CaseInsensitive)
					|| item.keywords.contains(query, Qt::CaseInsensitive)) {
					const auto sec = item.section;
					raw->addRow(item.icon, item.title, [sec] { return sec; }, item.action);
					++matches;
				}
			}
			if (matches == 0) {
				raw->addDescription(u"No matching settings."_q);
			}
			break;
		}
		// tdesktop's Settings: our photo, name and number, then a row per
		// section with its icon.
		raw->addCover([=] { return _profile; }, [=] {
			return _profile.jid.isEmpty() ? QByteArray() : _core->pictureBytes(_profile.jid);
		}, _callbacks.showProfile);
		if (TelegramLook()) {
			raw->addDivider(); // tdesktop: a divider under the cover.
		}
		raw->addRow(&st::menuIconProfile, u"My Account"_q, nullptr, [=] {
			_callbacks.showProfile();
		});
		raw->addRow(&st::menuIconNotifications, u"Notifications and Sounds"_q, nullptr, [=] {
			showPage(Page::Notifications, true);
		});
		raw->addRow(&st::menuIconLock, u"Privacy and Security"_q, nullptr, [=] {
			_core->fetchPrivacy();
			showPage(Page::Privacy, true);
		});
		raw->addRow(&st::menuIconChatBubble, u"Chat Settings"_q, nullptr, [=] {
			showPage(Page::Chats, true);
		});
		raw->addRow(&st::menuIconDownload, u"Data and Storage"_q, nullptr, [=] {
			showPage(Page::Data, true);
		});
		raw->addRow(&st::menuIconVideoCall, u"Speakers and Camera"_q, nullptr, [=] {
			showPage(Page::SpeakersAndCamera, true);
		});
		raw->addRow(&st::menuIconPowerUsage, u"Battery and Animations"_q, nullptr, [=] {
			showPage(Page::BatteryAndAnimations, true);
		});
		raw->addRow(&st::menuIconManage, u"Advanced"_q, nullptr, [=] {
			showPage(Page::Advanced, true);
		});
		raw->addDivider();
		// tdesktop: the interface scale right on the main page.
		raw->addToggle(&st::menuIconShowInChat, u"Default interface scale"_q, [] {
			return SavedScale() == 0;
		}, [=](bool automatic) {
			// Off: the slider shows, at the scale it last had.
			auto settings = Settings();
			settings.setValue(u"ui/scale"_q, automatic ? 0 : std::max(_scaleGroup->current(), 100));
			rebuild();
		});
		if (SavedScale() != 0) {
			raw->addSlider(std::vector<int>(kScales.begin(), kScales.end()), [=] {
				return _scaleGroup->current();
			}, [=](int scale) {
				_scaleGroup->setValue(scale);
			});
		}
		if (_scaleGroup->current() != _scaleAtStart) {
			raw->addButton(&st::settingsIconRestart, u"Restart Now to Apply"_q, [=] { this->restart(); });
		}
		raw->addDivider();
		raw->addRow(&st::menuIconShortcut, u"Keyboard Shortcuts"_q, nullptr, [=] {
			closeAnd(_callbacks.showShortcuts);
		});
		raw->addWidgets({ new SettingsFooterWidget(raw) }, 340, 30);
	} break;
	case Page::Notifications: {
		raw->addHeader(u"Notifications for chats"_q);
		raw->addToggle(&st::menuIconProfile, u"Private chats"_q, [] { return NotifyPrivateChats(); }, [](bool on) {
			SetBool(u"notifications/private"_q, on);
		});
		raw->addToggle(&st::menuIconGroups, u"Groups"_q, [] { return NotifyGroups(); }, [](bool on) {
			SetBool(u"notifications/groups"_q, on);
		});
		raw->addDescription(u"Muted chats stay quiet either way; mute or unmute one from its menu."_q);
		if (Core::Accounts().size() > 1) {
			raw->addDivider();
			raw->addHeader(u"Accounts"_q);
			raw->addToggle(&st::menuIconAddAccount, u"Notifications from all accounts"_q, [] { return NotifyAllAccounts(); }, [=](bool on) {
				SetBool(u"notifications/all_accounts"_q, on);
				if (_callbacks.allAccountsChanged) {
					_callbacks.allAccountsChanged(on);
				}
			});
			raw->addDescription(u"Your other accounts stay connected, so their new messages notify you and show in the main menu. Turned off, from the next start they connect only when you switch to them."_q);
		}
		raw->addDivider();
		raw->addHeader(u"Notifications"_q);
		raw->addToggle(&st::menuIconNotifications, u"Desktop notifications"_q, [] { return DesktopNotifications(); }, [](bool on) {
			SetBool(u"notifications/desktop"_q, on);
		});
		raw->addToggle(&st::menuIconDockBounce, u"Flash the taskbar icon"_q, [] { return FlashTaskbar(); }, [](bool on) {
			SetBool(u"notifications/flash"_q, on);
		});
		raw->addToggle(&st::menuIconUnmute, u"Allow sound"_q, [] { return NotificationSound(); }, [=](bool on) {
			SetBool(u"notifications/sound"_q, on);
			rebuild();
		});
		if (NotificationSound()) {
			raw->addHeader(u"Sound pack"_q);
			raw->addWidgets({ new SoundPackSelector(raw, true, [=] { rebuild(); }) }, 0, 0);
			const auto prefs = LoadSoundPreferences();
			if (prefs.pack == SoundPack::Custom) {
				raw->addHeader(u"Notification sounds"_q);
				raw->addRow(nullptr, u"Incoming message"_q, [=] {
					return SoundName(LoadSoundPreferences().customMessageSound);
				}, [=] {
					_soundTarget = SoundTarget::IncomingMessage;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
				raw->addRow(nullptr, u"Incoming call"_q, [=] {
					return SoundName(LoadSoundPreferences().customCallIncoming);
				}, [=] {
					_soundTarget = SoundTarget::IncomingCall;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
				raw->addRow(nullptr, _callSoundsExpanded ? u"Hide call lifecycle sounds"_q : u"Call lifecycle sounds"_q, nullptr, [=] {
					_callSoundsExpanded = !_callSoundsExpanded;
					rebuild();
				});
				if (_callSoundsExpanded) {
					raw->addRow(nullptr, u"Call ringback"_q, [=] {
						return SoundName(LoadSoundPreferences().customCallRingback);
					}, [=] {
						_soundTarget = SoundTarget::CallRingback;
						_allSoundsExpanded = false;
						showPage(Page::SoundChoice, true);
					});
					raw->addRow(nullptr, u"Call busy"_q, [=] {
						return SoundName(LoadSoundPreferences().customCallBusy);
					}, [=] {
						_soundTarget = SoundTarget::CallBusy;
						_allSoundsExpanded = false;
						showPage(Page::SoundChoice, true);
					});
					raw->addRow(nullptr, u"Call connected"_q, [=] {
						return SoundName(LoadSoundPreferences().customCallConnected);
					}, [=] {
						_soundTarget = SoundTarget::CallConnected;
						_allSoundsExpanded = false;
						showPage(Page::SoundChoice, true);
					});
					raw->addRow(nullptr, u"Call ended"_q, [=] {
						return SoundName(LoadSoundPreferences().customCallEnded);
					}, [=] {
						_soundTarget = SoundTarget::CallEnded;
						_allSoundsExpanded = false;
						showPage(Page::SoundChoice, true);
					});
				}
			}
			raw->addHeader(u"Sound preferences"_q);
			raw->addToggle(nullptr, u"Sounds for group messages"_q, [] { return GroupSounds(); }, [](bool on) {
				SetBool(u"notifications/group_sounds"_q, on);
			});
			raw->addToggle(nullptr, u"Sounds in active conversations"_q, [] {
				return LoadSoundPreferences().inChatSounds;
			}, [](bool on) {
				SetBool(u"notifications/in_chat_sounds"_q, on);
			});
			raw->addToggle(nullptr, u"Outgoing message sounds"_q, [] {
				return LoadSoundPreferences().outgoingSound;
			}, [](bool on) {
				SetBool(u"notifications/outgoing_sound"_q, on);
			});
			raw->addToggle(nullptr, u"Voice interaction sounds"_q, [] {
				const auto p = LoadSoundPreferences();
				return p.voiceSendSound || p.voiceSeqSounds;
			}, [](bool on) {
				SetBool(u"notifications/voice_send_sound"_q, on);
				SetBool(u"notifications/voice_seq_sounds"_q, on);
			});
			raw->addHeader(u"Sound volume"_q);
			raw->addSlider({ 25, 50, 75, 100 }, [] { return NotificationVolume(); }, [](int vol) {
				auto settings = Settings();
				settings.setValue(u"notifications/volume"_q, vol);
				Changes().fire({});
			});
		}
		raw->addToggle(&st::menuIconSoundOn, u"Sticker sounds"_q, [] { return StickerSounds(); }, [](bool on) {
			SetBool(u"stickers/sounds"_q, on);
		});
		raw->addDivider();
		raw->addHeader(u"Notification preview"_q);
		raw->addToggle(nullptr, u"Show sender name"_q, [] { return NotifyShowName(); }, [](bool on) {
			SetBool(u"notifications/show_name"_q, on);
		});
		raw->addToggle(nullptr, u"Show message text"_q, [] { return NotificationPreview(); }, [](bool on) {
			SetBool(u"notifications/preview"_q, on);
		});
		raw->addDivider();
		raw->addHeader(u"Calls"_q);
		raw->addToggle(&st::menuIconCallsReceive, u"Accept calls on this device"_q, [] { return AcceptCallsHere(); }, [](bool on) {
			SetBool(u"calls/accept"_q, on);
		});
		raw->addDescription(u"Off: calls don't ring here; answer them on your phone."_q);
		raw->addDivider();
		raw->addHeader(u"Badge counter"_q);
		const auto badgeChanged = [=] {
			if (_callbacks.badgeChanged) {
				_callbacks.badgeChanged();
			}
		};
		raw->addToggle(nullptr, u"Include muted chats"_q, [] { return BadgeIncludesMuted(); }, [=](bool on) {
			SetBool(u"badge/muted"_q, on);
			badgeChanged();
		});
		raw->addToggle(nullptr, u"Count unread messages"_q, [] { return BadgeCountsMessages(); }, [=](bool on) {
			SetBool(u"badge/messages"_q, on);
			badgeChanged();
		});
		raw->addToggle(nullptr, u"Show the count in the window title"_q, [] { return TitleCounter(); }, [=](bool on) {
			SetBool(u"badge/title"_q, on);
			badgeChanged();
		});
		raw->addToggle(nullptr, u"Show the count on the taskbar icon"_q, [] { return TaskbarCounter(); }, [=](bool on) {
			SetBool(u"badge/taskbar"_q, on);
			badgeChanged();
		});
		raw->addDivider();
		const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
		raw->addHeader(u"Display"_q);
		raw->addToggle(nullptr, u"Use Windows notifications"_q, [=] {
			return _callbacks.nativeNotifications();
		}, [=](bool native) {
			_callbacks.setNativeNotifications(native);
			rebuild();
		}, hasTray);
		if (!hasTray || !_callbacks.nativeNotifications()) {
			raw->addHeader(u"Location on the screen"_q);
			raw->addCorners([] { return NotifyCorner(); }, [](int corner) {
				auto settings = Settings();
				settings.setValue(u"notifications/corner"_q, corner);
				Changes().fire({});
			});
			raw->addHeader(u"Notifications count"_q);
			raw->addSlider({ 1, 2, 3, 4, 5 }, [] { return NotifyMaxShown(); }, [](int count) {
				auto settings = Settings();
				settings.setValue(u"notifications/count"_q, count);
				Changes().fire({});
			}, false);
		}
		raw->addDivider();
		// Errors and confirmations shown inside the window.
		raw->addHeader(u"In-app messages"_q);
		raw->addRow(&st::menuIconShowInChat, u"Position"_q, [] {
			return FeedbackPositionName(CurrentFeedbackPosition());
		}, [=] {
			_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
			const auto current = CurrentFeedbackPosition();
			for (auto i = 0; i <= int(FeedbackPosition::TopRight); ++i) {
				const auto position = FeedbackPosition(i);
				_menu->addAction(FeedbackPositionName(position), [=] {
					SetFeedbackPosition(position);
					update();
					ShowFeedbackToast(this, u"Messages appear here now."_q);
				}, (position == current) ? &st::menuIconChecked : nullptr);
			}
			_menu->popup(QCursor::pos());
		});
		raw->addToggle(nullptr, u"See-through"_q, [] { return FeedbackTranslucent(); }, [=](bool on) {
			SetFeedbackTranslucent(on);
			ShowFeedbackToast(this, on ? u"Messages are see-through."_q : u"Messages are solid."_q);
		});
		raw->addDescription(u"Errors and confirmations show here for a few seconds. Clicks always pass through them to what is underneath."_q);
	} break;
	case Page::Chats: {
		raw->addHeader(u"Themes"_q);
		const auto themeTile = [=](Theme::Kind kind) {
			return SettingsPage::Tile{
				.label = Theme::ThemeName(kind),
				.paint = [kind](QPainter &p, QRect r) {
					Theme::PaintThemePreview(p, r, kind);
				},
				.selected = [kind] { return Theme::Current() == kind; },
				.choose = [=] {
					QTimer::singleShot(160, this, [=] { Theme::SetCurrent(kind); update(); });
				},
			};
		};
		raw->addTiles({
			themeTile(Theme::Kind::WhatsAppLight),
			themeTile(Theme::Kind::WhatsAppDark),
			themeTile(Theme::Kind::Green),
			themeTile(Theme::Kind::Day),
			themeTile(Theme::Kind::OceanDusk),
			themeTile(Theme::Kind::Night),
		});
		raw->addHeader(u"Festive themes"_q);
		raw->addTiles({
			themeTile(Theme::Kind::Christmas),
			themeTile(Theme::Kind::NewYear),
			themeTile(Theme::Kind::Valentine),
			themeTile(Theme::Kind::Halloween),
		});
		raw->addToggle(&st::menuIconNightMode, u"Night mode"_q, [] { return Theme::NightMode(); }, [=](bool night) {
			QTimer::singleShot(160, this, [=] { Theme::SetNightMode(night); update(); });
		});
		raw->addToggle(&st::menuIconPalette, u"Modern look"_q, [] { return ModernLook(); }, [](bool on) {
			SetBool(u"appearance/modern"_q, on);
			Theme::RefreshAppearance();
		});
		raw->addDescription(u"Flat, rounder bubbles with a fine edge."_q);
		raw->addDivider();
		addSeasonalSection(raw);
		raw->addDivider();
		raw->addHeader(u"Chat list & categories"_q);
		raw->addToggle(&st::menuIconChatBubble, u"Show category bar"_q, [] { return CategoryBarShown(); }, [=](bool on) {
			SetBool(u"dialogs/category_bar"_q, on);
			rebuild();
		});
		if (CategoryBarShown()) {
			raw->addRow(&st::menuIconTagFilter, u"Chat categories"_q, nullptr, [=] {
				showPage(Page::Categories, true);
			});
			raw->addToggle(&st::menuIconShowInChat, u"Fit sidebar to categories automatically"_q, [] { return AutoSidebarResize(); }, [](bool on) {
				SetBool(u"dialogs/auto_sidebar_resize"_q, on);
			});
			raw->addDescription(u"Choose and reorder the tabs over the chat list. Tabs that don't fit go into the ⋯ menu; double-click the sidebar's edge to fit them all."_q);
		} else {
			raw->addDescription(u"Category tabs are hidden; All chats is shown."_q);
		}
		raw->addDivider();
		raw->addRow(&st::menuIconCustomize, u"Main menu"_q, nullptr, [=] {
			showPage(Page::MainMenu, true);
		});
		raw->addDivider();
		raw->addHeader(u"Status"_q);
		raw->addToggle(&st::menuIconStatus, u"Use Status"_q, [] { return StatusEnabled(); }, [=](bool on) {
			SetBool(u"status/enabled"_q, on);
			rebuild();
		});
		if (StatusEnabled()) {
			raw->addToggle(nullptr, u"Green rings on photos"_q, [] {
				return Flag(u"dialogs/status_rings"_q, true);
			}, [](bool on) {
				SetBool(u"dialogs/status_rings"_q, on);
			});
			raw->addDescription(u"The ring around a contact's photo when they post a Status."_q);
		} else {
			raw->addDescription(u"Status is hidden everywhere: no tab, no menu item, no rings on photos."_q);
		}
		raw->addDivider();
		raw->addHeader(u"Chat background"_q);
		const auto tile = [=](Background::Mode mode, const QString &label) {
			return SettingsPage::Tile{
				.label = label,
				.paint = [=](QPainter &p, QRect r) {
					Background::PaintPreview(p, r, mode);
					if (mode == Background::Mode::Image && !Background::HasImage()) {
						const auto &icon = st::settingsIconPhotos;
						icon.paint(p, r.x() + (r.width() - icon.width()) / 2, r.y() + (r.height() - icon.height()) / 2, r.right());
					}
				},
				.selected = [=] { return Background::CurrentMode() == mode; },
				.choose = [=] { _backgroundGroup->setValue(int(mode)); },
			};
		};
		raw->addTiles({
			tile(Background::Mode::Gradient, u"Gradient"_q),
			tile(Background::Mode::Plain, u"Plain"_q),
			tile(Background::Mode::Image, Background::HasImage() ? u"Your image"_q : u"Image"_q),
		});
		raw->addButton(&st::menuIconPhotoAccent, u"Choose from File"_q, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				RepaintAll();
			}
			_backgroundGroup->setValue(int(Background::CurrentMode()));
			rebuild();
		});
		if (Background::HasImage()) {
			raw->addHeader(u"Image blur"_q);
			raw->addSlider({ 0, 10, 25, 50, 75, 100 }, [] {
				return Background::ImageBlur();
			}, [=](int blur) {
				Background::SetImageBlur(blur);
				RepaintAll();
				update();
			});
			raw->addDescription(u"Blurs your own background image, so messages stand out from it."_q);
		}
		raw->addHeader(u"Wallpaper pattern"_q);
		const auto patternTile = [=](Background::PatternMode mode, const QString &label) {
			return SettingsPage::Tile{
				.label = label,
				.paint = [=](QPainter &p, QRect r) {
					Background::PaintPatternPreview(p, r, Background::CurrentMode(), mode);
				},
				.selected = [=] { return Background::CurrentPattern() == mode; },
				.choose = [=] {
					Background::SetPattern(mode);
					RepaintAll();
					rebuild();
				},
			};
		};
		raw->addTiles({
			patternTile(Background::PatternMode::FollowTheme, u"Follow Theme"_q),
			patternTile(Background::PatternMode::None, u"None"_q),
			patternTile(Background::PatternMode::ForestDoodles, u"Forest"_q),
			patternTile(Background::PatternMode::OceanDoodles, u"Ocean"_q),
			patternTile(Background::PatternMode::ChristmasDoodles, u"Christmas"_q),
		});
		if (Background::EffectivePattern() != Background::PatternMode::None) {
			raw->addHeader(u"Pattern intensity"_q);
			raw->addSlider({ 15, 35, 55, 75, 100 }, [] {
				return Background::PatternIntensity();
			}, [=](int intensity) {
				Background::SetPatternIntensity(intensity);
				RepaintAll();
				update();
			});
			raw->addHeader(u"Pattern scale"_q);
			raw->addSlider({ 75, 100, 125, 150 }, [] {
				return Background::PatternScale();
			}, [=](int scale) {
				Background::SetPatternScale(scale);
				RepaintAll();
				update();
			});
		}
		if (Background::CurrentPattern() != Background::PatternMode::FollowTheme
			|| Background::PatternIntensity() != 35
			|| Background::PatternScale() != 100) {
			raw->addButton(nullptr, u"Reset pattern to defaults"_q, [=] {
				Background::ResetPatternDefaults();
				RepaintAll();
				rebuild();
			});
		}
		raw->addDivider();
		raw->addHeader(u"Message layout"_q);
		raw->addDescription(u"Choose how messages are arranged in chats."_q);
		raw->addWidgets({
			new Ui::Whatagram::MessageLayoutCards(
				raw,
				[] { return MessagesOnLeft(); },
				[](bool allLeft) { SetBool(u"chats/all_left"_q, allLeft); },
				SettingsChanges()),
		}, 396, 0);
		raw->addHeader(u"Space between messages"_q);
		raw->addSlider({ 0, 2, 4, 6, 8, 12, 16 }, [] {
			return MessageSpacing();
		}, [](int spacing) {
			auto settings = Settings();
			settings.setValue(u"chats/message_spacing"_q, spacing);
			Changes().fire({});
		}, false);
		raw->addDescription(u"Extra pixels between messages in a chat. 0 is the default."_q);
		raw->addDivider();
		raw->addHeader(u"Messages"_q);
		raw->addRadio(u"Send with Enter"_q, [] { return SendWithEnter(); }, [] {
			SetBool(u"chats/send_enter"_q, true);
		});
		raw->addRadio(u"Send with Ctrl+Enter"_q, [] { return !SendWithEnter(); }, [] {
			SetBool(u"chats/send_enter"_q, false);
		});
		raw->addToggle(nullptr, u"Format as you type"_q, FormatAsYouType, [](bool on) {
			SetBool(u"chats/format_as_you_type"_q, on);
		});
		raw->addToggle(nullptr, u"Capitalize first letter"_q, CapitalizeFirstLetter, [](bool on) {
			SetBool(u"chats/capitalize_first"_q, on);
		});
		raw->addDivider();
		raw->addHeader(u"Double-click a message to"_q);
		for (const auto &[value, text] : {
				std::pair{ 1, u"Reply"_q },
				std::pair{ 2, u"React with ❤️"_q },
				std::pair{ 0, u"Nothing"_q } }) {
			raw->addRadio(text, [value = value] { return DoubleClickAction() == value; }, [value = value] {
				auto settings = Settings();
				settings.setValue(u"chats/double_click"_q, value);
				Changes().fire({});
			});
		}
		raw->addDivider();
		raw->addHeader(u"Messages deleted for everyone"_q);
		for (const auto &[value, text] : {
				std::pair{ 0, u"Remove them, as WhatsApp does"_q },
				std::pair{ 1, u"Keep them, marked deleted"_q },
				std::pair{ 2, u"Keep them, covered until pointed at"_q } }) {
			raw->addRadio(text, [value = value] { return KeepDeleted() == value; }, [=, value = value] {
				auto settings = Settings();
				settings.setValue(u"chats/keep_deleted"_q, value);
				_core->setKeepDeleted(value);
				Changes().fire({});
			});
		}
		raw->addDescription(u"Only what others delete from now on can be kept; what you delete is always removed (from zapfastX). Photos and voice messages are kept when they downloaded before the deletion."_q);
		raw->addDivider();
		raw->addHeader(u"Privacy in chats"_q);
		raw->addToggle(nullptr, u"Show when I'm typing"_q, [] { return SendTypingStatus(); }, [](bool on) {
			SetBool(u"chats/send_typing"_q, on);
		});
		raw->addToggle(nullptr, u"Link previews"_q, [] { return LinkPreviewsEnabled(); }, [](bool on) {
			SetLinkPreviewsEnabled(on);
			Changes().fire({});
		});
		raw->addDescription(u"Making a link preview fetches the page from this computer, which shows your IP address to that site."_q);
		raw->addDivider();
		raw->addHeader(u"Archived chats"_q);
		for (const auto &[place, text] : {
				std::pair{ ArchivePlace::List, u"Show in the chat list"_q },
				std::pair{ ArchivePlace::Collapsed, u"Collapsed in the chat list"_q },
				std::pair{ ArchivePlace::TopButton, u"A button next to search"_q },
				std::pair{ ArchivePlace::MainMenu, u"Move to the main menu"_q } }) {
			raw->addRadio(text, [place = place] { return ArchiveDisplay() == place; }, [place = place] {
				SetArchiveDisplay(place);
			});
		}
		raw->addDivider();
		raw->addRow(&st::menuIconShortcut, u"Keyboard Shortcuts"_q, nullptr, [=] {
			closeAnd(_callbacks.showShortcuts);
		});
	} break;
	case Page::Data: {
		using Download = AutoDownload::Type;
		for (const auto group : { false, true }) {
			if (group) {
				raw->addDivider();
			}
			raw->addHeader(group ? u"In groups"_q : u"In private chats"_q);
			for (const auto &[type, label, icon] : {
					std::tuple{ Download::Photos, u"Photos"_q, &st::menuIconPhoto },
					std::tuple{ Download::Voice, u"Voice messages"_q, &st::settingsIconVoice },
					std::tuple{ Download::Videos, u"Videos"_q, &st::settingsIconVideos },
					std::tuple{ Download::Files, u"Files"_q, &st::settingsIconFiles } }) {
				raw->addToggle(icon, label, [=, type = type] {
					return AutoDownload::Enabled(type, group);
				}, [=, type = type](bool on) {
					AutoDownload::SetEnabled(type, group, on);
					Changes().fire({});
				});
			}
		}
		raw->addDescription(u"Videos and files download automatically up to 16 MB."_q);
		raw->addDivider();
		raw->addHeader(u"Storage"_q);
		const auto size = [](int64_t bytes) {
			return (bytes >= (int64_t(1) << 30))
				? u"%1 GB"_q.arg(bytes / double(int64_t(1) << 30), 0, 'f', 1)
				: u"%1 MB"_q.arg(bytes / double(1 << 20), 0, 'f', 1);
		};
		const auto cachedBytes = std::make_shared<int64_t>(_core->mediaUsage().second);
		raw->addRow(&st::menuIconStorage, u"Media on this computer"_q, [cachedBytes, size] {
			return size(*cachedBytes);
		}, [] {});
		raw->addRow(&st::menuIconShowInFolder, u"Download folder"_q, [] {
			const auto dir = QDir::toNativeSeparators(DownloadPath());
			const auto name = QFileInfo(dir).fileName();
			return name.isEmpty() ? dir : name;
		}, [=] {
			const auto dir = QFileDialog::getExistingDirectory(this, u"Choose download folder"_q, DownloadPath());
			if (!dir.isEmpty()) {
				auto settings = Settings();
				settings.setValue(u"data/download_path"_q, dir);
				Changes().fire({});
				rebuild();
			}
		});
		raw->addToggle(nullptr, u"Ask where to save files"_q, [] { return AskDownloadPath(); }, [](bool on) {
			SetBool(u"data/ask_download_path"_q, on);
		});
		raw->addToggle(nullptr, u"Remove media older than 3 months"_q, [] { return CleanOldMedia(); }, [=](bool on) {
			SetBool(u"data/clean_old"_q, on);
		});
		raw->addButton(&st::menuIconDeleteAttention, u"Clear media cache"_q, [=] {
			const auto [files, bytes] = _core->cleanMedia(0);
			*cachedBytes = _core->mediaUsage().second;
			ShowFeedbackToast(
				this,
				u"Removed %1 files (%2). They download again when opened."_q.arg(files).arg(size(bytes)),
				FeedbackCategory::Storage,
				FeedbackSeverity::RoutineInfo);
			rebuild();
		}, true);
		raw->addDescription(u"Media of messages kept after their deletion, and favorite stickers, always stay (from zapfastX)."_q);
	} break;
	case Page::Privacy: {
		// tdesktop's Privacy and Security: each row shows its value and
		// opens its options.
		const auto value = [=](const QString &category) {
			return [=]() -> QString {
				const auto i = _privacy.find(category);
				if (i == _privacy.end()) {
					return u"\u2026"_q;
				} else if (category == u"timer"_q) {
					return Ui::Whatagram::TtlText(i->second.toInt());
				} else if (category == u"readreceipts"_q) {
					return (i->second == u"all"_q) ? u"On"_q : u"Off"_q;
				} else if (category == u"calladd"_q) {
					return (i->second == u"known"_q) ? u"Silence unknown"_q : u"Everybody"_q;
				}
				return PrivacyValueName(i->second);
			};
		};
		const auto open = [=](const QString &category) {
			return [=] {
				_privacyCategory = category;
				showPage(Page::PrivacyChoice, true);
			};
		};
		raw->addHeader(u"Security"_q);
		raw->addRow(&st::menuIconTimer, u"Auto-Delete Messages"_q, value(u"timer"_q), open(u"timer"_q));
		raw->addRow(&st::menuIconBlock, u"Blocked Users"_q, [=] {
			const auto count = _core->blocklist().size();
			return count ? QString::number(count) : u"None"_q;
		}, [=] {
			closeAnd(_callbacks.showBlocked);
		});
		raw->addToggle(&st::menuIconGhost, u"Ghost mode"_q, [] { return GhostMode(); }, [=](bool on) {
			SetBool(u"privacy/ghost"_q, on);
			if (on) {
				_core->setActive(false);
			}
		});
		raw->addDescription(u"Never appear online, even while Whatagram is open (from zapfastX). Your typing and read receipts follow their own settings."_q);
		raw->addToggle(&st::menuIconScreenPrivacy, u"Screen privacy"_q, [] { return ScreenPrivacy(); }, [=](bool on) {
			SetScreenPrivacy(on);
			rebuild();
		});
		if (ScreenPrivacy()) {
			for (const auto &[part, title] : {
					std::pair{ PrivacyPart::Previews, u"Hide chat previews"_q },
					std::pair{ PrivacyPart::Messages, u"Hide messages"_q },
					std::pair{ PrivacyPart::Media, u"Hide media"_q },
					std::pair{ PrivacyPart::Names, u"Hide names"_q },
					std::pair{ PrivacyPart::Avatars, u"Hide avatars"_q } }) {
				raw->addToggle(nullptr, title, [=] { return ScreenPrivacyHides(part); }, [=](bool on) {
					PrivacyParts()[int(part)] = on;
					SetBool(PrivacyPartKey(part), on);
				});
			}
		}
		raw->addDescription(u"Chats, names, photos and messages stay covered until you point at them, for people looking over your shoulder. Ctrl+Shift+H turns it on and off."_q);
		raw->addToggle(&st::menuIconMarkRead, u"Send status view receipts"_q, [] { return SendStatusViewReceipts(); }, [](bool on) {
			SetBool(u"privacy/status_view_receipts"_q, on);
		});
		raw->addToggle(&st::menuIconMarkRead, u"Read groups privately"_q, [] { return PrivateGroupReads(); }, [=](bool on) {
			SetBool(u"privacy/private_group_reads"_q, on);
			_core->setPrivateGroupReads(on);
		});
		raw->addToggle(nullptr, u"Sync group reads when read receipts are off"_q, SyncGroupReadsWithoutReceipts, [](bool on) {
			SetBool(u"privacy/sync_group_reads_without_receipts"_q, on);
		});
		raw->addDescription(u"WhatsApp always sends read receipts in groups, even with yours off. With Read groups privately on, reading a group here tells nobody; your phone keeps it unread."_q);
		raw->addDivider();
		raw->addHeader(u"Privacy"_q);
		for (const auto &[category, title] : {
				std::pair{ u"last"_q, u"Last Seen"_q },
				std::pair{ u"online"_q, u"Online"_q },
				std::pair{ u"profile"_q, u"Profile Photo"_q },
				std::pair{ u"status"_q, u"About"_q },
				std::pair{ u"groupadd"_q, u"Groups"_q },
				std::pair{ u"calladd"_q, u"Calls"_q },
				std::pair{ u"readreceipts"_q, u"Read Receipts"_q } }) {
			raw->addRow(nullptr, title, value(category), open(category));
		}

	} break;
	case Page::SoundChoice: {
		const auto category = [&] {
			switch (_soundTarget) {
			case SoundTarget::IncomingCall: return SoundCategory::IncomingCall;
			case SoundTarget::CallRingback: return SoundCategory::CallRingback;
			case SoundTarget::CallBusy: return SoundCategory::CallBusy;
			case SoundTarget::CallConnected: return SoundCategory::CallConnected;
			case SoundTarget::CallEnded: return SoundCategory::CallEnded;
			default: return SoundCategory::IncomingMessage;
			}
		}();
		const auto key = [&] {
			switch (_soundTarget) {
			case SoundTarget::IncomingCall: return u"notifications/custom_call_incoming"_q;
			case SoundTarget::CallRingback: return u"notifications/custom_call_ringback"_q;
			case SoundTarget::CallBusy: return u"notifications/custom_call_busy"_q;
			case SoundTarget::CallConnected: return u"notifications/custom_call_connected"_q;
			case SoundTarget::CallEnded: return u"notifications/custom_call_ended"_q;
			default: return u"notifications/custom_message_sound"_q;
			}
		}();
		const auto current = [=] {
			const auto prefs = LoadSoundPreferences();
			switch (_soundTarget) {
			case SoundTarget::IncomingCall: return prefs.customCallIncoming;
			case SoundTarget::CallRingback: return prefs.customCallRingback;
			case SoundTarget::CallBusy: return prefs.customCallBusy;
			case SoundTarget::CallConnected: return prefs.customCallConnected;
			case SoundTarget::CallEnded: return prefs.customCallEnded;
			default: return prefs.customMessageSound;
			}
		};
		const auto choose = [=](const QString &value) {
			auto settings = Settings();
			settings.setValue(key, value);
			Changes().fire({});
			PlaySound(value, true);
		};
		const auto header = [&] {
			switch (_soundTarget) {
			case SoundTarget::IncomingCall: return u"For incoming calls"_q;
			case SoundTarget::CallRingback: return u"For outgoing ringback"_q;
			case SoundTarget::CallBusy: return u"For busy tone"_q;
			case SoundTarget::CallConnected: return u"For call connected"_q;
			case SoundTarget::CallEnded: return u"For call ended"_q;
			default: return u"For incoming messages"_q;
			}
		}();
		raw->addHeader(header);
		const auto presets = AvailableSoundPresets(category);
		for (const auto &value : presets) {
			raw->addRadio(SoundName(value), [=] { return current() == value; }, [=] { choose(value); });
		}
		const auto custom = [=] {
			const auto value = current();
			return !presets.contains(value) && (!_allSoundsExpanded || !AllBuiltInSoundPresets().contains(value));
		};
		if (custom()) {
			raw->addRadio(SoundName(current()), custom, [=] { PlaySound(current(), true); });
		}
		raw->addRow(nullptr, _allSoundsExpanded ? u"Hide all sounds"_q : u"All sounds"_q, nullptr, [=] {
			_allSoundsExpanded = !_allSoundsExpanded;
			rebuild();
		});
		if (_allSoundsExpanded) {
			for (const auto &value : AllBuiltInSoundPresets()) {
				if (!presets.contains(value)) {
					raw->addRadio(SoundName(value), [=] { return current() == value; }, [=] { choose(value); });
				}
			}
		}
		raw->addButton(&st::settingsIconChooseSound, u"Choose from File"_q, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a sound"_q,
				QString(),
				u"Sounds (*.ogg *.wav *.mp3 *.m4a *.flac)"_q);
			if (!path.isEmpty()) {
				choose(path);
				showPage(Page::SoundChoice, false);
			}
		});
	} break;
	case Page::PrivacyChoice: {
		const auto category = _privacyCategory;
		const auto current = [=] {
			const auto i = _privacy.find(category);
			return (i == _privacy.end()) ? QString() : i->second;
		};
		const auto choose = [=](const QString &value) {
			return [=] {
				if (current() == value) {
					// Unchanged (and an except list must not be re-sent).
					QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
					return;
				}
				if (category == u"timer"_q) {
					_core->setDefaultTimer(value.toInt());
				} else {
					_core->setPrivacy(category, value);
				}
				_privacy[category] = value;
				QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
			};
		};
		auto options = std::vector<std::pair<QString, QString>>();
		auto header = QString();
		auto about = QString();
		if (category == u"timer"_q) {
			header = u"Default message timer"_q;
			for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
				options.push_back({ QString::number(secs), Ui::Whatagram::TtlText(secs) });
			}
			about = u"New chats you start will have disappearing messages on, for this long."_q;
		} else if (category == u"online"_q) {
			header = u"Who can see when I'm online"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"match_last_seen"_q, u"Same as Last Seen"_q } };
		} else if (category == u"calladd"_q) {
			// WhatsApp's "Silence unknown callers".
			header = u"Who can call me"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"known"_q, u"Silence unknown callers"_q } };
			about = u"Calls from numbers you don't know are silenced; they still show in the chat and in notifications."_q;
		} else if (category == u"readreceipts"_q) {
			header = u"Read receipts"_q;
			options = { { u"all"_q, u"On"_q }, { u"none"_q, u"Off"_q } };
			about = u"Off: you won't send or receive read receipts. They are always sent in groups."_q;
		} else {
			header = (category == u"last"_q)
				? u"Who can see my last seen"_q
				: (category == u"profile"_q)
				? u"Who can see my profile photo"_q
				: (category == u"status"_q)
				? u"Who can see my About"_q
				: u"Who can add me to groups"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"contacts"_q, u"My Contacts"_q } };
			// "My contacts except…": shown when the account holds it; the
			// people it leaves out are chosen on the phone (as in ZapFast).
			if (current() == u"contact_blacklist"_q) {
				options.push_back({ u"contact_blacklist"_q, u"My Contacts Except…"_q });
			}
			if (category != u"groupadd"_q) {
				options.push_back({ u"none"_q, u"Nobody"_q });
			}
			about = (current() == u"contact_blacklist"_q)
				? u"The people left out are chosen on your phone: Settings → Privacy."_q
				: u"To leave out particular people, choose “My contacts except…” on your phone; Whatagram shows and keeps it."_q;
		}
		raw->addHeader(header);
		for (const auto &[value, text] : options) {
			raw->addRadio(text, [=, value = value] { return current() == value; }, choose(value));
		}
		if (!about.isEmpty()) {
			raw->addDescription(about);
		}
	} break;
	case Page::Advanced: {
		raw->addHeader(u"Data and storage"_q);
		raw->addRow(&st::menuIconDownload, u"Automatic media download"_q, nullptr, [=] {
			showPage(Page::Data, true);
		});
		raw->addRow(&st::menuIconSync, u"Sync with phone"_q, nullptr, [=] {
			// Pinned, muted and archived chats, stars, names, stickers.
			_core->syncWithPhone();
		});
		raw->addDivider();
		const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
		raw->addHeader(u"System integration"_q);
		if (hasTray) {
			raw->addToggle(nullptr, u"Launch Whatagram when the system starts"_q, [] {
				return Tray::AutostartEnabled();
			}, [](bool on) {
				Tray::SetAutostart(on);
			});
			raw->addToggle(nullptr, u"Launch minimized"_q, [] { return StartMinimized(); }, [](bool on) {
				SetBool(u"advanced/start_minimized"_q, on);
			});
			raw->addToggle(nullptr, u"Close to the system tray"_q, [] { return CloseToTray(); }, [](bool on) {
				SetBool(u"advanced/close_to_tray"_q, on);
			});
			raw->addDescription(u"Off: closing the window quits Whatagram."_q);
		}
		raw->addDivider();
		raw->addHeader(u"Animation style"_q);
		const auto chooseStyle = [=](bool telegram) {
			if (TelegramAnimationStyle() == telegram) {
				return;
			}
			SetBool(u"advanced/telegram_animations"_q, telegram);
			update();
			Ui::CreateChild<ConfirmBox>(window(), u"Animation style"_q,
				u"The new animation style applies after Whatagram restarts. Restart now?"_q,
				u"Restart"_q, crl::guard(this, [=] { restart(); }));
		};
		raw->addRadio(u"Whatagram"_q, [] { return !TelegramAnimationStyle(); }, [=] { chooseStyle(false); });
		raw->addRadio(u"Telegram"_q, [] { return TelegramAnimationStyle(); }, [=] { chooseStyle(true); });
		raw->addDescription(u"Telegram: windows and boxes fade like in Telegram Desktop (a cached image, never the live window), and what Telegram does at once happens at once here: reply bars, chat list reordering, hover effects, notification popups. Applies after a restart."_q);
		raw->addDivider();
		raw->addHeader(u"Window appearance"_q);
		raw->addRadio(u"Integrated title bar"_q, [] { return !NativeWindowFrame(); }, [=] {
			SetBool(u"advanced/native_window_frame"_q, false);
			rebuild();
		});
		raw->addRadio(u"Native Windows title bar"_q, [] { return NativeWindowFrame(); }, [=] {
			SetBool(u"advanced/native_window_frame"_q, true);
			rebuild();
		});
		raw->addDescription(u"Integrated mode blends the title bar with your theme while preserving Windows Snap and resize controls."_q);
		raw->addDivider();
		raw->addHeader(u"Performance"_q);
		raw->addRow(&st::menuIconPowerUsage, u"Battery and animations"_q, nullptr, [=] {
			showPage(Page::BatteryAndAnimations, true);
		});
		raw->addDivider();
		raw->addHeader(u"Updates"_q);
		raw->addButton(nullptr, u"Check for updates"_q, [=] { checkForUpdates(); });
		raw->addWidgets({ new SettingsFooterWidget(raw) }, 340, 30);
	} break;
	case Page::Categories: {
		raw->addHeader(u"Category tabs"_q);
		raw->addDescription(u"Switch a tab on or off, or drag it by its handle to change the order. All chats always comes first."_q);
		const auto core = _core;
		raw->addWidgets({ new Dialogs::CategoryEditor(raw, [=] {
			auto labels = std::vector<std::pair<QString, QString>>();
			for (const auto &label : core->labels()) {
				if (label.custom()) {
					labels.emplace_back(label.id, label.name);
				}
			}
			return Categories(labels, !core->favoriteChats().isEmpty());
		}, st::settingsPadding) }, 0, 0);
		raw->addDivider();
		raw->addToggle(&st::menuIconShowInChat, u"Fit sidebar to categories automatically"_q, [] { return AutoSidebarResize(); }, [](bool on) {
			SetBool(u"dialogs/auto_sidebar_resize"_q, on);
		});
		raw->addDescription(u"Right-click the tabs over the chat list to show or hide them quickly."_q);
	} break;
	case Page::MainMenu: {
		raw->addHeader(u"Main menu shortcuts"_q);
		raw->addDescription(u"Choose which shortcuts appear in the main menu. You can also right-click an item in the menu to hide it."_q);
		for (const auto &[key, label, icon] : {
			std::tuple{ u"accounts"_q, u"Other accounts"_q, &st::menuIconProfile },
			std::tuple{ u"add_account"_q, u"Add Account"_q, &st::menuIconAddAccount },
			std::tuple{ u"locked"_q, u"Locked Chats"_q, &st::menuIconLock },
			std::tuple{ u"new_chat"_q, u"New Chat"_q, &st::menuIconNewChat },
			std::tuple{ u"new_group"_q, u"New Group"_q, &st::menuIconGroups },
			std::tuple{ u"new_channel"_q, u"New Channel"_q, &st::menuIconChannel },
			std::tuple{ u"join"_q, u"Join Group"_q, &st::menuIconLink },
			std::tuple{ u"status"_q, u"Status"_q, &st::menuIconStatus },
			std::tuple{ u"communities"_q, u"Communities"_q, &st::menuIconGroups },
			std::tuple{ u"starred"_q, u"Favorites"_q, &st::menuIconStar },
			std::tuple{ u"shortcuts"_q, u"Keyboard Shortcuts"_q, &st::menuIconShortcuts },
		}) {
			raw->addToggle(icon, label, [key] { return MainMenuItemShown(key); }, [key](bool on) {
				SetBool(u"menu/show_"_q + key, on);
			});
		}
	} break;
	case Page::SpeakersAndCamera: {
		const auto outputs = QMediaDevices::audioOutputs();
		const auto savedOut = SelectedAudioOutputId();
		raw->addHeader(u"Speakers / Headphones"_q);
		raw->addRadio(u"Default system device"_q, [savedOut] { return savedOut.isEmpty(); }, [=] {
			auto settings = Settings();
			settings.remove(u"audio/output_device_id"_q);
			Changes().fire({});
			rebuild();
		});
		for (const auto &dev : outputs) {
			const auto id = dev.id();
			raw->addRadio(dev.description(), [savedOut, id] { return savedOut == id; }, [=] {
				auto settings = Settings();
				settings.setValue(u"audio/output_device_id"_q, QString::fromLatin1(id.toHex()));
				Changes().fire({});
				rebuild();
			});
		}
		raw->addDivider();
		const auto inputs = QMediaDevices::audioInputs();
		const auto savedIn = SelectedAudioInputId();
		raw->addHeader(u"Microphone"_q);
		raw->addRadio(u"Default system device"_q, [savedIn] { return savedIn.isEmpty(); }, [=] {
			auto settings = Settings();
			settings.remove(u"audio/input_device_id"_q);
			Changes().fire({});
			rebuild();
		});
		auto activeInput = QMediaDevices::defaultAudioInput();
		for (const auto &dev : inputs) {
			const auto id = dev.id();
			if (!savedIn.isEmpty() && savedIn == id) {
				activeInput = dev;
			}
			raw->addRadio(dev.description(), [savedIn, id] { return savedIn == id; }, [=] {
				auto settings = Settings();
				settings.setValue(u"audio/input_device_id"_q, QString::fromLatin1(id.toHex()));
				Changes().fire({});
				rebuild();
			});
		}
		raw->addToggle(nullptr, u"Echo and noise cancellation"_q, [] { return CallEchoSuppression(); }, [=](bool on) {
			SetBool(u"calls/echo_suppression"_q, on);
			_core->setEchoSuppression(on);
		});
		raw->addDescription(u"Removes the other person's voice coming back from your speakers, and steady background noise, from your microphone. You can both talk at the same time."_q);
		raw->addHeader(u"Microphone test"_q);
		raw->addWidgets({ new MicTestWidget(raw, activeInput) }, 280, 0);
		raw->addDivider();
		const auto cameras = QMediaDevices::videoInputs();
		const auto savedCam = SelectedCameraId();
		raw->addHeader(u"Camera"_q);
		raw->addRadio(u"Default system camera"_q, [savedCam] { return savedCam.isEmpty(); }, [=] {
			auto settings = Settings();
			settings.remove(u"video/camera_id"_q);
			Changes().fire({});
			rebuild();
		});
		auto activeCam = QMediaDevices::defaultVideoInput();
		for (const auto &dev : cameras) {
			const auto id = dev.id();
			if (!savedCam.isEmpty() && savedCam == id) {
				activeCam = dev;
			}
			raw->addRadio(dev.description(), [savedCam, id] { return savedCam == id; }, [=] {
				auto settings = Settings();
				settings.setValue(u"video/camera_id"_q, QString::fromLatin1(id.toHex()));
				Changes().fire({});
				rebuild();
			});
		}
		raw->addHeader(u"Camera preview"_q);
		raw->addWidgets({ new CameraPreviewWidget(raw, activeCam) }, 280, 0);
	} break;
	case Page::BatteryAndAnimations: {
		const auto pwr = ReadPowerStatus();
		const auto powerLabel = !pwr.onBattery
			? u"On AC power"_q
			: pwr.batterySaver
			? (pwr.percent >= 0 ? u"Battery saver active (%1%)"_q.arg(pwr.percent) : u"Battery saver active"_q)
			: (pwr.percent >= 0 ? u"On battery (%1%)"_q.arg(pwr.percent) : u"On battery"_q);
		raw->addHeader(u"Power"_q);
		raw->addRow(&st::menuIconPowerUsage, u"Power status"_q, [powerLabel] { return powerLabel; }, [] {});
		raw->addToggle(nullptr, u"Reduce animations when battery saver is on"_q, [] {
			return ReduceAnimationsOnBattery();
		}, [](bool on) {
			SetBool(u"advanced/reduce_on_battery"_q, on);
			anim::SetDisabled(!EffectiveAnimationsEnabled());
		});
		raw->addDivider();
		raw->addHeader(u"Animations"_q);
		raw->addToggle(&st::menuIconPowerUsage, u"Interface animations"_q, [] { return AnimationsEnabled(); }, [](bool on) {
			SetBool(u"advanced/animations"_q, on);
			anim::SetDisabled(!EffectiveAnimationsEnabled());
		});
		raw->addToggle(nullptr, u"Animated stickers"_q, [] { return StickerAnimationsEnabled(); }, [](bool on) {
			SetBool(u"animations/stickers"_q, on);
		});
		raw->addToggle(nullptr, u"Autoplay GIFs"_q, [] { return GifAnimationsEnabled(); }, [](bool on) {
			SetBool(u"animations/gifs"_q, on);
		});
		raw->addToggle(nullptr, u"Chat effects & transitions"_q, [] { return ChatEffectsAnimationsEnabled(); }, [](bool on) {
			SetBool(u"animations/chat_effects"_q, on);
		});
	} break;
	}
	return result;
}

void SettingsBox::startReveal(QPixmap fromContent, int fromHeight) {
	auto to = Ui::GrabWidget(_content, QRect(QPoint(), _content->size()), st::boxBg->c);
	const auto overlay = Ui::CreateChild<SettingsReveal>(
		this,
		std::move(fromContent),
		std::move(to),
		[=] { return _scroll->geometry(); },
		[=] { return _scroll->scrollTop(); },
		[=] { return _reveal.value(1.); });
	if (!overlay->changed()) {
		delete overlay;
		return;
	}
	_revealOverlay = overlay;
	_revealFrom = fromHeight;
	_revealTo = panelHeight();
	// tdesktop's SlideWrap: slideWrapDuration (150ms), linear.
	_reveal.start([=] {
		layout();
		update();
		if (const auto raw = _revealOverlay.data()) {
			static_cast<SettingsReveal*>(raw)->refresh();
			if (!_reveal.animating()) {
				delete raw;
			}
		}
	}, 0., 1., 150, anim::linear);
	layout();
	overlay->refresh();
}

int SettingsBox::panelHeight() const {
	if (_reveal.animating()) {
		return anim::interpolate(_revealFrom, _revealTo, _reveal.value(1.));
	}
	const auto searchH = (_page == Page::Main) ? kSearchBarHeight : 0;
	const auto content = _content ? _content->height() : 0;
	const auto margin = TelegramLook() ? TelegramLayerTop(height()) : st::forwardMargin;
	return std::max(
		std::min(st::forwardTitleHeight + searchH + content + st::forwardRadius, height() - 2 * margin),
		st::forwardTitleHeight);
}

QRect SettingsBox::panelRect() const {
	const auto w = std::max(std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin), 0);
	const auto h = panelHeight();
	// Telegram style: Info::LayerWidget sits at a fixed top and grows down.
	const auto top = TelegramLook() ? TelegramLayerTop(height()) : (height() - h) / 2;
	return QRect((width() - w) / 2, top, w, h);
}

int SettingsLayerWidth() {
	return SettingsPanelWidth();
}

int TelegramLayerTop(int windowHeight) {
	// Info::LayerWidget::countGeometry: infoLayerTopMinimal..Maximal.
	return std::clamp(
		windowHeight / 24,
		style::ConvertScale(20),
		style::ConvertScale(40));
}

QPixmap SettingsBox::CapturePage(QWidget *page, QRect panel) {
	if (panel.isEmpty()) {
		return {};
	}
	// Capture only this page, ignoring its initial layer fade and outside dimmer.
	const auto effect = page->graphicsEffect();
	const auto enabled = effect && effect->isEnabled();
	if (enabled) {
		effect->setEnabled(false);
	}
	Ui::SendPendingMoveResizeEvents(page);
	const auto ratio = page->devicePixelRatioF();
	auto frame = QPixmap(QSize(
		int(std::ceil(panel.width() * ratio)),
		int(std::ceil(panel.height() * ratio))));
	frame.setDevicePixelRatio(ratio);
	frame.fill(st::boxBg->c);
	{
		auto p = QPainter(&frame);
		auto capture = QScopedValueRollback(CapturingSettingsPage, page);
		Ui::RenderWidget(p, page, QPoint(), panel);
	}
	if (enabled) {
		effect->setEnabled(true);
	}
	return frame;
}

void SettingsBox::PaintPageSurface(QPainter &p, QWidget *page, QRect panel) {
	if (page == CapturingSettingsPage) {
		p.fillRect(panel, st::boxBg);
		p.fillRect(panel.x(), panel.y() + st::forwardTitleHeight - st::lineWidth,
			panel.width(), st::lineWidth, st::shadowFg);
	} else {
		Ui::Whatagram::PaintBoxSurface(p, page->rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	}
}

void SettingsBox::SlidePages(QWidget *parent, QPixmap from, QPixmap to, bool forward, Fn<void()> done) {
	if (anim::Disabled() || from.isNull() || to.isNull()) {
		done();
		return;
	}
	new SettingsSlide(parent, std::move(from), std::move(to), forward, std::move(done));
}

void SettingsBox::openPrivacy() {
	_core->fetchPrivacy();
	showPage(Page::Privacy, true);
}

void SettingsBox::showPage(Page page, bool forward) {
	if (_sliding) {
		return;
	}
	const auto from = (_content && isVisible() && !anim::Disabled())
		? CapturePage(this, panelRect())
		: QPixmap();
	_page = page;
	_content = _scroll->setOwnedWidget(buildPage(page));
	_content->show();
	layout();
	_scroll->scrollToY(0);
	update();
	if (from.isNull()) {
		return;
	}
	const auto to = CapturePage(this, panelRect());
	_sliding = true;
	hide();
	SlidePages(parentWidget(), from, to, forward, [guard = QPointer(this)] {
		if (guard) {
			guard->_sliding = false;
			guard->show();
			guard->setFocus();
		}
	});
}

void SettingsBox::addSeasonalSection(not_null<SettingsPage*> raw) {
	const auto change = [=](Fn<void(SeasonalPrefs&)> edit, bool relayout) {
		auto prefs = CurrentSeasonalPrefs();
		edit(prefs);
		SetSeasonalPrefs(prefs);
		Changes().fire({});
		if (relayout) {
			rebuild();
		} else {
			update();
		}
	};
	const auto mode = [] { return CurrentSeasonalPrefs().mode; };
	raw->addHeader(u"Seasonal effects"_q);
	raw->addRadio(u"Automatic"_q, [=] { return mode() == SeasonalMode::Automatic; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Automatic; }, true);
	});
	raw->addRadio(u"Custom"_q, [=] { return mode() == SeasonalMode::Custom; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Custom; }, true);
	});
	raw->addRadio(u"Disabled"_q, [=] { return mode() == SeasonalMode::Disabled; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Disabled; }, true);
	});
	if (mode() == SeasonalMode::Custom) {
		raw->addRow(&st::menuIconStar, u"Experience"_q, [] {
			return SeasonName(CurrentSeasonalPrefs().custom);
		}, [=] {
			_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
			const auto current = CurrentSeasonalPrefs().custom;
			for (const auto season : AllSeasons()) {
				_menu->addAction(
					SeasonName(season),
					[=] { change([=](SeasonalPrefs &p) { p.custom = season; }, false); },
					(season == current) ? &st::menuIconChecked : nullptr);
			}
			_menu->popup(QCursor::pos());
		});
	}
	// Kept while Disabled, so turning it back on restores them.
	const auto globallyAnimated = AnimationsEnabled();
	raw->addToggle(&st::menuIconPowerUsage, u"Seasonal animations"_q, [=] {
		return globallyAnimated && CurrentSeasonalPrefs().animations;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.animations = on; }, false);
	}, globallyAnimated && mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconPalette, u"Seasonal app icon"_q, [] {
		return CurrentSeasonalPrefs().icons;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.icons = on; }, false);
	}, mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconSettings, u"Effects on the whole menu"_q, [=] {
		return globallyAnimated && CurrentSeasonalPrefs().menuSnow;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.menuSnow = on; }, false);
	}, globallyAnimated && mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconChatBubble, u"Effects over the chat list"_q, [=] {
		return globallyAnimated && CurrentSeasonalPrefs().chatListEffects;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.chatListEffects = on; }, false);
	}, globallyAnimated && mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconChatBubble, u"Effects in conversations"_q, [=] {
		return globallyAnimated && CurrentSeasonalPrefs().chatEffects;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.chatEffects = on; }, false);
	}, globallyAnimated && mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconPalette, u"Seasonal themes"_q, [] {
		return CurrentSeasonalPrefs().seasonalThemes;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.seasonalThemes = on; }, false);
	}, mode() != SeasonalMode::Disabled);
	raw->addToggle(&st::menuIconStar, u"Festive menu icons"_q, [] {
		return CurrentSeasonalPrefs().festiveMenuIcons;
	}, [=](bool on) {
		change([=](SeasonalPrefs &p) { p.festiveMenuIcons = on; }, false);
	}, mode() != SeasonalMode::Disabled);
	raw->addDescription(u"The Christmas theme replaces yours from December 1 to 30, New Year on December 31 and January 1, Valentine on February 14 and Halloween on October 31; then your own comes back. Picking another theme in that time turns this off."_q);
	raw->addDescription(u"Seasonal effects (Christmas snow, New Year, Valentine's, Halloween and birthdays) can cover the whole side menu instead of only its top."_q);
	raw->addDescription(u"Festive menu icons: use specially designed festive menu icons for Christmas, New Year, Valentine's Day and Halloween. These icons adapt to your current theme. They also come with a festive theme you pick, and stay when animations are off; the preview below shows them."_q);
	raw->addRow(&st::menuIconCalendar, u"Your birthday"_q, [] {
		const auto birthday = CurrentSeasonalPrefs().birthday;
		return birthday.isValid() ? QLocale().toString(birthday, u"d MMMM"_q) : u"Not set"_q;
	}, [=] {
		const auto birthday = CurrentSeasonalPrefs().birthday;
		Ui::CreateChild<InputBox>(
			this,
			u"Your birthday"_q,
			u"Day/month, like 14/03 (empty to remove)"_q,
			birthday.isValid() ? birthday.toString(u"dd/MM"_q) : QString(),
			u"Save"_q,
			[=](QString text) {
				text = text.trimmed();
				auto date = QDate();
				if (!text.isEmpty()) {
					const auto parts = text.split(QRegularExpression(uR"([/.\-\s]+)"_q), Qt::SkipEmptyParts);
					if (parts.size() >= 2) {
						date = QDate(2000, parts[1].toInt(), parts[0].toInt()); // 2000 keeps Feb 29
					}
					if (!date.isValid()) {
						ShowFeedbackToast(this, u"That isn't a day and month, like 14/03."_q, FeedbackCategory::Action, FeedbackSeverity::Warning);
						return;
					}
				}
				change([=](SeasonalPrefs &p) { p.birthday = date; }, false);
			});
	});
	const auto preview = Ui::CreateChild<Ui::SeasonalPreview>(raw.get());
	raw->addWidgets({ preview });
	raw->addButton(&st::menuIconGift, u"Preview"_q, [=] {
		if (!EffectiveAnimationsEnabled()) {
			ShowFeedbackToast(this, u"Animations are off (Battery and Animations), so seasonal effects don't play."_q);
			return;
		}
		const auto prefs = CurrentSeasonalPrefs();
		const auto today = ResolveSeason(prefs, QDate::currentDate());
		// What would show; with nothing on today, the chosen experience.
		preview->play((today != Season::None) ? today : prefs.custom);
	});
	raw->addDescription(u"Automatic follows the date: Christmas from 1 December to 1 January, New Year on 31 December and 1 January, Valentine's Day on 14 February, Halloween on 31 October, and your birthday (kept on this computer only). They play over the main menu's cover. Turning off Interface animations stops them; the seasonal icon stays."_q);
}

void SettingsBox::rebuild() {
	if (!_content) {
		return;
	}
	// After the click that asked for it has finished.
	QTimer::singleShot(0, this, [=] {
		const auto top = _scroll->scrollTop();
		const auto panelWidth = std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin);
		const auto reveal = TelegramLook() && !anim::Disabled() && !_sliding && isVisible();
		auto from = reveal
			? Ui::GrabWidget(_content, QRect(QPoint(), _content->size()), st::boxBg->c)
			: QPixmap();
		const auto fromHeight = panelHeight();
		delete _revealOverlay.data();
		_reveal.stop();
		_content = _scroll->setOwnedWidget(buildPage(_page));
		_content->show();
		_content->resizeToWidth(panelWidth);
		layout();
		_scroll->scrollToY(top);
		update();
		if (!from.isNull()) {
			startReveal(std::move(from), fromHeight);
		}
	});
}

void SettingsBox::showMoreMenu() {
	// tdesktop's settings menu: edit the profile, or log out.
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	_menu->addAction(u"Edit Profile"_q, [=] {
		_menu->hideMenu(true);
		_callbacks.showProfile();
	}, &st::menuIconEdit);
	_menu->addAction(u"Log Out"_q, [=] {
		closeAnd(_callbacks.showLogout);
	}, &st::menuIconLeaveAttention);
	_menu->popup(_more->mapToGlobal(QPoint(_more->width(), _more->height())));
}

void SettingsBox::checkForUpdates() {
	if (_checkingForUpdates) {
		return;
	}
	_checkingForUpdates = true;
	ShowFeedbackToast(this, u"Checking for updates…"_q, FeedbackCategory::Update, FeedbackSeverity::RoutineInfo);
	const auto manager = new QNetworkAccessManager(this);
	auto request = QNetworkRequest(QUrl(u"https://api.github.com/repos/lucasvhol/whatagram/releases/latest"_q));
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setRawHeader("User-Agent", "Whatagram");
	request.setTransferTimeout(15000);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
	const auto reply = manager->get(request);
	reply->setReadBufferSize(1024 * 1024 + 1);
	connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (reply->bytesAvailable() > 1024 * 1024) {
			reply->abort();
		}
	});
	connect(reply, &QNetworkReply::finished, this, [=] {
		_checkingForUpdates = false;
		manager->deleteLater();
		const auto tag = (reply->error() == QNetworkReply::NoError
				&& reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
			? Bridge::NewerReleaseTag(QCoreApplication::applicationVersion(), reply->readAll())
			: std::nullopt;
		if (!tag) {
			ShowFeedbackToast(this, u"Could not check for updates. Try again later."_q, FeedbackCategory::Update, FeedbackSeverity::Warning);
		} else if (!tag->isEmpty()) {
			Ui::CreateChild<ConfirmBox>(window(), u"Update available"_q,
				u"Whatagram %1 is available."_q.arg(*tag), u"Open release page"_q, [tag = *tag] {
					QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram/releases/tag/"_q + tag));
				}, false);
		} else {
			ShowFeedbackToast(this, u"Whatagram is up to date."_q, FeedbackCategory::Update, FeedbackSeverity::RoutineInfo);
		}
	});
}

SettingsBox::Page SettingsBox::parentPage() const {
	return (_page == Page::PrivacyChoice)
		? Page::Privacy
		: (_page == Page::SoundChoice)
		? Page::Notifications
		: (_page == Page::Data)
		? Page::Main
		: (_page == Page::MainMenu || _page == Page::Categories)
		? Page::Chats
		: Page::Main;
}

QString SettingsBox::pageTitle() const {
	if (_page == Page::SoundChoice) {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return u"Incoming Call"_q;
		case SoundTarget::CallRingback: return u"Call Ringback"_q;
		case SoundTarget::CallBusy: return u"Call Busy"_q;
		case SoundTarget::CallConnected: return u"Call Connected"_q;
		case SoundTarget::CallEnded: return u"Call Ended"_q;
		default: return u"Incoming Message"_q;
		}
	} else if (_page != Page::PrivacyChoice) {
		return PageTitle(_page);
	}
	const auto &c = _privacyCategory;
	return (c == u"last"_q) ? u"Last Seen"_q
		: (c == u"online"_q) ? u"Online"_q
		: (c == u"profile"_q) ? u"Profile Photo"_q
		: (c == u"status"_q) ? u"About"_q
		: (c == u"groupadd"_q) ? u"Groups"_q
		: (c == u"readreceipts"_q) ? u"Read Receipts"_q
		: (c == u"calladd"_q) ? u"Calls"_q
		: u"Auto-Delete Messages"_q;
}

void SettingsBox::debugClick(int y) {
	if (!_content) {
		return;
	}
	const auto point = QPointF(100, y);
	const auto global = QPointF(_content->mapToGlobal(point.toPoint()));
	auto press = QMouseEvent(QEvent::MouseButtonPress, point, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &press);
	auto release = QMouseEvent(QEvent::MouseButtonRelease, point, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &release);
}

void SettingsBox::openMainMenuSettings() {
	showPage(Page::MainMenu, true);
}

void SettingsBox::openCategorySettings() {
	showPage(Page::Categories, true);
}

void SettingsBox::debugPage(int page) {
	if (page == 5) {
		_core->fetchPrivacy();
	}
	showPage(Page(std::clamp(page, 0, int(Page::Categories))), true);
}

void SettingsBox::setSearchExpanded(bool expanded) {
	if (_searchExpanded == expanded) {
		if (expanded && _search) {
			_search->setFocus();
		}
		return;
	}
	_searchExpanded = expanded;
	if (!expanded && _search && !_search->getLastText().isEmpty()) {
		_search->setText(QString());
	}
	if (!expanded && _searchFocused) {
		// Keys go back to the box (Escape closes it, Ctrl+F reopens).
		setFocus();
	}
	_searchAnim.start(
		[=] { layout(); },
		expanded ? 0. : 1.,
		expanded ? 1. : 0.,
		st::fadeWrapDuration,
		anim::easeOutCirc);
	if (expanded && _search && _page == Page::Main) {
		_search->show();
		_search->setFocus();
	}
	layout();
	if (_page == Page::Main) {
		rebuild();
	}
}

void SettingsBox::layout() {
	if (_content) {
		_content->resizeToWidth(std::max(0, std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin)));
	}
	const auto panel = panelRect();
	auto top = panel.y() + st::forwardTitleHeight;
	const auto searchProgress = (_page == Page::Main)
		? _searchAnim.value(_searchExpanded ? 1. : 0.)
		: 0.;
	const auto searchHeight = int(std::round(kSearchBarHeight * searchProgress));
	_searchBand = QRect(panel.x(), top, panel.width(), searchHeight);
	if (_search) {
		// While it opens the field stays shown, even on the first frame
		// (no height yet): hiding it would take away the focus it was just
		// given, and the first key typed would be lost.
		const auto opening = _searchExpanded && _page == Page::Main;
		if (_page == Page::Main && (searchHeight > 0 || opening)) {
			const auto pad = st::settingsPadding.left();
			const auto searchW = std::max(panel.width() - 2 * pad, 60);
			_search->resizeToWidth(searchW);
			_search->moveToLeft(panel.x() + pad, top + (searchHeight - _search->height()) / 2);
			_search->show();
			if (_searchClear) {
				_searchClear->moveToLeft(
					_search->x() + searchW - _searchClear->width(),
					_search->y() + (_search->height() - _searchClear->height()) / 2);
				_searchClear->setVisible(_searchExpanded && !_search->getLastText().isEmpty());
				_searchClear->raise();
			}
			top += searchHeight;
		} else {
			_search->hide();
			if (_searchClear) {
				_searchClear->hide();
			}
		}
	}
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	_more->moveToLeft(panel.right() + 1 - _close->width() - _more->width() + 6, panel.y() + (st::forwardTitleHeight - _more->height()) / 2);
	_more->setVisible(_page == Page::Main);
	_searchToggle->moveToLeft(_more->x() - _searchToggle->width() + 4, panel.y() + (st::forwardTitleHeight - _searchToggle->height()) / 2);
	_searchToggle->setVisible(_page == Page::Main);
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	_back->setVisible(_page != Page::Main);
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
	layout();
}

bool SettingsBox::eventFilter(QObject *object, QEvent *event) {
	if (object == _search.data()
		&& (event->type() == QEvent::Enter || event->type() == QEvent::Leave)) {
		const auto over = (event->type() == QEvent::Enter);
		if (_searchOver != over) {
			_searchOver = over;
			_searchOverAnimation.start(
				[=] { update(_searchBand); },
				over ? 0. : 1.,
				over ? 1. : 0.,
				120,
				anim::easeOutCirc);
		}
	}
	return RpWidget::eventFilter(object, event);
}

void SettingsBox::paintSearchSurface(QPainter &p) {
	if (!_search || _search->isHidden() || _searchBand.isEmpty()) {
		return;
	}
	const auto &colors = Theme::SettingsSearch();
	const auto over = _searchOverAnimation.value(_searchOver ? 1. : 0.);
	const auto focus = _searchFocusAnimation.value(_searchFocused ? 1. : 0.);
	const auto bg = anim::color(anim::color(colors.bg, colors.bgOver, over), colors.bgActive, focus);
	const auto border = anim::color(colors.border, colors.borderActive, focus);
	const auto rect = QRectF(_search->geometry()).adjusted(0.5, 0.5, -0.5, -0.5);
	const auto radius = rect.height() / 2.;
	p.save();
	p.setClipRect(_searchBand);
	// Fades in with the bar as it opens.
	p.setOpacity(std::clamp(_searchBand.height() / double(kSearchBarHeight), 0., 1.));
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(border, st::settingsSearchBorder));
	p.setBrush(bg);
	p.drawRoundedRect(rect, radius, radius);
	p.restore();
}

void SettingsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	PaintPageSurface(p, this, panel);
	paintSearchSurface(p);
	const auto backShown = (_page != Page::Main);
	const auto titleBaseline = panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + (backShown ? _back->width() : st::settingsPadding.left()),
		titleBaseline,
		pageTitle());
}

void SettingsBox::restart() {
	// The new process waits for this one's single-instance lock.
	QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
	QCoreApplication::quit();
}

void SettingsBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void SettingsBox::keyPressEvent(QKeyEvent *e) {
	if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_F && _page == Page::Main) {
		setSearchExpanded(true);
	} else if (e->key() == Qt::Key_Escape) {
		if (_page == Page::Main && _searchExpanded) {
			setSearchExpanded(false);
		} else if (_page != Page::Main) {
			showPage(parentPage(), false);
		} else {
			close();
		}
	} else if (e->key() == Qt::Key_Backspace && _page != Page::Main) {
		showPage(parentPage(), false);
	}
}

void SettingsBox::close() {
	StopSoundPreview();
	Ui::Whatagram::FadeOutLayer(this);
}

void SettingsBox::closeAnd(Fn<void()> callback) {
	close();
	if (callback) {
		callback();
	}
}

} // namespace Window
