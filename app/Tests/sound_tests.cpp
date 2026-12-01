// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/sound.h"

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
		qputenv("TELEZAP_DATA_DIR", _tempDir->path().toUtf8());
	}

	void init() {
		Window::SetSoundBackendForTesting(&_backend);
		_backend.reset();
		Window::ResetSoundDeduplicationForTesting();
	}

	void cleanup() {
		Window::SetSoundBackendForTesting(nullptr);
	}

	void soundPackBehavioralFidelityMatrix() {
		Window::SoundPreferences tg;
		tg.pack = Window::SoundPack::Telegram;
		tg.telegramSound = u"telegram"_q;

		Window::SoundPreferences wa;
		wa.pack = Window::SoundPack::WhatsApp;
		wa.waBackgroundSound = u"synth-bg"_q;
		wa.waCurrentSound = u"synth-current"_q;
		wa.waInChatSounds = true;
		wa.waOutgoingSound = true;
		wa.waVoiceSendSound = true;
		wa.waVoiceSeqSounds = true;

		// 1. Eligible background incoming message
		{
			Window::SoundEventContext ctx{
				.event = Window::SoundEvent::MsgIncomingBackground,
				.activeConversation = false,
			};
			const auto rt = Window::ResolveSoundEvent(ctx, tg);
			QVERIFY(rt.play);
			QCOMPARE(rt.choice, u"telegram"_q);

			const auto rw = Window::ResolveSoundEvent(ctx, wa);
			QVERIFY(rw.play);
			QCOMPARE(rw.choice, u"synth-bg"_q);
		}

		// 2. Incoming message in active focused conversation
		{
			Window::SoundEventContext ctx{
				.event = Window::SoundEvent::MsgIncomingCurrent,
				.activeConversation = true,
				.appFocused = true,
			};
			QVERIFY(!Window::ResolveSoundEvent(ctx, tg).play); // Telegram suppresses active read chat

			const auto rw = Window::ResolveSoundEvent(ctx, wa);
			QVERIFY(rw.play);
			QCOMPARE(rw.choice, u"synth-current"_q);

			auto waOff = wa;
			waOff.waInChatSounds = false;
			QVERIFY(!Window::ResolveSoundEvent(ctx, waOff).play); // Intentional silence, no fallback
		}

		// 3. Outgoing message & voice message acks
		{
			Window::SoundEventContext msgOut{ .event = Window::SoundEvent::MsgOutgoing };
			Window::SoundEventContext voiceOut{ .event = Window::SoundEvent::VoiceMsgOutgoing };
			QVERIFY(!Window::ResolveSoundEvent(msgOut, tg).play);
			QVERIFY(!Window::ResolveSoundEvent(voiceOut, tg).play);

			const auto rwMsg = Window::ResolveSoundEvent(msgOut, wa);
			const auto rwVoice = Window::ResolveSoundEvent(voiceOut, wa);
			QVERIFY(rwMsg.play && rwMsg.choice == u"synth-sent"_q);
			QVERIFY(rwVoice.play && rwVoice.choice == u"synth-voice-send"_q);
		}

		// 4. Voice sequence transition & natural end
		{
			Window::SoundEventContext next{ .event = Window::SoundEvent::VoiceSeqNext };
			Window::SoundEventContext end{ .event = Window::SoundEvent::VoiceSeqEnd };
			QVERIFY(!Window::ResolveSoundEvent(next, tg).play);
			QVERIFY(!Window::ResolveSoundEvent(end, tg).play);

			const auto rn = Window::ResolveSoundEvent(next, wa);
			const auto re = Window::ResolveSoundEvent(end, wa);
			QVERIFY(rn.play && rn.choice == u"synth-voice-next"_q);
			QVERIFY(re.play && re.choice == u"synth-voice-end"_q);
		}

		// 5. Historical sync -> silence in both packs
		{
			Window::SoundEventContext syncCtx{
				.event = Window::SoundEvent::MsgIncomingBackground,
				.historySync = true,
			};
			QVERIFY(!Window::ResolveSoundEvent(syncCtx, tg).play);
			QVERIFY(!Window::ResolveSoundEvent(syncCtx, wa).play);
		}

		// 6. Muted conversation -> silence in both packs
		{
			Window::SoundEventContext mutedCtx{
				.event = Window::SoundEvent::MsgIncomingBackground,
				.chatMuted = true,
			};
			QVERIFY(!Window::ResolveSoundEvent(mutedCtx, tg).play);
			QVERIFY(!Window::ResolveSoundEvent(mutedCtx, wa).play);
		}

		// 7. Duplicate backend event prevention
		{
			Window::SoundEventContext dupCtx{
				.event = Window::SoundEvent::MsgOutgoing,
				.eventKey = u"out:chat1:id1"_q,
			};
			QVERIFY(Window::TriggerSoundEvent(dupCtx, &wa));
			QVERIFY(!Window::TriggerSoundEvent(dupCtx, &wa));
			QCOMPARE(_backend.onceCalls.size(), size_t(1));
		}

		// 8. Intentional silence choice ("none") never triggers fallback
		{
			_backend.reset();
			auto tgNone = tg;
			tgNone.telegramSound = u"none"_q;
			Window::SoundEventContext ctx{ .event = Window::SoundEvent::MsgIncomingBackground };
			QVERIFY(!Window::TriggerSoundEvent(ctx, &tgNone));
			QCOMPARE(_backend.onceCalls.size(), size_t(0));
		}
	}

	void packSwitchingPreservesIndependentPreferences() {
		QSettings s(_tempDir->path() + u"/settings.ini"_q, QSettings::IniFormat);
		s.setValue(u"notifications/message_sound"_q, u"pidgin"_q);
		s.setValue(u"notifications/wa_message_sound"_q, u"synth-alert-04"_q);
		s.sync();

		Window::SetCurrentSoundPack(Window::SoundPack::WhatsApp);
		auto pWa = Window::LoadSoundPreferences();
		QCOMPARE(pWa.pack, Window::SoundPack::WhatsApp);
		QCOMPARE(pWa.waBackgroundSound, u"wa-msg-incoming"_q);
		QCOMPARE(pWa.waCallRingtoneChoice, u"wa-call-incoming"_q);

		Window::SetCurrentSoundPack(Window::SoundPack::Telegram);
		auto pTg = Window::LoadSoundPreferences();
		QCOMPARE(pTg.pack, Window::SoundPack::Telegram);
		QCOMPARE(pTg.telegramSound, u"pidgin"_q);

		Window::SetCurrentSoundPack(Window::SoundPack::Custom);
		auto pCustom = Window::LoadSoundPreferences();
		QCOMPARE(pCustom.pack, Window::SoundPack::Custom);
		QCOMPARE(pCustom.waBackgroundSound, u"synth-alert-04"_q);
		QCOMPARE(pCustom.telegramSound, u"pidgin"_q);
	}

	void generatedCallTonesAndCountryRingback() {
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

		for (int i = 1; i <= 10; ++i) {
			const auto id = u"synth-alert-%1"_q.arg(i, 2, 10, QChar('0'));
			const auto wav = Window::GeneratePresetNotificationWav(id);
			QVERIFY(wav.size() > 44);
			QCOMPARE(wav.left(4), QByteArray("RIFF"));
		}

		Window::PlayCallTone(Window::CallToneKind::Incoming);
		QCOMPARE(_backend.loopCalls.size(), size_t(1));
		Window::StopCallTone();
		QVERIFY(_backend.stopCalls >= 1);
	}

private:
	std::unique_ptr<QTemporaryDir> _tempDir;
	MockSoundBackend _backend;
};

QTEST_MAIN(SoundTests)
#include "sound_tests.moc"
