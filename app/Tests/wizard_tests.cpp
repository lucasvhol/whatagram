// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"
#include "dialogs/category_editor.h"
#include "ui/widgets/buttons.h"
#include "intro/phone_number.h"
#include "intro/app_icon_cards.h"
#include "intro/category_preview.h"
#include "intro/intro_widget.h"
#include "intro/menu_card.h"
#include "intro/notification_preview.h"
#include "window/notification_content.h"
#include "window/notifications.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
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
#include "ui/helpers.h"
#include "ui/toggle_row.h"
#include "ui/widgets/checkbox.h"
#include <algorithm>
#include "dialogs/filter_tabs.h"
#include "window/auto_download.h"
#include "window/background.h"
#include "window/main_menu_items.h"
#include "window/seasonal.h"
#include "window/settings_box.h"
#include "window/sound.h"
#include "window/theme.h"

#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QProcess>
#include <QtCore/QProcessEnvironment>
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

namespace Ui::Whatagram {
// The wizard's message layout cards (ui/helpers.cpp, not linked here).
MessageLayoutCards::MessageLayoutCards(QWidget *parent, Fn<bool()>, Fn<void(bool)>, rpl::producer<>) : RpWidget(parent) {}
void MessageLayoutCards::resizeEvent(QResizeEvent*) {}
void MessageLayoutCards::paintEvent(QPaintEvent*) {}
void MessageLayoutCards::mouseMoveEvent(QMouseEvent*) {}
void MessageLayoutCards::leaveEventHook(QEvent*) {}
void MessageLayoutCards::mousePressEvent(QMouseEvent*) {}
void MessageLayoutCards::mouseReleaseEvent(QMouseEvent*) {}
void MessageLayoutCards::keyPressEvent(QKeyEvent*) {}
} // namespace Ui::Whatagram

namespace Window {
SoundPack CurrentSoundPack() { return SoundPack::Telegram; }
QString SoundPackName(SoundPack) { return u"Classic"_q; }
void StopSoundPreview() {}
} // namespace Window

namespace Window::Background {
bool HasImage() { return false; }
PatternMode EffectivePattern() { return PatternMode::None; }
Mode CurrentMode() { return Mode::Gradient; }
PatternMode CurrentPattern() { return PatternMode::None; }
int PatternIntensity() { return 35; }
void SetPattern(PatternMode) {}
void PaintPatternPreview(QPainter&, QRect, Mode, PatternMode, int, int) {}
} // namespace Window::Background

using namespace Window;

class WizardTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void initTestCase();
	void categoryEditorToggleDoesNotClipAtScales();
	void prefsChromeStaysPutBetweenSteps();
	void toggleRowTogglesOnClickAndSpaceAndEmitsOnce();
	void festiveRowIsTruthfulInAndOutOfSeason();
	void wizardAndSettingsStayInSync();
	void appIconIsChosenInTheFirstStep();
	void mainMenuTableIsTheOneOrder();
	void menuLeavesOutWhatHasItsOwnTab();
	void layoutStepFollowsTheTable();
	void autoDownloadPresetsRoundTrip();
	void mediaAndBadgeStayInSync();
	void notificationContentHidesWhatPolicyHides();
	void stayConnectedStepSyncsAndPreviews();
	void keyboardReachesEveryControl();
	void pagesFitAtEveryScale();
	void codeDoesNotMoveThePage();
	void enterContinues();
	void phoneNumbers();
	void stageTiming();
};

void WizardTests::initTestCase() {
	QCoreApplication::setOrganizationName(u"WhatagramTests"_q);
	QCoreApplication::setApplicationName(u"WhatagramWizardTests"_q);
	Theme::SetCurrent(Theme::Kind::Green);
}

// A child run's QtTest log (the last of it), removed once read.
[[nodiscard]] QString TakeLog(const QString &path) {
	auto result = QString();
	{
		auto file = QFile(path);
		if (file.open(QIODevice::ReadOnly)) {
			result = QString::fromUtf8(file.readAll()).right(2000);
		}
	}
	QFile::remove(path);
	return result;
}

