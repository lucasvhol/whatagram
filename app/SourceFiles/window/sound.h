// SPDX-License-Identifier: GPL-3.0-or-later
//
// Centralized notification & call sound architecture:
//   1. Event eligibility and unified playback policy (pack-independent).
//   2. Sound pack definitions and asset mappings (Telegram, WhatsApp, Whatagram, Custom).
//   3. User preferences, custom overrides, and legacy migration.
//   4. Audio resource resolution (Qt resources, ITU/country ringback synthesis, local files).
//   5. Audio playback and looping lifecycle.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QUrl>
#include <functional>

namespace Window {

enum class SoundPack {
	Telegram,
	WhatagramDay,
	WhatagramNight,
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

enum class SoundCategory {
	IncomingMessage,
	IncomingCall,
	CallRingback,
	CallBusy,
	CallConnected,
	CallEnded,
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

	// Pack-independent optional interaction preferences (off by default).
	bool inChatSounds = false;
	bool outgoingSound = false;
	bool voiceSendSound = false;
	bool voiceSeqSounds = false;

	// Custom pack selections (preserved across pack switches).
	QString customMessageSound = u"tg-message"_q;
	QString customCallIncoming = u"tg-call-incoming"_q;
	QString customCallRingback = u"tg-call-ringback"_q;
	QString customCallBusy = u"tg-call-busy"_q;
	QString customCallConnected = u"tg-call-connected"_q;
	QString customCallEnded = u"tg-call-ended"_q;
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

// Pack asset mapping for the 6 primary sound events.
[[nodiscard]] QString PackSoundChoice(SoundPack pack, SoundCategory category);

[[nodiscard]] SoundPreferences LoadSoundPreferences();
[[nodiscard]] SoundPack CurrentSoundPack();
void SetCurrentSoundPack(SoundPack pack);

// What the packs are called in the app. The one with Telegram Desktop's sounds
// is "Classic" (its sounds are credited in docs/THIRD_PARTY.md).
[[nodiscard]] QString SoundPackName(SoundPack pack);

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
void PreviewSound(const QString &choice, std::function<void()> onStopped = {});
void StopSoundPreview();

// Human-readable name and context-aware presets for settings lists.
[[nodiscard]] QString SoundName(const QString &choice);
[[nodiscard]] QStringList AvailableSoundPresets(SoundCategory category);
[[nodiscard]] QStringList AllBuiltInSoundPresets();
[[nodiscard]] QUrl ResolveSoundUrl(const QString &choice);

// Synthesized WAV generators (exposed for deterministic verification).
[[nodiscard]] QByteArray GenerateCallToneWav(
	CallToneKind kind,
	const QString &selfPhoneDigits = {});
[[nodiscard]] QString MatchRingbackCountryCode(const QString &selfPhoneDigits);

// Looping call-tone lifecycle.
void PlayCallTone(CallToneKind kind, const QString &selfPhoneDigits = {});
void PlayCallTone(bool incoming, const QString &selfPhoneDigits = {});
void StopCallTone();

} // namespace Window
