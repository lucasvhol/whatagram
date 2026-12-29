// SPDX-License-Identifier: GPL-3.0-or-later
//
// Phase 10G: seasonal policy (dates, precedence, preferences, celebration
// rate limit, icon fallback) and the effect layer's lifecycle (global
// animation switch, hide/show, pause, finite fireworks, destruction while
// animating, repeated open/close, every theme, high DPI, frame cost).
#include "window/seasonal.h"
#include "window/theme.h"
#include "window/tray.h"
#include "settings/settings_preferences.h"
#include "core/application.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/effects/festive_icons.h"
#include "ui/effects/animations.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QProcess>
#include <QtCore/QRandomGenerator>
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <QtCore/QElapsedTimer>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryDir>
#include <QtCore/QTimer>
#include <QtCore/QTimeZone>
#include <QtGui/QBackingStore>
#include <QtGui/QPainter>
#include <QtGui/QPaintEvent>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtTest/QtTest>

namespace Window {
bool ModernLook() {
	return false;
}
// tray.cpp's tooltip choice (settings_preferences.cpp isn't linked here).
TrayTooltipStyle TrayTooltip() {
	return TrayTooltipStyle::Unread;
}
// And its icon choice, set by the tests.
AppIconStyle TestAppIcon = AppIconStyle::Standard;
AppIconStyle SelectedAppIcon() {
	return TestAppIcon;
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
	void kawaiiIconReplacesTheStandardOne();
	void menuExtras();
	void effectsFollowFestiveThemes();
	void festiveIconPackPolicy();
	void festiveSettingsIconsHaveTheirOwnOption();
	void festiveIconPackCalendar();
	void festiveIconPackFollowsThemeAndPrefsAtRuntime();
	void festiveIconManifestUsesStableIds();
	void festiveIconAssetsAreBundled();
	void festiveIconMissingResourceFallsBack();
	void festiveIconRendersInEveryThemeAndScale();
	void festiveIconPaintIsCached();
	void festivePreviewShowsIcons();

	// Effects.
	void globalAnimationSwitchStopsParticles();
	void hiddenEffectStopsScheduling();
	void festiveFallsAsTheSnowDoes();
	void pausedEffectHoldsStill();
	void framesLeaveTheContentAlone();
	void framesMatchAFullRepaint();
	void nothingMovesUnseen();
	void fireworksAreFiniteAndWaitForShow();
	void effectStylesChangeTheEffect();
	void destroyingWhileAnimatingIsSafe();
	void repeatedOpenCloseKeepsOneLayer();
	void everyThemeRenders();
	void highDpiSprites();
	void trayBadgeSitsApartInTheBottomRight();
	void taskbarBadgeLeavesTheIconVisible();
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
		.effectsWithThemes = true,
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
	QVERIFY(read.effectsWithThemes);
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
	QVERIFY(!defaults.effectsWithThemes); // holidays only
	QVERIFY(!defaults.festiveMenuIcons);
	QVERIFY(!defaults.festiveSettingsIcons);

	// The Settings icons came later: they follow the menu's until chosen.
	auto older = QSettings(_data.filePath(u"older.ini"_q), QSettings::IniFormat);
	older.setValue(u"seasonal/festive_menu_icons"_q, true);
	QVERIFY(ReadSeasonalPrefs(older).festiveSettingsIcons);
	auto chosen = ReadSeasonalPrefs(older);
	chosen.festiveSettingsIcons = false;
	WriteSeasonalPrefs(older, chosen);
	QVERIFY(ReadSeasonalPrefs(older).festiveMenuIcons);
	QVERIFY(!ReadSeasonalPrefs(older).festiveSettingsIcons);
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

void SeasonalTests::kawaiiIconReplacesTheStandardOne() {
	SetSeasonalPrefs(SeasonalPrefs{ .mode = SeasonalMode::Disabled });
	const auto app = [] { return AppIcon().pixmap(QSize(48, 48), 1.).toImage(); };
	const auto restore = gsl::finally([] {
		TestAppIcon = AppIconStyle::Standard;
		RefreshAppIconSource();
	});
	RefreshAppIconSource();
	const auto standardApp = app();
	const auto standardTray = TrayIconImage(32);
	QVERIFY(!standardApp.isNull());

	TestAppIcon = AppIconStyle::Kawaii;
	RefreshAppIconSource();
	QVERIFY(!app().isNull());
	QVERIFY(app() != standardApp);
	QVERIFY(TrayIconImage(32) != standardTray);
	QCOMPARE(app(), QIcon(AppIconResource(AppIconStyle::Kawaii)).pixmap(QSize(48, 48), 1.).toImage());

	TestAppIcon = AppIconStyle::Standard;
	RefreshAppIconSource();
	QCOMPARE(app(), standardApp);
	QCOMPARE(TrayIconImage(32), standardTray);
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

}

void SeasonalTests::effectsFollowFestiveThemes() {
	const auto plain = D(2027, 6, 1);
	const auto christmas = D(2026, 12, 25);
	auto prefs = SeasonalPrefs();

	// Holidays only (the default): the date decides, whatever the theme.
	QVERIFY(!prefs.effectsWithThemes);
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::Valentine), Season::None);
	QCOMPARE(ResolveEffectSeason(prefs, christmas, Season::Halloween), Season::Christmas);
	QCOMPARE(ResolveEffectSeason(prefs, christmas, Season::None), Season::Christmas);

