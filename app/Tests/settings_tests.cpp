// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"
#include "dialogs/category_editor.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/settings_registry.h"
#include "settings/settings_search.h"
#include "settings/widgets/camera_preview.h"
#include "settings/widgets/microphone_test.h"
#include "settings/widgets/sound_pack_selector.h"
#include "settings/widgets/storage_chart.h"
#include "settings/widgets/theme_preview.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/effects/animations.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"
#include "window/background.h"
#include "window/seasonal.h"
#include "window/settings_box.h"
#include "window/theme.h"
#include "window/window_placement.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QSet>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtMultimedia/QAudioSource>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QVideoSink>
#include <QtTest/QtTest>

namespace Window {
void SettingsBox::openProfile() {}
void SettingsBox::openShortcuts() {}
SoundPackSelector::SoundPackSelector(QWidget *parent, bool, Fn<void()>) : RpWidget(parent) {}
SoundPackSelector::~SoundPackSelector() = default;
int SoundPackSelector::naturalHeight() const { return 0; }
int SoundPackSelector::resizeGetHeight(int) { return 0; }
void SoundPackSelector::paintEvent(QPaintEvent*) {}
void SoundPackSelector::mouseMoveEvent(QMouseEvent*) {}
void SoundPackSelector::mousePressEvent(QMouseEvent*) {}
void SoundPackSelector::mouseReleaseEvent(QMouseEvent*) {}
void SoundPackSelector::leaveEventHook(QEvent*) {}
void SoundPackSelector::hideEvent(QHideEvent*) {}
void SoundPackSelector::keyPressEvent(QKeyEvent*) {}
void SoundPackSelector::focusInEvent(QFocusEvent*) {}
void SoundPackSelector::focusOutEvent(QFocusEvent*) {}
MicTestWidget::MicTestWidget(QWidget *parent, const QAudioDevice&) : RpWidget(parent) {}
MicTestWidget::~MicTestWidget() = default;
int MicTestWidget::resizeGetHeight(int) { return 0; }
void MicTestWidget::paintEvent(QPaintEvent*) {}
CameraPreviewWidget::CameraPreviewWidget(QWidget *parent, const QCameraDevice&) : RpWidget(parent) {}
CameraPreviewWidget::~CameraPreviewWidget() = default;
int CameraPreviewWidget::resizeGetHeight(int) { return 0; }
void CameraPreviewWidget::paintEvent(QPaintEvent*) {}
void CameraPreviewWidget::mouseReleaseEvent(QMouseEvent*) {}
void CameraPreviewWidget::hideEvent(QHideEvent*) {}
} // namespace Window

namespace Dialogs {
CategoryEditor::CategoryEditor(QWidget *parent, Fn<std::vector<Window::CategoryInfo>()>, QMargins) : RpWidget(parent) {}
int CategoryEditor::resizeGetHeight(int) { return 0; }
void CategoryEditor::paintEvent(QPaintEvent*) {}
void CategoryEditor::mouseMoveEvent(QMouseEvent*) {}
void CategoryEditor::mousePressEvent(QMouseEvent*) {}
void CategoryEditor::mouseReleaseEvent(QMouseEvent*) {}
void CategoryEditor::leaveEventHook(QEvent*) {}
} // namespace Dialogs

namespace Ui {
SeasonalPreview::SeasonalPreview(QWidget *parent) : RpWidget(parent) {}
void SeasonalPreview::paintEvent(QPaintEvent*) {}
void SeasonalPreview::resizeEvent(QResizeEvent*) {}
namespace Whatagram {
void OpenAppFooterLink(FooterLink) {}
void PaintInitialsUserpic(QPainter&, int, int, int, const QString&, const QString&) {}
int AppFooterHeight() { return 0; }
FooterLink AppFooterHitTest(const QRect&, QPoint) { return FooterLink::None; }
void PaintAppFooter(QPainter&, const QRect&, const QColor&, FooterLink, double) {}
} // namespace Whatagram
} // namespace Ui

namespace Window::Background {
bool HasImage() { return false; }
PatternMode EffectivePattern() { return PatternMode::None; }
} // namespace Window::Background

using namespace Window;

class SettingsTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void initTestCase();
	void registryIdsAreUniqueAndNonEmpty();
	void searchRankingPrefersTitlePrefixOverKeywords();
	void preferencesPreserveDefaultsAndRoundTrip();
	void settingsAreReadFromMemoryAndSavedAtOnce();
	void windowPlacementIsKeptBetweenRuns();
	void windowPlacementFitsTheScreensThereAre();
	void settingsPageKeyboardNavigationAndHighlight();
	void rendersWidgetsAcrossAllThemesWithoutCrash();
};

void SettingsTests::initTestCase() {
	QCoreApplication::setOrganizationName(u"WhatagramTests"_q);
	QCoreApplication::setApplicationName(u"WhatagramSettingsTests"_q);
	Theme::SetCurrent(Theme::Kind::Green);
}

void SettingsTests::registryIdsAreUniqueAndNonEmpty() {
	const auto &entries = Settings::AllSearchEntries();
	QVERIFY(entries.size() >= 45);
	auto ids = QSet<QString>();
	for (const auto &entry : entries) {
		QVERIFY(!entry.id.isEmpty());
		QVERIFY(!entry.title.isEmpty());
		QVERIFY(!entry.section.isEmpty());
		QVERIFY2(!ids.contains(entry.id), qPrintable(u"Duplicate id: "_q + entry.id));
		ids.insert(entry.id);
	}
}

void SettingsTests::searchRankingPrefersTitlePrefixOverKeywords() {
	const auto matches = Settings::SearchSettings(u"night"_q);
	QVERIFY(!matches.empty());
	QCOMPARE(matches.front().entry->id, u"appearance.night_mode"_q);

	const auto ghost = Settings::SearchSettings(u"ghost mode"_q);
	QVERIFY(!ghost.empty());
	QCOMPARE(ghost.front().entry->id, u"privacy.ghost"_q);
	QCOMPARE(ghost.front().entry->page, SettingsBox::Page::Activity);
	QCOMPARE(ghost.front().entry->targetId, u"privacy.ghost"_q);

	const auto empty = Settings::SearchSettings(u"zzzz_nonexistent_setting_xyz"_q);
	QVERIFY(empty.empty());
}

void SettingsTests::preferencesPreserveDefaultsAndRoundTrip() {
	QSettings s;
	s.clear();
	QCOMPARE(DesktopNotifications(), true);
	QCOMPARE(NotifyPrivateChats(), true);
	QCOMPARE(GhostMode(), false);
	QCOMPARE(SendWithEnter(), true);
	QCOMPARE(AnimationsEnabled(), true);
	QCOMPARE(AcceptCallsHere(), true);
	QCOMPARE(DownloadPath().isEmpty(), false);

	SettingsInternal::SetBool(u"privacy/ghost"_q, true);
	QCOMPARE(GhostMode(), true);
	SettingsInternal::SetBool(u"privacy/ghost"_q, false);
	QCOMPARE(GhostMode(), false);

	// Kept deletions: 3 (folded to one line) is valid; nonsense clamps.
	// Settings() is QtTest's sandboxed settings.ini, which outlives a run.
	SettingsInternal::Settings().remove(u"chats/keep_deleted"_q);
	SettingsInternal::Settings().remove(u"privacy/keep_deleted_statuses"_q);
	QCOMPARE(KeepDeleted(), 0);
	SettingsInternal::Settings().setValue(u"chats/keep_deleted"_q, 3);
	QCOMPARE(KeepDeleted(), 3);
	SettingsInternal::Settings().setValue(u"chats/keep_deleted"_q, 9);
	QCOMPARE(KeepDeleted(), 3);
	QCOMPARE(KeepDeletedStatuses(), false);
	SettingsInternal::SetBool(u"privacy/keep_deleted_statuses"_q, true);
	QCOMPARE(KeepDeletedStatuses(), true);
	SettingsInternal::Settings().remove(u"chats/keep_deleted"_q);
	SettingsInternal::Settings().remove(u"privacy/keep_deleted_statuses"_q);

	// The app's icon: the standard one unless the kawaii one was chosen.
	SettingsInternal::Settings().remove(u"appearance/app_icon"_q);
	QVERIFY(SelectedAppIcon() == AppIconStyle::Standard);
	SetSelectedAppIcon(AppIconStyle::Kawaii);
	QVERIFY(SelectedAppIcon() == AppIconStyle::Kawaii);
	SetSelectedAppIcon(AppIconStyle::Standard);
	QVERIFY(SelectedAppIcon() == AppIconStyle::Standard);
	SettingsInternal::Settings().remove(u"appearance/app_icon"_q);
}

