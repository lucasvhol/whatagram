// SPDX-License-Identifier: GPL-3.0-or-later
//
// Phase 10G: seasonal policy (dates, precedence, preferences, celebration
// rate limit, icon fallback) and the effect layer's lifecycle (global
// animation switch, hide/show, pause, finite fireworks, destruction while
// animating, repeated open/close, every theme, high DPI, frame cost).
#include "window/seasonal.h"
#include "window/theme.h"
#include "window/tray.h"
#include "core/application.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/effects/animations.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QDir>
#include <cmath>
#include <QtCore/QElapsedTimer>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimeZone>
#include <QtGui/QPainter>
#include <QtTest/QtTest>

namespace Window {
bool ModernLook() {
	return false;
}
} // namespace Window

using namespace Window;

namespace {

QDate D(int y, int m, int d) {
	return QDate(y, m, d);
}

void Spin(int ms) {
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < ms) {
		QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
	}
}

// Draws the widget into an image and counts the pixels it changed from
// the plain background.
int PaintedPixels(QWidget *widget, int ratio = 1) {
	auto image = QImage(widget->size() * ratio, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	image.fill(Qt::transparent);
	widget->render(&image);
	auto count = 0;
	const auto bg = st::windowBg->c.rgb();
	for (auto y = 0; y != image.height(); ++y) {
		const auto line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
		for (auto x = 0; x != image.width(); ++x) {
			if ((line[x] | 0xFF000000) != (bg | 0xFF000000) && qAlpha(line[x])) {
				++count;
			}
		}
	}
	return count;
}

} // namespace

class SeasonalTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void init();

	// Policy.
	void automaticDateRanges();
	void decemberFirstActivates();
	void newYearTakesPrecedenceOverChristmas();
	void yearRollover();
	void customWorksOutsideItsSeason();
	void disabledShowsNothingAndKeepsPreferences();
	void settingsPersist();
	void runtimeChangesNotify();
	void birthdayAndLeapDay();
	void localDateDecidesAcrossTimeZones();
	void celebrationsAreRateLimited();
	void iconFallsBackToStandard();
	void menuExtras();

	// Effects.
	void globalAnimationSwitchStopsParticles();
	void hiddenEffectStopsScheduling();
	void pausedEffectHoldsStill();
	void fireworksAreFiniteAndWaitForShow();
	void destroyingWhileAnimatingIsSafe();
	void repeatedOpenCloseKeepsOneLayer();
	void everyThemeRenders();
	void highDpiSprites();
	void trayBadgeSitsApartInTheBottomRight();
	void trayIconStyleSettingIsForgotten();
	void frameCost();

private:
	QTemporaryDir _data;
};

void SeasonalTests::init() {
	anim::SetDisabled(false);
	style::SetDevicePixelRatio(1);
	SetSeasonalPrefs(SeasonalPrefs());
}

void SeasonalTests::automaticDateRanges() {
	const auto none = QDate();
	QCOMPARE(AutomaticSeason(D(2026, 11, 30), none), Season::None);
	QCOMPARE(AutomaticSeason(D(2026, 12, 15), none), Season::Christmas);
	QCOMPARE(AutomaticSeason(D(2026, 12, 30), none), Season::Christmas);
	QCOMPARE(AutomaticSeason(D(2027, 1, 2), none), Season::None);
	QCOMPARE(AutomaticSeason(D(2027, 2, 13), none), Season::None);
	QCOMPARE(AutomaticSeason(D(2027, 2, 14), none), Season::Valentine);
	QCOMPARE(AutomaticSeason(D(2027, 2, 15), none), Season::None);
	QCOMPARE(AutomaticSeason(D(2027, 10, 30), none), Season::None);
	QCOMPARE(AutomaticSeason(D(2027, 10, 31), none), Season::Halloween);
	QCOMPARE(AutomaticSeason(D(2027, 11, 1), none), Season::None);
	QCOMPARE(AutomaticSeason(QDate(), none), Season::None);
}

void SeasonalTests::decemberFirstActivates() {
	QCOMPARE(AutomaticSeason(D(2026, 12, 1), QDate()), Season::Christmas);
	QCOMPARE(AutomaticSeason(D(2028, 12, 1), QDate()), Season::Christmas); // leap year
}

