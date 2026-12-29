#include "window/theme.h"
#include "window/seasonal.h"
#include "window/settings_box.h"
#include "core/application.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"
#include "styles/style_whatagram.h"
#include "ui/box_button.h"
#include "ui/box_chrome.h"
#include "ui/effects/animations.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"

#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

#include <cmath>
#include <tuple>
#include <vector>

namespace Window {
namespace {
bool gModernLook = false;
} // namespace
bool ModernLook() {
	return gModernLook;
}
} // namespace Window

using namespace Window;

class ThemeTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void roundTripsAllThemesAndEmitsPaletteChanged();
	void enforcesWcagContrastAcrossAllThemes();
	void forwardedHeaderColorsAreReadableAndMuted();
	void settingsSearchStandsOutInEveryTheme();
	void enforcesSemanticDialogServiceAndComposerContrast();
	void keepsMessageMenuLegibleAcrossAllThemes();
	void resolvesModernAliasesAfterOverlay();
	void verifiesForestWdsAlignmentAndAlphaContracts();
	void preservesOceanThemeInvariance();
	void verifiesMediaViewContrastAcrossAllThemes();
	void hoverResetCancelsAnimation();
	void festiveThemesBringTheirIconPack();
	void firstRunDefaultsRespectSystemSchemeAndPreserveExistingSettings();
	void chosenBaseAndSeasonalSeparationOnDec10AndNewYearExpiry();
	void communityTagsAndButtonsAreReadableInEveryTheme();
	void dialogButtonsStandOutInEveryTheme();
};

void ThemeTests::roundTripsAllThemesAndEmitsPaletteChanged() {
	auto changedCount = 0;
	rpl::lifetime life;
	style::PaletteChanged() | rpl::on_next([&] {
		++changedCount;
	}, life);

	const auto kinds = {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
	};
	for (const auto kind : kinds) {
		Theme::SetCurrent(kind);
		QCOMPARE(Theme::Current(), kind);
		const auto expectedNight = (kind != Theme::Kind::Day && kind != Theme::Kind::WhatsAppLight);
		QCOMPARE(Theme::NightMode(), expectedNight);
	}
	QVERIFY(changedCount >= 4);

	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
	Theme::SetNightMode(false);
	QCOMPARE(Theme::Current(), Theme::Kind::WhatsAppLight);
	Theme::SetNightMode(true);
	QCOMPARE(Theme::Current(), Theme::Kind::WhatsAppDark);
}