void SettingsTests::settingsAreReadFromMemoryAndSavedAtOnce() {
	const auto path = Core::DataDir() + u"/settings.ini"_q;
	const auto key = u"test/memory"_q;
	const auto onDisk = [&] {
		auto file = QFile(path);
		return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
	};
	// Saved as soon as the writer is gone, and seen by readers before that.
	{
		auto settings = Core::SettingsFile();
		settings.setValue(key, 41);
		QCOMPARE(settings.value(key).toInt(), 41);
		QCOMPARE(Core::SettingsFile().value(key).toInt(), 41);
	}
	QVERIFY(onDisk().contains("memory=41"));
	// A QSettings elsewhere in the app, and the other way around.
	QSettings(path, QSettings::IniFormat).setValue(key, 42);
	QCOMPARE(Core::SettingsFile().value(key).toInt(), 42);
	Core::SettingsFile().setValue(key, 43);
	QCOMPARE(QSettings(path, QSettings::IniFormat).value(key).toInt(), 43);
	// Another thread.
	auto other = 0;
	const auto thread = std::unique_ptr<QThread>(QThread::create([&] {
		other = Core::SettingsFile().value(key).toInt();
		Core::SettingsFile().setValue(key, 44);
	}));
	thread->start();
	QVERIFY(thread->wait(5000));
	QCOMPARE(other, 43);
	QCOMPARE(Core::SettingsFile().value(key).toInt(), 44);
	// Reading doesn't go to the disk; sync() does.
	const auto saved = onDisk();
	QVERIFY(QFile::remove(path));
	QCOMPARE(Core::SettingsFile().value(key).toInt(), 44);
	Core::SettingsFile().sync();
	QVERIFY(!Core::SettingsFile().contains(key));
	auto file = QFile(path);
	QVERIFY(file.open(QIODevice::WriteOnly));
	file.write(saved);
	file.close();
	Core::SettingsFile().sync();
	QCOMPARE(Core::SettingsFile().value(key).toInt(), 44);
	Core::SettingsFile().remove(key);
	QVERIFY(!Core::SettingsFile().contains(key));
	QVERIFY(!onDisk().contains("memory="));
}

void SettingsTests::windowPlacementIsKeptBetweenRuns() {
	{
		auto settings = Core::SettingsFile();
		settings.remove(u"window/geometry"_q);
		settings.remove(u"window/maximized"_q);
	}
	QVERIFY(!Window::SavedWindowPlacement());
	Window::SaveWindowPlacement({}); // nothing to keep yet
	QVERIFY(!Window::SavedWindowPlacement());
	const auto left = Window::WindowPlacement{ QRect(-1500, 40, 1200, 800), false };
	Window::SaveWindowPlacement(left);
	QVERIFY(Window::SavedWindowPlacement() == left);
	// Maximized, it still knows where to go back to.
	const auto maximized = Window::WindowPlacement{ left.normal, true };
	Window::SaveWindowPlacement(maximized);
	QVERIFY(Window::SavedWindowPlacement() == maximized);
	// As another run reads it.
	Core::SettingsFile().sync();
	const auto file = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	QCOMPARE(file.value(u"window/geometry"_q).toRect(), left.normal);
	QCOMPARE(file.value(u"window/maximized"_q).toBool(), true);
}