void SeasonalTests::newYearTakesPrecedenceOverChristmas() {
	QCOMPARE(AutomaticSeason(D(2026, 12, 31), QDate()), Season::NewYear);
	QCOMPARE(AutomaticSeason(D(2027, 1, 1), QDate()), Season::NewYear);
	QVERIFY(IsCelebration(Season::NewYear));
	QVERIFY(!IsCelebration(Season::Christmas));
}

void SeasonalTests::yearRollover() {
	auto date = D(2026, 12, 29);
	const auto expected = std::vector<Season>{
		Season::Christmas, // Dec 29
		Season::Christmas, // Dec 30
		Season::NewYear, // Dec 31
		Season::NewYear, // Jan 1
		Season::None, // Jan 2
	};
	for (const auto season : expected) {
		QCOMPARE(AutomaticSeason(date, QDate()), season);
		date = date.addDays(1);
	}
}

void SeasonalTests::customWorksOutsideItsSeason() {
	auto prefs = SeasonalPrefs{ .mode = SeasonalMode::Custom, .custom = Season::Christmas };
	QCOMPARE(ResolveSeason(prefs, D(2027, 6, 1)), Season::Christmas);
	QCOMPARE(ResolveSeason(prefs, D(2026, 11, 15)), Season::Christmas);
	prefs.custom = Season::Halloween;
	QCOMPARE(ResolveSeason(prefs, D(2026, 12, 25)), Season::Halloween);
}

void SeasonalTests::disabledShowsNothingAndKeepsPreferences() {
	auto prefs = SeasonalPrefs{
		.mode = SeasonalMode::Disabled,
		.custom = Season::Valentine,
		.animations = false,
		.icons = false,
		.birthday = D(2000, 3, 14),
	};
	QCOMPARE(ResolveSeason(prefs, D(2026, 12, 25)), Season::None);
	QCOMPARE(ResolveSeason(prefs, D(2027, 3, 14)), Season::None);
	SetSeasonalPrefs(prefs);
	auto back = CurrentSeasonalPrefs();
	QCOMPARE(back.mode, SeasonalMode::Disabled);
	back.mode = SeasonalMode::Custom; // turned back on: the rest is intact
	QCOMPARE(back.custom, Season::Valentine);
	QCOMPARE(back.animations, false);
	QCOMPARE(back.icons, false);
	QCOMPARE(back.birthday, D(2000, 3, 14));
	QCOMPARE(ResolveSeason(back, D(2027, 6, 1)), Season::Valentine);
}

void SeasonalTests::settingsPersist() {
	const auto path = _data.filePath(u"persist.ini"_q);
	const auto prefs = SeasonalPrefs{
		.mode = SeasonalMode::Custom,
		.custom = Season::NewYear,
		.animations = false,
		.icons = true,
		.menuSnow = true,
		.festiveMenuIcons = true,
		.birthday = D(2000, 2, 29),
	};
	{
		auto settings = QSettings(path, QSettings::IniFormat);
		WriteSeasonalPrefs(settings, prefs);
		WriteLastCelebration(settings, Season::NewYear, 1234567);
	}
	auto settings = QSettings(path, QSettings::IniFormat);
	const auto read = ReadSeasonalPrefs(settings);
	QCOMPARE(read.mode, prefs.mode);
	QCOMPARE(read.custom, prefs.custom);
	QCOMPARE(read.animations, prefs.animations);
	QCOMPARE(read.icons, prefs.icons);
	QVERIFY(read.menuSnow);
	QVERIFY(read.festiveMenuIcons);
	QCOMPARE(read.birthday.month(), 2);
	QCOMPARE(read.birthday.day(), 29);
	const auto last = ReadLastCelebration(settings);
	QVERIFY(last.has_value());
	QCOMPARE(last->first, Season::NewYear);
	QCOMPARE(last->second, qint64(1234567));

	// A fresh install: Automatic, animations and icons on, no birthday.
	auto empty = QSettings(_data.filePath(u"empty.ini"_q), QSettings::IniFormat);
	const auto defaults = ReadSeasonalPrefs(empty);
	QCOMPARE(defaults.mode, SeasonalMode::Automatic);
	QVERIFY(defaults.animations);
	QVERIFY(defaults.icons);
	QVERIFY(!defaults.birthday.isValid());
	QVERIFY(!defaults.menuSnow); // opt-in extras
	QVERIFY(!defaults.festiveMenuIcons);
}

