// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/sound_pack_selector.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "window/sound.h"

#include <QtWidgets/QFileDialog>

namespace Window {

void SettingsBox::buildSoundsPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	if (!NotificationSound()) {
		raw->addHeader(u"Sounds"_q);
		raw->addDescription(u"Sounds are off for the whole app."_q);
		raw->addButton(&st::menuIconUnmute, u"Turn sounds on"_q, [=] {
			SetBool(u"notifications/sound"_q, true);
			rebuild();
		});
	}
	if (NotificationSound()) {
		raw->addHeader(u"Sound pack"_q);
		raw->addWidgets({ new SoundPackSelector(raw, true, [=] { rebuild(); }) }, 0, 0);
		const auto prefs = LoadSoundPreferences();
		if (prefs.pack == SoundPack::Custom) {
			raw->addHeader(u"Custom sounds"_q);
			raw->addRow(nullptr, u"Incoming message"_q, [=] {
				return SoundName(LoadSoundPreferences().customMessageSound);
			}, [=] {
				_soundTarget = SoundTarget::IncomingMessage;
				_allSoundsExpanded = false;
				showPage(Page::SoundChoice, true);
			});
			raw->addRow(nullptr, u"Incoming call"_q, [=] {
				return SoundName(LoadSoundPreferences().customCallIncoming);
			}, [=] {
				_soundTarget = SoundTarget::IncomingCall;
				_allSoundsExpanded = false;
				showPage(Page::SoundChoice, true);
			});
			raw->addRow(nullptr, _callSoundsExpanded ? u"Fewer call sounds"_q : u"More call sounds"_q, nullptr, [=] {
				_callSoundsExpanded = !_callSoundsExpanded;
				rebuild();
			});
			if (_callSoundsExpanded) {
				raw->addRow(nullptr, u"Call ringback"_q, [=] {
					return SoundName(LoadSoundPreferences().customCallRingback);
				}, [=] {
					_soundTarget = SoundTarget::CallRingback;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
				raw->addRow(nullptr, u"Call busy"_q, [=] {
					return SoundName(LoadSoundPreferences().customCallBusy);
				}, [=] {
					_soundTarget = SoundTarget::CallBusy;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
				raw->addRow(nullptr, u"Call connected"_q, [=] {
					return SoundName(LoadSoundPreferences().customCallConnected);
				}, [=] {
					_soundTarget = SoundTarget::CallConnected;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
				raw->addRow(nullptr, u"Call ended"_q, [=] {
					return SoundName(LoadSoundPreferences().customCallEnded);
				}, [=] {
					_soundTarget = SoundTarget::CallEnded;
					_allSoundsExpanded = false;
					showPage(Page::SoundChoice, true);
				});
			}
		}
		raw->addDivider();
		raw->addHeader(u"Sound preferences"_q);
		raw->addToggle(nullptr, u"Sounds for group messages"_q, [] { return GroupSounds(); }, [](bool on) {
			SetBool(u"notifications/group_sounds"_q, on);
		});
		raw->addToggle(nullptr, u"Sounds in active conversations"_q, [] {
			return LoadSoundPreferences().inChatSounds;
		}, [](bool on) {
			SetBool(u"notifications/in_chat_sounds"_q, on);
		});
		raw->addToggle(nullptr, u"Outgoing message sounds"_q, [] {
			return LoadSoundPreferences().outgoingSound;
		}, [](bool on) {
			SetBool(u"notifications/outgoing_sound"_q, on);
		});
		raw->addToggle(nullptr, u"Voice interaction sounds"_q, [] {
			const auto p = LoadSoundPreferences();
			return p.voiceSendSound || p.voiceSeqSounds;
		}, [](bool on) {
			SetBool(u"notifications/voice_send_sound"_q, on);
			SetBool(u"notifications/voice_seq_sounds"_q, on);
		});
		raw->addHeader(u"Sound volume"_q);
		raw->addSlider({ 25, 50, 75, 100 }, [] { return NotificationVolume(); }, [](int vol) {
			auto settings = Settings();
			settings.setValue(u"notifications/volume"_q, vol);
			NotifySettingsChanged();
		});
	}
	raw->addDivider();
	raw->addToggle(&st::menuIconSoundOn, u"Sticker sounds"_q, [] { return StickerSounds(); }, [](bool on) {
		SetBool(u"stickers/sounds"_q, on);
	});
	raw->setLastEntryId(u"sounds.stickers"_q);
}

void SettingsBox::buildSoundChoicePage(not_null<SettingsPage*> raw) {
	using SettingsInternal::Settings;

	const auto category = [&] {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return SoundCategory::IncomingCall;
		case SoundTarget::CallRingback: return SoundCategory::CallRingback;
		case SoundTarget::CallBusy: return SoundCategory::CallBusy;
		case SoundTarget::CallConnected: return SoundCategory::CallConnected;
		case SoundTarget::CallEnded: return SoundCategory::CallEnded;
		default: return SoundCategory::IncomingMessage;
		}
	}();
	const auto key = [&] {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return u"notifications/custom_call_incoming"_q;
		case SoundTarget::CallRingback: return u"notifications/custom_call_ringback"_q;
		case SoundTarget::CallBusy: return u"notifications/custom_call_busy"_q;
		case SoundTarget::CallConnected: return u"notifications/custom_call_connected"_q;
		case SoundTarget::CallEnded: return u"notifications/custom_call_ended"_q;
		default: return u"notifications/custom_message_sound"_q;
		}
	}();
	const auto current = [=] {
		const auto prefs = LoadSoundPreferences();
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return prefs.customCallIncoming;
		case SoundTarget::CallRingback: return prefs.customCallRingback;
		case SoundTarget::CallBusy: return prefs.customCallBusy;
		case SoundTarget::CallConnected: return prefs.customCallConnected;
		case SoundTarget::CallEnded: return prefs.customCallEnded;
		default: return prefs.customMessageSound;
		}
	};
	const auto choose = [=](const QString &value) {
		auto settings = Settings();
		settings.setValue(key, value);
		NotifySettingsChanged();
		PlaySound(value, true);
	};
	const auto header = [&] {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return u"For incoming calls"_q;
		case SoundTarget::CallRingback: return u"For outgoing ringback"_q;
		case SoundTarget::CallBusy: return u"For busy tone"_q;
		case SoundTarget::CallConnected: return u"For call connected"_q;
		case SoundTarget::CallEnded: return u"For call ended"_q;
		default: return u"For incoming messages"_q;
		}
	}();
	raw->addHeader(header);
	const auto presets = AvailableSoundPresets(category);
	for (const auto &value : presets) {
		raw->addRadio(SoundName(value), [=] { return current() == value; }, [=] { choose(value); });
	}
	const auto custom = [=] {
		const auto value = current();
		return !presets.contains(value) && (!_allSoundsExpanded || !AllBuiltInSoundPresets().contains(value));
	};
	if (custom()) {
		raw->addRadio(SoundName(current()), custom, [=] { PlaySound(current(), true); });
	}
	raw->addRow(nullptr, _allSoundsExpanded ? u"Show fewer sounds"_q : u"Show all sounds"_q, nullptr, [=] {
		_allSoundsExpanded = !_allSoundsExpanded;
		rebuild();
	});
	if (_allSoundsExpanded) {
		for (const auto &value : AllBuiltInSoundPresets()) {
			if (!presets.contains(value)) {
				raw->addRadio(SoundName(value), [=] { return current() == value; }, [=] { choose(value); });
			}
		}
	}
	raw->addButton(&st::settingsIconChooseSound, u"Choose from file"_q, [=] {
		const auto path = QFileDialog::getOpenFileName(
			this,
			u"Choose a sound"_q,
			QString(),
			u"Sounds (*.ogg *.wav *.mp3 *.m4a *.flac)"_q);
		if (!path.isEmpty()) {
			choose(path);
			showPage(Page::SoundChoice, false);
		}
	});
}

} // namespace Window