void ThemeTests::enforcesWcagContrastAcrossAllThemes() {
	gModernLook = false;
	for (const auto kind : {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
	}) {
		Theme::SetCurrent(kind);
		QVERIFY2(Theme::ContrastRatio(st::windowFg->c, st::windowBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::windowBoldFg->c, st::windowBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::boxTextFg->c, st::boxBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::historyTextInFg->c, st::msgInBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::historyTextOutFg->c, st::msgOutBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		const auto btnMin = (kind == Theme::Kind::WhatsAppDark || kind == Theme::Kind::WhatsAppLight || kind == Theme::Kind::OceanDusk)
			? 4.5
			: 2.5;
		QVERIFY2(Theme::ContrastRatio(st::activeButtonFg->c, st::activeButtonBg->c) >= btnMin, qPrintable(QString::number(int(kind))));
	}
}

void ThemeTests::forwardedHeaderColorsAreReadableAndMuted() {
	const auto opaque = [](QColor fg, QColor bg) {
		const auto a = fg.alphaF();
		return QColor::fromRgbF(
			fg.redF() * a + bg.redF() * (1.0 - a),
			fg.greenF() * a + bg.greenF() * (1.0 - a),
			fg.blueF() * a + bg.blueF() * (1.0 - a));
	};
	const auto kinds = {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
		Theme::Kind::Christmas,
		Theme::Kind::Valentine,
		Theme::Kind::Halloween,
		Theme::Kind::NewYear,
	};
	for (const auto modern : { false, true }) {
		gModernLook = modern;
		for (const auto kind : kinds) {
			Theme::SetCurrent(kind);
			const auto tag = QString("kind=%1 modern=%2").arg(int(kind)).arg(modern ? 1 : 0);
			// Every theme has its own, and the current one is applied.
			const auto table = Theme::ForwardedColorsFor(kind);
			QVERIFY2(table.in.isValid() && table.outSelected.isValid(), qPrintable(tag));
			QCOMPARE(Theme::ForwardedFg(false, false), table.in);
			QCOMPARE(Theme::ForwardedFg(true, true), table.outSelected);
			const auto check = [&](bool out, bool selected, QColor bg) {
				const auto bubble = opaque(bg, st::windowBg->c);
				const auto fg = Theme::ForwardedFg(out, selected);
				const auto ratio = Theme::ContrastRatio(opaque(fg, bubble), bubble);
				QVERIFY2(ratio >= 4.5, qPrintable(QString("%1 out=%2 selected=%3 ratio=%4")
					.arg(tag).arg(out).arg(selected).arg(ratio)));
			};
			check(false, false, st::msgInBg->c);
			check(true, false, st::msgOutBg->c);
			check(false, true, st::msgInBgSelected->c);
			check(true, true, st::msgOutBgSelected->c);
			// Metadata, not an accent: its own color, never brighter in
			// saturation than the service (accent) color it replaces.
			QVERIFY2(Theme::ForwardedFg(false, false) != st::msgInServiceFg->c, qPrintable(tag));
			QVERIFY2(
				Theme::ForwardedFg(false, false).hsvSaturationF()
					<= st::msgInServiceFg->c.hsvSaturationF() + 0.01,
				qPrintable(tag));
		}
	}
	gModernLook = false;

	// The approved references.
	QCOMPARE(Theme::ForwardedColorsFor(Theme::Kind::Green).in, QColor(u"#86b69a"_q));
	QCOMPARE(Theme::ForwardedColorsFor(Theme::Kind::Green).out, QColor(u"#a1b8af"_q));
	QCOMPARE(Theme::ForwardedColorsFor(Theme::Kind::WhatsAppLight).in, QColor(u"#527a65"_q));
	QCOMPARE(Theme::ForwardedColorsFor(Theme::Kind::Christmas).in, QColor(u"#c9b67d"_q));
	QCOMPARE(Theme::ForwardedColorsFor(Theme::Kind::Christmas).out, QColor(u"#e0bd92"_q));

	// Switching themes switches the color at once.
	Theme::SetCurrent(Theme::Kind::Green);
	QCOMPARE(Theme::ForwardedFg(false, false), QColor(u"#86b69a"_q));
	Theme::SetCurrent(Theme::Kind::Christmas);
	QCOMPARE(Theme::ForwardedFg(false, false), QColor(u"#c9b67d"_q));

	// A palette without forwarding colors: the accent, muted toward the text.
	const auto derived = Theme::DerivedForwardedColors(
		QColor(u"#21c063"_q),
		QColor(u"#a1b8af"_q),
		QColor(u"#fafafa"_q),
		QColor(u"#fafafa"_q));
	QVERIFY(derived.in.isValid() && derived.out.isValid());
	QVERIFY(derived.in.hsvSaturationF() < QColor(u"#21c063"_q).hsvSaturationF());
	QCOMPARE(derived.inSelected, derived.in);
}

void ThemeTests::settingsSearchStandsOutInEveryTheme() {
	for (const auto modern : { false, true }) {
		gModernLook = modern;
		for (const auto kind : {
			Theme::Kind::Day,
			Theme::Kind::Night,
			Theme::Kind::Green,
			Theme::Kind::WhatsAppDark,
			Theme::Kind::WhatsAppLight,
			Theme::Kind::OceanDusk,
			Theme::Kind::Christmas,
			Theme::Kind::Valentine,
			Theme::Kind::Halloween,
			Theme::Kind::NewYear,
		}) {
			Theme::SetCurrent(kind);
			const auto tag = QString("kind=%1 modern=%2").arg(int(kind)).arg(modern ? 1 : 0);
			const auto &search = Theme::SettingsSearch();
			const auto panel = st::boxBg->c;
			// Its own surface, seen against the panel (Forest Night's was
			// the panel's own color) but not glaring.
			const auto lift = Theme::ContrastRatio(search.bg, panel);
			QVERIFY2(lift >= 1.1 && lift <= 1.6, qPrintable(tag + u" lift="_q + QString::number(lift)));
			QVERIFY2(search.bgOver != search.bg, qPrintable(tag));
			QVERIFY2(
				Theme::ContrastRatio(search.borderActive, panel)
					> Theme::ContrastRatio(search.border, panel),
				qPrintable(tag));
			// What is typed in it stays readable in every state.
			for (const auto &bg : { search.bg, search.bgOver, search.bgActive }) {
				QVERIFY2(Theme::ContrastRatio(st::boxTextFg->c, bg) >= 4.5, qPrintable(tag));
			}
			// Resolved when the theme changes: the same as derived now.
			const auto derived = Theme::DeriveSettingsSearchColors(
				panel,
				st::boxTextFg->c,
				st::windowActiveTextFg->c);
			QCOMPARE(search.bg, derived.bg);
			QCOMPARE(search.borderActive, derived.borderActive);
		}
	}
	gModernLook = false;
	// Not the chat list's search field (it matched the panel in Forest Night).
	Theme::SetCurrent(Theme::Kind::Green);
	QVERIFY(Theme::SettingsSearch().bg != st::filterInputInactiveBg->c);
}

void ThemeTests::enforcesSemanticDialogServiceAndComposerContrast() {
	const auto composite = [](QColor fg, QColor bg) {
		const auto a = fg.alphaF();
		return QColor::fromRgbF(
			fg.redF() * a + bg.redF() * (1.0 - a),
			fg.greenF() * a + bg.greenF() * (1.0 - a),
			fg.blueF() * a + bg.blueF() * (1.0 - a));
	};
	for (const auto modern : { false, true }) {
		gModernLook = modern;
		for (const auto kind : {
			Theme::Kind::Day,
			Theme::Kind::Night,
			Theme::Kind::Green,
			Theme::Kind::WhatsAppDark,
			Theme::Kind::WhatsAppLight,
			Theme::Kind::OceanDusk,
		}) {
			Theme::SetCurrent(kind);
			const auto tag = QString("kind=%1 modern=%2").arg(int(kind)).arg(modern ? 1 : 0);
			const auto check = [&](const char *name, QColor fg, QColor bg, double minRatio) {
				const auto opaqueBg = composite(bg, st::windowBg->c);
				const auto opaqueFg = composite(fg, opaqueBg);
				const auto ratio = Theme::ContrastRatio(opaqueFg, opaqueBg);
				QVERIFY2(ratio >= minRatio, qPrintable(QString("%1 (%2) ratio=%3 < %4")
					.arg(name, tag).arg(ratio, 0, 'f', 2).arg(minRatio)));
			};
			const auto activeMin = (kind == Theme::Kind::Day) ? 2.8 : 4.5;
			const auto subMin = (kind == Theme::Kind::Day) ? 2.7 : 3.0;
			const auto unreadMin = (kind == Theme::Kind::Day) ? 2.6 : 3.0;
			const auto serviceMin = (kind == Theme::Kind::Day) ? 1.9 : 3.5;

			// Conversation list: normal, hovered, active/selected, unread badges, and receipts.
			check("dialogsName", st::dialogsNameFg->c, st::dialogsBg->c, 4.5);
			check("dialogsNameOver", st::dialogsNameFgOver->c, st::dialogsBgOver->c, 4.5);
			check("dialogsNameActive", st::dialogsNameFgActive->c, st::dialogsBgActive->c, activeMin);
			check("dialogsText", st::dialogsTextFg->c, st::dialogsBg->c, subMin);
			check("dialogsTextOver", st::dialogsTextFgOver->c, st::dialogsBgOver->c, subMin);
			check("dialogsTextActive", st::dialogsTextFgActive->c, st::dialogsBgActive->c, activeMin);
			check("dialogsDate", st::dialogsDateFg->c, st::dialogsBg->c, subMin);
			check("dialogsDateOver", st::dialogsDateFgOver->c, st::dialogsBgOver->c, subMin);
			check("dialogsDateActive", st::dialogsDateFgActive->c, st::dialogsBgActive->c, activeMin);
			check("dialogsSentIconActive", st::dialogsSentIconFgActive->c, st::dialogsBgActive->c, activeMin);
			check("dialogsUnread", st::dialogsUnreadFg->c, st::dialogsUnreadBg->c, unreadMin);
			check("dialogsUnreadActive", st::dialogsUnreadFgActive->c, st::dialogsUnreadBgActive->c, unreadMin);

			// Date separators & service messages.
			check("msgService", st::msgServiceFg->c, st::msgServiceBg->c, serviceMin);

			// Subtext, composer placeholders, and disabled controls.
			check("windowSubText", st::windowSubTextFg->c, st::windowBg->c, subMin);
			check("composePlaceholder", st::placeholderFg->c, st::historyComposeButtonBg->c, 2.5);
			check("menuDisabled", st::menuFgDisabled->c, st::menuBg->c, 1.4);

			// Status composer controls.
			check("statusReplyText", st::mediaviewControlFg->c, st::mediaviewMenuBg->c, 4.5);
			check("statusReplyPlaceholder", st::mediaviewPlaybackProgressFg->c, st::mediaviewMenuBg->c, 3.0);
		}
		// Ocean Dusk must retain its blue-toned identity even when ModernLook is enabled.
		Theme::SetCurrent(Theme::Kind::OceanDusk);
		QVERIFY(st::dialogsBgActive->c.blue() > st::dialogsBgActive->c.red());
		QVERIFY(st::windowBg->c.blue() > st::windowBg->c.red());
	}
	gModernLook = false;
	Theme::RefreshAppearance();
}

void ThemeTests::resolvesModernAliasesAfterOverlay() {
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
	gModernLook = true;
	Theme::RefreshAppearance();
	QCOMPARE(st::windowBg->c, QColor(0x18, 0x18, 0x18));
	QCOMPARE(st::boxBg->c, QColor(0x20, 0x20, 0x20));
	// Modern look enhances surfaces without erasing Forest's outgoing bubble identity.
	QCOMPARE(st::msgOutBg->c, QColor(0x00, 0x5c, 0x4b));
	Theme::SetCurrent(Theme::Kind::WhatsAppLight);
	QCOMPARE(st::msgOutBg->c, QColor(0xd9, 0xfd, 0xd3));
	gModernLook = false;
	Theme::RefreshAppearance();
}

void ThemeTests::verifiesForestWdsAlignmentAndAlphaContracts() {
	gModernLook = false;

	// Forest Day = WhatsApp Web light palette.
	Theme::SetCurrent(Theme::Kind::WhatsAppLight);
	QVERIFY(Theme::IsForest());
	QCOMPARE(st::windowBg->c, QColor(0xff, 0xff, 0xff));
	QCOMPARE(st::windowFg->c, QColor(0x0a, 0x0a, 0x0a));
	QCOMPARE(st::msgInBg->c, QColor(0xff, 0xff, 0xff));
	QCOMPARE(st::msgOutBg->c, QColor(0xd9, 0xfd, 0xd3));
	QCOMPARE(st::historyComposeAreaBg->c, QColor(0xf7, 0xf5, 0xf3));
	QCOMPARE(st::historyComposeButtonBg->c, QColor(0xff, 0xff, 0xff));
	QCOMPARE(st::historyOutIconFgSelected->c, QColor(0x00, 0x7b, 0xfc));
	QCOMPARE(st::dialogsBgActive->c, QColor(0xf6, 0xf5, 0xf4));
	QCOMPARE(st::msgOutDateFg->c, QColor(0x57, 0x65, 0x54));
	QCOMPARE(st::layerBg->c, QColor(0x00, 0x00, 0x00, 0x52));
	QCOMPARE(st::menuSeparatorFg->c, QColor(0x00, 0x00, 0x00, 0x1a));
	QCOMPARE(Theme::ChatBackground(), std::optional<QColor>(QColor(0xf5, 0xf1, 0xeb)));

	// Forest Night = WhatsApp Web dark palette.
	Theme::SetCurrent(Theme::Kind::Green);
	QVERIFY(Theme::IsForest());
	QCOMPARE(st::windowBg->c, QColor(0x16, 0x17, 0x17));
	QCOMPARE(st::windowFg->c, QColor(0xfa, 0xfa, 0xfa));
	QCOMPARE(st::boxBg->c, QColor(0x1d, 0x1f, 0x1f));
	QCOMPARE(st::msgInBg->c, QColor(0x24, 0x26, 0x26));
	QCOMPARE(st::msgOutBg->c, QColor(0x14, 0x4d, 0x37));
	QCOMPARE(st::historyComposeAreaBg->c, QColor(0x16, 0x17, 0x17));
	QCOMPARE(st::historyComposeButtonBg->c, QColor(0x24, 0x26, 0x26));
	QCOMPARE(st::historyOutIconFgSelected->c, QColor(0x53, 0xbd, 0xeb));
	QCOMPARE(st::dialogsBgActive->c, QColor(0x2d, 0x2e, 0x2e));
	QCOMPARE(st::msgOutDateFg->c, QColor(0xa1, 0xb8, 0xaf));
	QCOMPARE(st::layerBg->c, QColor(0x00, 0x00, 0x00, 0x52));
	QCOMPARE(st::menuSeparatorFg->c, QColor(0xff, 0xff, 0xff, 0x1a));
	QCOMPARE(st::titleButtonBg->c, st::titleBg->c);
	QCOMPARE(st::titleButtonBgActive->c, st::titleBgActive->c);
	QCOMPARE(st::titleButtonCloseBg->c, st::titleBg->c);
	QCOMPARE(st::titleButtonCloseBgActive->c, st::titleBgActive->c);
	QCOMPARE(Theme::ChatBackground(), std::optional<QColor>(QColor(0x16, 0x17, 0x17)));

	// Forest Dusk = Whatagram-exclusive dark green variation.
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
	QVERIFY(Theme::IsForest());
	QCOMPARE(st::windowBg->c, QColor(0x11, 0x1b, 0x21));
	QCOMPARE(st::msgOutBg->c, QColor(0x00, 0x5c, 0x4b));
	QCOMPARE(st::historyComposeAreaBg->c, QColor(0x11, 0x1b, 0x21));
	QCOMPARE(st::historyComposeButtonBg->c, QColor(0x1e, 0x2b, 0x32));
	QCOMPARE(st::historyOutIconFgSelected->c, QColor(0x53, 0xbd, 0xeb));
	QCOMPARE(Theme::ChatBackground(), std::optional<QColor>(QColor(0x0e, 0x18, 0x15)));
}

void ThemeTests::keepsMessageMenuLegibleAcrossAllThemes() {
	for (const auto kind : {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
		Theme::Kind::Christmas,
		Theme::Kind::Valentine,
		Theme::Kind::Halloween,
		Theme::Kind::NewYear,
	}) {
		Theme::SetCurrent(kind);
		const auto tag = QString::number(int(kind));
		const auto &menu = st::menuWithIcons;
		QVERIFY2(Theme::ContrastRatio(menu.itemFg->c, menu.itemBg->c) >= 4.5, qPrintable(tag));
		QVERIFY2(Theme::ContrastRatio(menu.itemFgOver->c, menu.itemBgOver->c) >= 4.5, qPrintable(tag));
		const auto &attention = st::menuWithIconsAttention;
		QVERIFY2(Theme::ContrastRatio(attention.itemFg->c, menu.itemBg->c) >= 2.5, qPrintable(tag));
		QVERIFY2(Theme::ContrastRatio(attention.itemFgOver->c, menu.itemBgOver->c) >= 2.5, qPrintable(tag));
	}
}

void ThemeTests::preservesOceanThemeInvariance() {
	gModernLook = false;
	for (const auto kind : { Theme::Kind::Day, Theme::Kind::OceanDusk, Theme::Kind::Night }) {
		Theme::SetCurrent(kind);
		QVERIFY(!Theme::IsForest());
		QVERIFY(!Theme::ChatBackground().has_value());
	}
	Theme::SetCurrent(Theme::Kind::OceanDusk);
	QCOMPARE(st::windowBg->c, QColor(0x1a, 0x26, 0x34));
	QCOMPARE(st::windowBgActive->c, QColor(0x5e, 0xb5, 0xf7));
	QCOMPARE(st::msgOutBg->c, QColor(0x2b, 0x54, 0x7e));
}

void ThemeTests::verifiesMediaViewContrastAcrossAllThemes() {
	for (const auto kind : {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
	}) {
		Theme::SetCurrent(kind);
		const auto opaqueBg = QColor(
			st::mediaviewBg->c.red(),
			st::mediaviewBg->c.green(),
			st::mediaviewBg->c.blue());
		QVERIFY2(Theme::ContrastRatio(st::mediaviewControlFg->c, opaqueBg) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::mediaviewCaptionFg->c, opaqueBg) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::mediaviewMenuFg->c, st::mediaviewMenuBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::mediaviewTextLinkFg->c, opaqueBg) >= 4.5, qPrintable(QString::number(int(kind))));
	}
}