void SeasonalTests::runtimeChangesNotify() {
	auto fired = 0;
	rpl::lifetime lifetime;
	SeasonalChanges() | rpl::on_next([&] { ++fired; }, lifetime);
	SetSeasonalPrefs(SeasonalPrefs{ .mode = SeasonalMode::Custom, .custom = Season::Halloween });
	QCOMPARE(fired, 1);
	QCOMPARE(CurrentSeason(), Season::Halloween);
	SetSeasonalPrefs(SeasonalPrefs{ .mode = SeasonalMode::Disabled });
	QCOMPARE(fired, 2);
	QCOMPARE(CurrentSeason(), Season::None);
}

void SeasonalTests::birthdayAndLeapDay() {
	const auto birthday = D(2000, 3, 14);
	QCOMPARE(AutomaticSeason(D(2027, 3, 14), birthday), Season::Birthday);
	QCOMPARE(AutomaticSeason(D(2027, 3, 15), birthday), Season::None);
	// The user's own day comes first, even over New Year.
	QCOMPARE(AutomaticSeason(D(2027, 1, 1), D(2000, 1, 1)), Season::Birthday);
	QCOMPARE(AutomaticSeason(D(2026, 12, 20), D(2000, 12, 20)), Season::Birthday);
	// Feb 29: on Feb 29 in leap years, Feb 28 otherwise.
	const auto leap = D(2000, 2, 29);
	QVERIFY(IsBirthday(leap, D(2028, 2, 29)));
	QVERIFY(!IsBirthday(leap, D(2028, 2, 28)));
	QVERIFY(IsBirthday(leap, D(2027, 2, 28)));
	QVERIFY(!IsBirthday(leap, D(2027, 3, 1)));
	QVERIFY(!IsBirthday(QDate(), D(2027, 3, 1)));
	// Custom Birthday works without a date set.
	QCOMPARE(ResolveSeason(SeasonalPrefs{ .mode = SeasonalMode::Custom, .custom = Season::Birthday }, D(2027, 7, 7)), Season::Birthday);
}

void SeasonalTests::localDateDecidesAcrossTimeZones() {
	// The same instant is a different local day in different zones; the
	// season follows the local date (re-checked when the app wakes up).
	const auto instant = QDateTime(D(2026, 11, 30), QTime(23, 30), QTimeZone::UTC);
	QCOMPARE(AutomaticSeason(instant.toTimeZone(QTimeZone("UTC")).date(), QDate()), Season::None);
	QCOMPARE(AutomaticSeason(instant.toTimeZone(QTimeZone("Europe/Berlin")).date(), QDate()), Season::Christmas);
	const auto eve = QDateTime(D(2026, 12, 31), QTime(23, 30), QTimeZone::UTC);
	QCOMPARE(AutomaticSeason(eve.toTimeZone(QTimeZone("Asia/Tokyo")).date(), QDate()), Season::NewYear); // Jan 1
	QCOMPARE(AutomaticSeason(eve.toTimeZone(QTimeZone("America/Sao_Paulo")).date(), QDate()), Season::NewYear); // Dec 31
	const auto after = QDateTime(D(2027, 1, 1), QTime(23, 30), QTimeZone::UTC);
	QCOMPARE(AutomaticSeason(after.toTimeZone(QTimeZone("Asia/Tokyo")).date(), QDate()), Season::None); // Jan 2
}

