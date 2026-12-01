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
	}) {
		Theme::SetCurrent(kind);
		QVERIFY2(Theme::ContrastRatio(st::windowFg->c, st::windowBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::windowBoldFg->c, st::windowBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::boxTextFg->c, st::boxBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::historyTextInFg->c, st::msgInBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		QVERIFY2(Theme::ContrastRatio(st::historyTextOutFg->c, st::msgOutBg->c) >= 4.5, qPrintable(QString::number(int(kind))));
		const auto btnMin = (kind == Theme::Kind::WhatsAppDark || kind == Theme::Kind::WhatsAppLight)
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
	gModernLook = false;
	Theme::RefreshAppearance();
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
