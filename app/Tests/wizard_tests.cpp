// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"
#include "dialogs/category_editor.h"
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
#include "ui/toggle_row.h"
#include "window/background.h"
#include "window/seasonal.h"
#include "window/settings_box.h"
#include "window/theme.h"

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
bool TelegramAnimationProfile() { return false; }
void PaintInitialsUserpic(QPainter&, int, int, int, const QString&, const QString&) {}
QString FallbackTitle(const QString &s) { return s; }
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

class WizardTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void initTestCase();
	void categoryEditorToggleDoesNotClipAtScales();
	void toggleRowTogglesOnClickAndSpaceAndEmitsOnce();
};

void WizardTests::initTestCase() {
	QCoreApplication::setOrganizationName(u"WhatagramTests"_q);
	QCoreApplication::setApplicationName(u"WhatagramWizardTests"_q);
	Theme::SetCurrent(Theme::Kind::Green);
}

void WizardTests::categoryEditorToggleDoesNotClipAtScales() {
	if (!qEnvironmentVariableIsSet("WHATAGRAM_TEST_SCALE")) {
		for (const auto scale : { 150, 200 }) {
			QProcess proc;
			auto env = QProcessEnvironment::systemEnvironment();
			env.insert(u"WHATAGRAM_TEST_SCALE"_q, QString::number(scale));
			proc.setProcessEnvironment(env);
			proc.start(
				QCoreApplication::applicationFilePath(),
				{ u"categoryEditorToggleDoesNotClipAtScales"_q });
			QVERIFY2(proc.waitForFinished(15000), qPrintable(proc.errorString()));
			QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
			QCOMPARE(proc.exitCode(), 0);
		}
	}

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
