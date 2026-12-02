#include "window/theme.h"
#include "window/settings_box.h"
#include "core/application.h"
#include "styles/palette.h"
#include "ui/effects/animations.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"

#include <QtCore/QStandardPaths>
#include <QtTest/QtTest>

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
	void resolvesModernAliasesAfterOverlay();
	void verifiesForestWdsAlignmentAndAlphaContracts();
	void preservesOceanThemeInvariance();
	void verifiesMediaViewContrastAcrossAllThemes();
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
#include "theme_tests.moc"