void SeasonalTests::celebrationsAreRateLimited() {
	const auto hour = qint64(3600);
	const auto t = qint64(1'800'000'000);
	QVERIFY(ShouldCelebrate(Season::NewYear, t, Season::None, 0));
	QVERIFY(!ShouldCelebrate(Season::NewYear, t + hour, Season::NewYear, t));
	QVERIFY(!ShouldCelebrate(Season::NewYear, t + 5 * hour, Season::NewYear, t));
	QVERIFY(ShouldCelebrate(Season::NewYear, t + 6 * hour, Season::NewYear, t));
	QVERIFY(ShouldCelebrate(Season::Birthday, t + hour, Season::NewYear, t)); // another one
	QVERIFY(ShouldCelebrate(Season::NewYear, t - hour, Season::NewYear, t)); // clock set back
	QVERIFY(!ShouldCelebrate(Season::Christmas, t, Season::None, 0)); // ambient only
	// Stored through the app's settings: reopening right away doesn't replay.
	QVERIFY(TakeAutomaticCelebration(Season::Birthday));
	QVERIFY(!TakeAutomaticCelebration(Season::Birthday));
}

void SeasonalTests::iconFallsBackToStandard() {
	const auto standard = QString::fromLatin1(kStandardIconResource);
	const auto missing = [](const QString&) { return false; };
	const auto present = [](const QString&) { return true; };
	QCOMPARE(ResolveIconResource(Season::Christmas, true, missing), standard);
	QCOMPARE(ResolveIconResource(Season::Christmas, false, present), standard);
	QCOMPARE(ResolveIconResource(Season::None, true, present), standard);
	QCOMPARE(ResolveIconResource(Season::Christmas, true, present), u":/app/seasonal/whatagram_christmas.ico"_q);
	QCOMPARE(ResolveIconResource(Season::NewYear, true, present), u":/app/seasonal/whatagram_new_year.ico"_q);
	// No seasonal variants are bundled in this build: the standard icon.
	SetSeasonalPrefs(SeasonalPrefs{ .mode = SeasonalMode::Custom, .custom = Season::Halloween });
	QCOMPARE(CurrentIconResource(), standard);
	RefreshAppIconSource();
	QVERIFY(!AppIcon().availableSizes().isEmpty());
}

void SeasonalTests::menuExtras() {
	QVERIFY(IsWinter(Season::Christmas));
	QVERIFY(IsWinter(Season::NewYear));
	QVERIFY(!IsWinter(Season::Valentine));
	QVERIFY(!IsWinter(Season::Birthday));

	// Snow over a whole side menu: several upstream layers, one per band.
	auto host = QWidget();
	host.resize(300, 720);
	host.show();
	auto snow = Ui::SeasonalEffect(&host, {
		.season = Season::Christmas,
		.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
		.snowLayers = 3,
	});
	snow.setGeometry(host.rect());
	snow.show();
	snow.setPaused(false);
	Spin(150);
	QVERIFY(snow.hasSnow());
	// Flakes reach the lower bands too, not only the cover's height.
	auto image = QImage(snow.size(), QImage::Format_ARGB32_Premultiplied);
	snow.render(&image);
	auto lower = 0;
	for (auto y = 300; y != image.height(); ++y) {
		for (auto x = 0; x != image.width(); ++x) {
			lower += (image.pixel(x, y) != st::windowBg->c.rgb()) ? 1 : 0;
		}
	}
	QVERIFY(lower > 0);
	snow.hide();
	QVERIFY(!snow.hasSnow());

	// Snow rests on the icon's own top, in light and dark menus: it adds
	// pixels at and above the shape's top, and leaves most of it visible.
	for (const auto kind : { Theme::Kind::WhatsAppLight, Theme::Kind::WhatsAppDark }) {
		Theme::SetCurrent(kind);
		const auto &icon = st::menuToggleIcon;
		const auto canvas = QSize(icon.width() + 16, icon.height() + 16);
		const auto render = [&](bool snow) {
			auto image = QImage(canvas, QImage::Format_ARGB32_Premultiplied);
			image.fill(st::windowBg->c);
			auto p = QPainter(&image);
			icon.paint(p, 8, 8, canvas.width());
			if (snow) {
				Ui::PaintSnowCap(p, icon, 8, 8);
			}
			p.end();
			return image;
		};
		const auto plain = render(false);
		const auto capped = render(true);
		auto changed = 0;
		auto topmost = canvas.height();
		auto iconTop = canvas.height();
		for (auto y = 0; y != canvas.height(); ++y) {
			for (auto x = 0; x != canvas.width(); ++x) {
				if (plain.pixel(x, y) != st::windowBg->c.rgb()) {
					iconTop = std::min(iconTop, y);
				}
				if (capped.pixel(x, y) != plain.pixel(x, y)) {
					++changed;
					topmost = std::min(topmost, y);
				}
			}
		}
		QVERIFY(changed > 4);
		QVERIFY(topmost < iconTop); // on top of the shape, not inside it
		QVERIFY(changed < canvas.width() * canvas.height() / 3);
	}
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
}

void SeasonalTests::globalAnimationSwitchStopsParticles() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	anim::SetDisabled(true);
	for (const auto season : AllSeasons()) {
		auto effect = Ui::SeasonalEffect(&host, { .season = season, .celebrate = true });
		effect.setGeometry(host.rect());
		effect.show();
		effect.setPaused(false);
		QVERIFY(!effect.hasSnow());
		QVERIFY(!effect.hasDrift());
		QVERIFY(!effect.celebrating());
		QVERIFY(!effect.driftAnimating());
	}
	anim::SetDisabled(false);
}

