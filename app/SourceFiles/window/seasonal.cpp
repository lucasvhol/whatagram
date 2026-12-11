// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/seasonal.h"

#include "core/application.h"

#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>

namespace Window {
namespace {

constexpr auto kMode = "seasonal/mode";
constexpr auto kCustom = "seasonal/custom";
constexpr auto kAnimations = "seasonal/animations";
constexpr auto kIcons = "seasonal/icons";
constexpr auto kMenuSnow = "seasonal/menu_snow";
constexpr auto kFestiveMenuIcons = "seasonal/festive_menu_icons";
constexpr auto kChatListEffects = "seasonal/chat_list_effects";
constexpr auto kChatEffects = "seasonal/chat_effects";
constexpr auto kChristmasTheme = "seasonal/christmas_theme";
constexpr auto kBirthday = "seasonal/birthday"; // "MM-dd", empty when unset
constexpr auto kLastSeason = "seasonal/last_celebration_season";
constexpr auto kLastSecs = "seasonal/last_celebration_at";

// A year with Feb 29, so a stored Feb 29 birthday stays valid.
constexpr auto kBirthdayYear = 2000;

[[nodiscard]] QSettings AppSettings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

[[nodiscard]] bool InRange(QDate date, int fromMonth, int fromDay, int tillMonth, int tillDay) {
	// Inclusive; a range that wraps the year (Dec -> Jan) is two parts.
	const auto key = date.month() * 100 + date.day();
	const auto from = fromMonth * 100 + fromDay;
	const auto till = tillMonth * 100 + tillDay;
	return (from <= till)
		? (key >= from && key <= till)
		: (key >= from || key <= till);
}

rpl::event_stream<> &ChangesStream() {
	static auto result = rpl::event_stream<>();
	return result;
}

} // namespace

const std::vector<Season> &AllSeasons() {
	static const auto result = std::vector<Season>{
		Season::Christmas,
		Season::NewYear,
		Season::Valentine,
		Season::Halloween,
		Season::Birthday,
	};
	return result;
}

QString SeasonName(Season season) {
	switch (season) {
	case Season::None: return u"None"_q;
	case Season::Christmas: return u"Christmas"_q;
	case Season::NewYear: return u"New Year"_q;
	case Season::Valentine: return u"Valentine's Day"_q;
	case Season::Halloween: return u"Halloween"_q;
	case Season::Birthday: return u"Birthday"_q;
	}
	return QString();
}

QString SeasonKey(Season season) {
	switch (season) {
	case Season::None: return u"none"_q;
	case Season::Christmas: return u"christmas"_q;
	case Season::NewYear: return u"new_year"_q;
	case Season::Valentine: return u"valentine"_q;
	case Season::Halloween: return u"halloween"_q;
	case Season::Birthday: return u"birthday"_q;
	}
	return u"none"_q;
}

Season SeasonFromKey(const QString &key) {
	for (const auto season : AllSeasons()) {
		if (SeasonKey(season) == key) {
			return season;
		}
	}
	return Season::None;
}

bool IsBirthday(QDate birthday, QDate date) {
	if (!birthday.isValid() || !date.isValid()) {
		return false;
	}
	if (birthday.month() == 2 && birthday.day() == 29 && !QDate::isLeapYear(date.year())) {
		return date.month() == 2 && date.day() == 28;
	}
	return date.month() == birthday.month() && date.day() == birthday.day();
}

Season AutomaticSeason(QDate date, QDate birthday) {
	if (!date.isValid()) {
		return Season::None;
	}
	// Precedence: the user's own day, then New Year over Christmas.
	if (IsBirthday(birthday, date)) {
		return Season::Birthday;
	} else if (InRange(date, 12, 31, 1, 1)) {
		return Season::NewYear;
	} else if (InRange(date, 12, 1, 1, 1)) {
		return Season::Christmas;
	} else if (date.month() == 2 && date.day() == 14) {
		return Season::Valentine;
	} else if (date.month() == 10 && date.day() == 31) {
		return Season::Halloween;
	}
	return Season::None;
}

UpcomingSeason NextAutomaticSeason(QDate date, QDate birthday) {
	if (!date.isValid()) {
		return {};
	}
	const auto now = AutomaticSeason(date, birthday);
	for (auto day = 1; day <= 366; ++day) {
		const auto next = date.addDays(day);
		const auto season = AutomaticSeason(next, birthday);
		if (season != Season::None && season != now) {
			return { season, next };
		}
	}
	return {};
}

Season ResolveSeason(const SeasonalPrefs &prefs, QDate date) {
	switch (prefs.mode) {
	case SeasonalMode::Disabled: return Season::None;
	case SeasonalMode::Custom: return prefs.custom;
	case SeasonalMode::Automatic: return AutomaticSeason(date, prefs.birthday);
	}
	return Season::None;
}

bool IsWinter(Season season) {
	return season == Season::Christmas || season == Season::NewYear;
}

bool IsCelebration(Season season) {
	return season == Season::NewYear || season == Season::Birthday;
}

bool ShouldCelebrate(Season season, qint64 nowSecs, Season lastSeason, qint64 lastSecs) {
	if (!IsCelebration(season)) {
		return false;
	} else if (lastSeason != season) {
		return true;
	}
	// A clock set back counts as "long ago" rather than blocking forever.
	return (nowSecs < lastSecs) || (nowSecs - lastSecs >= kCelebrationIntervalSecs);
}

QString SeasonalIconResource(Season season) {
	return (season == Season::None)
		? QString::fromLatin1(kStandardIconResource)
		: (u":/app/seasonal/whatagram_"_q + SeasonKey(season) + u".ico"_q);
}

QString ResolveIconResource(
		Season season,
		bool iconsEnabled,
		const std::function<bool(const QString&)> &exists) {
	if (!iconsEnabled || season == Season::None) {
		return QString::fromLatin1(kStandardIconResource);
	}
	const auto seasonal = SeasonalIconResource(season);
	return (exists && exists(seasonal))
		? seasonal
		: QString::fromLatin1(kStandardIconResource);
}

const std::vector<MenuIconPack> &AllFestiveMenuIconPacks() {
	static const auto result = std::vector<MenuIconPack>{
		MenuIconPack::Winter,
		MenuIconPack::Valentine,
		MenuIconPack::Halloween,
	};
	return result;
}

MenuIconPack MenuIconPackForSeason(Season season) {
	switch (season) {
	case Season::Christmas:
	case Season::NewYear: return MenuIconPack::Winter;
	case Season::Valentine: return MenuIconPack::Valentine;
	case Season::Halloween: return MenuIconPack::Halloween;
	case Season::Birthday:
	case Season::None: return MenuIconPack::Standard;
	}
	return MenuIconPack::Standard;
}

QString MenuIconPackKey(MenuIconPack pack) {
	switch (pack) {
	case MenuIconPack::Winter: return u"christmas"_q;
	case MenuIconPack::Valentine: return u"valentine"_q;
	case MenuIconPack::Halloween: return u"halloween"_q;
	case MenuIconPack::Standard: return QString();
	}
	return QString();
}

MenuIconPack ResolveMenuIconPack(
		const SeasonalPrefs &prefs,
		QDate date,
		Season themeSeason) {
	if (!prefs.festiveMenuIcons || prefs.mode == SeasonalMode::Disabled) {
		return MenuIconPack::Standard;
	}
	if (const auto pack = MenuIconPackForSeason(themeSeason); pack != MenuIconPack::Standard) {
		return pack;
	}
	return MenuIconPackForSeason(ResolveSeason(prefs, date));
}

QString FestiveMenuIconName(MenuIconPack pack, const QString &actionId) {
	if (pack == MenuIconPack::Standard) {
		return QString();
	}
	// Telegram Android's drawer icons where the action matches one, and the
	// Whatagram variants (the standard symbol with the pack's badge) for the
	// rest. Locked Chats and Add Account keep theirs: a badge there would
	// cut the shackle or the head and change what the icon says.
	static const auto map = QHash<QString, QString>{
		{ u"profile"_q, u"contacts"_q },
		{ u"accounts"_q, u"contacts"_q },
		{ u"new_chat"_q, u"new_chat"_q },
		{ u"new_group"_q, u"groups"_q },
		{ u"communities"_q, u"groups"_q },
		{ u"new_channel"_q, u"new_channel"_q },
		{ u"join"_q, u"join"_q },
		{ u"status"_q, u"status"_q },
		{ u"starred"_q, u"saved"_q },
		{ u"settings"_q, u"settings"_q },
		{ u"shortcuts"_q, u"shortcuts"_q },
		{ u"archived"_q, u"archive"_q },
		{ u"night"_q, u"night"_q },
	};
	return map.value(actionId);
}

QString FestiveMenuIconResource(
		MenuIconPack pack,
		const QString &actionId,
		const std::function<bool(const QString&)> &exists) {
	const auto name = FestiveMenuIconName(pack, actionId);
	if (name.isEmpty()) {
		return QString();
	}
	const auto base = QString::fromLatin1(kFestiveMenuIconRoot)
		+ MenuIconPackKey(pack)
		+ u'/'
		+ name;
	return (exists && exists(base + u"@3x.png"_q)) ? base : QString();
}

SeasonalPrefs ReadSeasonalPrefs(QSettings &settings) {
	auto result = SeasonalPrefs();
	const auto mode = settings.value(kMode, 0).toInt();
	result.mode = (mode == 1)
		? SeasonalMode::Custom
		: (mode == 2)
		? SeasonalMode::Disabled
		: SeasonalMode::Automatic;
	const auto custom = SeasonFromKey(settings.value(kCustom).toString());
	result.custom = (custom == Season::None) ? Season::Christmas : custom;
	result.animations = settings.value(kAnimations, true).toBool();
	result.icons = settings.value(kIcons, true).toBool();
	result.menuSnow = settings.value(kMenuSnow, false).toBool();
	result.festiveMenuIcons = settings.value(kFestiveMenuIcons, false).toBool();
	result.chatListEffects = settings.value(kChatListEffects, false).toBool();
	result.chatEffects = settings.value(kChatEffects, false).toBool();
	result.seasonalThemes = settings.value(kChristmasTheme, true).toBool();
	const auto birthday = settings.value(kBirthday).toString();
	if (!birthday.isEmpty()) {
		result.birthday = QDate::fromString(QString::number(kBirthdayYear) + u'-' + birthday, u"yyyy-MM-dd"_q);
	}
	return result;
}

void WriteSeasonalPrefs(QSettings &settings, const SeasonalPrefs &prefs) {
	settings.setValue(kMode, (prefs.mode == SeasonalMode::Custom) ? 1 : (prefs.mode == SeasonalMode::Disabled) ? 2 : 0);
	settings.setValue(kCustom, SeasonKey(prefs.custom));
	settings.setValue(kAnimations, prefs.animations);
	settings.setValue(kIcons, prefs.icons);
	settings.setValue(kMenuSnow, prefs.menuSnow);
	settings.setValue(kFestiveMenuIcons, prefs.festiveMenuIcons);
	settings.setValue(kChatListEffects, prefs.chatListEffects);
	settings.setValue(kChatEffects, prefs.chatEffects);
	settings.setValue(kChristmasTheme, prefs.seasonalThemes);
	settings.setValue(kBirthday, prefs.birthday.isValid() ? prefs.birthday.toString(u"MM-dd"_q) : QString());
}

std::optional<std::pair<Season, qint64>> ReadLastCelebration(QSettings &settings) {
	const auto season = SeasonFromKey(settings.value(kLastSeason).toString());
	if (season == Season::None) {
		return std::nullopt;
	}
	return std::make_pair(season, settings.value(kLastSecs, 0).toLongLong());
}

void WriteLastCelebration(QSettings &settings, Season season, qint64 secs) {
	settings.setValue(kLastSeason, SeasonKey(season));
	settings.setValue(kLastSecs, secs);
}

SeasonalPrefs CurrentSeasonalPrefs() {
	auto settings = AppSettings();
	return ReadSeasonalPrefs(settings);
}

bool FestiveEnabled() {
	const auto prefs = CurrentSeasonalPrefs();
	return (prefs.mode != SeasonalMode::Disabled) && prefs.seasonalThemes;
}

void SetSeasonalPrefs(const SeasonalPrefs &prefs) {
	{
		auto settings = AppSettings();
		WriteSeasonalPrefs(settings, prefs);
	}
	ChangesStream().fire({});
}

Season CurrentSeason() {
	return ResolveSeason(CurrentSeasonalPrefs(), QDate::currentDate());
}

bool TakeAutomaticCelebration(Season season) {
	auto settings = AppSettings();
	const auto now = QDateTime::currentSecsSinceEpoch();
	const auto last = ReadLastCelebration(settings);
	if (!ShouldCelebrate(season, now, last ? last->first : Season::None, last ? last->second : 0)) {
		return false;
	}
	WriteLastCelebration(settings, season, now);
	return true;
}

QString CurrentIconResource() {
	const auto prefs = CurrentSeasonalPrefs();
	return ResolveIconResource(ResolveSeason(prefs, QDate::currentDate()), prefs.icons, [](const QString &path) {
		return QFile::exists(path);
	});
}

rpl::producer<> SeasonalChanges() {
	return ChangesStream().events();
}

void StartSeasonalWatcher() {
	static auto started = false;
	if (started || !qApp) {
		return;
	}
	started = true;
	struct State {
		QTimer *midnight = nullptr; // owned by the application
		Season last = Season::None;
		QString icon;
	};
	static auto state = State();
	state.last = CurrentSeason();
	state.icon = CurrentIconResource();
	state.midnight = new QTimer(qApp);
	state.midnight->setSingleShot(true);
	state.midnight->setTimerType(Qt::VeryCoarseTimer);
	const auto arm = [] {
		// Just past the next local midnight; re-armed after each check.
		const auto now = QDateTime::currentDateTime();
		const auto next = QDateTime(now.date().addDays(1), QTime(0, 0, 5));
		state.midnight->start(std::clamp(now.msecsTo(next), qint64(1000), qint64(25) * 3600 * 1000));
	};
	const auto check = [=] {
		const auto season = CurrentSeason();
		const auto icon = CurrentIconResource();
		if (season != state.last || icon != state.icon) {
			state.last = season;
			state.icon = icon;
			ChangesStream().fire({});
		}
		arm();
	};
	QObject::connect(state.midnight, &QTimer::timeout, qApp, check);
	// Back in the foreground: the date, clock or time zone may have moved.
	QObject::connect(qApp, &QGuiApplication::applicationStateChanged, qApp, [=](Qt::ApplicationState s) {
		if (s == Qt::ApplicationActive) {
			check();
		}
	});
	arm();
}

} // namespace Window
