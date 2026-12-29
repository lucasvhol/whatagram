// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/widgets/checkbox.h"
#include "window/background.h"
#include "window/seasonal.h"
#include "window/theme.h"
#include "window/tray.h"

#include <QtCore/QTimer>
#include <QtGui/QIcon>
#include <QtGui/QPainter>

#include <algorithm>
#include <array>
#include <vector>

namespace Window {
namespace {

constexpr auto kScales = std::array{ 100, 125, 150, 175, 200 };

QString BackgroundSummary() {
	switch (Background::CurrentMode()) {
	case Background::Mode::Gradient: return u"Gradient"_q;
	case Background::Mode::Plain: return u"Plain"_q;
	case Background::Mode::Image: return Background::HasImage() ? u"Your image"_q : u"Image"_q;
	}
	return u"Gradient"_q;
}

QString SeasonalSummary() {
	const auto prefs = CurrentSeasonalPrefs();
	switch (prefs.mode) {
	case SeasonalMode::Automatic: return u"Automatic"_q;
	case SeasonalMode::Custom: return SeasonName(prefs.custom);
	case SeasonalMode::Disabled: return u"Disabled"_q;
	}
	return u"Automatic"_q;
}

} // namespace

void SettingsBox::buildAppearancePage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addRow(&st::menuIconPalette, u"Themes"_q, [] {
		return Theme::ThemeName(Theme::Current());
	}, [=] {
		showPage(Page::Themes, true);
	});
	raw->addRow(&st::menuIconPhoto, u"Chat background"_q, [] {
		return BackgroundSummary();
	}, [=] {
		showPage(Page::Background, true);
	});
	raw->addRow(&st::menuIconStar, u"Seasonal customization"_q, [] {
		return SeasonalSummary();
	}, [=] {
		showPage(Page::Seasonal, true);
	});
	raw->addDivider();
	raw->addHeader(u"Display"_q);
	raw->addToggle(&st::menuIconNightMode, u"Night mode"_q, [] { return Theme::NightMode(); }, [=](bool night) {
		QTimer::singleShot(160, this, [=] { Theme::SetNightMode(night); update(); });
	});
	raw->setLastEntryId(u"appearance.night_mode"_q);
	raw->addToggle(&st::menuIconChatBubble, u"Modern look"_q, [] { return ModernLook(); }, [](bool on) {
		SetBool(u"appearance/modern"_q, on);
		Theme::RefreshAppearance();
	});
	raw->setLastEntryId(u"appearance.modern_look"_q);
	raw->addDescription(u"Flat, rounder bubbles with a fine edge."_q);
	raw->addDivider();
	raw->addHeader(u"App icon"_q);
	raw->setLastEntryId(u"appearance.app_icon"_q);
	const auto iconTile = [=](AppIconStyle style, const QString &label) {
		return SettingsPage::Tile{
			.label = label,
			.paint = [icon = QIcon(AppIconResource(style))](QPainter &p, QRect rect) {
				p.fillRect(rect, st::windowBgOver);
				const auto skip = rect.width() / 6;
				icon.paint(&p, rect.marginsRemoved({ skip, skip, skip, skip }));
			},
			.selected = [=] { return SelectedAppIcon() == style; },
			.choose = [=] {
				SetSelectedAppIcon(style);
				update();
			},
		};
	};
	raw->addTiles({
		iconTile(AppIconStyle::Standard, u"Standard"_q),
		iconTile(AppIconStyle::Kawaii, u"Kawaii"_q),
	});
	raw->addDescription(u"Changes the window, taskbar and tray icon, while shortcuts keep the standard one."_q);
	raw->addDivider();
	raw->addHeader(u"Title bar"_q);
	raw->addRadio(u"Integrated title bar"_q, [] { return !NativeWindowFrame(); }, [=] {
		SetBool(u"advanced/native_window_frame"_q, false);
		rebuild();
	});
	raw->setLastEntryId(u"appearance.window_frame"_q);
	raw->addRadio(u"Native Windows title bar"_q, [] { return NativeWindowFrame(); }, [=] {
		SetBool(u"advanced/native_window_frame"_q, true);
		rebuild();
	});
	raw->addDescription(u"Integrated mode blends the title bar with your theme while preserving Windows Snap and resize controls."_q);
	raw->addDivider();
	raw->addHeader(u"Interface scale"_q);
	raw->addToggle(&st::settingsIconScale, u"Default interface scale"_q, [] {
		return SavedScale() == 0;
	}, [=](bool automatic) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, automatic ? 0 : std::max(_scaleGroup->current(), 100));
		NotifySettingsChanged();
		rebuild();
	});
	raw->setLastEntryId(u"appearance.scale"_q);
	if (SavedScale() != 0) {
		raw->addSlider(std::vector<int>(kScales.begin(), kScales.end()), [=] {
			return _scaleGroup->current();
		}, [=](int scale) {
			_scaleGroup->setValue(scale);
		});
	}
	if (_scaleGroup->current() != _scaleAtStart) {
		raw->addButton(&st::settingsIconRestart, u"Restart now to apply"_q, [=] { this->restart(); });
	}
}

} // namespace Window
