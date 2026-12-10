// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/theme_preview.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "window/theme.h"

#include <QtCore/QTimer>

namespace Window {

void SettingsBox::buildThemesPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	const auto chooseTheme = [=](Theme::Kind kind) {
		QTimer::singleShot(160, this, [=] {
			Theme::SetCurrent(kind);
			update();
		});
	};
	raw->addHeader(u"Forest"_q);
	raw->addWidgets({
		new ThemePreviewWidget(raw, {
			Theme::Kind::WhatsAppLight,
			Theme::Kind::Green,
			Theme::Kind::WhatsAppDark,
		}, chooseTheme),
	}, 0, 0);
	raw->addHeader(u"Ocean"_q);
	raw->addWidgets({
		new ThemePreviewWidget(raw, {
			Theme::Kind::Day,
			Theme::Kind::OceanDusk,
			Theme::Kind::Night,
		}, chooseTheme),
	}, 0, 0);
	raw->addHeader(u"Festive themes"_q);
	raw->addWidgets({
		new ThemePreviewWidget(raw, {
			Theme::Kind::Christmas,
			Theme::Kind::NewYear,
			Theme::Kind::Valentine,
			Theme::Kind::Halloween,
		}, chooseTheme),
	}, 0, 0);
	raw->addDivider();
	raw->addToggle(&st::menuIconNightMode, u"Night mode"_q, [] { return Theme::NightMode(); }, [=](bool night) {
		QTimer::singleShot(160, this, [=] { Theme::SetNightMode(night); update(); });
	});
	raw->addToggle(&st::menuIconPalette, u"Modern look"_q, [] { return ModernLook(); }, [](bool on) {
		SetBool(u"appearance/modern"_q, on);
		Theme::RefreshAppearance();
	});
}

} // namespace Window