void SeasonalTests::hiddenEffectStopsScheduling() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto snow = Ui::SeasonalEffect(&host, { .season = Season::Christmas });
	snow.setGeometry(host.rect());
	snow.show();
	QVERIFY(snow.hasSnow());
	snow.hide();
	QVERIFY(!snow.hasSnow()); // nothing left to tick
	snow.show();
	QVERIFY(snow.hasSnow());

	auto hearts = Ui::SeasonalEffect(&host, { .season = Season::Valentine });
	hearts.setGeometry(host.rect());
	hearts.show();
	QVERIFY(hearts.hasDrift());
	QVERIFY(hearts.driftAnimating());
	hearts.hide();
	QVERIFY(!hearts.hasDrift());
	QVERIFY(!hearts.driftAnimating());
}

void SeasonalTests::pausedEffectHoldsStill() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto effect = Ui::SeasonalEffect(&host, { .season = Season::Halloween });
	effect.setGeometry(host.rect());
	effect.setPaused(true); // like the menu while it slides in
	effect.show();
	QVERIFY(effect.hasDrift());
	QVERIFY(!effect.driftAnimating());
	effect.setPaused(false);
	QVERIFY(effect.driftAnimating());
	effect.setPaused(true);
	QVERIFY(!effect.driftAnimating());
}

void SeasonalTests::fireworksAreFiniteAndWaitForShow() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto effect = Ui::SeasonalEffect(&host, { .season = Season::NewYear, .celebrate = true });
	effect.setGeometry(host.rect());
	effect.setPaused(true);
	effect.show();
	QVERIFY(!effect.celebrating()); // not while the menu slides in
	effect.setPaused(false);
	QVERIFY(effect.celebrating());
	// Runs its course, then frees itself (the fall lasts a few seconds).
	QElapsedTimer timer;
	timer.start();
	while (effect.celebrating() && timer.elapsed() < 15000) {
		effect.repaint();
		QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
	}
	QVERIFY(!effect.celebrating());
	QVERIFY(timer.elapsed() < 15000);
	// The golden accents keep drifting; no new fireworks on their own.
	QVERIFY(effect.hasDrift());
	Spin(300);
	QVERIFY(!effect.celebrating());
	// The preview's replay plays it again.
	effect.replay();
	QVERIFY(effect.celebrating());
	// Without celebrate (an automatic one already played), none at all.
	auto quiet = Ui::SeasonalEffect(&host, { .season = Season::NewYear, .celebrate = false });
	quiet.setGeometry(host.rect());
	quiet.show();
	quiet.setPaused(false);
	QVERIFY(!quiet.celebrating());
}

void SeasonalTests::destroyingWhileAnimatingIsSafe() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	for (const auto season : AllSeasons()) {
		auto effect = new Ui::SeasonalEffect(&host, { .season = season, .celebrate = true });
		effect->setGeometry(host.rect());
		effect->show();
		effect->setPaused(false);
		Spin(60);
		delete effect; // mid-animation
		Spin(60); // no stale frame callbacks reach it
	}
	QVERIFY(true);
}

