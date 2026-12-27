// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/effects/animations.h"

namespace Window {

void SettingsBox::buildPerformancePage(not_null<SettingsPage*> raw) {
	using SettingsInternal::ReadPowerStatus;
	using SettingsInternal::SetBool;

	const auto pwr = ReadPowerStatus();
	const auto powerLabel = !pwr.onBattery
		? u"On AC power"_q
		: pwr.batterySaver
		? (pwr.percent >= 0 ? u"Battery saver active (%1%)"_q.arg(pwr.percent) : u"Battery saver active"_q)
		: (pwr.percent >= 0 ? u"On battery (%1%)"_q.arg(pwr.percent) : u"On battery"_q);
	raw->addHeader(u"Power"_q);
	raw->addRow(nullptr, u"Power status"_q, [powerLabel] { return powerLabel; }, [] {});
	raw->addToggle(nullptr, u"Fewer animations on battery saver"_q, [] {
		return ReduceAnimationsOnBattery();
	}, [](bool on) {
		SetBool(u"advanced/reduce_on_battery"_q, on);
		anim::SetDisabled(!EffectiveAnimationsEnabled());
	});
	raw->addDivider();
	raw->addHeader(u"Animations"_q);
	raw->addToggle(nullptr, u"Interface animations"_q, [] { return AnimationsEnabled(); }, [](bool on) {
		SetBool(u"advanced/animations"_q, on);
		anim::SetDisabled(!EffectiveAnimationsEnabled());
	});
	raw->addToggle(nullptr, u"Animated stickers"_q, [] { return StickerAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/stickers"_q, on);
	});
	raw->addToggle(nullptr, u"Autoplay GIFs"_q, [] { return GifAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/gifs"_q, on);
	});
	raw->addToggle(nullptr, u"Chat effects and transitions"_q, [] { return ChatEffectsAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/chat_effects"_q, on);
	});
}

} // namespace Window
