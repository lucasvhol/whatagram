// SPDX-License-Identifier: GPL-3.0-or-later
//
// Seasonal and celebration experiences (Phase 10G): which one is active, and
// the user's preferences for it. Pure policy, no rendering: the main menu's
// cover effect (ui/effects/seasonal_effect.h) and the app icon (tray.cpp)
// read it. See internal/seasonal/SEASONAL_POLICY.md.
#pragma once

#include <QtCore/QDate>
#include <QtCore/QDateTime>
#include <QtCore/QString>

#include <rpl/producer.h>

#include <functional>
#include <map>
#include <optional>
#include <vector>

class QSettings;

namespace Window {

enum class Season {
	None,
	Christmas,
	NewYear,
	Valentine,
	Halloween,
	Birthday,
};

// How a season's effect moves. Each season offers a few (EffectStyles),
// the first its default: the effect it has always had.
enum class EffectStyle {
	Fall, // drifting down, as snow (Ui::Snowflakes, Ui::FestiveFall)
	Rise, // floating up, as balloons
	Drift, // wandering in place (Ui::DriftingParticles)
	Fireworks, // rockets bursting into sparks (Ui::FireworksBursts)
};

enum class SeasonalMode {
	Automatic, // by the local calendar date
	Custom, // the chosen experience, any day of the year
	Disabled, // nothing, whatever the date
};

struct SeasonalPrefs {
	SeasonalMode mode = SeasonalMode::Automatic;
	Season custom = Season::Christmas;
	bool animations = true;
	bool icons = true;
	// Main menu extra: the season's effect over the whole side menu instead
	// of only its cover (any season).
	bool menuSnow = false;
	// The same effect over the chat list and over an open conversation.
	bool chatListEffects = false;
	bool chatEffects = false;
	// When the effects play: on the holiday only (the default), or also
	// whenever a festive theme is in use, any day. See ResolveEffectSeason.
	bool effectsWithThemes = false;
	// Telegram Android's festive drawer icons on the side menu's rows
	// (static: kept with animations off). See ResolveMenuIconPack.
	bool festiveMenuIcons = false;
	// The same for the Settings column. See ResolveSettingsIconPack.
	bool festiveSettingsIcons = false;
	// The season's theme (Christmas, Valentine, Halloween) while it lasts.
	bool seasonalThemes = true;
	// Month and day only (the year is ignored); invalid when not set.
	QDate birthday;
	// Each season's chosen effect style; a season not here (or with a
	// style it doesn't offer) has its default. See StyleFor.
	std::map<Season, EffectStyle> styles;
};

// The styles `season`'s effect comes in, its default first; empty for None.
[[nodiscard]] const std::vector<EffectStyle> &EffectStyles(Season season);
// "Falling snow", "Fireworks": the style as that season shows it.
[[nodiscard]] QString EffectStyleName(Season season, EffectStyle style);
[[nodiscard]] QString EffectStyleKey(EffectStyle style); // settings names
[[nodiscard]] std::optional<EffectStyle> EffectStyleFromKey(const QString &key);
// The style `season` plays in: the chosen one if it offers it, else its
// default.
[[nodiscard]] EffectStyle StyleFor(const SeasonalPrefs &prefs, Season season);

// Every experience, in the order the settings list them.
[[nodiscard]] const std::vector<Season> &AllSeasons();
[[nodiscard]] QString SeasonName(Season season);
[[nodiscard]] QString SeasonKey(Season season); // settings and resource names
[[nodiscard]] Season SeasonFromKey(const QString &key);

// What the calendar alone selects on `date` (Automatic mode), birthday
// first, then New Year over Christmas where they overlap.
[[nodiscard]] Season AutomaticSeason(QDate date, QDate birthday);

// The next season the calendar brings after date (a different one from
// date's own, within a year) and its first day; Season::None if none.
struct UpcomingSeason {
	Season season = Season::None;
	QDate date;
};
[[nodiscard]] UpcomingSeason NextAutomaticSeason(QDate date, QDate birthday);
// The active experience for the preferences on `date`.
[[nodiscard]] Season ResolveSeason(const SeasonalPrefs &prefs, QDate date);
// The season whose effect plays (the side menu, the chat list, an open
// conversation), in order: nothing when seasonal mode is Disabled; then the
// birthday, the user's own day; then, with effectsWithThemes, the festive
// theme in use (`themeSeason`, None for the regular themes), whatever the
// date; then today's experience (ResolveSeason).
[[nodiscard]] Season ResolveEffectSeason(
	const SeasonalPrefs &prefs,
	QDate date,
	Season themeSeason);
// Whether `date` is the birthday: Feb 29 birthdays fall on Feb 28 in
// years without Feb 29.
[[nodiscard]] bool IsBirthday(QDate birthday, QDate date);

// The winter experiences the menu extras apply to: Christmas and New Year.
[[nodiscard]] bool IsWinter(Season season);

// The finite celebrations (fireworks): New Year and Birthday.
[[nodiscard]] bool IsCelebration(Season season);
// Automatic celebrations play at most once per this many seconds, so
// reopening the menu doesn't replay them; the settings preview always does.
inline constexpr auto kCelebrationIntervalSecs = qint64(6 * 3600);
[[nodiscard]] bool ShouldCelebrate(
	Season season,
	qint64 nowSecs,
	Season lastSeason,
	qint64 lastSecs);

// The seasonal icon resource to use, or the standard one when seasonal
// icons are off, nothing is active, or the variant isn't bundled.
inline constexpr auto kStandardIconResource = ":/app/whatagram.ico";
[[nodiscard]] QString SeasonalIconResource(Season season);
[[nodiscard]] QString ResolveIconResource(
	Season season,
	bool iconsEnabled,
	const std::function<bool(const QString&)> &exists);

// Festive icon packs for the main menu and the Settings column (Telegram
// Android 11.5.3's drawer icons and Whatagram's own, drawn to match;
// app/Resources/icons/seasonal/). The
// pack is independent of the color palette: the icons are alpha masks,
// tinted with the row's icon color when painted.
enum class MenuIconPack {
	Standard,
	Christmas,
	NewYear,
	Valentine,
	Halloween,
	Birthday,
};
[[nodiscard]] const std::vector<MenuIconPack> &AllFestiveMenuIconPacks();
// The pack a season brings (None has none).
[[nodiscard]] MenuIconPack MenuIconPackForSeason(Season season);
// Folder name under :/menu_icons/seasonal/; empty for Standard.
[[nodiscard]] QString MenuIconPackKey(MenuIconPack pack);
// The one policy, in order: the option off, or seasonal mode Disabled, gives
// the standard icons; then a festive theme in use brings its own pack
// (`themeSeason`, the season that theme belongs to, None for the regular
// themes), whatever the date; then today's experience (ResolveSeason).
// Animations and the seasonal-theme option don't take part.
[[nodiscard]] MenuIconPack ResolveMenuIconPack(
	const SeasonalPrefs &prefs,
	QDate date,
	Season themeSeason);
// The same policy for the Settings column, which has its own option.
[[nodiscard]] MenuIconPack ResolveSettingsIconPack(
	const SeasonalPrefs &prefs,
	QDate date,
	Season themeSeason);

// The manifest: a menu action's stable id (main_window.cpp: "profile",
// "new_chat", "settings", ..., and "night" for the night mode switch) to its
// asset name in a pack; empty when the action keeps its standard icon.
[[nodiscard]] QString FestiveMenuIconName(MenuIconPack pack, const QString &actionId);
// The asset's resource path without the scale suffix (":/.../groups", with
// "@2x.png" / "@3x.png" / ".png" files), or empty when the pack, the action
// or the bundled file (checked with `exists` on the "@3x.png" file) is
// missing: the caller then paints the standard icon.
[[nodiscard]] QString FestiveMenuIconResource(
	MenuIconPack pack,
	const QString &actionId,
	const std::function<bool(const QString&)> &exists);
inline constexpr auto kFestiveMenuIconRoot = ":/menu_icons/seasonal/";

// The Settings column's sections with festive artwork ("appearance", "chats",
// ..., "about"), in its order, and their resource: as above, empty when the
// section or its file is missing.
[[nodiscard]] const std::vector<QString> &FestiveSettingsSections();
[[nodiscard]] QString FestiveSettingsIconResource(
	MenuIconPack pack,
	const QString &section,
	const std::function<bool(const QString&)> &exists);

// Stored in the app's QSettings under seasonal/*.
[[nodiscard]] SeasonalPrefs ReadSeasonalPrefs(const QSettings &settings);
void WriteSeasonalPrefs(QSettings &settings, const SeasonalPrefs &prefs);
[[nodiscard]] std::optional<std::pair<Season, qint64>> ReadLastCelebration(
	const QSettings &settings);
void WriteLastCelebration(QSettings &settings, Season season, qint64 secs);

// The app's current state (its settings and today's local date).
[[nodiscard]] SeasonalPrefs CurrentSeasonalPrefs();
[[nodiscard]] bool FestiveEnabled();
void SetSeasonalPrefs(const SeasonalPrefs &prefs);
[[nodiscard]] Season CurrentSeason();
// Whether the menu should play its celebration now (and remember it).
[[nodiscard]] bool TakeAutomaticCelebration(Season season);
// The icon resource for now.
[[nodiscard]] QString CurrentIconResource();

// Fires when the active experience or its preferences change: preference
// edits, local midnight, and the app becoming active again (a clock or time
// zone change while away). One timer to the next midnight, no polling.
[[nodiscard]] rpl::producer<> SeasonalChanges();
// Started once by the app.
void StartSeasonalWatcher();

} // namespace Window