void ThemeTests::hoverResetCancelsAnimation() {
	auto hover = Ui::Whatagram::HoverAnimator<int>();
	auto repaints = 0;
	const auto repaint = [&] { ++repaints; };
	for (auto i = 0; i != 4; ++i) {
		hover.setOver(3, repaint);
		hover.reset();
		const auto before = repaints;
		QTest::qWait(150);
		QCOMPARE(repaints, before);
		QVERIFY(!hover.current().has_value());
		QCOMPARE(hover.value(3), 0.);
	}
	hover.setOver(4, repaint);
	QTest::qWait(150);
	QCOMPARE(hover.value(4), 1.);
	hover.clear(repaint);
	QTest::qWait(150);
	QCOMPARE(hover.value(4), 0.);
}

int main(int argc, char **argv) {
	Core::BaseIntegration baseIntegration(argc, argv);
	base::Integration::Set(&baseIntegration);
	Core::Application application(argc, argv);
	QStandardPaths::setTestModeEnabled(true);
	Ui::MainQueueProcessor processor;
	Core::UiIntegration uiIntegration;
	Ui::Integration::Set(&uiIntegration);
	style::internal::StartFonts();
	style::StartManager(style::kScaleDefault);
	Ui::Animations::Manager animations;
	ThemeTests tests;
	const auto result = QTest::qExec(&tests, argc, argv);
	style::StopManager();
	return result;
}
void ThemeTests::festiveThemesBringTheirIconPack() {
	// The six regular themes have no pack of their own; each festive one
	// has its season's.
	const auto expected = std::vector<std::tuple<Theme::Kind, Season, MenuIconPack>>{
		{ Theme::Kind::WhatsAppLight, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::WhatsAppDark, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::Green, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::Day, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::OceanDusk, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::Night, Season::None, MenuIconPack::Standard },
		{ Theme::Kind::Christmas, Season::Christmas, MenuIconPack::Christmas },
		{ Theme::Kind::NewYear, Season::NewYear, MenuIconPack::NewYear },
		{ Theme::Kind::Valentine, Season::Valentine, MenuIconPack::Valentine },
		{ Theme::Kind::Halloween, Season::Halloween, MenuIconPack::Halloween },
	};
	auto prefs = SeasonalPrefs();
	prefs.festiveMenuIcons = true;
	prefs.seasonalThemes = false;
	const auto plain = QDate(2027, 6, 1);
	for (const auto &[kind, season, pack] : expected) {
		QCOMPARE(Theme::FestiveSeason(kind), season);
		QCOMPARE(Theme::IsFestive(kind), season != Season::None);
		QCOMPARE(ResolveMenuIconPack(prefs, plain, Theme::FestiveSeason(kind)), pack);
		// Every regular palette with every pack (Custom picks the pack).
		if (season == Season::None) {
			for (const auto custom : { Season::Christmas, Season::NewYear, Season::Valentine, Season::Halloween }) {
				auto chosen = prefs;
				chosen.mode = SeasonalMode::Custom;
				chosen.custom = custom;
				QCOMPARE(ResolveMenuIconPack(chosen, plain, Theme::FestiveSeason(kind)), MenuIconPackForSeason(custom));
			}
		}
	}
	// The pack follows the theme in use at runtime.
	SetSeasonalPrefs(prefs);
	Theme::SetCurrent(Theme::Kind::Halloween);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPack::Halloween);
	Theme::SetCurrent(Theme::Kind::OceanDusk);
	QCOMPARE(Theme::CurrentMenuIconPack(), MenuIconPackForSeason(ResolveSeason(prefs, QDate::currentDate())));
	SetSeasonalPrefs(SeasonalPrefs());
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
}

