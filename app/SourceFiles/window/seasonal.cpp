// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/seasonal.h"

#include "core/application.h"

#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>

#include <algorithm>

namespace Window {
namespace {

constexpr auto kMode = "seasonal/mode";
constexpr auto kCustom = "seasonal/custom";
constexpr auto kAnimations = "seasonal/animations";
constexpr auto kIcons = "seasonal/icons";
constexpr auto kMenuSnow = "seasonal/menu_snow";
constexpr auto kFestiveMenuIcons = "seasonal/festive_menu_icons";
constexpr auto kFestiveSettingsIcons = "seasonal/festive_settings_icons";
constexpr auto kChatListEffects = "seasonal/chat_list_effects";
constexpr auto kChatEffects = "seasonal/chat_effects";
constexpr auto kEffectsWithThemes = "seasonal/effects_with_themes";
constexpr auto kChristmasTheme = "seasonal/christmas_theme";
constexpr auto kBirthday = "seasonal/birthday"; // "MM-dd", empty when unset
constexpr auto kStylePrefix = "seasonal/style_"; // + SeasonKey: EffectStyleKey
constexpr auto kLastSeason = "seasonal/last_celebration_season";
constexpr auto kLastSecs = "seasonal/last_celebration_at";

// A year with Feb 29, so a stored Feb 29 birthday stays valid.
constexpr auto kBirthdayYear = 2000;

[[nodiscard]] Core::SettingsFile AppSettings() {
	return Core::SettingsFile();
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

const std::vector<EffectStyle> &EffectStyles(Season season) {
	using Style = EffectStyle;
	static const auto christmas = std::vector{ Style::Fall, Style::Drift };
	static const auto newYear = std::vector{ Style::Fall, Style::Fireworks };
	static const auto valentine = std::vector{ Style::Fall, Style::Rise };
	static const auto halloween = std::vector{ Style::Fall, Style::Drift };
	static const auto birthday = std::vector{ Style::Drift, Style::Fireworks };
	static const auto none = std::vector<Style>();
	switch (season) {
	case Season::Christmas: return christmas;
	case Season::NewYear: return newYear;
	case Season::Valentine: return valentine;
	case Season::Halloween: return halloween;
	case Season::Birthday: return birthday;
	case Season::None: break;
	}
	return none;
}

QString EffectStyleName(Season season, EffectStyle style) {
	using Style = EffectStyle;
	switch (style) {
	case Style::Fireworks: return u"Fireworks"_q;
	case Style::Rise:
		return (season == Season::Valentine) ? u"Rising hearts"_q : u"Rising"_q;
	case Style::Drift:
		switch (season) {
		case Season::Christmas: return u"Drifting stars"_q;
		case Season::Halloween: return u"Drifting moons"_q;
		case Season::Birthday: return u"Drifting confetti"_q;
		default: return u"Drifting"_q;
		}
	case Style::Fall:
		switch (season) {
		case Season::Christmas: return u"Falling snow"_q;
		case Season::NewYear: return u"Falling sparkles"_q;
		case Season::Valentine: return u"Falling hearts"_q;
		case Season::Halloween: return u"Falling moons"_q;
		default: return u"Falling"_q;
		}
	}
	return QString();
}

QString EffectStyleKey(EffectStyle style) {
	switch (style) {
	case EffectStyle::Fall: return u"fall"_q;
	case EffectStyle::Rise: return u"rise"_q;
	case EffectStyle::Drift: return u"drift"_q;
	case EffectStyle::Fireworks: return u"fireworks"_q;
	}
	return u"fall"_q;
}

std::optional<EffectStyle> EffectStyleFromKey(const QString &key) {
	for (const auto style : { EffectStyle::Fall, EffectStyle::Rise, EffectStyle::Drift, EffectStyle::Fireworks }) {
		if (EffectStyleKey(style) == key) {
			return style;
		}
	}
	return std::nullopt;
}

EffectStyle StyleFor(const SeasonalPrefs &prefs, Season season) {
	const auto &styles = EffectStyles(season);
	if (styles.empty()) {
		return EffectStyle::Fall;
	}
	const auto i = prefs.styles.find(season);
	if (i != end(prefs.styles)
		&& std::find(begin(styles), end(styles), i->second) != end(styles)) {
		return i->second;
	}
	return styles.front();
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

Season ResolveEffectSeason(
		const SeasonalPrefs &prefs,
		QDate date,
		Season themeSeason) {
	const auto today = ResolveSeason(prefs, date);
	if (prefs.mode == SeasonalMode::Disabled
		|| !prefs.effectsWithThemes
		|| today == Season::Birthday
		|| themeSeason == Season::None) {
		return today;
	}
	return themeSeason;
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
		MenuIconPack::Christmas,
		MenuIconPack::NewYear,
		MenuIconPack::Valentine,
		MenuIconPack::Halloween,
		MenuIconPack::Birthday,
	};
	return result;
}

MenuIconPack MenuIconPackForSeason(Season season) {
	switch (season) {
	case Season::Christmas: return MenuIconPack::Christmas;
	case Season::NewYear: return MenuIconPack::NewYear;
	case Season::Valentine: return MenuIconPack::Valentine;
	case Season::Halloween: return MenuIconPack::Halloween;
	case Season::Birthday: return MenuIconPack::Birthday;
	case Season::None: return MenuIconPack::Standard;
	}
	return MenuIconPack::Standard;
}

QString MenuIconPackKey(MenuIconPack pack) {
	switch (pack) {
	case MenuIconPack::Christmas: return u"christmas"_q;
	case MenuIconPack::NewYear: return u"new_year"_q;
	case MenuIconPack::Valentine: return u"valentine"_q;
	case MenuIconPack::Halloween: return u"halloween"_q;
	case MenuIconPack::Birthday: return u"birthday"_q;
	case MenuIconPack::Standard: return QString();
	}
	return QString();
}

namespace {

[[nodiscard]] MenuIconPack ResolveIconPack(
		bool enabled,
		const SeasonalPrefs &prefs,
		QDate date,
		Season themeSeason) {
	if (!enabled || prefs.mode == SeasonalMode::Disabled) {
		return MenuIconPack::Standard;
	}
	if (const auto pack = MenuIconPackForSeason(themeSeason); pack != MenuIconPack::Standard) {
		return pack;
	}
	return MenuIconPackForSeason(ResolveSeason(prefs, date));
}

[[nodiscard]] QString BundledIcon(
		MenuIconPack pack,
		const QString &name,
		const std::function<bool(const QString&)> &exists) {
	const auto base = QString::fromLatin1(kFestiveMenuIconRoot)
		+ MenuIconPackKey(pack)
		+ u'/'
		+ name;
	return (exists && exists(base + u"@3x.png"_q)) ? base : QString();
}

} // namespace

MenuIconPack ResolveMenuIconPack(
		const SeasonalPrefs &prefs,
		QDate date,
		Season themeSeason) {
	return ResolveIconPack(prefs.festiveMenuIcons, prefs, date, themeSeason);
}

MenuIconPack ResolveSettingsIconPack(
		const SeasonalPrefs &prefs,
		QDate date,
		Season themeSeason) {
	return ResolveIconPack(prefs.festiveSettingsIcons, prefs, date, themeSeason);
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
	return name.isEmpty() ? QString() : BundledIcon(pack, name, exists);
}

const std::vector<QString> &FestiveSettingsSections() {
	static const auto result = std::vector<QString>{
		u"appearance"_q,
		u"chats"_q,
		u"writing"_q,
		u"status"_q,
		u"chat_list"_q,
		u"notifications"_q,
		u"privacy"_q,
		u"data"_q,
		u"devices"_q,
		u"battery"_q,
		u"advanced"_q,
		u"shortcuts"_q,
		u"about"_q,
	};
	return result;
}

QString FestiveSettingsIconResource(
		MenuIconPack pack,
		const QString &section,
		const std::function<bool(const QString&)> &exists) {
	const auto &sections = FestiveSettingsSections();
	return (pack == MenuIconPack::Standard || std::find(begin(sections), end(sections), section) == end(sections))
		? QString()
		: BundledIcon(pack, u"settings_"_q + section, exists);
}

SeasonalPrefs ReadSeasonalPrefs(const QSettings &settings) {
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
	// Newer than the menu's: until it is chosen, it follows that one.
	result.festiveSettingsIcons = settings.value(kFestiveSettingsIcons, result.festiveMenuIcons).toBool();
	result.chatListEffects = settings.value(kChatListEffects, false).toBool();
	result.chatEffects = settings.value(kChatEffects, false).toBool();
	result.effectsWithThemes = settings.value(kEffectsWithThemes, false).toBool();
	result.seasonalThemes = settings.value(kChristmasTheme, true).toBool();
	const auto birthday = settings.value(kBirthday).toString();
	if (!birthday.isEmpty()) {
		result.birthday = QDate::fromString(QString::number(kBirthdayYear) + u'-' + birthday, u"yyyy-MM-dd"_q);
	}
	for (const auto season : AllSeasons()) {
		const auto key = QString::fromLatin1(kStylePrefix) + SeasonKey(season);
		if (const auto style = EffectStyleFromKey(settings.value(key).toString())) {
			result.styles[season] = *style;
		}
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
	settings.setValue(kFestiveSettingsIcons, prefs.festiveSettingsIcons);
	settings.setValue(kChatListEffects, prefs.chatListEffects);
	settings.setValue(kChatEffects, prefs.chatEffects);
	settings.setValue(kEffectsWithThemes, prefs.effectsWithThemes);
	settings.setValue(kChristmasTheme, prefs.seasonalThemes);
	settings.setValue(kBirthday, prefs.birthday.isValid() ? prefs.birthday.toString(u"MM-dd"_q) : QString());
	for (const auto season : AllSeasons()) {
		const auto key = QString::fromLatin1(kStylePrefix) + SeasonKey(season);
		if (const auto i = prefs.styles.find(season); i != end(prefs.styles)) {
			settings.setValue(key, EffectStyleKey(i->second));
		} else {
			settings.remove(key);
		}
	}
}

std::optional<std::pair<Season, qint64>> ReadLastCelebration(const QSettings &settings) {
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
	return ReadSeasonalPrefs(AppSettings().forReading());
}

bool FestiveEnabled() {
	const auto prefs = CurrentSeasonalPrefs();
	return (prefs.mode != SeasonalMode::Disabled) && prefs.seasonalThemes;
}

void SetSeasonalPrefs(const SeasonalPrefs &prefs) {
	{
		auto settings = AppSettings();
		WriteSeasonalPrefs(settings.forWriting(), prefs);
	}
	ChangesStream().fire({});
}

Season CurrentSeason() {
	return ResolveSeason(CurrentSeasonalPrefs(), QDate::currentDate());
}

bool TakeAutomaticCelebration(Season season) {
	auto settings = AppSettings();
	const auto now = QDateTime::currentSecsSinceEpoch();
	const auto last = ReadLastCelebration(settings.forReading());
	if (!ShouldCelebrate(season, now, last ? last->first : Season::None, last ? last->second : 0)) {
		return false;
	}
	WriteLastCelebration(settings.forWriting(), season, now);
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
