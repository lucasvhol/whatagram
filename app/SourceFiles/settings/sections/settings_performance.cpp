// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/effects/animations.h"
#include "ui/qt_object_factory.h"
#include "window/confirm_box.h"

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
	raw->addRow(&st::menuIconPowerUsage, u"Power status"_q, [powerLabel] { return powerLabel; }, [] {});
	raw->addToggle(nullptr, u"Reduce animations when battery saver is on"_q, [] {
		return ReduceAnimationsOnBattery();
	}, [](bool on) {
		SetBool(u"advanced/reduce_on_battery"_q, on);
		anim::SetDisabled(!EffectiveAnimationsEnabled());
	});
	raw->addDivider();
	raw->addHeader(u"Animation style"_q);
	raw->setLastEntryId(u"performance.animation_style"_q);
	const auto chooseStyle = [=](bool telegram) {
		if (TelegramAnimationStyle() == telegram) {
			return;
		}
		SetBool(u"advanced/telegram_animations"_q, telegram);
		update();
		Ui::CreateChild<ConfirmBox>(window(), u"Animation style"_q,
			u"The new animation style applies after Whatagram restarts. Restart now?"_q,
			u"Restart"_q, crl::guard(this, [=] { restart(); }));
	};
	raw->addRadio(u"Whatagram"_q, [] { return !TelegramAnimationStyle(); }, [=] { chooseStyle(false); });
	raw->addRadio(u"Telegram"_q, [] { return TelegramAnimationStyle(); }, [=] { chooseStyle(true); });
	raw->addDescription(u"Telegram: windows and boxes fade like in Telegram Desktop (a cached image, never the live window), and what Telegram does at once happens at once here. Applies after a restart."_q);
	raw->addDivider();
	raw->addHeader(u"Animations"_q);
	raw->addToggle(&st::menuIconPowerUsage, u"Interface animations"_q, [] { return AnimationsEnabled(); }, [](bool on) {
		SetBool(u"advanced/animations"_q, on);
		anim::SetDisabled(!EffectiveAnimationsEnabled());
	});
	raw->addToggle(nullptr, u"Animated stickers"_q, [] { return StickerAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/stickers"_q, on);
	});
	raw->addToggle(nullptr, u"Autoplay GIFs"_q, [] { return GifAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/gifs"_q, on);
	});
	raw->addToggle(nullptr, u"Chat effects & transitions"_q, [] { return ChatEffectsAnimationsEnabled(); }, [](bool on) {
		SetBool(u"animations/chat_effects"_q, on);
	});
}

} // namespace Window