void SeasonalTests::repeatedOpenCloseKeepsOneLayer() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto preview = Ui::SeasonalPreview(&host);
	preview.resize(300, 112);
	preview.show();
	for (auto i = 0; i != 40; ++i) {
		preview.play((i % 2) ? Season::Christmas : Season::NewYear);
		QCoreApplication::processEvents();
	}
	QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	const auto layers = [&] {
		auto result = std::vector<Ui::SeasonalEffect*>();
		for (const auto child : preview.findChildren<QWidget*>()) {
			if (const auto effect = dynamic_cast<Ui::SeasonalEffect*>(child)) {
				result.push_back(effect);
			}
		}
		return result;
	};
	QCOMPARE(int(layers().size()), 1);
	QCOMPARE(layers().front(), preview.effect());
	preview.stop();
	QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
	QVERIFY(layers().empty());
	QVERIFY(!preview.effect());
}

void SeasonalTests::everyThemeRenders() {
	const auto kinds = {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
	};
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	for (const auto season : AllSeasons()) {
		auto effect = Ui::SeasonalEffect(&host, {
			.season = season,
			.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
		});
		effect.setGeometry(host.rect());
		effect.show();
		effect.setPaused(false);
		for (const auto kind : kinds) {
			Theme::SetCurrent(kind); // rebuilds brushes and sprites
			Spin(150);
			QVERIFY2(PaintedPixels(&effect) > 0, qPrintable(SeasonName(season)));
		}
	}
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
}

void SeasonalTests::highDpiSprites() {
	style::SetDevicePixelRatio(2);
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	for (const auto season : { Season::Christmas, Season::Valentine, Season::Halloween, Season::NewYear, Season::Birthday }) {
		auto effect = Ui::SeasonalEffect(&host, {
			.season = season,
			.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
		});
		effect.setGeometry(host.rect());
		effect.show();
		effect.setPaused(false);
		Spin(150);
		QVERIFY2(PaintedPixels(&effect, 2) > 0, qPrintable(SeasonName(season)));
	}
	style::SetDevicePixelRatio(1);
}

void SeasonalTests::trayBadgeSitsApartInTheBottomRight() {
	// The app's identity icon follows the season and carries no badge.
	SetSeasonalPrefs(SeasonalPrefs{ .mode = SeasonalMode::Custom, .custom = Season::Christmas, .icons = true });
	RefreshAppIconSource();
	QVERIFY(!AppIcon().availableSizes().isEmpty());
	QVERIFY(!TrayIcon(7).availableSizes().isEmpty());

	for (const auto size : { 16, 20, 24, 32, 48 }) {
		const auto tag = QString::number(size);
		const auto plain = TrayIconImage(size, 0);
		const auto unread = TrayIconImage(size, 7);
		const auto muted = TrayIconImage(size, 7, true);
		QCOMPARE(plain.size(), QSize(size, size));
		const auto center = QPointF(size * kTrayBadgeCenter, size * kTrayBadgeCenter);
		const auto radius = size * kTrayBadgeDiameter / 2.;
		const auto distance = [&](int x, int y) {
			return std::hypot(x + 0.5 - center.x(), y + 0.5 - center.y());
		};
		const auto at = QPoint(int(center.x()), int(center.y()));

		// Red for unread, gray when it's all muted, nothing without.
		const auto red = unread.pixelColor(at);
		QVERIFY2(red.red() > 200 && red.green() < 110 && red.alpha() > 240,
			qPrintable(tag + u" "_q + red.name(QColor::HexArgb)));
		const auto gray = muted.pixelColor(at);
		QVERIFY2(std::abs(gray.red() - gray.green()) < 20 && gray.alpha() > 240,
			qPrintable(tag + u" "_q + gray.name(QColor::HexArgb)));
		QVERIFY2(plain.pixelColor(at).alpha() < 40, qPrintable(tag));

		auto plane = 0;
		for (auto y = 0; y != size; ++y) {
			for (auto x = 0; x != size; ++x) {
				const auto d = distance(x, y);
				// Away from the dot the plane is untouched: not shrunk,
				// moved or cut into.
				if (d > radius + 1.) {
					QVERIFY2(unread.pixel(x, y) == plain.pixel(x, y),
						qPrintable(u"%1 at %2,%3"_q.arg(tag).arg(x).arg(y)));
				}
				// A transparent gap around the dot: the plane keeps clear.
				if (d <= radius + size * 0.04) {
					QVERIFY2(qAlpha(plain.pixel(x, y)) < 64,
						qPrintable(u"%1 plane at %2,%3"_q.arg(tag).arg(x).arg(y)));
				}
				plane += (qAlpha(plain.pixel(x, y)) > 128) ? 1 : 0;
			}
		}
		// The plane itself is there, filling most of the canvas.
		QVERIFY2(plane > size * size / 4, qPrintable(tag));
	}
}