void ThemeTests::firstRunDefaultsRespectSystemSchemeAndPreserveExistingSettings() {
	QTemporaryDir dir;
	QVERIFY(dir.isValid());

	// 1. Fresh light -> Forest Day + Disabled
	{
		const auto path = dir.filePath(u"light.ini"_q);
		QSettings s(path, QSettings::IniFormat);
		Theme::ApplyFirstRunDefaults(s, false);
		QCOMPARE(s.value(u"ui/theme"_q).toInt(), int(Theme::Kind::WhatsAppLight));
		QCOMPARE(s.value(u"seasonal/mode"_q).toInt(), int(SeasonalMode::Disabled));
		QCOMPARE(s.value(u"app/first_run_defaults"_q).toBool(), true);
	}

	// 2. Fresh dark -> Forest Night (Kind::Green) + dark_theme + whatsapp_theme_offered + Disabled
	{
		const auto path = dir.filePath(u"dark.ini"_q);
		QSettings s(path, QSettings::IniFormat);
		Theme::ApplyFirstRunDefaults(s, true);
		QCOMPARE(s.value(u"ui/theme"_q).toInt(), int(Theme::Kind::Green));
		QCOMPARE(s.value(u"ui/dark_theme"_q).toInt(), int(Theme::Kind::Green));
		QCOMPARE(s.value(u"ui/whatsapp_theme_offered"_q).toBool(), true);
		QCOMPARE(s.value(u"seasonal/mode"_q).toInt(), int(SeasonalMode::Disabled));
		QCOMPARE(s.value(u"app/first_run_defaults"_q).toBool(), true);
	}

	// 3. Fresh unknown -> Forest Day + Disabled
	{
		const auto path = dir.filePath(u"unknown.ini"_q);
		QSettings s(path, QSettings::IniFormat);
		Theme::ApplyFirstRunDefaults(s, std::nullopt);
		QCOMPARE(s.value(u"ui/theme"_q).toInt(), int(Theme::Kind::WhatsAppLight));
		QCOMPARE(s.value(u"seasonal/mode"_q).toInt(), int(SeasonalMode::Disabled));
		QCOMPARE(s.value(u"app/first_run_defaults"_q).toBool(), true);
	}

	// 4. Existing user with ui/theme and no seasonal keys -> stays Automatic, marker only
	{
		const auto path = dir.filePath(u"existing_auto.ini"_q);
		QSettings s(path, QSettings::IniFormat);
		s.setValue(u"ui/theme"_q, int(Theme::Kind::Day));
		Theme::ApplyFirstRunDefaults(s, true);
		QCOMPARE(s.value(u"ui/theme"_q).toInt(), int(Theme::Kind::Day));
		QVERIFY(!s.contains(u"seasonal/mode"_q));
		QCOMPARE(ReadSeasonalPrefs(s).mode, SeasonalMode::Automatic);
		QCOMPARE(s.value(u"app/first_run_defaults"_q).toBool(), true);
	}

	// 5. Existing user with seasonal/mode = Disabled -> preserved, marker only
	{
		const auto path = dir.filePath(u"existing_disabled.ini"_q);
		QSettings s(path, QSettings::IniFormat);
		s.setValue(u"seasonal/mode"_q, int(SeasonalMode::Disabled));
		Theme::ApplyFirstRunDefaults(s, true);
		QVERIFY(!s.contains(u"ui/theme"_q));
		QCOMPARE(s.value(u"seasonal/mode"_q).toInt(), int(SeasonalMode::Disabled));
		QCOMPARE(s.value(u"app/first_run_defaults"_q).toBool(), true);
	}
}

