// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"
#include "ui/widgets/checkbox.h"
#include "window/background.h"

#include <QtGui/QPainterPath>
#include <QtWidgets/QFileDialog>

#include <algorithm>

namespace Window {
namespace {

class BackgroundLivePreview final : public Ui::RpWidget {
public:
	explicit BackgroundLivePreview(QWidget *parent)
	: RpWidget(parent) {
		const auto w = std::max(
			SettingsInternal::SettingsPanelWidth() - st::settingsPadding.left() - st::settingsPadding.right(),
			200);
		resize(w, style::ConvertScale(120));
	}

protected:
	void paintEvent(QPaintEvent *) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = rect();
		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(r), 10, 10);
		p.save();
		p.setClipPath(clip);
		Background::Paint(p, r, r);

		const auto pad = style::ConvertScale(14);
		const auto inW = std::min(int(r.width() * 0.58), style::ConvertScale(210));
		const auto outW = std::min(int(r.width() * 0.56), style::ConvertScale(200));
		const auto bubH = style::ConvertScale(34);
		const auto inRect = QRectF(pad, style::ConvertScale(16), inW, bubH);
		const auto outRect = QRectF(r.width() - pad - outW, style::ConvertScale(62), outW, bubH);

		p.setPen(Qt::NoPen);
		p.setBrush(st::msgInBg);
		p.drawRoundedRect(inRect, 10, 10);
		p.setBrush(st::msgOutBg);
		p.drawRoundedRect(outRect, 10, 10);

		p.setFont(st::normalFont);
		p.setPen(st::historyTextInFg);
		p.drawText(inRect.adjusted(12, 0, -12, 0), Qt::AlignVCenter | Qt::AlignLeft, u"Looking great!"_q);
		p.setPen(st::historyTextOutFg);
		p.drawText(outRect.adjusted(12, 0, -12, 0), Qt::AlignVCenter | Qt::AlignLeft, u"Clean & readable"_q);
		p.restore();

		p.setPen(QPen(st::shadowFg, 1.));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
	}
};

} // namespace

void SettingsBox::buildBackgroundPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::RepaintAll;

	raw->addHeader(u"Live preview"_q);
	const auto livePreview = Ui::CreateChild<BackgroundLivePreview>(raw.get());
	raw->addWidgets({ livePreview }, 0, 0);
	raw->addDivider();

	raw->addHeader(u"Background mode"_q);
	const auto tile = [=](Background::Mode mode, const QString &label) {
		return SettingsPage::Tile{
			.label = label,
			.paint = [=](QPainter &p, QRect r) {
				Background::PaintPreview(p, r, mode);
				if (mode == Background::Mode::Image && !Background::HasImage()) {
					const auto &icon = st::settingsIconPhotos;
					icon.paint(p, r.x() + (r.width() - icon.width()) / 2, r.y() + (r.height() - icon.height()) / 2, r.right());
				}
			},
			.selected = [=] { return Background::CurrentMode() == mode; },
			.choose = [=] { _backgroundGroup->setValue(int(mode)); },
		};
	};
	raw->addTiles({
		tile(Background::Mode::Gradient, u"Gradient"_q),
		tile(Background::Mode::Plain, u"Plain"_q),
		tile(Background::Mode::Image, Background::HasImage() ? u"Your image"_q : u"Image"_q),
	});
	raw->addButton(&st::menuIconPhotoAccent, u"Choose from File"_q, [=] {
		const auto path = QFileDialog::getOpenFileName(
			this,
			u"Choose a background image"_q,
			QString(),
			u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
		if (!path.isEmpty() && Background::SetImage(path)) {
			RepaintAll();
			NotifySettingsChanged();
		}
		_backgroundGroup->setValue(int(Background::CurrentMode()));
		rebuild();
	});
	if (Background::HasImage()) {
		raw->addHeader(u"Image blur"_q);
		raw->setLastEntryId(u"background.blur"_q);
		raw->addSlider({ 0, 10, 25, 50, 75, 100 }, [] {
			return Background::ImageBlur();
		}, [=](int blur) {
			Background::SetImageBlur(blur);
			RepaintAll();
			NotifySettingsChanged();
			livePreview->update();
			update();
		});
		raw->addDescription(u"Blurs your own background image so messages stay easy to read."_q);
	}
	raw->addDivider();
	raw->addHeader(u"Wallpaper pattern"_q);
	const auto patternTile = [=](Background::PatternMode mode, const QString &label) {
		return SettingsPage::Tile{
			.label = label,
			.paint = [=](QPainter &p, QRect r) {
				Background::PaintPatternPreview(p, r, Background::CurrentMode(), mode);
			},
			.selected = [=] { return Background::CurrentPattern() == mode; },
			.choose = [=] {
				Background::SetPattern(mode);
				RepaintAll();
				NotifySettingsChanged();
				rebuild();
			},
		};
	};
	raw->addTiles({
		patternTile(Background::PatternMode::FollowTheme, u"Follow Theme"_q),
		patternTile(Background::PatternMode::None, u"None"_q),
		patternTile(Background::PatternMode::ForestDoodles, u"Forest"_q),
		patternTile(Background::PatternMode::OceanDoodles, u"Ocean"_q),
		patternTile(Background::PatternMode::ChristmasDoodles, u"Christmas"_q),
	});
	if (Background::EffectivePattern() != Background::PatternMode::None) {
		raw->addHeader(u"Pattern intensity"_q);
		raw->addSlider({ 15, 35, 55, 75, 100 }, [] {
			return Background::PatternIntensity();
		}, [=](int intensity) {
			Background::SetPatternIntensity(intensity);
			RepaintAll();
			NotifySettingsChanged();
			livePreview->update();
			update();
		});
		raw->addHeader(u"Pattern scale"_q);
		raw->addSlider({ 75, 100, 125, 150 }, [] {
			return Background::PatternScale();
		}, [=](int scale) {
			Background::SetPatternScale(scale);
			RepaintAll();
			NotifySettingsChanged();
			livePreview->update();
			update();
		});
	}
	if (Background::CurrentPattern() != Background::PatternMode::FollowTheme
		|| Background::PatternIntensity() != 35
		|| Background::PatternScale() != 100) {
		raw->addButton(nullptr, u"Reset pattern to defaults"_q, [=] {
			Background::ResetPatternDefaults();
			RepaintAll();
			NotifySettingsChanged();
			rebuild();
		});
	}
}

} // namespace Window