	// Holidays and festive themes: a festive theme brings its own effect on
	// any day, and over the holiday's; a regular theme leaves the date's.
	prefs.effectsWithThemes = true;
	for (const auto season : { Season::Christmas, Season::NewYear, Season::Valentine, Season::Halloween }) {
		QCOMPARE(ResolveEffectSeason(prefs, plain, season), season);
	}
	QCOMPARE(ResolveEffectSeason(prefs, christmas, Season::Halloween), Season::Halloween);
	QCOMPARE(ResolveEffectSeason(prefs, christmas, Season::None), Season::Christmas);
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::None), Season::None);

	// The user's own day stays theirs.
	prefs.birthday = D(2000, 6, 1);
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::Halloween), Season::Birthday);
	prefs.birthday = QDate();

	// Custom: the chosen experience, unless a festive theme is in use.
	prefs.mode = SeasonalMode::Custom;
	prefs.custom = Season::Christmas;
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::None), Season::Christmas);
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::Valentine), Season::Valentine);
	prefs.effectsWithThemes = false;
	QCOMPARE(ResolveEffectSeason(prefs, plain, Season::Valentine), Season::Christmas);

	// Disabled: nothing, with either choice.
	prefs.mode = SeasonalMode::Disabled;
	for (const auto with : { false, true }) {
		prefs.effectsWithThemes = with;
		QCOMPARE(ResolveEffectSeason(prefs, christmas, Season::Christmas), Season::None);
		QCOMPARE(ResolveEffectSeason(prefs, plain, Season::Halloween), Season::None);
	}

	// At runtime: the theme in use and the stored choice.
	SetSeasonalPrefs(SeasonalPrefs{ .effectsWithThemes = true });
	Theme::SetCurrent(Theme::Kind::Valentine);
	QCOMPARE(Theme::CurrentEffectSeason(), (AutomaticSeason(QDate::currentDate(), QDate()) == Season::Birthday)
		? Season::Birthday
		: Season::Valentine);
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
	QCOMPARE(Theme::CurrentEffectSeason(), AutomaticSeason(QDate::currentDate(), QDate()));
	SetSeasonalPrefs(SeasonalPrefs());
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
		QVERIFY(!effect.hasFall());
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
	QVERIFY(hearts.hasFall());
	hearts.hide();
	QVERIFY(!hearts.hasFall()); // nothing left to tick

	auto confetti = Ui::SeasonalEffect(&host, { .season = Season::Birthday });
	confetti.setGeometry(host.rect());
	confetti.show();
	QVERIFY(confetti.hasDrift());
	QVERIFY(confetti.driftAnimating());
	confetti.hide();
	QVERIFY(!confetti.hasDrift());
	QVERIFY(!confetti.driftAnimating());
}

void SeasonalTests::festiveFallsAsTheSnowDoes() {
	// Valentine's hearts, New Year's bursts and Halloween's moons: the
	// snow's layer, not drifting sprites; as many layers as the snow on a
	// taller area, reaching its lower bands too.
	auto host = QWidget();
	host.resize(300, 720);
	host.show();
	for (const auto season : { Season::Valentine, Season::NewYear, Season::Halloween }) {
		const auto tag = SeasonName(season);
		auto effect = Ui::SeasonalEffect(&host, {
			.season = season,
			.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
			.snowLayers = 3,
		});
		effect.setGeometry(host.rect());
		effect.show();
		effect.setPaused(false);
		Spin(150);
		QVERIFY2(effect.hasFall(), qPrintable(tag));
		QVERIFY2(!effect.hasSnow(), qPrintable(tag));
		QVERIFY2(!effect.hasDrift(), qPrintable(tag));
		QVERIFY2(!effect.driftAnimating(), qPrintable(tag));
		auto image = QImage(effect.size(), QImage::Format_ARGB32_Premultiplied);
		effect.render(&image);
		auto lower = 0;
		for (auto y = 300; y != image.height(); ++y) {
			for (auto x = 0; x != image.width(); ++x) {
				lower += (image.pixel(x, y) != st::windowBg->c.rgb()) ? 1 : 0;
			}
		}
		QVERIFY2(lower > 0, qPrintable(tag));
		// Paused, it holds still: two frames apart paint the same.
		effect.setPaused(true);
		auto first = QImage(effect.size(), QImage::Format_ARGB32_Premultiplied);
		effect.render(&first);
		Spin(120);
		auto second = QImage(effect.size(), QImage::Format_ARGB32_Premultiplied);
		effect.render(&second);
		QVERIFY2(first == second, qPrintable(tag));
		effect.hide();
		QVERIFY2(!effect.hasFall(), qPrintable(tag));
	}
	// Christmas keeps tdesktop's own snow.
	auto snow = Ui::SeasonalEffect(&host, { .season = Season::Christmas });
	snow.setGeometry(host.rect());
	snow.show();
	QVERIFY(snow.hasSnow());
	QVERIFY(!snow.hasFall());
}