void SettingsTests::windowPlacementFitsTheScreensThereAre() {
	const auto minimum = QSize(640, 480);
	const auto main = QRect(0, 0, 1920, 1040); // without the taskbar
	const auto left = QRect(-1920, 0, 1920, 1040);
	const auto fit = [&](QRect wanted, std::vector<QRect> screens) {
		return Window::FitWindowPlacement(wanted, screens, minimum);
	};
	// Where it was, also partly off a screen or across two.
	for (const auto &same : { QRect(100, 80, 1100, 720), QRect(1500, 500, 1100, 720), QRect(-600, 10, 1200, 800), main }) {
		QCOMPARE(fit(same, { main, left }), same);
	}
	// The second screen is gone: the default place, not out of sight.
	QVERIFY(fit(QRect(-1500, 40, 1200, 800), { main }).isEmpty());
	QVERIFY(fit(QRect(100, 80, 1100, 720), {}).isEmpty());
	QVERIFY(fit(QRect(), { main }).isEmpty());
	// Only its bottom shows: the title bar comes back into reach.
	QCOMPARE(fit(QRect(100, -300, 1100, 720), { main }), QRect(100, 0, 1100, 720));
	QCOMPARE(fit(QRect(1880, 100, 1100, 720), { main }), QRect(820, 100, 1100, 720));
	// The screen is smaller now.
	QCOMPARE(fit(QRect(100, 80, 1800, 1000), { QRect(0, 0, 1280, 680) }), QRect(0, 0, 1280, 680));
	// Never smaller than the window can be.
	QCOMPARE(fit(QRect(10, 10, 200, 100), { main }), QRect(QPoint(10, 10), minimum));
}

void SettingsTests::settingsPageKeyboardNavigationAndHighlight() {
	auto page = SettingsPage(nullptr);
	page.addHeader(u"General"_q);
	auto toggled = false;
	page.addToggle(&st::menuIconNightMode, u"Night mode"_q, [&] { return toggled; }, [&](bool on) { toggled = on; });
	page.setLastEntryId(u"appearance.night_mode"_q);
	page.addToggle(&st::menuIconPalette, u"Modern look"_q, [] { return false; }, [](bool) {});
	page.setLastEntryId(u"appearance.modern_look"_q);
	page.resizeToWidth(420);

	QVERIFY(page.entryRectById(u"appearance.night_mode"_q).has_value());
	QVERIFY(!page.entryRectById(u"missing.id"_q).has_value());

	QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
	QVERIFY(page.handleKeyPress(&down));
	QCOMPARE(page.focusedIndex(), 1);

	QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
	QVERIFY(page.handleKeyPress(&enter));
	QCOMPARE(toggled, true);

	page.highlightId(u"appearance.modern_look"_q);
	QCOMPARE(page.focusedIndex(), 2);
}

void SettingsTests::rendersWidgetsAcrossAllThemesWithoutCrash() {
	const auto themes = std::vector<Theme::Kind>{
		Theme::Kind::WhatsAppLight,
		Theme::Kind::WhatsAppDark,
		Theme::Kind::Green,
		Theme::Kind::Day,
		Theme::Kind::OceanDusk,
		Theme::Kind::Night,
		Theme::Kind::Christmas,
		Theme::Kind::NewYear,
		Theme::Kind::Valentine,
		Theme::Kind::Halloween,
	};
	QElapsedTimer timer;
	timer.start();
	for (const auto kind : themes) {
		Theme::SetCurrent(kind);
		auto page = SettingsPage(nullptr);
		page.addHeader(u"Themes"_q);
		auto *themesWidget = new ThemePreviewWidget(
			&page,
			{ Theme::Kind::WhatsAppLight, Theme::Kind::WhatsAppDark, Theme::Kind::Green },
			[](Theme::Kind) {});
		page.addWidgets({ themesWidget }, 0, 0);
		page.addDivider();
		auto *chart = new StorageChartWidget(&page);
		chart->setSlices({
			{ 0, u"Photos"_q, 12 * 1024 * 1024, 24, StorageChartWidget::CategoryColor(0), true },
			{ 1, u"Videos"_q, 38 * 1024 * 1024, 5, StorageChartWidget::CategoryColor(1), true },
		}, false);
		page.addWidgets({ chart }, 0, 0);
		page.resizeToWidth(440);

		QImage img(page.size(), QImage::Format_ARGB32_Premultiplied);
		img.fill(Qt::transparent);
		page.render(&img);
		QVERIFY(img.width() == 440 && img.height() > 200);
	}
	qInfo() << "Rendered SettingsPage + ThemePreviewWidget + StorageChartWidget across 10 themes in" << timer.elapsed() << "ms";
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
	SettingsTests tc;
	const auto result = QTest::qExec(&tc, argc, argv);
	style::StopManager();
	return result;
}

#include "settings_tests.moc"