void ThemeTests::chosenBaseAndSeasonalSeparationOnDec10AndNewYearExpiry() {
	QTemporaryDir dir;
	QVERIFY(dir.isValid());
	const auto prevDataDir = qEnvironmentVariable("WHATAGRAM_DATA_DIR");
	qputenv("WHATAGRAM_DATA_DIR", dir.path().toUtf8());

	const auto dec10 = QDate(2026, 12, 10);
	const auto dec31 = QDate(2026, 12, 31);
	const auto jan2 = QDate(2027, 1, 2);

	// Fresh install on 10 Dec -> base theme shown, not Christmas.
	const auto expectedFresh = Theme::SystemPrefersDark().value_or(false)
		? Theme::Kind::Green
		: Theme::Kind::WhatsAppLight;
	Theme::ApplyFirstRunDefaults();
	Theme::ApplySaved();
	QCOMPARE(Theme::ChosenBase(), expectedFresh);
	QVERIFY(!FestiveEnabled());
	QCOMPARE(Theme::EffectiveForDate(dec10), expectedFresh);

	// Enable festive -> Christmas on 10 Dec, base preserved.
	{
		auto prefs = CurrentSeasonalPrefs();
		prefs.mode = SeasonalMode::Automatic;
		prefs.seasonalThemes = true;
		SetSeasonalPrefs(prefs);
	}
	QVERIFY(FestiveEnabled());
	QCOMPARE(Theme::EffectiveForDate(dec10), Theme::Kind::Christmas);
	QCOMPARE(Theme::ChosenBase(), expectedFresh);

	// Disable festive -> back to chosen base.
	{
		auto prefs = CurrentSeasonalPrefs();
		prefs.mode = SeasonalMode::Disabled;
		prefs.seasonalThemes = false;
		SetSeasonalPrefs(prefs);
	}
	QVERIFY(!FestiveEnabled());
	QCOMPARE(Theme::EffectiveForDate(dec10), expectedFresh);

	// Pick Ocean Day during an active season -> D3 pauses seasonalThemes while keeping mode/icons.
	{
		auto prefs = CurrentSeasonalPrefs();
		prefs.mode = SeasonalMode::Custom;
		prefs.custom = Season::Christmas;
		prefs.icons = true;
		prefs.seasonalThemes = true;
		SetSeasonalPrefs(prefs);
	}
	QVERIFY(FestiveEnabled());
	Theme::SetCurrent(Theme::Kind::Day);
	QCOMPARE(Theme::Current(), Theme::Kind::Day);
	QCOMPARE(Theme::ChosenBase(), Theme::Kind::Day);
	QVERIFY(!FestiveEnabled());
	QVERIFY(!CurrentSeasonalPrefs().seasonalThemes);
	QCOMPARE(CurrentSeasonalPrefs().mode, SeasonalMode::Custom);
	QVERIFY(CurrentSeasonalPrefs().icons);

	// Season expiry: 31 Dec -> New Year, 2 Jan -> restores chosen base.
	Theme::SetCurrent(Theme::Kind::WhatsAppDark);
	{
		auto prefs = CurrentSeasonalPrefs();
		prefs.mode = SeasonalMode::Automatic;
		prefs.seasonalThemes = true;
		SetSeasonalPrefs(prefs);
	}
	QCOMPARE(Theme::EffectiveForDate(dec31), Theme::Kind::NewYear);
	QCOMPARE(Theme::EffectiveForDate(jan2), Theme::Kind::WhatsAppDark);

	// Hand-picked festive Kind maps ChosenBase() to Forest Dusk (WhatsAppDark).
	Theme::SetCurrent(Theme::Kind::Christmas);
	QCOMPARE(Theme::ChosenBase(), Theme::Kind::WhatsAppDark);

	if (prevDataDir.isEmpty()) {
		qunsetenv("WHATAGRAM_DATA_DIR");
	} else {
		qputenv("WHATAGRAM_DATA_DIR", prevDataDir.toUtf8());
	}
}