void SeasonalTests::pausedEffectHoldsStill() {
	auto host = QWidget();
	host.resize(300, 160);
	host.show();
	auto effect = Ui::SeasonalEffect(&host, { .season = Season::Birthday });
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

namespace {

// Stands for a conversation: rows of different colors that can scroll and
// change, counting how often it is asked to paint.
class LiveContent final : public QWidget {
public:
	using QWidget::QWidget;

	int paints = 0;
	int shift = 0;
	QRect gif; // plays there
	int gifFrame = 0;

protected:
	void paintEvent(QPaintEvent *e) override {
		++paints;
		auto p = QPainter(this);
		p.fillRect(e->rect(), QColor(20, 30, 40));
		p.setRenderHint(QPainter::Antialiasing);
		for (auto y = 0; y < height(); y += 23) {
			const auto row = (y + shift) / 23;
			p.setBrush(QColor((row * 37) % 255, (row * 71) % 255, (row * 113) % 255));
			p.setPen(Qt::white);
			p.drawRoundedRect(QRectF(7.3 + (row % 5) * 11, y + 1.5, width() * 0.6, 19.), 6, 6);
			p.drawText(QPointF(20., y + 15.), QString::number(row * 1234567));
		}
		if (!gif.isEmpty()) {
			p.setRenderHint(QPainter::Antialiasing, false);
			p.fillRect(gif, QColor((gifFrame * 47) % 255, (gifFrame * 91) % 255, 80));
			p.fillRect(QRect(gif.x() + (gifFrame * 5) % gif.width(), gif.y(), 1, gif.height()), Qt::white);
		}
	}
};

// Something above the effect: a round button, a bar.
class Above final : public QWidget {
public:
	Above(QWidget *parent, QColor color) : QWidget(parent), _color(color) {
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(Qt::NoPen);
		p.setBrush(_color);
		p.drawEllipse(rect());
	}

private:
	const QColor _color;

};

[[nodiscard]] QImage Shown(QWidget *window) {
	const auto device = window->backingStore()->paintDevice();
	return static_cast<QImage*>(device)->copy();
}

constexpr auto kSameColor = 2; // of 255

// The window as the frames left it against all of it painted again.
[[nodiscard]] QString DiffersFromRepaint(QWidget *window, Ui::SeasonalEffect &effect) {
	const auto shown = Shown(window);
	effect.setPaused(true); // the same moment
	window->repaint();
	const auto right = Shown(window);
	effect.setPaused(false);
	if (shown == right) {
		return QString();
	}
	auto count = 0;
	auto most = 0;
	auto first = QPoint();
	for (auto y = 0; y != right.height(); ++y) {
		for (auto x = 0; x != right.width(); ++x) {
			const auto a = shown.pixel(x, y);
			const auto b = right.pixel(x, y);
			if (a != b && !count++) {
				first = { x, y };
			}
			most = std::max({
				most,
				std::abs(qRed(a) - qRed(b)),
				std::abs(qGreen(a) - qGreen(b)),
				std::abs(qBlue(a) - qBlue(b)),
			});
		}
	}
	// A turned sprite is sampled from where each of its pieces starts: Qt
	// rounds a pixel of it differently by a step or two.
	return (most <= kSameColor)
		? QString()
		: u"%1 pixels, by up to %2, first at %3,%4"_q.arg(count).arg(most).arg(first.x()).arg(first.y());
}

struct EveryStyle {
	Season season;
	EffectStyle style;
};
[[nodiscard]] std::vector<EveryStyle> EveryEffect() {
	auto result = std::vector<EveryStyle>();
	for (const auto season : AllSeasons()) {
		for (const auto style : EffectStyles(season)) {
			result.push_back({ season, style });
		}
	}
	return result;
}

} // namespace

void SeasonalTests::framesLeaveTheContentAlone() {
	// The reason for Ui::LiveLayer: a frame over a conversation used to
	// paint every message again, half of a processor core in all.
	auto host = QWidget();
	host.resize(420, 520);
	auto content = LiveContent(&host);
	content.setGeometry(host.rect());
	host.show();
	QVERIFY(QTest::qWaitForWindowExposed(&host));
	for (const auto &[season, style] : EveryEffect()) {
		const auto tag = SeasonName(season) + u" / "_q + EffectStyleName(season, style);
		auto effect = Ui::SeasonalEffect(&host, { .season = season, .style = style, .snowLayers = 2, .opacity = 0.7 });
		effect.setGeometry(QRect(10, 20, 380, 470));
		effect.show();
		Spin(100);
		const auto paints = content.paints;
		const auto direct = effect.directFrames();
		Spin(300);
		QVERIFY2(effect.directFrames() > direct + 3, qPrintable(tag));
		QCOMPARE(content.paints, paints);

		// After a picture of the window (a transition) the copy is taken
		// again, all of it at once.
		(void)host.grab();
		Spin(100);
		const auto after = content.paints;
		Spin(200);
		QCOMPARE(content.paints, after);
	}
}

void SeasonalTests::framesMatchAFullRepaint() {
	auto runs = std::vector<std::unique_ptr<QProcess>>();
	if (!qEnvironmentVariableIsSet("WHATAGRAM_TEST_RATIO")) {
		// The window's own scale is set before the application starts: these
		// run next to this one.
		for (const auto ratio : { "1.25", "1.5", "2" }) {
			auto env = QProcessEnvironment::systemEnvironment();
			env.insert(u"WHATAGRAM_TEST_RATIO"_q, QString::fromLatin1(ratio));
			env.insert(u"QT_SCALE_FACTOR"_q, QString::fromLatin1(ratio));
			runs.push_back(std::make_unique<QProcess>());
			runs.back()->setProcessEnvironment(env);
			runs.back()->setProcessChannelMode(QProcess::MergedChannels);
			runs.back()->start(
				QCoreApplication::applicationFilePath(),
				{ u"framesMatchAFullRepaint"_q, u"-o"_q, _data.filePath(u"ratio_%1.txt"_q.arg(QString::fromLatin1(ratio))) + u",txt"_q });
		}
	}
	auto host = QWidget();
	host.resize(421, 523); // odd: edges fall between pixels
	auto content = LiveContent(&host);
	content.setGeometry(3, 5, 411, 507);
	host.show();
	QVERIFY(QTest::qWaitForWindowExposed(&host));
	if (qEnvironmentVariableIsSet("WHATAGRAM_TEST_RATIO")) {
		QCOMPARE(host.devicePixelRatio(), qEnvironmentVariable("WHATAGRAM_TEST_RATIO").toDouble());
	}
	for (const auto &[season, style] : EveryEffect()) {
		const auto tag = SeasonName(season) + u" / "_q + EffectStyleName(season, style);
		auto effect = Ui::SeasonalEffect(&host, { .season = season, .style = style, .snowLayers = 2, .opacity = 0.7 });
		effect.setGeometry(QRect(11, 21, 379, 467));
		effect.show();
		auto button = Above(&host, QColor(255, 255, 255, 120));
		button.setGeometry(140, 101, 151, 303);
		button.show();
		auto solid = Above(&host, QColor(0, 90, 60));
		solid.setGeometry(37, 41, 93, 87);
		solid.show();
		const auto check = [&](const QString &when) {
			const auto before = effect.directFrames();
			QElapsedTimer timer;
			timer.start();
			do {
				Spin(100);
			} while (effect.directFrames() < before + 3 && timer.elapsed() < 3000);
			const auto differs = DiffersFromRepaint(&host, effect);
			QVERIFY2(effect.directFrames() > before, qPrintable(tag + u": no frame "_q + when));
			QVERIFY2(differs.isEmpty(), qPrintable(tag + u", "_q + when + u": "_q + differs));
		};
		check(u"at rest"_q);
		// A new message: a part of the content.
		content.shift += 23 * 7;
		content.update(0, 200, content.width(), 61);
		content.update(0, 0, content.width(), 200);
		content.update(0, 261, content.width(), content.height() - 261);
		check(u"the content changed"_q);
		content.scroll(0, -23);
		content.shift += 23;
		content.update();
		check(u"scrolled"_q);
		button.move(97, 188);
		check(u"something above moved"_q);
		effect.setGeometry(QRect(31, 60, 345, 401));
		check(u"moved and resized"_q);
		// A GIF plays beneath, and the effect goes on over it.
		content.gif = QRect(60, 90, 220, 260);
		auto player = QTimer();
		player.callOnTimeout([&] {
			++content.gifFrame;
			content.update(content.gif);
		});
		player.start(20);
		const auto played = effect.directFrames();
		Spin(400);
		player.stop();
		QCoreApplication::processEvents(); // its last frame
		QVERIFY2(effect.directFrames() > played, qPrintable(tag));
		check(u"after a GIF played"_q);
		content.gif = QRect();
		content.update();
		// Faded as a whole, as a page change does, and back.
		const auto fade = new QGraphicsOpacityEffect(&content);
		fade->setOpacity(0.4);
		content.setGraphicsEffect(fade);
		check(u"the content faded"_q);
		content.setGraphicsEffect(nullptr);
		check(u"and back"_q);
		(void)host.grab(); // a picture of it, for a transition
		check(u"after a picture"_q);
		button.hide();
		check(u"nothing above"_q);
	}
	for (const auto &run : runs) {
		// Waiting for one that has already ended returns false.
		QVERIFY(run->state() == QProcess::NotRunning || run->waitForFinished(60000));
		auto log = QFile(run->arguments().back().chopped(4));
		const auto opened = log.open(QIODevice::ReadOnly);
		const auto text = opened ? log.readAll() : QByteArray("no log");
		QVERIFY2(opened && run->exitStatus() == QProcess::NormalExit && run->exitCode() == 0, text.constData());
	}
}

void SeasonalTests::nothingMovesUnseen() {
	auto host = QWidget();
	host.resize(300, 320);
	auto content = LiveContent(&host);
	content.setGeometry(host.rect());
	host.show();
	QVERIFY(QTest::qWaitForWindowExposed(&host));
	host.activateWindow();
	QVERIFY(QTest::qWaitForWindowActive(&host));
	auto effect = Ui::SeasonalEffect(&host, { .season = Season::Christmas, .snowLayers = 2, .pauseWhenInactive = true });
	effect.setGeometry(host.rect());
	effect.show();
	const auto still = [&] {
		const auto frames = effect.directFrames();
		const auto paints = content.paints;
		Spin(200);
		return (effect.directFrames() == frames) && (content.paints == paints);
	};
	Spin(100);
	QVERIFY(effect.animating());
	QVERIFY(!still());

	// Settings or a box, all over it.
	auto box = Above(&host, QColor(0, 0, 0, 90));
	box.setGeometry(host.rect());
	box.show();
	Spin(100);
	QVERIFY(!effect.animating());
	QVERIFY(still());
	// One that lets the mouse through is only a decoration.
	box.setAttribute(Qt::WA_TransparentForMouseEvents);
	Spin(100);
	QVERIFY(effect.animating());
	box.hide();
	Spin(100);
	QVERIFY(!still());

	// Another window in front.
	auto other = QWidget();
	other.show();
	other.activateWindow();
	QVERIFY(QTest::qWaitForWindowActive(&other));
	Spin(50);
	QVERIFY(!effect.animating());
	QVERIFY(still());
	other.hide();
	host.activateWindow();
	QVERIFY(QTest::qWaitForWindowActive(&host));
	QVERIFY(effect.animating());
	QVERIFY(!still());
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
	// The fireworks' bursts keep falling; no new celebration on its own.
	QVERIFY(effect.hasFall());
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

void SeasonalTests::effectStylesChangeTheEffect() {
	using Style = EffectStyle;
	// Every season's default is the effect it always had.
	const auto none = SeasonalPrefs();
	QCOMPARE(StyleFor(none, Season::Christmas), Style::Fall);
	QCOMPARE(StyleFor(none, Season::NewYear), Style::Fall);
	QCOMPARE(StyleFor(none, Season::Valentine), Style::Fall);
	QCOMPARE(StyleFor(none, Season::Halloween), Style::Fall);
	QCOMPARE(StyleFor(none, Season::Birthday), Style::Drift);
	for (const auto season : AllSeasons()) {
		QVERIFY(EffectStyles(season).size() >= 2);
		for (const auto style : EffectStyles(season)) {
			QVERIFY(!EffectStyleName(season, style).isEmpty());
			QCOMPARE(EffectStyleFromKey(EffectStyleKey(style)), std::optional(style));
		}
	}
	// A style the season doesn't offer falls back to its default.
	auto odd = SeasonalPrefs();
	odd.styles[Season::Valentine] = Style::Fireworks;
	QCOMPARE(StyleFor(odd, Season::Valentine), Style::Fall);

	// They persist, and an unset one stays unset.
	const auto path = _data.filePath(u"styles.ini"_q);
	auto chosen = SeasonalPrefs();
	chosen.styles[Season::NewYear] = Style::Fireworks;
	chosen.styles[Season::Valentine] = Style::Rise;
	{
		auto settings = QSettings(path, QSettings::IniFormat);
		WriteSeasonalPrefs(settings, chosen);
	}
	{
		auto settings = QSettings(path, QSettings::IniFormat);
		const auto read = ReadSeasonalPrefs(settings);
		QCOMPARE(StyleFor(read, Season::NewYear), Style::Fireworks);
		QCOMPARE(StyleFor(read, Season::Valentine), Style::Rise);
		QCOMPARE(read.styles.count(Season::Christmas), size_t(0));
		// Back to the default: the key goes.
		WriteSeasonalPrefs(settings, SeasonalPrefs());
		QVERIFY(ReadSeasonalPrefs(settings).styles.empty());
	}

	// Each style plays its own particles.
	auto host = QWidget();
	host.resize(300, 320);
	host.show();
	struct Case {
		Season season;
		Style style;
		bool snow, fall, drift, bursts;
	};
	for (const auto &c : {
		Case{ Season::Christmas, Style::Drift, false, false, true, false },
		Case{ Season::NewYear, Style::Fireworks, false, false, false, true },
		Case{ Season::Valentine, Style::Rise, false, true, false, false },
		Case{ Season::Halloween, Style::Drift, false, false, true, false },
		Case{ Season::Birthday, Style::Fireworks, false, false, false, true },
	}) {
		const auto tag = SeasonName(c.season) + u" / "_q + EffectStyleName(c.season, c.style);
		auto effect = Ui::SeasonalEffect(&host, {
			.season = c.season,
			.style = c.style,
			.background = [](QPainter &p, QRect clip) { p.fillRect(clip, st::windowBg); },
		});
		effect.setGeometry(host.rect());
		effect.show();
		effect.setPaused(false);
		QCOMPARE(effect.style(), c.style);
		QVERIFY2(effect.hasSnow() == c.snow, qPrintable(tag));
		QVERIFY2(effect.hasFall() == c.fall, qPrintable(tag));
		QVERIFY2(effect.hasDrift() == c.drift, qPrintable(tag));
		QVERIFY2(effect.hasBursts() == c.bursts, qPrintable(tag));
		// Something shows within a burst's climb and blast.
		auto drawn = false;
		QElapsedTimer timer;
		timer.start();
		while (!drawn && timer.elapsed() < 3000) {
			Spin(50);
			auto image = QImage(effect.size(), QImage::Format_ARGB32_Premultiplied);
			effect.render(&image);
			for (auto y = 0; !drawn && y != image.height(); ++y) {
				for (auto x = 0; x != image.width(); ++x) {
					if (image.pixel(x, y) != st::windowBg->c.rgb()) {
						drawn = true;
						break;
					}
				}
			}
		}
		QVERIFY2(drawn, qPrintable(tag));
		effect.hide();
		QVERIFY2(!effect.hasBursts() && !effect.hasDrift() && !effect.hasFall(), qPrintable(tag));
	}

	// Chosen in the settings, an effect already playing switches to it.
	auto live = Ui::SeasonalEffect(&host, { .season = Season::NewYear });
	live.setGeometry(host.rect());
	live.show();
	QVERIFY(live.hasFall());
	auto prefs = SeasonalPrefs();
	prefs.styles[Season::NewYear] = Style::Fireworks;
	SetSeasonalPrefs(prefs);
	QVERIFY(live.hasBursts());
	QVERIFY(!live.hasFall());
	SetSeasonalPrefs(SeasonalPrefs());
	QVERIFY(live.hasFall());
	QVERIFY(!live.hasBursts());

	// New Year's celebration is its own gold fireworks, finite.
	auto salvo = Ui::SeasonalEffect(&host, { .season = Season::NewYear, .celebrate = true });
	salvo.setGeometry(host.rect());
	salvo.show();
	salvo.setPaused(false);
	QVERIFY(salvo.celebrating());
	QVERIFY(!salvo.hasBursts()); // the ambient style is still the fall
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

	for (const auto size : { 16, 20, 24, 28, 32, 40, 48 }) {
		const auto tag = QString::number(size);
		const auto plain = TrayIconImage(size, 0);
		const auto unread = TrayIconImage(size, 7);
		const auto muted = TrayIconImage(size, 7, true);
		QCOMPARE(plain.size(), QSize(size, size));
		const auto dot = TrayBadgeRect(size);
		const auto gap = TrayBadgeGap(size);
		QVERIFY(dot.width() >= 5 && dot.right() == size - 1 && dot.bottom() == size - 1);
		const auto center = QRectF(dot).center();
		const auto radius = dot.width() / 2.;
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
		auto cut = 0;
		for (auto y = 0; y != size; ++y) {
			for (auto x = 0; x != size; ++x) {
				const auto d = distance(x, y);
				// Away from the dot the plane is untouched: not shrunk,
				// moved or cut into.
				if (d > radius + gap + 1.) {
					QVERIFY2(unread.pixel(x, y) == plain.pixel(x, y),
						qPrintable(u"%1 at %2,%3"_q.arg(tag).arg(x).arg(y)));
				}
				// A clear gap around the dot.
				if (d > radius + gap * 0.5 - 0.1 && d < radius + gap * 0.5 + 0.1 && gap > 1) {
					QVERIFY2(qAlpha(unread.pixel(x, y)) < 64,
						qPrintable(u"%1 gap at %2,%3"_q.arg(tag).arg(x).arg(y)));
				}
				const auto solid = (qAlpha(plain.pixel(x, y)) > 128);
				plane += solid ? 1 : 0;
				cut += (solid && d <= radius + gap) ? 1 : 0;
			}
		}
		// The plane itself is there, filling most of the canvas.
		QVERIFY2(plane > size * size / 4, qPrintable(tag));
		// The dot and its gap take no more than the plane's tip.
		QVERIFY2(cut * 100 < plane * 6, qPrintable(u"%1: %2 of %3"_q.arg(tag).arg(cut).arg(plane)));
	}
}

void SeasonalTests::taskbarBadgeLeavesTheIconVisible() {
	for (const auto size : { 16, 20, 24, 32 }) {
		for (const auto count : { 3, 42, 120 }) {
			const auto length = (count > 99) ? 3 : QString::number(count).size();
			const auto tag = u"%1 at %2"_q.arg(count).arg(size);
			const auto badge = TaskbarBadge(count, size);
			const auto pill = TaskbarBadgeRect(int(length), size);
			QVERIFY2(QRect(0, 0, size, size).contains(pill), qPrintable(tag));
			auto white = QRect();
			for (auto y = 0; y != size; ++y) {
				for (auto x = 0; x != size; ++x) {
					const auto color = badge.pixelColor(x, y);
					if (!pill.contains(x, y)) {
						QVERIFY2(color.alpha() == 0, qPrintable(tag));
					} else if (color.alpha() == 255) {
						// Red to white: no colored edges on the digits.
						QVERIFY2(std::abs(color.green() - color.blue()) < 24, qPrintable(tag));
						if (color.green() > 170) {
							white |= QRect(x, y, 1, 1);
						}
					}
				}
			}
			// The count is there, inside the pill and in its middle.
			QVERIFY2(white.height() * 2 >= pill.height(), qPrintable(tag));
			QVERIFY2(std::abs((white.top() - pill.top()) - (pill.bottom() - white.bottom())) <= 1, qPrintable(tag));
			QVERIFY2(std::abs((white.left() - pill.left()) - (pill.right() - white.right())) <= 2, qPrintable(tag));
			QVERIFY2(white.left() > pill.left() && white.right() < pill.right(), qPrintable(tag));
		}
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

namespace {

const auto kAllThemes = {
	Theme::Kind::WhatsAppLight, // Forest Day
	Theme::Kind::WhatsAppDark, // Forest Dusk
	Theme::Kind::Green, // Forest Night
	Theme::Kind::Day, // Ocean Day
	Theme::Kind::OceanDusk,
	Theme::Kind::Night, // Ocean Night
	Theme::Kind::Christmas,
	Theme::Kind::NewYear,
	Theme::Kind::Valentine,
	Theme::Kind::Halloween,
};

// Every action id main_window.cpp gives the side menu, and the switch.
const auto kMenuIds = {
	u"profile"_q, u"accounts"_q, u"add_account"_q, u"locked"_q,
	u"archived"_q, u"new_chat"_q, u"new_group"_q, u"new_channel"_q,
	u"join"_q, u"status"_q, u"communities"_q, u"starred"_q,
	u"settings"_q, u"shortcuts"_q, u"night"_q,
};

bool Bundled(const QString &path) {
	return QFile::exists(path);
}

SeasonalPrefs Festive(SeasonalMode mode, Season custom = Season::Christmas) {
	auto result = SeasonalPrefs();
	result.mode = mode;
	result.custom = custom;
	result.festiveMenuIcons = true;
	return result;
}

} // namespace

void SeasonalTests::festiveIconPackPolicy() {
	const auto plain = D(2027, 6, 1); // no season
	const auto christmas = D(2026, 12, 15);

	// 1. The option off: standard, whatever the date, mode or theme.
	auto off = Festive(SeasonalMode::Automatic);
	off.festiveMenuIcons = false;
	QCOMPARE(ResolveMenuIconPack(off, christmas, Season::None), MenuIconPack::Standard);
	QCOMPARE(ResolveMenuIconPack(off, plain, Season::Halloween), MenuIconPack::Standard);

	// 2. Seasonal mode Disabled: standard, even with a festive theme.
	const auto disabled = Festive(SeasonalMode::Disabled);
	QCOMPARE(ResolveMenuIconPack(disabled, christmas, Season::None), MenuIconPack::Standard);
	for (const auto season : AllSeasons()) {
		QCOMPARE(ResolveMenuIconPack(disabled, plain, season), MenuIconPack::Standard);
	}

	// 3. A festive theme brings its pack, any day, over the calendar's.
	const auto automatic = Festive(SeasonalMode::Automatic);
	QCOMPARE(ResolveMenuIconPack(automatic, plain, Season::Christmas), MenuIconPack::Christmas);
	QCOMPARE(ResolveMenuIconPack(automatic, plain, Season::NewYear), MenuIconPack::NewYear);
	QCOMPARE(ResolveMenuIconPack(automatic, plain, Season::Valentine), MenuIconPack::Valentine);
	QCOMPARE(ResolveMenuIconPack(automatic, plain, Season::Halloween), MenuIconPack::Halloween);
	QCOMPARE(ResolveMenuIconPack(automatic, christmas, Season::Halloween), MenuIconPack::Halloween);

	// 4. Otherwise the experience of the day (Automatic or Custom).
	QCOMPARE(ResolveMenuIconPack(automatic, christmas, Season::None), MenuIconPack::Christmas);
	QCOMPARE(ResolveMenuIconPack(automatic, plain, Season::None), MenuIconPack::Standard);
	const auto expected = std::map<Season, MenuIconPack>{
		{ Season::Christmas, MenuIconPack::Christmas },
		{ Season::NewYear, MenuIconPack::NewYear },
		{ Season::Valentine, MenuIconPack::Valentine },
		{ Season::Halloween, MenuIconPack::Halloween },
		{ Season::Birthday, MenuIconPack::Birthday },
	};
	for (const auto &[season, pack] : expected) {
		QCOMPARE(MenuIconPackForSeason(season), pack);
		QCOMPARE(ResolveMenuIconPack(Festive(SeasonalMode::Custom, season), plain, Season::None), pack);
	}
	QCOMPARE(MenuIconPackForSeason(Season::None), MenuIconPack::Standard);

	// Independent of the other seasonal options.
	auto quiet = Festive(SeasonalMode::Automatic);
	quiet.animations = false;
	quiet.seasonalThemes = false;
	quiet.icons = false;
	quiet.menuSnow = false;
	quiet.chatEffects = quiet.chatListEffects = false;
	QCOMPARE(ResolveMenuIconPack(quiet, christmas, Season::None), MenuIconPack::Christmas);
	quiet.menuSnow = quiet.chatEffects = quiet.chatListEffects = true;
	QCOMPARE(ResolveMenuIconPack(quiet, christmas, Season::None), MenuIconPack::Christmas);

	// Birthday on a Christmas day: the birthday wins the day (unless a
	// festive theme is in use).
	auto birthday = Festive(SeasonalMode::Automatic);
	birthday.birthday = D(2000, 12, 15);
	QCOMPARE(ResolveMenuIconPack(birthday, christmas, Season::None), MenuIconPack::Birthday);
	QCOMPARE(ResolveMenuIconPack(birthday, christmas, Season::Christmas), MenuIconPack::Christmas);
}

void SeasonalTests::festiveSettingsIconsHaveTheirOwnOption() {
	const auto christmas = D(2026, 12, 15);
	const auto plain = D(2027, 6, 1);
	auto prefs = SeasonalPrefs();
	prefs.festiveMenuIcons = true;
	QCOMPARE(ResolveSettingsIconPack(prefs, christmas, Season::None), MenuIconPack::Standard);
	prefs.festiveMenuIcons = false;
	prefs.festiveSettingsIcons = true;
	QCOMPARE(ResolveMenuIconPack(prefs, christmas, Season::None), MenuIconPack::Standard);
	// On, it follows the menu's policy: the theme first, then the day.
	QCOMPARE(ResolveSettingsIconPack(prefs, christmas, Season::None), MenuIconPack::Christmas);
	QCOMPARE(ResolveSettingsIconPack(prefs, christmas, Season::Halloween), MenuIconPack::Halloween);
	QCOMPARE(ResolveSettingsIconPack(prefs, D(2026, 12, 31), Season::None), MenuIconPack::NewYear);
	QCOMPARE(ResolveSettingsIconPack(prefs, plain, Season::None), MenuIconPack::Standard);
	prefs.mode = SeasonalMode::Disabled;
	QCOMPARE(ResolveSettingsIconPack(prefs, christmas, Season::Halloween), MenuIconPack::Standard);

	// Every section has artwork in every pack, at the three scales; no two
	// sections of a pack share it.
	QCOMPARE(int(FestiveSettingsSections().size()), 13);
	for (const auto pack : AllFestiveMenuIconPacks()) {
		auto seen = std::vector<QImage>();
		for (const auto &section : FestiveSettingsSections()) {
			const auto base = FestiveSettingsIconResource(pack, section, Bundled);
			QVERIFY2(!base.isEmpty(), qPrintable(MenuIconPackKey(pack) + u'/' + section));
			for (const auto &[suffix, size] : std::vector<std::pair<QString, int>>{
					{ u".png"_q, 24 }, { u"@2x.png"_q, 48 }, { u"@3x.png"_q, 72 } }) {
				const auto image = QImage(base + suffix);
				QCOMPARE(image.size(), QSize(size, size));
				QVERIFY(image.hasAlphaChannel());
				if (size == 72) {
					QVERIFY(std::find(seen.begin(), seen.end(), image) == seen.end());
					seen.push_back(image);
				}
			}
		}
	}
	QVERIFY(FestiveSettingsIconResource(MenuIconPack::Standard, u"chats"_q, Bundled).isEmpty());
	QVERIFY(FestiveSettingsIconResource(MenuIconPack::Christmas, u"Chats"_q, Bundled).isEmpty());
	QVERIFY(FestiveSettingsIconResource(MenuIconPack::Christmas, u"chats"_q, nullptr).isEmpty());
}

void SeasonalTests::festiveIconPackCalendar() {
	// Whatagram's own calendar, not Telegram Android's.
	const auto prefs = Festive(SeasonalMode::Automatic);
	const auto at = [&](int y, int m, int d) {
		return ResolveMenuIconPack(prefs, D(y, m, d), Season::None);
	};
	QCOMPARE(at(2026, 11, 30), MenuIconPack::Standard);
	QCOMPARE(at(2026, 12, 1), MenuIconPack::Christmas);
	QCOMPARE(at(2026, 12, 30), MenuIconPack::Christmas); // Christmas
	QCOMPARE(at(2026, 12, 31), MenuIconPack::NewYear);
	QCOMPARE(at(2027, 1, 1), MenuIconPack::NewYear);
	QCOMPARE(at(2027, 1, 2), MenuIconPack::Standard);
	QCOMPARE(at(2027, 2, 13), MenuIconPack::Standard);
	QCOMPARE(at(2027, 2, 14), MenuIconPack::Valentine);
	QCOMPARE(at(2027, 2, 15), MenuIconPack::Standard);
	QCOMPARE(at(2027, 10, 30), MenuIconPack::Standard);
	QCOMPARE(at(2027, 10, 31), MenuIconPack::Halloween);
	QCOMPARE(at(2027, 11, 1), MenuIconPack::Standard);
	QCOMPARE(at(2028, 12, 1), MenuIconPack::Christmas); // leap year
}

void SeasonalTests::festiveIconPackFollowsThemeAndPrefsAtRuntime() {
	// Custom mode pins the season so the real date doesn't matter.
	SetSeasonalPrefs(Festive(SeasonalMode::Custom, Season::Halloween));
	auto changes = 0;
	auto life = rpl::lifetime();
	SeasonalChanges() | rpl::on_next([&] { ++changes; }, life);

	// Every regular theme takes the season's pack; colors are the theme's.
	for (const auto kind : { Theme::Kind::WhatsAppLight, Theme::Kind::WhatsAppDark, Theme::Kind::Green, Theme::Kind::Day, Theme::Kind::OceanDusk, Theme::Kind::Night }) {
		Theme::SetCurrent(kind);
		QCOMPARE(Theme::FestiveSeason(kind), Season::None);
		QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Halloween);
	}
	// A festive theme picked by hand brings its own, outside its season.
	auto prefs = CurrentSeasonalPrefs();
	prefs.seasonalThemes = false;
	SetSeasonalPrefs(prefs);
	Theme::SetCurrent(Theme::Kind::Valentine);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Valentine);
	Theme::SetCurrent(Theme::Kind::NewYear);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::NewYear);
	Theme::SetCurrent(Theme::Kind::Christmas);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Christmas);
	Theme::SetCurrent(Theme::Kind::Halloween);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Halloween);

	// Preference changes apply at once, and notify the open menu.
	const auto before = changes;
	prefs = CurrentSeasonalPrefs();
	prefs.festiveMenuIcons = false;
	SetSeasonalPrefs(prefs);
	QVERIFY(changes > before);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Standard);
	prefs.festiveMenuIcons = true;
	prefs.mode = SeasonalMode::Disabled;
	SetSeasonalPrefs(prefs);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Standard);
	// Animations off keep the static icons.
	prefs.mode = SeasonalMode::Custom;
	prefs.animations = false;
	SetSeasonalPrefs(prefs);
	anim::SetDisabled(true);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Halloween);
	anim::SetDisabled(false);

	// Persisted (read back from the settings file, as after a restart).
	QVERIFY(CurrentSeasonalPrefs().festiveMenuIcons);
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
}

