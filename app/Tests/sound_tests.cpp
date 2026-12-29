// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"
#include "window/sound.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QSettings>
#include <QtCore/QTemporaryDir>
#include <QtTest/QtTest>

namespace {

class MockSoundBackend final : public Window::SoundBackend {
public:
	struct PlayCall {
		QUrl url;
		bool preview = false;
	};

	void playOnce(const QUrl &url, bool preview) override {
		onceCalls.push_back({ url, preview });
	}
	void playLoop(const QUrl &url, double volume) override {
		loopCalls.push_back({ url, volume });
	}
	void stopLoop() override {
		++stopCalls;
	}

	void reset() {
		onceCalls.clear();
		loopCalls.clear();
		stopCalls = 0;
	}

	std::vector<PlayCall> onceCalls;
	std::vector<std::pair<QUrl, double>> loopCalls;
	int stopCalls = 0;
};

} // namespace

class SoundTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void initTestCase() {
		_tempDir = std::make_unique<QTemporaryDir>();
		QVERIFY(_tempDir->isValid());
		qputenv("WHATAGRAM_DATA_DIR", _tempDir->path().toUtf8());
	}

	void init() {
		Window::SetSoundBackendForTesting(&_backend);
		_backend.reset();
		Window::ResetSoundDeduplicationForTesting();
		QFile::remove(_tempDir->path() + u"/settings.ini"_q);
		Core::SettingsFile().sync();
	}

	void cleanup() {
		Window::SetSoundBackendForTesting(nullptr);
	}

	void unifiedPolicyAcrossPredefinedPacks() {
		for (const auto pack : {
			Window::SoundPack::Telegram,
			Window::SoundPack::WhatagramDay,
			Window::SoundPack::WhatagramNight,
		}) {
			Window::SoundPreferences prefs;
			prefs.pack = pack;

			// 1. Background incoming message plays the pack's incoming message asset.
			{
				Window::SoundEventContext ctx{
					.event = Window::SoundEvent::MsgIncomingBackground,
					.activeConversation = false,
				};
				const auto r = Window::ResolveSoundEvent(ctx, prefs);
				QVERIFY(r.play);
				QCOMPARE(r.choice, Window::PackSoundChoice(pack, Window::SoundCategory::IncomingMessage));
			}

			// 2. Active & focused conversation suppresses incoming message sound by default.
			{
				Window::SoundEventContext ctx{
					.event = Window::SoundEvent::MsgIncomingCurrent,
					.activeConversation = true,
					.appFocused = true,
				};
				QVERIFY(!Window::ResolveSoundEvent(ctx, prefs).play);

				auto withInChat = prefs;
				withInChat.inChatSounds = true;
				QVERIFY(Window::ResolveSoundEvent(ctx, withInChat).play);
			}

			// 3. Outgoing, voice send, and voice sequence sounds are off by default across all packs.
			for (const auto ev : {
				Window::SoundEvent::MsgOutgoing,
				Window::SoundEvent::VoiceMsgOutgoing,
				Window::SoundEvent::VoiceSeqNext,
				Window::SoundEvent::VoiceSeqEnd,
			}) {
				QVERIFY(!Window::ResolveSoundEvent({ .event = ev }, prefs).play);
			}

			// 4. Historical sync, muted chats, paused notifications -> silence in all packs.
			QVERIFY(!Window::ResolveSoundEvent({
				.event = Window::SoundEvent::MsgIncomingBackground,
				.historySync = true,
			}, prefs).play);
			QVERIFY(!Window::ResolveSoundEvent({
				.event = Window::SoundEvent::MsgIncomingBackground,
				.chatMuted = true,
			}, prefs).play);

			auto paused = prefs;
			paused.notificationsPaused = true;
			QVERIFY(!Window::ResolveSoundEvent({
				.event = Window::SoundEvent::MsgIncomingBackground,
			}, paused).play);
		}
	}

	void allEighteenPrimaryAssetsResolveAndExist() {
		for (const auto pack : {
			Window::SoundPack::Telegram,
			Window::SoundPack::WhatagramDay,
			Window::SoundPack::WhatagramNight,
		}) {
			for (const auto cat : {
				Window::SoundCategory::IncomingMessage,
				Window::SoundCategory::IncomingCall,
				Window::SoundCategory::CallRingback,
				Window::SoundCategory::CallBusy,
				Window::SoundCategory::CallConnected,
				Window::SoundCategory::CallEnded,
			}) {
				const auto choice = Window::PackSoundChoice(pack, cat);
				const auto url = Window::ResolveSoundUrl(choice);
				QVERIFY2(url.isValid() && !url.isEmpty(), qPrintable(choice));
				QVERIFY2(url.scheme() == u"qrc"_q, qPrintable(url.toString()));
				const auto qrcPath = u":"_q + url.path();
				QVERIFY2(QFile::exists(qrcPath), qPrintable(qrcPath));
			}
		}
	}

	void duplicateSuppressionAndIntentionalSilence() {
		Window::SoundPreferences prefs;
		prefs.pack = Window::SoundPack::WhatagramDay;

		Window::SoundEventContext dupCtx{
			.event = Window::SoundEvent::MsgIncomingBackground,
			.eventKey = u"msg:chat1:id1"_q,
		};
		QVERIFY(Window::TriggerSoundEvent(dupCtx, &prefs));
		QVERIFY(!Window::TriggerSoundEvent(dupCtx, &prefs));
		QCOMPARE(_backend.onceCalls.size(), size_t(1));

		_backend.reset();
		Window::SoundPreferences customNone;
		customNone.pack = Window::SoundPack::Custom;
		customNone.customMessageSound = u"none"_q;
		Window::SoundEventContext ctx{ .event = Window::SoundEvent::MsgIncomingBackground };
		QVERIFY(!Window::TriggerSoundEvent(ctx, &customNone));
		QCOMPARE(_backend.onceCalls.size(), size_t(0));
	}

	// The Custom list names each sound after the pack it comes from.
	void soundNamesFollowTheirPack() {
		QCOMPARE(Window::SoundPackName(Window::SoundPack::Telegram), u"Classic"_q);
		for (const auto pack : {
			Window::SoundPack::Telegram,
			Window::SoundPack::WhatagramDay,
			Window::SoundPack::WhatagramNight,
		}) {
			for (const auto category : {
				Window::SoundCategory::IncomingMessage,
				Window::SoundCategory::IncomingCall,
				Window::SoundCategory::CallRingback,
				Window::SoundCategory::CallBusy,
				Window::SoundCategory::CallConnected,
				Window::SoundCategory::CallEnded,
			}) {
				const auto name = Window::SoundName(Window::PackSoundChoice(pack, category));
				QVERIFY2(name.startsWith(Window::SoundPackName(pack) + u' '), qPrintable(name));
			}
		}
	}

	void packSwitchingAndLegacyMigration() {
		QSettings s(_tempDir->path() + u"/settings.ini"_q, QSettings::IniFormat);
		s.setValue(u"notifications/sound_pack"_q, u"whatsapp"_q);
		s.setValue(u"notifications/wa_message_sound"_q, u"pidgin"_q);
		s.sync();

		// Removed WhatsApp / legacy Whatagram packs deterministically migrate to Ocean.
		QCOMPARE(Window::CurrentSoundPack(), Window::SoundPack::WhatagramDay);

		s.setValue(u"notifications/sound_pack"_q, u"whatagram"_q);
		s.sync();
		QCOMPARE(Window::CurrentSoundPack(), Window::SoundPack::WhatagramDay);

		// Legacy WhatsApp custom choices migrate to their Ocean equivalents.
		QCOMPARE(Window::ResolveSoundUrl(u"wa-message"_q), Window::ResolveSoundUrl(u"wg-day-message"_q));
		QCOMPARE(Window::ResolveSoundUrl(u"wa-call-incoming"_q), Window::ResolveSoundUrl(u"wg-day-call-incoming"_q));

		// Legacy Pidgin sound still resolves for backward compatibility.
		const auto pidginUrl = Window::ResolveSoundUrl(u"pidgin"_q);
		QVERIFY(pidginUrl.isValid());
		QVERIFY(QFile::exists(u":"_q + pidginUrl.path()));

		Window::SetCurrentSoundPack(Window::SoundPack::WhatagramNight);
		auto pNight = Window::LoadSoundPreferences();
		QCOMPARE(pNight.pack, Window::SoundPack::WhatagramNight);
		QCOMPARE(pNight.customMessageSound, u"pidgin"_q);

		Window::SetCurrentSoundPack(Window::SoundPack::Custom);
		auto pCustom = Window::LoadSoundPreferences();
		QCOMPARE(pCustom.pack, Window::SoundPack::Custom);
		QCOMPARE(pCustom.customMessageSound, u"pidgin"_q);
	}

	void pauseExpirationClearsAutomatically() {
		QSettings s(_tempDir->path() + u"/settings.ini"_q, QSettings::IniFormat);
		s.setValue(u"notifications/paused"_q, true);
		s.setValue(u"notifications/paused_until"_q, QDateTime::currentSecsSinceEpoch() - 10);
		s.sync();

		const auto prefs = Window::LoadSoundPreferences();
		QVERIFY(!prefs.notificationsPaused);
	}

	void callTonesCountryRingbackAndBusyLifecycle() {
		QCOMPARE(Window::MatchRingbackCountryCode(u"919876543210@s.whatsapp.net"_q), u"91"_q);
		QCOMPARE(Window::MatchRingbackCountryCode(u"971501234567@s.whatsapp.net"_q), u"971"_q);
		QCOMPARE(Window::MatchRingbackCountryCode(u"447700900123@s.whatsapp.net"_q), u"44"_q);
		QCOMPARE(Window::MatchRingbackCountryCode(u""_q), u"1"_q);

		for (const auto kind : {
			Window::CallToneKind::Incoming,
			Window::CallToneKind::OutgoingRingback,
			Window::CallToneKind::Busy,
			Window::CallToneKind::CallWaiting,
			Window::CallToneKind::Reconnecting,
			Window::CallToneKind::PoorConnection,
		}) {
			const auto wav = Window::GenerateCallToneWav(kind, u"447700900123"_q);
			QVERIFY(wav.size() > 44);
			QCOMPARE(wav.left(4), QByteArray("RIFF"));
			QCOMPARE(wav.mid(8, 4), QByteArray("WAVE"));
		}

		// Incoming call loops; Busy plays once (non-looping) and stops any active loop.
		Window::PlayCallTone(Window::CallToneKind::Incoming);
		QCOMPARE(_backend.loopCalls.size(), size_t(1));
		Window::PlayCallTone(Window::CallToneKind::Busy);
		QCOMPARE(_backend.onceCalls.size(), size_t(1));
		QVERIFY(_backend.stopCalls >= 1);
		Window::StopCallTone();
		QVERIFY(_backend.stopCalls >= 2);
	}

private:
	std::unique_ptr<QTemporaryDir> _tempDir;
	MockSoundBackend _backend;
};

QTEST_MAIN(SoundTests)
#include "sound_tests.moc"