// The interface scale is fixed for a process (style::StartManager), so a
// test run at 100% reruns `test` alone in child processes at 150 and 200.
#define RERUN_AT_OTHER_SCALES(test) \
	do { \
		if (!qEnvironmentVariableIsSet("WHATAGRAM_TEST_SCALE")) { \
			for (const auto scale : { 150, 200 }) { \
				QProcess proc; \
				auto env = QProcessEnvironment::systemEnvironment(); \
				env.insert(u"WHATAGRAM_TEST_SCALE"_q, QString::number(scale)); \
				proc.setProcessEnvironment(env); \
				const auto log = QDir::temp().filePath( \
					u"wizard_tests_%1_%2.txt"_q \
						.arg(scale) \
						.arg(QCoreApplication::applicationPid())); \
				proc.start( \
					QCoreApplication::applicationFilePath(), \
					{ u"" #test ""_q, u"-o"_q, log + u",txt"_q }); \
				const auto finished = proc.waitForFinished(30000); \
				const auto output = TakeLog(log); \
				QVERIFY2(finished, qPrintable(proc.errorString())); \
				QCOMPARE(proc.exitStatus(), QProcess::NormalExit); \
				QVERIFY2( \
					proc.exitCode() == 0, \
					qPrintable(u"at %1%: "_q.arg(scale) + output)); \
			} \
		} \
	} while (false)

void WizardTests::categoryEditorToggleDoesNotClipAtScales() {
	RERUN_AT_OTHER_SCALES(categoryEditorToggleDoesNotClipAtScales);

	const auto source = [] {
		return std::vector<CategoryInfo>{
			{ u"unread"_q, u"Unread"_q, true, true },
			{ u"groups"_q, u"Groups"_q, false, true },
		};
	};
	Dialogs::CategoryEditor editor(nullptr, source, QMargins(0, 0, 0, 0));
	const auto widgetWidth = style::ConvertScale(360);
	editor.resizeToWidth(widgetWidth);
	QVERIFY(editor.height() > 0);

	const auto pad = 20;
	const auto innerRect = QRect(pad, pad, editor.width(), editor.height());

	// 1. Grab the widget into a larger transparent image. QWidget::render()
	// clips to rect(), so alpha outside it can never show a clipped knob on
	// its own: measure instead how much of the switch survived. Row 0 is on
	// (knob at the right end), row 1 is off (knob at the left end), and the
	// editor paints no background, so from the off knob's left edge to the
	// on knob's right edge spans the whole switch, ToggleOuterSize() wide.
	// A knob cut at the right edge leaves that span about one overhang
	// (3-6 px) short.
	QImage grabbed(editor.width() + 2 * pad, editor.height() + 2 * pad, QImage::Format_ARGB32_Premultiplied);
	grabbed.fill(Qt::transparent);
	editor.render(&grabbed, QPoint(pad, pad), QRegion(), QWidget::DrawChildren);
	for (int y = 0; y < grabbed.height(); ++y) {
		for (int x = 0; x < grabbed.width(); ++x) {
			if (!innerRect.contains(x, y)) {
				QCOMPARE(qAlpha(grabbed.pixel(x, y)), 0);
			}
		}
	}
	const auto outer = ToggleOuterSize();
	const auto rowH = st::settingsRowHeight;
	QCOMPARE(editor.height(), 2 * rowH);
	const auto scanLeft = pad + editor.width() - outer.width() - 4;
	const auto scanRight = pad + editor.width(); // exclusive
	const auto columnsWithAlpha = [&](int row) {
		auto minX = scanRight;
		auto maxX = scanLeft - 1;
		for (int y = pad + row * rowH; y < pad + (row + 1) * rowH; ++y) {
			for (int x = scanLeft; x < scanRight; ++x) {
				if (qAlpha(grabbed.pixel(x, y)) > 0) {
					minX = std::min(minX, x);
					maxX = std::max(maxX, x);
				}
			}
		}
		return std::make_pair(minX, maxX);
	};
	const auto [onMin, onMax] = columnsWithAlpha(0);
	const auto [offMin, offMax] = columnsWithAlpha(1);
	QVERIFY2(onMax >= onMin && offMax >= offMin, "switch not painted");
	const auto span = onMax - offMin + 1;
	QVERIFY2(
		span >= outer.width() - 2,
		qPrintable(u"switch span %1 px, expected about %2 px (knob clipped?)"_q
			.arg(span)
			.arg(outer.width())));

	// 2. Paint PaintToggle directly without widget clipping at the exact position
	// CategoryEditor uses (switchLeft = width - ToggleOverhang().right() - settingsToggleWidth)
	// to verify the knob+stroke itself stays strictly inside rect() for both off (0.) and on (1.).
	for (const auto on : { 0., 1. }) {
		QImage unclipped(editor.width() + 2 * pad, editor.height() + 2 * pad, QImage::Format_ARGB32_Premultiplied);
		unclipped.fill(Qt::transparent);
		QPainter p(&unclipped);
		const auto overhang = ToggleOverhang();
		const auto switchLeft = pad + editor.width() - st::settingsToggleWidth - overhang.right();
		const auto trackH = double(st::settingsToggleHeight);
		PaintToggle(
			p,
			QRectF(switchLeft, pad + (rowH - trackH) / 2., st::settingsToggleWidth, trackH),
			on);
		p.end();

		bool hasAlphaInside = false;
		for (int y = 0; y < unclipped.height(); ++y) {
			for (int x = 0; x < unclipped.width(); ++x) {
				const auto alpha = qAlpha(unclipped.pixel(x, y));
				if (innerRect.contains(x, y)) {
					if (alpha > 0) {
						hasAlphaInside = true;
					}
				} else {
					QCOMPARE(alpha, 0);
				}
			}
		}
		QVERIFY(hasAlphaInside);
	}
}

void WizardTests::prefsChromeStaysPutBetweenSteps() {
	RERUN_AT_OTHER_SCALES(prefsChromeStaysPutBetweenSteps);

	anim::SetDisabled(true);
	const auto steps = {
		Intro::Stage::MakeItYours,
		Intro::Stage::ChatYourWay,
		Intro::Stage::Layout,
		Intro::Stage::StayConnected,
	};
	const auto scaled = [](int w, int h) {
		return QSize(style::ConvertScale(w), style::ConvertScale(h));
	};
	// 900x640, 1280x800 and a maximized 1920x1032 window at 100%; the
	// same in logical pixels at the other scales.
	for (const auto size : { scaled(900, 640), scaled(1280, 800), scaled(1920, 1032), QSize(1920, 1032) }) {
		Intro::Widget widget(nullptr);
		widget.resize(size);
		auto first = std::optional<Intro::Widget::PrefsGeometry>();
		for (const auto stage : steps) {
			widget.setStage(stage);
			QCOMPARE(widget.stage(), stage);
			const auto g = widget.prefsGeometry();
			const auto whereBytes = u"%1x%2, step %3"_q
				.arg(size.width())
				.arg(size.height())
				.arg(int(stage))
				.toUtf8();
			const auto where = whereBytes.constData();

			// Header, footer and content share the column's edges, and
			// the column keeps the window margins.
			QVERIFY2(g.header.left() >= st::introPrefsMargin, where);
			QVERIFY2(size.width() - g.header.right() - 1 >= st::introPrefsMargin, where);
			QVERIFY2(g.header.width() <= st::introPrefsWidth, where);
			QCOMPARE(g.footer.left(), g.header.left());
			QCOMPARE(g.footer.right(), g.header.right());
			QCOMPARE(g.content.left(), g.header.left());
			QCOMPARE(g.content.right(), g.header.right());
			QCOMPARE(g.primary.right(), g.footer.right());
			QVERIFY2(g.skip.right() < g.primary.left(), where);
			QVERIFY2(g.back.left() >= 0 && g.back.left() < g.header.left(), where);
			QVERIFY2(g.footer.contains(g.primary.center()), where);
			QVERIFY2(g.footer.contains(g.back.center()), where);

			// Content that fits the viewport sits in it a little high
			// (40/60), never at its very top.
			if (g.content.height() + 2 * st::introPrefsContentMargin < g.viewport.height()) {
				const auto above = g.content.top() - g.viewport.top();
				const auto below = g.viewport.bottom() - g.content.bottom();
				QVERIFY2(above > st::introPrefsContentMargin, where);
				QVERIFY2(above <= below, where);
			} else {
				QCOMPARE(g.content.top() - g.viewport.top(), st::introPrefsContentMargin);
			}

			if (!first) {
				first = g;
				continue;
			}
			QCOMPARE(g.header, first->header);
			QCOMPARE(g.footer, first->footer);
			QCOMPARE(g.back, first->back);
			QCOMPARE(g.skip, first->skip);
			QCOMPARE(g.primary, first->primary);
			QCOMPARE(g.viewport, first->viewport);
			QCOMPARE(g.content.left(), first->content.left());
			QCOMPARE(g.content.width(), first->content.width());
		}
	}
	anim::SetDisabled(false);
}

void WizardTests::toggleRowTogglesOnClickAndSpaceAndEmitsOnce() {
	Ui::ToggleRow row(
		nullptr,
		u"Show message text"_q,
		false,
		u"Display message previews in notifications."_q);
	row.resizeToWidth(360);
	QCOMPARE(row.focusPolicy(), Qt::StrongFocus);
	QVERIFY(!row.checked());
	QVERIFY(row.height() > st::settingsRowHeight);

	int emissions = 0;
	bool lastValue = false;
	auto lifetime = rpl::lifetime();
	row.checkedChanges() | rpl::on_next([&](bool value) {
		++emissions;
		lastValue = value;
	}, lifetime);

	QTest::mouseClick(&row, Qt::LeftButton);
	QCOMPARE(row.checked(), true);
	QCOMPARE(emissions, 1);
	QCOMPARE(lastValue, true);

	QTest::keyClick(&row, Qt::Key_Space);
	QCOMPARE(row.checked(), false);
	QCOMPARE(emissions, 2);
	QCOMPARE(lastValue, false);

	QTest::keyClick(&row, Qt::Key_Return);
	QCOMPARE(row.checked(), true);
	QCOMPARE(emissions, 3);
	QCOMPARE(lastValue, true);

	row.setChecked(true, anim::type::instant);
	QCOMPARE(emissions, 3);
}

[[nodiscard]] Ui::ToggleRow *FindToggleRow(QWidget *parent, const QString &title) {
	for (const auto child : parent->findChildren<QWidget*>()) {
		const auto row = dynamic_cast<Ui::ToggleRow*>(child);
		if (row && row->title() == title) {
			return row;
		}
	}
	return nullptr;
}

void WizardTests::festiveRowIsTruthfulInAndOutOfSeason() {
	const auto christmas = QDate(2026, 12, 24);
	const auto july = QDate(2026, 7, 15);
	QVERIFY(AutomaticSeason(christmas, QDate()) != Season::None);
	QVERIFY(AutomaticSeason(july, QDate()) == Season::None);

	auto prefs = CurrentSeasonalPrefs();
	prefs.birthday = QDate();
	prefs.mode = SeasonalMode::Automatic;
	prefs.seasonalThemes = true;
	SetSeasonalPrefs(prefs);
	QVERIFY(FestiveEnabled());

	// In season: no "Next" teaser and nothing paused.
	const auto inSeason = Intro::FestiveDescription(christmas);
	QVERIFY2(!inSeason.contains(u"Next:"_q), qPrintable(inSeason));
	QVERIFY2(!inSeason.contains(u"paused"_q), qPrintable(inSeason));

	// Out of season: the upcoming season and its first day.
	const auto next = NextAutomaticSeason(july, QDate());
	QVERIFY(next.season != Season::None);
	QVERIFY(next.date > july);
	const auto outOfSeason = Intro::FestiveDescription(july);
	QVERIFY2(outOfSeason.contains(u"Next: "_q + SeasonName(next.season)), qPrintable(outOfSeason));

	// D3: a base theme picked in season pauses the holiday theme; the row
	// reads off and says so, but only while a season is on.
	prefs.seasonalThemes = false;
	SetSeasonalPrefs(prefs);
	QVERIFY(!FestiveEnabled());
	QVERIFY(Intro::FestiveDescription(christmas).contains(u"paused"_q));
	QVERIFY(!Intro::FestiveDescription(july).contains(u"paused"_q));

	// Disabled: off and never "paused".
	prefs.mode = SeasonalMode::Disabled;
	SetSeasonalPrefs(prefs);
	QVERIFY(!FestiveEnabled());
	QVERIFY(!Intro::FestiveDescription(christmas).contains(u"paused"_q));
}

void WizardTests::wizardAndSettingsStayInSync() {
	anim::SetDisabled(true);
	SetCapitalizeFirstLetter(false);
	SetSendWithEnter(true);
	auto prefs = CurrentSeasonalPrefs();
	prefs.mode = SeasonalMode::Disabled;
	SetSeasonalPrefs(prefs);

	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.setStage(Intro::Stage::ChatYourWay);
	const auto capitalize = FindToggleRow(&widget, u"Capitalize first letter"_q);
	const auto enter = FindToggleRow(&widget, u"Send messages with Enter"_q);
	const auto festive = FindToggleRow(&widget, u"Festive themes & effects"_q);
	QVERIFY(capitalize && enter && festive);
	QVERIFY(!capitalize->checked());
	QVERIFY(enter->checked());
	QVERIFY(!festive->checked());

	// Settings -> wizard: the stored setting changes, the rows follow.
	SetCapitalizeFirstLetter(true);
	SetSendWithEnter(false);
	prefs.mode = SeasonalMode::Automatic;
	prefs.seasonalThemes = true;
	SetSeasonalPrefs(prefs);
	QVERIFY(capitalize->checked());
	QVERIFY(!enter->checked());
	QVERIFY(festive->checked());

	// Wizard -> settings: toggling a row writes the typed setting.
	capitalize->setChecked(false);
	QVERIFY(!CapitalizeFirstLetter());
	enter->setChecked(true);
	QVERIFY(SendWithEnter());
	festive->setChecked(false);
	QVERIFY(!FestiveEnabled());
	QCOMPARE(CurrentSeasonalPrefs().mode, SeasonalMode::Disabled);
	festive->setChecked(true);
	QVERIFY(FestiveEnabled());
}

void WizardTests::appIconIsChosenInTheFirstStep() {
	const auto find = [](QWidget *parent) -> Intro::AppIconCards* {
		for (const auto child : parent->findChildren<QWidget*>()) {
			if (const auto cards = dynamic_cast<Intro::AppIconCards*>(child)) {
				return cards;
			}
		}
		return nullptr;
	};
	anim::SetDisabled(true);
	SetSelectedAppIcon(AppIconStyle::Standard);
	Intro::Widget widget(nullptr);
	for (const auto width : { 1280, 700, int(st::windowMinWidth) }) {
		widget.resize(width, 800);
		widget.setStage(Intro::Stage::MakeItYours);
		QVERIFY(!widget.grab().isNull()); // a hidden widget lays out when drawn
		const auto cards = find(&widget);
		QVERIFY(cards && cards->isVisibleTo(&widget));
		const auto standard = cards->cardRect(AppIconStyle::Standard);
		const auto kawaii = cards->cardRect(AppIconStyle::Kawaii);
		QVERIFY(cards->rect().contains(standard) && cards->rect().contains(kawaii));
		QVERIFY(standard.right() < kawaii.left());
		QVERIFY(standard.width() > 2 * st::introPrefsIconCardIcon);

		// Under nothing else of its step.
		for (const auto child : cards->parentWidget()->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
			QVERIFY(child == cards || !child->isVisibleTo(&widget) || !child->geometry().intersects(cards->geometry()));
		}

		QTest::mouseClick(cards, Qt::LeftButton, {}, kawaii.center());
		QCOMPARE(SelectedAppIcon(), AppIconStyle::Kawaii);
		QTest::mouseClick(cards, Qt::LeftButton, {}, standard.center());
		QCOMPARE(SelectedAppIcon(), AppIconStyle::Standard);
		QTest::keyClick(cards, Qt::Key_Right);
		QCOMPARE(SelectedAppIcon(), AppIconStyle::Standard); // only moved there
		QTest::keyClick(cards, Qt::Key_Space);
		QCOMPARE(SelectedAppIcon(), AppIconStyle::Kawaii);
		QTest::keyClick(cards, Qt::Key_Left);
		QTest::keyClick(cards, Qt::Key_Return);
		QCOMPARE(SelectedAppIcon(), AppIconStyle::Standard);
	}
	widget.setStage(Intro::Stage::ChatYourWay);
	QVERIFY(!find(&widget)->isVisibleTo(&widget));
}

void WizardTests::mainMenuTableIsTheOneOrder() {
	// The side menu's order (MainWindow::showMainMenu walks this table).
	auto ids = QStringList();
	auto seen = QSet<QString>();
	for (const auto &item : MainMenuItems()) {
		ids.push_back(item.id);
		QVERIFY2(!seen.contains(item.id), qPrintable(item.id));
		seen.insert(item.id);
		QVERIFY(item.icon != nullptr);
		QVERIFY(!item.settingsLabel.isEmpty());
		QVERIFY(item.key.isEmpty() || item.key == item.id);
		QVERIFY(!item.label.isEmpty() || item.condition == MainMenuCondition::OtherAccounts);
	}
	QCOMPARE(ids, (QStringList{
		u"accounts"_q, u"add_account"_q, u"archived"_q,
		u"locked"_q, u"new_chat"_q, u"new_group"_q, u"new_channel"_q,
		u"join"_q, u"status"_q, u"communities"_q, u"calls"_q, u"starred"_q,
		u"settings"_q, u"shortcuts"_q }));
	// Entries of one group stand together.
	auto group = 0;
	for (const auto &item : MainMenuItems()) {
		QVERIFY(item.group >= group);
		group = item.group;
	}
	// Settings is always there (our profile is the menu's cover); New chat
	// can be hidden.
	auto keys = QStringList();
	for (const auto &item : CustomizableMainMenuItems()) {
		keys.push_back(item.key);
	}
	QVERIFY(!keys.contains(u"settings"_q));
	QVERIFY(keys.contains(u"new_chat"_q));
	// Conditional entries carry a hint; plain ones don't.
	for (const auto &item : MainMenuItems()) {
		QCOMPARE(
			MainMenuConditionHint(item.condition).isEmpty(),
			item.condition == MainMenuCondition::None);
	}
}

void WizardTests::menuLeavesOutWhatHasItsOwnTab() {
	SettingsInternal::Settings().remove(u"menu"_q);
	SetCategoryBarShown(true);
	for (const auto &key : { u"status"_q, u"communities"_q }) {
		SetCategoryShown(key, true);
		QVERIFY2(!MainMenuItemShown(key), qPrintable(key));
		SetCategoryShown(key, false);
		QVERIFY2(MainMenuItemShown(key), qPrintable(key));
		SetCategoryShown(key, true);
		// A choice made by hand stays, tab or not.
		SetMainMenuItemShown(key, true);
		QVERIFY2(MainMenuItemShown(key), qPrintable(key));
	}
	SetCategoryShown(u"communities"_q, true);
	SettingsInternal::Settings().remove(u"menu/show_communities"_q);
	SetCategoryBarShown(false); // no tabs at all
	QVERIFY(MainMenuItemShown(u"communities"_q));
	SetCategoryBarShown(true);
	QVERIFY(!MainMenuItemShown(u"shortcuts"_q));
	QVERIFY(MainMenuItemShown(u"new_chat"_q));
}

void WizardTests::layoutStepFollowsTheTable() {
	anim::SetDisabled(true);
	for (const auto &item : CustomizableMainMenuItems()) {
		SetMainMenuItemShown(item.key, true);
	}
	SetCategoryBarShown(true);
	SetCategoryShown(u"groups"_q, true);

	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.setStage(Intro::Stage::Layout);

	auto card = (Intro::MenuCard*)nullptr;
	auto preview = (Intro::CategoryPreview*)nullptr;
	for (const auto child : widget.findChildren<QWidget*>()) {
		if (const auto found = dynamic_cast<Intro::MenuCard*>(child)) {
			card = found;
		} else if (const auto found = dynamic_cast<Intro::CategoryPreview*>(child)) {
			preview = found;
		}
	}
	QVERIFY(card != nullptr);
	QVERIFY(preview != nullptr);
	QVERIFY(card->isVisibleTo(&widget));
	QVERIFY(preview->isVisibleTo(&widget));

	// The card is the control: one toggle row per customizable entry, in order.
	const auto items = CustomizableMainMenuItems();
	const auto &rows = card->rows();
	QCOMPARE(int(rows.size()), int(items.size()));
	auto previousY = -1;
	auto newChat = (Ui::ToggleRow*)nullptr;
	for (auto i = 0; i != int(items.size()); ++i) {
		QCOMPARE(rows[i]->title(), items[i].settingsLabel);
		QVERIFY(rows[i]->y() > previousY);
		previousY = rows[i]->y();
		if (items[i].key == u"new_chat"_q) {
			newChat = rows[i];
		}
	}
	QVERIFY(newChat != nullptr);
	newChat->setChecked(false, anim::type::instant);
	QVERIFY(!MainMenuItemShown(u"new_chat"_q));
	SetMainMenuItemShown(u"new_chat"_q, true);
	QVERIFY(newChat->checked());

	// The category preview is the real tab strip and follows Settings.
	const auto tabs = preview->tabs();
	const auto withGroups = tabs->requiredWidth();
	SetCategoryShown(u"groups"_q, false);
	QVERIFY(tabs->requiredWidth() < withGroups);
	SetCategoryShown(u"groups"_q, true);
	QCOMPARE(tabs->requiredWidth(), withGroups);
	// Every tab is laid out (fade at the edge, no "more" chip).
	QVERIFY(tabs->width() >= tabs->requiredWidth());

	const auto bar = FindToggleRow(&widget, u"Category tabs"_q);
	QVERIFY(bar != nullptr);
	QVERIFY(bar->checked());
	bar->setChecked(false, anim::type::instant);
	QVERIFY(!CategoryBarShown());
	QVERIFY(!tabs->isVisibleTo(preview));
	SetCategoryBarShown(true);
	QVERIFY(bar->checked());

	// Side by side at 1280: two equal cards sharing a top.
	QCOMPARE(card->width(), preview->width());
	QCOMPARE(card->y(), preview->y());
	QVERIFY(preview->x() > card->x());

	// Narrow: stacked.
	// Narrow: stacked (hidden widgets defer resize events, so show it).
	widget.show();
	widget.resize(640, 640);
	QCoreApplication::processEvents();
	QVERIFY(preview->y() >= card->y() + card->height());
}

void WizardTests::autoDownloadPresetsRoundTrip() {
	using namespace Window::AutoDownload;
	using T = Type;
	const auto types = { T::Photos, T::Voice, T::Videos, T::Files };
	for (const auto preset : { Preset::Nothing, Preset::PrivateEverything, Preset::PhotosAndVoice }) {
		ApplyPreset(preset);
		QVERIFY(CurrentPreset() == preset);
		for (const auto type : { T::Videos, T::Files }) {
			QVERIFY(!Enabled(type, true));
		}
	}
	ApplyPreset(Preset::PrivateEverything);
	for (const auto type : types) {
		QVERIFY(Enabled(type, false));
	}
	QVERIFY(Enabled(T::Photos, true));
	ApplyPreset(Preset::Nothing);
	for (const auto type : types) {
		QVERIFY(!Enabled(type, false));
		QVERIFY(!Enabled(type, true));
	}
	// A custom mix from Settings matches no preset.
	SetEnabled(T::Files, false, true);
	QVERIFY(!CurrentPreset().has_value());
	ApplyPreset(Preset::PhotosAndVoice);
	QVERIFY(Enabled(T::Photos, false) && Enabled(T::Voice, true));
	QVERIFY(!Enabled(T::Videos, false));
}

void WizardTests::mediaAndBadgeStayInSync() {
	using namespace Window::AutoDownload;
	anim::SetDisabled(true);
	ApplyPreset(Preset::PhotosAndVoice);
	SetTaskbarCounter(false);

	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.setStage(Intro::Stage::ChatYourWay);
	auto radios = std::vector<Ui::Radiobutton*>();
	for (const auto child : widget.findChildren<QWidget*>()) {
		if (const auto radio = dynamic_cast<Ui::Radiobutton*>(child)) {
			radios.push_back(radio);
		}
	}
	QCOMPARE(int(radios.size()), 3);
	std::sort(radios.begin(), radios.end(), [](auto a, auto b) { return a->y() < b->y(); });
	QVERIFY(static_cast<Ui::Checkbox*>(radios[0])->checked());
	QVERIFY(radios[0]->isVisibleTo(&widget));
	QTest::mouseClick(radios[2], Qt::LeftButton, {}, QPoint(10, radios[2]->height() / 2));
	QVERIFY(CurrentPreset() == Preset::Nothing);
	ApplyPreset(Preset::PrivateEverything);
	QVERIFY(static_cast<Ui::Checkbox*>(radios[1])->checked());
	ApplyPreset(Preset::PhotosAndVoice);
	QVERIFY(static_cast<Ui::Checkbox*>(radios[0])->checked());

	widget.setStage(Intro::Stage::StayConnected);
	const auto badge = FindToggleRow(&widget, u"Show unread count on the taskbar"_q);
	QVERIFY(badge != nullptr);
	QVERIFY(badge->isVisibleTo(&widget));
	QVERIFY(!badge->checked());
	badge->setChecked(true, anim::type::instant);
	QVERIFY(TaskbarCounter());
	SetTaskbarCounter(false);
	QVERIFY(!badge->checked());
}

void WizardTests::notificationContentHidesWhatPolicyHides() {
	auto reads = 0;
	const auto message = [&] {
		++reads;
		return std::make_optional(NotificationMessage{
			.text = u"secret plans"_q,
			.kindLabel = QString(),
			.sender = u"Bob"_q,
		});
	};
	// Everything shown.
	auto all = BuildNotificationContent({ true, true }, u"Team"_q, message);
	QCOMPARE(all.title, u"Team"_q);
	QCOMPARE(all.text, u"Bob: secret plans"_q);
	QCOMPARE(all.namelessText, u"secret plans"_q);
	QVERIFY(all.messageRead);
	QCOMPARE(reads, 1);

	// Text hidden: the message is never read.
	reads = 0;
	const auto hidden = BuildNotificationContent({ true, false }, u"Team"_q, message);
	QCOMPARE(reads, 0);
	QCOMPARE(hidden.title, u"Team"_q);
	QCOMPARE(hidden.text, HiddenNotificationText());
	QVERIFY(!hidden.text.contains(u"secret"_q));
	QVERIFY(!hidden.namelessText.contains(u"secret"_q));

	// Names hidden: no chat or sender name.
	const auto nameless = BuildNotificationContent({ false, true }, u"Team"_q, message, u"Whatagram → Work"_q);
	QCOMPARE(nameless.title, u"Whatagram → Work"_q);
	QCOMPARE(nameless.text, u"secret plans"_q);

	// Kind labels: "Photo, caption" and a bare "Photo".
	const auto photo = BuildNotificationContent({ true, true }, u"Ann"_q, [] {
		return std::make_optional(NotificationMessage{ .kindLabel = u"Photo"_q });
	});
	QCOMPARE(photo.text, u"Photo"_q);
	const auto caption = BuildNotificationContent({ true, true }, u"Ann"_q, [] {
		return std::make_optional(NotificationMessage{ .text = u"look"_q, .kindLabel = u"Photo"_q });
	});
	QCOMPARE(caption.text, u"Photo, look"_q);

	// Not loaded yet: empty, not read.
	const auto missing = BuildNotificationContent({ true, true }, u"Ann"_q, [] {
		return std::optional<NotificationMessage>();
	});
	QVERIFY(!missing.messageRead);

	// An open popup made more private loses exactly what is hidden.
	const auto noText = RestrictNotificationContent(all, { true, false });
	QCOMPARE(noText.title, u"Team"_q);
	QCOMPARE(noText.text, HiddenNotificationText());
	const auto noName = RestrictNotificationContent(all, { false, true });
	QCOMPARE(noName.title, HiddenNotificationTitle());
	QCOMPARE(noName.text, u"secret plans"_q);
	const auto neither = RestrictNotificationContent(noName, { false, false });
	QVERIFY(!neither.text.contains(u"secret"_q));
	// Never more than before: restoring the policy shows nothing back.
	const auto again = RestrictNotificationContent(noText, { true, true });
	QCOMPARE(again.text, HiddenNotificationText());

	QVERIFY((NotificationPolicy{ false, false }).atLeastAsPrivateAs({ true, true }));
	QVERIFY(!(NotificationPolicy{ true, false }).atLeastAsPrivateAs({ false, true }));
}

void WizardTests::stayConnectedStepSyncsAndPreviews() {
	anim::SetDisabled(true);
	SetDesktopNotifications(true);
	SetNotificationPreview(true);

	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.setStage(Intro::Stage::StayConnected);
	const auto showText = FindToggleRow(&widget, u"Show message text"_q);
	const auto desktop = FindToggleRow(&widget, u"Desktop notifications"_q);
	QVERIFY(showText && desktop && FindToggleRow(&widget, u"Notification sounds"_q));
	auto preview = (Intro::NotificationPreview*)nullptr;
	for (const auto child : widget.findChildren<QWidget*>()) {
		if (const auto found = dynamic_cast<Intro::NotificationPreview*>(child)) {
			preview = found;
		}
	}
	QVERIFY(preview && preview->isVisibleTo(&widget));
	QVERIFY(showText->checked());
	const auto sample = preview->data().text;
	QVERIFY(sample != HiddenNotificationText());

	// Wizard -> setting -> preview.
	showText->setChecked(false);
	QVERIFY(!NotificationPreview());
	QCOMPARE(preview->data().text, HiddenNotificationText());

	// Settings -> wizard.
	SetNotificationPreview(true);
	QVERIFY(showText->checked());
	QCOMPARE(preview->data().text, sample);
	SetDesktopNotifications(false);
	QVERIFY(!desktop->checked());
	SetDesktopNotifications(true);

	// The card starts the column's second half, right of the sound packs;
	// in a narrow window it is under them, on the column's edge.
	const auto cardLeft = [&] {
		return preview->mapTo(&widget, QPoint(st::introPrefsNotificationPreviewShadow, 0)).x();
	};
	const auto g = widget.prefsGeometry();
	const auto half = (g.content.width() - st::introPrefsGroupGap) / 2;
	QCOMPARE(cardLeft(), g.content.left() + g.content.width() - half);
	widget.resize(560, 800);
	QVERIFY(!widget.grab().isNull()); // a hidden widget lays out when drawn
	QCOMPARE(cardLeft(), widget.prefsGeometry().content.left());
}

// Every control on steps 3-6 can be reached with Tab: lists what can't.
void WizardTests::keyboardReachesEveryControl() {
	anim::SetDisabled(true);
	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.show();
	QVERIFY(QTest::qWaitForWindowExposed(&widget));
	const auto steps = {
		Intro::Stage::MakeItYours,
		Intro::Stage::ChatYourWay,
		Intro::Stage::Layout,
		Intro::Stage::StayConnected,
		Intro::Stage::Welcome,
		Intro::Stage::Auth,
		Intro::Stage::Complete,
	};
	widget.setQr(u"2@test"_q);
	for (const auto stage : steps) {
		widget.setStage(stage);
		QCoreApplication::processEvents();
		auto wanted = QSet<QWidget*>();
		for (const auto child : widget.findChildren<QWidget*>()) {
			if (!child->isVisibleTo(&widget) || child->width() <= 0) {
				continue;
			}
			if (dynamic_cast<Ui::ToggleRow*>(child)
				|| dynamic_cast<Ui::Checkbox*>(child)
				|| dynamic_cast<Ui::LinkButton*>(child)
				|| (dynamic_cast<Ui::RoundButton*>(child) && child->parentWidget() == &widget)
				|| dynamic_cast<Intro::AppIconCards*>(child)
				|| dynamic_cast<Window::Theme::ThemeFamilyCards*>(child)) {
				// (MessageLayoutCards is stubbed in this binary.)
				wanted.insert(child);
			}
		}
		QVERIFY(!wanted.isEmpty());
		widget.activateWindow();
		widget.setFocus();
		auto reached = QSet<QWidget*>();
		for (auto i = 0; i != 120; ++i) {
			QTest::keyClick(QApplication::focusWidget() ? QApplication::focusWidget() : &widget, Qt::Key_Tab);
			if (const auto focus = QApplication::focusWidget()) {
				reached.insert(focus);
			}
		}
		auto missing = QStringList();
		for (const auto w : wanted) {
			if (!reached.contains(w)) {
				missing.push_back(QString::fromLatin1(w->metaObject()->className())
					+ u" "_q + w->accessibleName()
					+ u" at "_q + QString::number(w->y()));
			}
		}
		const auto where = (u"step %1 unreachable: "_q.arg(int(stage)) + missing.join(u", "_q)).toUtf8();
		QVERIFY2(missing.isEmpty(), where.constData());
	}
}

// Building the wizard and switching steps: reported, loosely bounded.
// Welcome, Link, Sync and Complete, in the smallest window and in the
// default one: every row inside the window and under the one before.
void WizardTests::pagesFitAtEveryScale() {
	RERUN_AT_OTHER_SCALES(pagesFitAtEveryScale);

	anim::SetDisabled(true);
	enum class Case { Welcome, Loading, Qr, Failed, Phone, PhoneFailed, PairCode, Sync, SyncFailed, Complete };
	for (const auto size : { QSize(st::windowMinWidth, st::windowMinHeight - style::ConvertScale(24)), QSize(st::windowDefaultWidth, st::windowDefaultHeight - style::ConvertScale(24)) }) {
		for (auto i = int(Case::Welcome); i <= int(Case::Complete); ++i) {
			const auto what = Case(i);
			Intro::Widget widget(nullptr);
			widget.resize(size);
			const auto auth = (what > Case::Welcome && what < Case::Sync);
			widget.setStage((what == Case::Welcome)
				? Intro::Stage::Welcome
				: auth
				? Intro::Stage::Auth
				: (what == Case::Complete)
				? Intro::Stage::Complete
				: Intro::Stage::Sync);
			QVERIFY(!widget.grab().isNull()); // a hidden widget lays out when drawn
			if (what == Case::Qr) {
				widget.setQr(QString(230, u'x'));
			} else if (what == Case::Phone || what == Case::PhoneFailed) {
				widget.showPhoneEntryMode();
			} else if (what == Case::PairCode) {
				widget.setPairCode(u"ABCD1234"_q);
			} else if (what == Case::Sync) {
				widget.setSyncProgress(40, 120);
			}
			if (what == Case::Failed || what == Case::PhoneFailed || what == Case::SyncFailed) {
				widget.setAuthError(u"WhatsApp could not be reached. Check your connection and try again."_q);
			}
			const auto &page = widget.page();
			auto rows = std::vector<QRect>();
			for (const auto &row : { page.mark, page.title, page.text, page.steps, page.fields, page.status, page.bar, page.link }) {
				if (!row.isEmpty()) {
					rows.push_back(row);
				}
			}
			if (!auth || what == Case::Phone || what == Case::PhoneFailed) {
				rows.push_back(page.primary);
			} else {
				QVERIFY(page.mark.contains(page.primary)); // Retry, in the card
			}
			ranges::sort(rows, ranges::less(), [](const QRect &r) { return r.y(); });
			const auto where = u"case %1 in %2x%3"_q.arg(i).arg(size.width()).arg(size.height()).toUtf8();
			QVERIFY2(rows.size() > 3, where.constData());
			auto bottom = 0;
			for (const auto &row : rows) {
				QVERIFY2(row.y() >= bottom, where.constData());
				QVERIFY2(row.x() >= 0 && row.right() < size.width(), where.constData());
				bottom = row.y() + row.height();
			}
			QVERIFY2(bottom <= size.height(), where.constData());
			QVERIFY(!widget.grab().isNull());
		}
	}
}

void WizardTests::codeDoesNotMoveThePage() {
	anim::SetDisabled(true);
	Intro::Widget widget(nullptr);
	widget.resize(1100, 696);
	widget.setStage(Intro::Stage::Auth);
	QVERIFY(!widget.grab().isNull());
	const auto before = widget.page();
	widget.setQr(QString(230, u'x'));
	QCOMPARE(widget.page().mark, before.mark);
	QCOMPARE(widget.page().steps, before.steps);
	QCOMPARE(widget.page().link, before.link);

	// An error on the phone page keeps the button where it was.
	widget.showPhoneEntryMode();
	const auto form = widget.page();
	widget.setAuthError(u"Wrong number"_q);
	QCOMPARE(widget.page().primary, form.primary);
}

// Enter is the page's main button, whatever was clicked last; a button
// reached with Tab keeps its own.
void WizardTests::enterContinues() {
	anim::SetDisabled(true);
	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	widget.show();
	widget.activateWindow();
	QVERIFY(QTest::qWaitForWindowExposed(&widget));
	const auto enter = [&] {
		const auto focus = QApplication::focusWidget();
		QTest::keyClick(focus ? focus : &widget, Qt::Key_Return);
	};
	QCOMPARE(widget.stage(), Intro::Stage::Welcome);
	enter();
	QCOMPARE(widget.stage(), Intro::Stage::Auth);
	enter(); // nothing to continue with yet
	QCOMPARE(widget.stage(), Intro::Stage::Auth);

	widget.setStage(Intro::Stage::ChatYourWay);
	const auto row = FindToggleRow(&widget, u"Capitalize first letter"_q);
	QVERIFY(row);
	const auto was = row->checked();
	row->setFocus(Qt::MouseFocusReason);
	enter();
	QCOMPARE(row->checked(), was);
	QCOMPARE(widget.stage(), Intro::Stage::Layout);

	for (const auto child : widget.findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
		if (dynamic_cast<Ui::RoundButton*>(child) && child->x() < widget.width() / 2) {
			child->setFocus(Qt::TabFocusReason); // Back
		}
	}
	enter();
	QCOMPARE(widget.stage(), Intro::Stage::ChatYourWay);
}

void WizardTests::phoneNumbers() {
	using namespace Intro;
	QCOMPARE(CallingCode(u"BR"_q), u"55"_q);
	QCOMPARE(CallingCode(u"us"_q), u"1"_q);
	QCOMPARE(CallingCode(u"AD"_q), u"376"_q);
	QCOMPARE(CallingCode(u"ZW"_q), u"263"_q);
	QCOMPARE(CallingCode(u"XX"_q), QString());
	QCOMPARE(CallingCode(QString()), QString());

	QCOMPARE(ParsePhoneNumber(u"+55"_q, u"(11) 91234-5678"_q).full, u"+5511912345678"_q);
	QCOMPARE(ParsePhoneNumber(u"55 "_q, u"11 91234 5678"_q).full, u"+5511912345678"_q);
	QCOMPARE(ParsePhoneNumber(u"+55"_q, u"+351 912 345 678"_q).full, u"+351912345678"_q);
	QCOMPARE(int(ParsePhoneNumber(u"+"_q, u"912345678"_q).problem), int(PhoneProblem::NoCountryCode));
	QCOMPARE(int(ParsePhoneNumber(u"+55"_q, u" - "_q).problem), int(PhoneProblem::NoNumber));
}

void WizardTests::stageTiming() {
	anim::SetDisabled(true);
	auto timer = QElapsedTimer();
	timer.start();
	Intro::Widget widget(nullptr);
	widget.resize(1280, 800);
	const auto built = timer.elapsed();
	auto worst = qint64(0);
	for (const auto stage : {
			Intro::Stage::MakeItYours,
			Intro::Stage::ChatYourWay,
			Intro::Stage::Layout,
			Intro::Stage::StayConnected }) {
		timer.restart();
		widget.setStage(stage);
		const auto image = widget.grab();
		worst = std::max(worst, timer.elapsed());
		QVERIFY(!image.isNull());
	}
	qInfo("wizard built in %lld ms; slowest step switch + frame %lld ms", built, worst);
	QVERIFY(built < 2000);
	QVERIFY(worst < 1000);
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
	const auto scale = qEnvironmentVariableIntValue("WHATAGRAM_TEST_SCALE");
	style::StartManager(scale > 0 ? scale : style::kScaleDefault);
	Ui::Animations::Manager animations;
	WizardTests tc;
	const auto result = QTest::qExec(&tc, argc, argv);
	style::StopManager();
	return result;
}

#include "wizard_tests.moc"