void SeasonalTests::festiveIconManifestUsesStableIds() {
	// By id, so reordering, hiding or renaming rows changes nothing.
	auto ids = std::vector<QString>(kMenuIds.begin(), kMenuIds.end());
	for (const auto pack : AllFestiveMenuIconPacks()) {
		auto first = std::map<QString, QString>();
		for (const auto &id : ids) {
			first[id] = FestiveMenuIconResource(pack, id, Bundled);
		}
		std::shuffle(ids.begin(), ids.end(), *QRandomGenerator::global());
		ids.erase(ids.begin() + 3); // a hidden entry
		for (const auto &id : ids) {
			QCOMPARE(FestiveMenuIconResource(pack, id, Bundled), first[id]);
		}
		ids.assign(kMenuIds.begin(), kMenuIds.end());

		// Upstream artwork where Telegram Android has the action.
		const auto key = MenuIconPackKey(pack);
		const auto root = QString::fromLatin1(kFestiveMenuIconRoot) + key + u'/';
		QCOMPARE(first[u"profile"_q], root + u"contacts"_q);
		QCOMPARE(first[u"accounts"_q], root + u"contacts"_q);
		QCOMPARE(first[u"new_group"_q], root + u"groups"_q);
		QCOMPARE(first[u"communities"_q], root + u"groups"_q);
		QCOMPARE(first[u"starred"_q], root + u"saved"_q);
		QCOMPARE(first[u"settings"_q], root + u"settings"_q);
		// Whatagram's variants for the rest.
		for (const auto &id : { u"new_chat"_q, u"new_channel"_q, u"join"_q, u"status"_q, u"shortcuts"_q, u"night"_q }) {
			QCOMPARE(first[id], root + id);
		}
		QCOMPARE(first[u"archived"_q], root + u"archive"_q);
		// Kept standard on purpose.
		QVERIFY(first[u"locked"_q].isEmpty());
		QVERIFY(first[u"add_account"_q].isEmpty());
		// Text is never an id.
		QVERIFY(FestiveMenuIconResource(pack, u"Settings"_q, Bundled).isEmpty());
		QVERIFY(FestiveMenuIconResource(pack, u"My Profile"_q, Bundled).isEmpty());
	}
	for (const auto &id : kMenuIds) {
		QVERIFY(FestiveMenuIconName(MenuIconPack::Standard, id).isEmpty());
	}
	QVERIFY(MenuIconPackKey(MenuIconPack::Standard).isEmpty());
}

