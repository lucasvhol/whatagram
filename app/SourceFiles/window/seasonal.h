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
	// Main menu extras: the season's effect over the whole side menu instead
	// of only its cover (any season), and snow-capped menu icons (Christmas,
	// New Year).
	bool menuSnow = false;
	// The same effect over the chat list and over an open conversation.
	bool chatListEffects = false;
	bool chatEffects = false;
	bool festiveMenuIcons = false;
	// The season's theme (Christmas, Valentine, Halloween) while it lasts.
	bool seasonalThemes = true;
	// Month and day only (the year is ignored); invalid when not set.
	QDate birthday;
};

// Every experience, in the order the settings list them.
[[nodiscard]] const std::vector<Season> &AllSeasons();
[[nodiscard]] QString SeasonName(Season season);
[[nodiscard]] QString SeasonKey(Season season); // settings and resource names
[[nodiscard]] Season SeasonFromKey(const QString &key);

// What the calendar alone selects on `date` (Automatic mode), birthday
// first, then New Year over Christmas where they overlap.
[[nodiscard]] Season AutomaticSeason(QDate date, QDate birthday);
// The active experience for the preferences on `date`.
[[nodiscard]] Season ResolveSeason(const SeasonalPrefs &prefs, QDate date);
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

// Stored in the app's QSettings under seasonal/*.
[[nodiscard]] SeasonalPrefs ReadSeasonalPrefs(QSettings &settings);
void WriteSeasonalPrefs(QSettings &settings, const SeasonalPrefs &prefs);
[[nodiscard]] std::optional<std::pair<Season, qint64>> ReadLastCelebration(
	QSettings &settings);
void WriteLastCelebration(QSettings &settings, Season season, qint64 secs);

// The app's current state (its settings and today's local date).
[[nodiscard]] SeasonalPrefs CurrentSeasonalPrefs();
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
