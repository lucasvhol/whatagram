// SPDX-License-Identifier: GPL-3.0-or-later
//
// Centralized sound pack behavioral resolver, distributable synthesized
// presets, custom local file resolution, and ITU/country call-tone synthesis.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QUrl>

namespace Window {

enum class SoundPack {
	Telegram,
	WhatsApp,
	Custom,
};

enum class SoundEvent {
	MsgIncomingBackground,
	MsgIncomingCurrent,
	MsgOutgoing,
	VoiceMsgOutgoing,
	VoiceSeqNext,
	VoiceSeqEnd,
	CallIncoming,
	CallOutgoingRingback,
	CallBusy,
	CallWaiting,
	CallReconnecting,
	CallConnect,
	CallEnd,
};

enum class MessageAudioKind {
	Plain,
	Mention,
	AudioOrVoice,
	Video,
};

enum class CallToneKind {
	Incoming,
	OutgoingRingback,
	Busy,
	CallWaiting,
	Reconnecting,
	PoorConnection,
};

struct SoundEventContext {
	SoundEvent event = SoundEvent::MsgIncomingBackground;
	MessageAudioKind messageKind = MessageAudioKind::Plain;
	bool isGroup = false;
	bool activeConversation = false;
	bool appFocused = true;
	bool chatMuted = false;
	bool historySync = false;
	QString eventKey; // e.g. "msg:<chat>:<id>" for duplicate suppression
};

struct SoundPreferences {
	SoundPack pack = SoundPack::Telegram;
	bool notificationsPaused = false;
	bool globalSoundEnabled = true;
	bool groupSounds = true;

	// Telegram pack preferences (preserved independently of WhatsApp pack).
	QString telegramSound = u"telegram"_q;
	QString telegramMentionSound = u"pidgin-alert"_q;
	QString telegramAudioSound = u"telegram"_q;
	QString telegramVideoSound = u"telegram"_q;

	// WhatsApp / Custom pack preferences.
	QString waBackgroundSound = u"wa-msg-incoming"_q;
	QString waCurrentSound = u"synth-current"_q;
	QString waMentionSound = u"wa-msg-incoming"_q;
	QString waAudioSound = u"wa-msg-incoming"_q;
	QString waVideoSound = u"wa-msg-incoming"_q;
	bool waInChatSounds = true;
	bool waOutgoingSound = true;
	bool waVoiceSendSound = true;
	bool waVoiceSeqSounds = true;
	QString waOutgoingChoice = u"synth-sent"_q;
	QString waVoiceSendChoice = u"synth-voice-send"_q;
	QString waVoiceSeqNextChoice = u"synth-voice-next"_q;
	QString waVoiceSeqEndChoice = u"synth-voice-end"_q;
	QString waCallRingtoneChoice = u"wa-call-incoming"_q;
	QString waCallHangupChoice = u"tg-call-end"_q;
};

struct SoundResolution {
	bool play = false;
	QString choice;
};

class SoundBackend {
public:
	virtual ~SoundBackend() = default;
	virtual void playOnce(const QUrl &url, bool preview) = 0;
	virtual void playLoop(const QUrl &url, double volume) = 0;
	virtual void stopLoop() = 0;
};

// Pure eligibility + asset resolution (testable without audio hardware).
[[nodiscard]] SoundResolution ResolveSoundEvent(
	const SoundEventContext &ctx,
	const SoundPreferences &prefs);

[[nodiscard]] SoundPreferences LoadSoundPreferences();
[[nodiscard]] SoundPack CurrentSoundPack();
void SetCurrentSoundPack(SoundPack pack);

// Test hooks.
void SetSoundBackendForTesting(SoundBackend *backend);
void ResetSoundDeduplicationForTesting();

// Triggers an application sound event through policy, deduplication, and
// asset resolution. Returns true if playback was dispatched.
bool TriggerSoundEvent(
	const SoundEventContext &ctx,
	const SoundPreferences *overridePrefs = nullptr);

// Plays a specific choice directly (used for settings previews).
void PlaySound(const QString &choice, bool preview = false);

// Human-readable name for settings lists.
[[nodiscard]] QString SoundName(const QString &choice);
[[nodiscard]] QStringList AvailableSoundPresets(SoundPack pack);
[[nodiscard]] QUrl ResolveSoundUrl(const QString &choice);

// Synthesized WAV generators (exposed for deterministic verification).
[[nodiscard]] QByteArray GeneratePresetNotificationWav(const QString &choice);
[[nodiscard]] QByteArray GenerateCallToneWav(
	CallToneKind kind,
	const QString &selfPhoneDigits = {});
[[nodiscard]] QString MatchRingbackCountryCode(const QString &selfPhoneDigits);

// Looping call-tone lifecycle.
void PlayCallTone(CallToneKind kind, const QString &selfPhoneDigits = {});
void PlayCallTone(bool incoming, const QString &selfPhoneDigits = {});
void StopCallTone();

} // namespace Window