void SeasonalTests::festiveIconAssetsAreBundled() {
	// Every manifest entry has its three scales, square, white, with a
	// real antialiased alpha mask (not a hard 1-bit edge).
	for (const auto pack : AllFestiveMenuIconPacks()) {
		for (const auto &id : kMenuIds) {
			const auto name = FestiveMenuIconName(pack, id);
			if (name.isEmpty()) {
				continue;
			}
			const auto base = QString::fromLatin1(kFestiveMenuIconRoot) + MenuIconPackKey(pack) + u'/' + name;
			for (const auto &[suffix, size] : std::vector<std::pair<QString, int>>{
					{ u".png"_q, 24 }, { u"@2x.png"_q, 48 }, { u"@3x.png"_q, 72 } }) {
				const auto image = QImage(base + suffix).convertToFormat(QImage::Format_ARGB32);
				QVERIFY2(!image.isNull(), qPrintable(base + suffix));
				QCOMPARE(image.size(), QSize(size, size));
				auto partial = 0, solid = 0;
				for (auto y = 0; y != size; ++y) {
					for (auto x = 0; x != size; ++x) {
						const auto a = qAlpha(image.pixel(x, y));
						partial += (a > 0 && a < 255) ? 1 : 0;
						solid += (a == 255) ? 1 : 0;
					}
				}
				QVERIFY2(partial > 0 && solid > 0, qPrintable(base + suffix));
			}
		}
	}
}