namespace {

// WCAG 2.x relative luminance and contrast, computed here so the test
// doesn't lean on the code it checks.
double Luminance(QColor color) {
	const auto channel = [](double c) {
		return (c <= 0.03928) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
	};
	return 0.2126 * channel(color.redF())
		+ 0.7152 * channel(color.greenF())
		+ 0.0722 * channel(color.blueF());
}

double Contrast(QColor a, QColor b) {
	const auto la = Luminance(a);
	const auto lb = Luminance(b);
	return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

// The tag colour at 15% over the row, as the chat list paints it.
QColor Over(QColor top, double alpha, QColor bottom) {
	return QColor::fromRgbF(
		float(bottom.redF() + (top.redF() - bottom.redF()) * alpha),
		float(bottom.greenF() + (top.greenF() - bottom.greenF()) * alpha),
		float(bottom.blueF() + (top.blueF() - bottom.blueF()) * alpha));
}

} // namespace

void ThemeTests::communityTagsAndButtonsAreReadableInEveryTheme() {
	// ZF15: every new token resolves in every theme, and the community tag
	// (text in the tag colour on a 15% fill of it) reads at 3:1 or better.
	gModernLook = false;
	for (const auto kind : {
		Theme::Kind::Day,
		Theme::Kind::Night,
		Theme::Kind::Green,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::WhatsAppLight,
		Theme::Kind::OceanDusk,
		Theme::Kind::Christmas,
		Theme::Kind::Valentine,
		Theme::Kind::Halloween,
		Theme::Kind::NewYear,
	}) {
		Theme::SetCurrent(kind);
		const auto name = qPrintable(QString::number(int(kind)));
		const auto tag = st::dialogsCommunityTagFg->c;
		QVERIFY2(tag.isValid() && tag.alpha() == 255, name);
		for (const auto &icon : {
				&st::dialogsForumIcon, &st::dialogsChannelIcon, &st::communityCreateIcon,
				&st::communityTopicArrow, &st::communityMenuIcon, &st::communityRemoveIcon }) {
			QVERIFY2(!icon->empty() && icon->width() > 0, name);
		}
		const auto fill = Over(tag, .15, st::dialogsBg->c);
		QVERIFY2(Contrast(tag, fill) >= 3., qPrintable(u"tag %1: %2"_q.arg(int(kind)).arg(Contrast(tag, fill))));
		// The selected row outlines it in the name colour, on the row itself:
		// exactly the name's contrast, which must stay a readable 2:1+.
		QVERIFY2(Contrast(st::dialogsNameFgActive->c, st::dialogsBgActive->c) >= 2., name);
		// The Join button and the section bar.
		QVERIFY2(Contrast(st::activeButtonFg->c, st::activeButtonBg->c) >= 2.5, name);
		QVERIFY2(Contrast(st::windowFg->c, st::searchedBarBg->c) >= 4.5, qPrintable(u"bar %1: %2"_q.arg(int(kind)).arg(Contrast(st::windowFg->c, st::searchedBarBg->c))));
	}
}

void ThemeTests::dialogButtonsStandOutInEveryTheme() {
	// Cancel used to be bare text on the box: its shape must show in every
	// theme, the main button more, and the words read on all of them.
	using Ui::Whatagram::BoxButton;
	const auto quiet = &Ui::Whatagram::BoxButtonStyle(BoxButton::Quiet);
	const auto quietDanger = &Ui::Whatagram::BoxButtonStyle(BoxButton::QuietDanger);
	const auto main = &Ui::Whatagram::BoxButtonStyle(BoxButton::Main);
	const auto danger = &Ui::Whatagram::BoxButtonStyle(BoxButton::Danger);
	for (const auto modern : { false, true }) {
		gModernLook = modern;
		for (const auto kind : {
			Theme::Kind::Day,
			Theme::Kind::Night,
			Theme::Kind::Green,
			Theme::Kind::WhatsAppDark,
			Theme::Kind::WhatsAppLight,
			Theme::Kind::OceanDusk,
			Theme::Kind::Christmas,
			Theme::Kind::Valentine,
			Theme::Kind::Halloween,
			Theme::Kind::NewYear,
		}) {
			Theme::SetCurrent(kind);
			const auto box = st::boxBg->c;
			const auto check = [&](const char *what, QColor a, QColor b, double least) {
				const auto ratio = Contrast(a, b);
				QVERIFY2(ratio >= least, qPrintable(u"theme %1 modern %2, %3: %4"_q
					.arg(int(kind)).arg(modern).arg(QString::fromLatin1(what)).arg(ratio)));
			};
			check("Cancel on the box", quiet->textBg->c, box, 1.2);
			check("Cancel under the mouse", quiet->textBgOver->c, quiet->textBg->c, 1.08);
			check("Cancel's word", quiet->textFg->c, quiet->textBgOver->c, 7.);
			check("quiet Delete's word", quietDanger->textFg->c, quietDanger->textBgOver->c, 4.5);
			check("main on the box", main->textBg->c, box, 2.5);
			check("main's word", main->textFg->c, main->textBg->c, 2.5);
			check("Delete on the box", danger->textBg->c, box, 2.2);
			check("Delete's word", danger->textFg->c, danger->textBg->c, 4.5);
		}
	}
	gModernLook = false;
}

#include "theme_tests.moc"