void SeasonalTests::trayIconStyleSettingIsForgotten() {
	{
		auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
		settings.setValue(u"tray/icon_style"_q, 3);
	}
	ForgetTrayIconStyle();
	const auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	QVERIFY(!settings.contains(u"tray/icon_style"_q));
	// And the tray's icon is the one icon there is.
	QVERIFY(!TrayIconImage(16, 3).isNull());
}

void SeasonalTests::frameCost() {
	// One frame of each effect at the main menu cover's size, painted the
	// way the menu does (background, then particles). Reported for
	// PERFORMANCE_VALIDATION.md; the bound keeps a regression visible.
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto target = QImage(QSize(300, 160), QImage::Format_ARGB32_Premultiplied);
	for (const auto season : AllSeasons()) {
		auto effect = Ui::SeasonalEffect(&host, {
			.season = season,
			.celebrate = true,
			.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
		});
		effect.setGeometry(host.rect());
		QElapsedTimer opening;
		opening.start();
		effect.show(); // what the menu adds to its opening: sprites, particles
		effect.setPaused(false);
		qInfo("opening cost %-16s %.3f ms", qPrintable(SeasonName(season)), opening.nsecsElapsed() / 1e6);
		QVERIFY2(opening.nsecsElapsed() < 30'000'000, qPrintable(SeasonName(season)));
		constexpr auto kFrames = 240;
		QElapsedTimer timer;
		timer.start();
		for (auto i = 0; i != kFrames; ++i) {
			effect.render(&target);
			QCoreApplication::processEvents(QEventLoop::AllEvents);
		}
		const auto perFrame = timer.nsecsElapsed() / 1e6 / kFrames;
		qInfo("frame cost %-16s %.3f ms", qPrintable(SeasonName(season)), perFrame);
		QVERIFY2(perFrame < 4., qPrintable(SeasonName(season)));
	}
	// Baseline: the same cover with no seasonal layer.
	auto plain = Ui::SeasonalEffect(&host, {
		.season = Season::None,
		.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
	});
	plain.setGeometry(host.rect());
	plain.show();
	QElapsedTimer timer;
	timer.start();
	for (auto i = 0; i != 240; ++i) {
		plain.render(&target);
		QCoreApplication::processEvents(QEventLoop::AllEvents);
	}
	qInfo("frame cost %-16s %.3f ms", "None (baseline)", timer.nsecsElapsed() / 1e6 / 240);
}

int main(int argc, char **argv) {
	Core::BaseIntegration baseIntegration(argc, argv);
	base::Integration::Set(&baseIntegration);
	// One fixed folder, cleared each run: the app log keeps a file open in
	// it until exit, so a per-run temporary folder could not be removed.
	const auto data = QDir::tempPath() + u"/whatagram-seasonal-tests"_q;
	QDir(data).removeRecursively();
	QDir().mkpath(data);
	qputenv("WHATAGRAM_DATA_DIR", data.toUtf8());
	Core::Application application(argc, argv);
	QStandardPaths::setTestModeEnabled(true);
	Ui::MainQueueProcessor processor;
	Core::UiIntegration uiIntegration;
	Ui::Integration::Set(&uiIntegration);
	style::internal::StartFonts();
	style::StartManager(style::kScaleDefault);
	Ui::Animations::Manager animations;
	SeasonalTests tests;
	const auto result = QTest::qExec(&tests, argc, argv);
	style::StopManager();
	return result;
}

#include "seasonal_tests.moc"