void SeasonalTests::festiveIconMissingResourceFallsBack() {
	const auto none = [](const QString&) { return false; };
	QVERIFY(FestiveMenuIconResource(MenuIconPack::Christmas, u"settings"_q, none).isEmpty());
	QVERIFY(FestiveMenuIconResource(MenuIconPack::Christmas, u"settings"_q, nullptr).isEmpty());
	// A bad path paints nothing and says so; the menu then paints the
	// standard icon.
	auto image = QImage(48, 48, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	QVERIFY(!Ui::PaintFestiveIcon(p, u":/menu_icons/seasonal/none/missing"_q, QRect(0, 0, 24, 24), Qt::black));
	QVERIFY(!Ui::PaintFestiveIcon(p, QString(), QRect(0, 0, 24, 24), Qt::black));
	p.end();
	QCOMPARE(image.pixel(12, 12), QColor(Qt::transparent).rgba());
	QVERIFY(Ui::FestiveIconMask(u":/menu_icons/seasonal/none/missing"_q, 24).isNull());
}

void SeasonalTests::festiveIconRendersInEveryThemeAndScale() {
	// 100%, 125%, 150%, 175% and 200%: lib_ui scales the logical size, the
	// device pixel ratio stays 1 below 200%; and a 2x screen at 100%.
	struct Case { int logical; int ratio; };
	const auto cases = { Case{ 24, 1 }, Case{ 30, 1 }, Case{ 36, 1 }, Case{ 42, 1 }, Case{ 48, 1 }, Case{ 24, 2 } };
	for (const auto kind : kAllThemes) {
		Theme::SetCurrent(kind);
		const auto fg = st::menuIconFg->c;
		const auto bg = st::windowBg->c;
		// Visible on the menu, in light and dark palettes alike.
		QVERIFY2(Theme::ContrastRatio(fg, bg) > 1.5, qPrintable(Theme::ThemeName(kind)));
		for (const auto pack : AllFestiveMenuIconPacks()) {
			const auto resource = FestiveMenuIconResource(pack, u"settings"_q, Bundled);
			QVERIFY(!resource.isEmpty());
			for (const auto [logical, ratio] : cases) {
				style::SetDevicePixelRatio(ratio);
				const auto pad = 4;
				auto image = QImage(QSize(logical + 2 * pad, logical + 2 * pad) * ratio, QImage::Format_ARGB32_Premultiplied);
				image.setDevicePixelRatio(ratio);
				image.fill(bg);
				auto p = QPainter(&image);
				QVERIFY(Ui::PaintFestiveIcon(p, resource, QRect(pad, pad, logical, logical), fg));
				p.end();
				auto expectedImg = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
				expectedImg.fill(bg);
				{
					auto ep = QPainter(&expectedImg);
					ep.fillRect(0, 0, 1, 1, fg);
				}
				const auto expectedRgb = expectedImg.pixel(0, 0);
				auto inside = 0, outside = 0, exact = 0, blended = 0;
				for (auto y = 0; y != image.height(); ++y) {
					for (auto x = 0; x != image.width(); ++x) {
						const auto c = image.pixel(x, y);
						if (c == bg.rgb()) {
							continue;
						}
						const auto in = QRect(QPoint(pad, pad) * ratio, QSize(logical, logical) * ratio).contains(x, y);
						(in ? inside : outside) += 1;
						(c == expectedRgb ? exact : blended) += 1;
					}
				}
				const auto what = Theme::ThemeName(kind) + u" "_q + MenuIconPackKey(pack) + u" "_q + QString::number(logical) + u"@"_q + QString::number(ratio);
				QVERIFY2(outside == 0, qPrintable(what)); // no bleeding past the icon's box
				QVERIFY2(inside > logical * ratio, qPrintable(what));
				QVERIFY2(exact > 0, qPrintable(what)); // the palette's own icon color
				QVERIFY2(blended > 0, qPrintable(what)); // antialiased edges kept
			}
			style::SetDevicePixelRatio(1);
		}
	}
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
}

void SeasonalTests::festiveIconPaintIsCached() {
	Ui::ClearFestiveIconCache();
	const auto resource = FestiveMenuIconResource(MenuIconPack::Christmas, u"new_group"_q, Bundled);
	auto image = QImage(64, 64, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::white);
	auto p = QPainter(&image);
	QVERIFY(Ui::PaintFestiveIcon(p, resource, QRect(4, 4, 24, 24), Qt::black));
	const auto cached = Ui::FestiveIconCacheSize();
	QVERIFY(cached > 0);
	// A side menu's worth of rows, many frames: no decoding, no growth.
	auto timer = QElapsedTimer();
	timer.start();
	for (auto i = 0; i != 2000; ++i) {
		Ui::PaintFestiveIcon(p, resource, QRect(4, 4, 24, 24), Qt::black);
	}
	const auto elapsed = timer.elapsed();
	p.end();
	QCOMPARE(Ui::FestiveIconCacheSize(), cached);
	QVERIFY2(elapsed < 200, qPrintable(QString::number(elapsed) + u" ms for 2000 paints"_q));
	qInfo("festive icon: 2000 cached paints in %lld ms", qint64(elapsed));
	// A new color adds one tinted image, not a new mask.
	p.begin(&image);
	Ui::PaintFestiveIcon(p, resource, QRect(4, 4, 24, 24), Qt::red);
	p.end();
	QCOMPARE(Ui::FestiveIconCacheSize(), cached + 1);
}

void SeasonalTests::festivePreviewShowsIcons() {
	auto host = QWidget();
	host.resize(320, 140);
	host.show();
	auto preview = Ui::SeasonalPreview(&host);
	preview.resize(300, preview.height());
	preview.show();
	// Its first row: every season's own icons, no two seasons' alike.
	auto rows = std::vector<QImage>();
	for (const auto season : AllSeasons()) {
		SetSeasonalPrefs(Festive(SeasonalMode::Custom, season));
		auto image = QImage(preview.size(), QImage::Format_RGB32);
		image.fill(st::windowBg->c);
		preview.render(&image);
		const auto row = image.copy(14, 14, 180, 24);
		auto painted = 0;
		for (auto y = 0; y != row.height(); ++y) {
			for (auto x = 0; x != row.width(); ++x) {
				painted += (row.pixel(x, y) != st::windowBg->c.rgb()) ? 1 : 0;
			}
		}
		QVERIFY2(painted > 100, qPrintable(SeasonName(season)));
		QVERIFY(std::find(rows.begin(), rows.end(), row) == rows.end());
		rows.push_back(row);
	}
}

#include "seasonal_tests.moc"
