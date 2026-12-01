// SPDX-License-Identifier: GPL-3.0-or-later
//
// Country-specific ringback table and busy/call-waiting/reconnect/poor-connection
// tone synthesis adapted from whatSnap (MIT, commit 2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e,
// src/audio/ringback.rs). Clean-room synthesized presets are used for WhatsApp-style
// pack defaults because redistribution rights for proprietary WhatsApp .ogg assets
// in whatSnap/sounds could not be established (see third_party/Resources/PROVENANCE.md).
#include "window/sound.h"

#include "core/application.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QDebug>
#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QSettings>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QSoundEffect>

#include <algorithm>
#include <cmath>
#include <deque>
#include <memory>
#include <vector>

namespace Window {
namespace {

constexpr auto kRate = 44100;
constexpr auto kDedupWindowMs = 5000;
constexpr auto kMaxDedupEntries = 256;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QByteArray Wav(const std::vector<int16_t> &samples) {
	auto wav = QByteArray();
	const auto dataSize = int(samples.size() * 2);
	wav.reserve(44 + dataSize);
	const auto u32 = [&](uint32_t v) {
		v = qToLittleEndian(v);
		wav.append(reinterpret_cast<const char*>(&v), 4);
	};
	const auto u16 = [&](uint16_t v) {
		v = qToLittleEndian(v);
		wav.append(reinterpret_cast<const char*>(&v), 2);
	};
	wav.append("RIFF");
	u32(36 + dataSize);
	wav.append("WAVEfmt ");
	u32(16);
	u16(1);
	u16(1);
	u32(kRate);
	u32(kRate * 2);
	u16(2);
	u16(16);
	wav.append("data");
	u32(dataSize);
	for (const auto sample : samples) {
		u16(uint16_t(sample));
	}
	return wav;
}

struct RingbackSpec {
	const char *prefix;
	int f1;
	int f2;
	bool modulated;
	std::initializer_list<int> cadenceMs;
};

// ITU / national dialing-code ringback table (adapted from whatSnap src/audio/ringback.rs).
const RingbackSpec kRingbacks[] = {
	{ "1", 440, 480, false, { 2000, 4000 } },
	{ "20", 425, 50, true, { 2000, 1000 } },
	{ "213", 425, 0, false, { 1500, 3500 } },
	{ "216", 425, 0, false, { 1200, 4600 } },
	{ "220", 425, 0, false, { 1000, 4000 } },
	{ "221", 400, 0, false, { 1700, 3300 } },
	{ "222", 425, 0, false, { 1500, 3500 } },
	{ "223", 425, 0, false, { 1700, 3300 } },
	{ "224", 450, 0, false, { 400, 200 } },
	{ "225", 450, 0, false, { 1000, 4000 } },
	{ "226", 425, 0, false, { 1000, 4000 } },
	{ "227", 440, 0, false, { 1700, 3300 } },
	{ "229", 440, 0, false, { 1500, 3500 } },
	{ "230", 425, 0, false, { 1000, 4000 } },
	{ "231", 425, 0, false, { 1000, 4000 } },
	{ "232", 425, 0, false, { 1000, 4000 } },
	{ "233", 400, 0, false, { 1000, 4000 } },
	{ "234", 400, 0, false, { 2000, 4000 } },
	{ "236", 425, 0, false, { 1700, 3300 } },
	{ "237", 440, 0, false, { 1700, 3300 } },
	{ "239", 425, 0, false, { 1000, 5000 } },
	{ "241", 440, 0, false, { 1500, 3000 } },
	{ "244", 400, 0, false, { 1000, 5000 } },
	{ "246", 440, 0, false, { 1000, 3000 } },
	{ "247", 440, 0, false, { 1000, 3000 } },
	{ "248", 425, 0, false, { 400, 200, 400, 2000 } },
	{ "250", 440, 0, false, { 1700, 3300 } },
	{ "251", 425, 0, false, { 1000, 4000 } },
	{ "253", 425, 0, false, { 1500, 3500 } },
	{ "254", 425, 0, false, { 1000, 4000, 1000, 2000, 1000, 5000, 400, 200 } },
	{ "255", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "256", 425, 0, false, { 1000, 4000, 0, 0 } },
	{ "257", 425, 0, false, { 1700, 3300 } },
	{ "258", 400, 0, false, { 1000, 5000 } },
	{ "260", 425, 0, false, { 1000, 4000 } },
	{ "261", 425, 0, false, { 1660, 3330 } },
	{ "262", 440, 0, false, { 1500, 3500 } },
	{ "263", 400, 450, true, { 400, 200, 400, 2000 } },
	{ "264", 400, 33, true, { 400, 200, 400, 2000 } },
	{ "265", 425, 0, false, { 1000, 4000 } },
	{ "267", 400, 0, false, { 400, 200, 400, 2000 } },
	{ "268", 400, 0, false, { 400, 200, 400, 4000 } },
	{ "269", 425, 0, false, { 1710, 3310 } },
	{ "27", 400, 33, true, { 400, 200, 400, 2000 } },
	{ "290", 400, 450, false, { 400, 200 } },
	{ "297", 425, 0, false, { 1000, 4000 } },
	{ "298", 425, 0, false, { 1000, 4000 } },
	{ "299", 445, 0, false, { 1000, 4000 } },
	{ "30", 425, 0, false, { 1000, 4000 } },
	{ "31", 425, 0, false, { 1000, 4000 } },
	{ "32", 425, 0, false, { 1000, 3000 } },
	{ "33", 440, 0, false, { 1500, 3500 } },
	{ "34", 425, 0, false, { 1500, 3000 } },
	{ "350", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "351", 400, 0, false, { 1000, 5000 } },
	{ "352", 425, 0, false, { 1000, 4000 } },
	{ "353", 400, 0, false, { 400, 200, 400, 2000 } },
	{ "354", 425, 0, false, { 1200, 4700 } },
	{ "355", 425, 0, false, { 1000, 4000 } },
	{ "356", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "357", 425, 0, false, { 1500, 3000 } },
	{ "358", 425, 0, false, { 1000, 4000 } },
	{ "359", 425, 0, false, { 1000, 9000 } },
	{ "36", 425, 0, false, { 1200, 3700 } },
	{ "370", 425, 0, false, { 800, 3200 } },
	{ "372", 425, 0, false, { 1000, 4000 } },
	{ "373", 425, 0, false, { 800, 3200 } },
	{ "375", 425, 0, false, { 800, 3200 } },
	{ "377", 425, 0, false, { 1660, 3330 } },
	{ "378", 425, 0, false, { 1000, 4000 } },
	{ "385", 425, 0, false, { 1000, 4000 } },
	{ "386", 425, 0, false, { 1000, 4000 } },
	{ "39", 425, 0, false, { 1000, 4000 } },
	{ "40", 400, 16, true, { 2000, 4000 } },
	{ "41", 425, 0, false, { 1000, 4000 } },
	{ "420", 425, 0, false, { 1000, 4000 } },
	{ "421", 425, 0, false, { 1000, 4000 } },
	{ "43", 420, 0, false, { 1000, 5000 } },
	{ "44", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "45", 425, 0, false, { 1000, 4000 } },
	{ "46", 425, 0, false, { 1000, 5000 } },
	{ "47", 425, 0, false, { 1000, 4000 } },
	{ "48", 425, 0, false, { 1000, 4000 } },
	{ "49", 425, 0, false, { 250, 4000, 1000, 4000, 1000, 4000 } },
	{ "500", 400, 450, false, { 400, 200 } },
	{ "503", 425, 0, false, { 1200, 5000 } },
	{ "504", 440, 0, false, { 500, 4000, 2000, 4000 } },
	{ "506", 425, 0, false, { 1200, 4600 } },
	{ "507", 425, 0, false, { 1200, 4650 } },
	{ "508", 440, 0, false, { 1500, 3500 } },
	{ "52", 425, 0, false, { 1000, 4000 } },
	{ "53", 440, 480, false, { 2000, 4000 } },
	{ "54", 425, 0, false, { 1000, 4000 } },
	{ "55", 425, 0, false, { 1000, 4000 } },
	{ "56", 400, 0, false, { 1000, 3000 } },
	{ "590", 440, 0, false, { 1500, 3500 } },
	{ "592", 425, 0, false, { 1750, 3250 } },
	{ "593", 425, 0, false, { 1200, 4650 } },
	{ "594", 440, 0, false, { 1500, 3500 } },
	{ "595", 425, 0, false, { 1000, 4000 } },
	{ "596", 440, 0, false, { 1500, 3500 } },
	{ "597", 425, 0, false, { 15000, 500 } },
	{ "598", 425, 0, false, { 1000, 4000 } },
	{ "60", 425, 0, false, { 400, 200, 400, 2000 } },
	{ "61", 400, 17, true, { 400, 200, 400, 2000 } },
	{ "62", 425, 0, false, { 1000, 4000 } },
	{ "63", 450, 0, false, { 1000, 10000 } },
	{ "64", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "65", 425, 24, true, { 400, 200, 400, 2000 } },
	{ "66", 400, 0, false, { 1000, 4000 } },
	{ "673", 400, 450, false, { 400, 300, 400, 2000 } },
	{ "674", 400, 0, false, { 1000, 4000 } },
	{ "675", 425, 0, false, { 400, 200, 400, 2000 } },
	{ "677", 400, 450, false, { 400, 200 } },
	{ "678", 425, 0, false, { 1000, 4000 } },
	{ "679", 425, 25, true, { 400, 200, 400, 2000 } },
	{ "681", 440, 0, false, { 1500, 3500 } },
	{ "685", 425, 25, true, { 375, 250, 375, 2000 } },
	{ "686", 425, 0, false, { 400, 200, 400, 2000 } },
	{ "687", 440, 0, false, { 1500, 3500 } },
	{ "689", 440, 0, false, { 1500, 3500 } },
	{ "7", 425, 0, false, { 800, 3200 } },
	{ "81", 400, 16, true, { 1000, 2000 } },
	{ "82", 440, 480, false, { 1000, 2000 } },
	{ "850", 440, 480, false, { 1000, 2000 } },
	{ "852", 440, 480, false, { 400, 200, 400, 3000 } },
	{ "853", 425, 0, false, { 1000, 4000 } },
	{ "856", 425, 0, false, { 1000, 4000 } },
	{ "86", 450, 0, false, { 1000, 4000 } },
	{ "90", 450, 0, false, { 2000, 4000 } },
	{ "91", 400, 25, true, { 400, 200, 400, 2600 } },
	{ "92", 450, 0, false, { 1000, 4000 } },
	{ "94", 450, 0, false, { 1000, 4000 } },
	{ "960", 400, 0, false, { 400, 200, 400, 2000 } },
	{ "961", 435, 0, false, { 1200, 4400 } },
	{ "962", 420, 40, true, { 1200, 4800 } },
	{ "963", 425, 0, false, { 1000, 4000 } },
	{ "964", 425, 0, false, { 1200, 4650 } },
	{ "965", 425, 0, false, { 1000, 4000 } },
	{ "966", 425, 0, false, { 1200, 4600 } },
	{ "968", 425, 0, false, { 400, 200, 400, 2000 } },
	{ "971", 400, 450, false, { 400, 200, 400, 2000 } },
	{ "972", 400, 0, false, { 1000, 3000 } },
	{ "973", 440, 0, false, { 400, 200, 400, 2000 } },
	{ "974", 400, 450, false, { 400, 200, 400, 2200 } },
	{ "975", 400, 25, false, { 400, 200, 400, 2600 } },
	{ "977", 425, 0, false, { 1100, 3100 } },
	{ "98", 425, 0, false, { 1000, 4000 } },
	{ "992", 425, 0, false, { 800, 3200 } },
	{ "993", 425, 0, false, { 400, 4000 } },
	{ "996", 425, 0, false, { 800, 3200 } },
};

const RingbackSpec &FindRingback(const QString &selfPhoneDigits) {
	auto digits = QString();
	for (const auto ch : selfPhoneDigits) {
		if (ch.isDigit()) {
			digits.append(ch);
		} else if (!digits.isEmpty()) {
			break; // stop at '@s.whatsapp.net'
		}
	}
	const RingbackSpec *best = &kRingbacks[0];
	auto bestLen = 0;
	const auto utf8 = digits.toLatin1();
	for (const auto &entry : kRingbacks) {
		const auto len = int(std::strlen(entry.prefix));
		if (len > bestLen && utf8.startsWith(entry.prefix)) {
			best = &entry;
			bestLen = len;
		}
	}
	return *best;
}

void AppendToneBurst(
		std::vector<int16_t> &out,
		double f1,
		double f2,
		bool modulated,
		int ms,
		double level,
		double phaseOffsetSec = 0.) {
	const auto count = ms * kRate / 1000;
	const auto fade = std::max(1, int(0.005 * kRate));
	for (auto k = 0; k < count; ++k) {
		const auto t = phaseOffsetSec + double(k) / kRate;
		const auto carrier = std::sin(2. * M_PI * f1 * t);
		double tone = carrier;
		if (f2 > 0.) {
			const auto second = std::sin(2. * M_PI * f2 * t);
			tone = modulated
				? carrier * (0.5 + 0.5 * second)
				: 0.5 * (carrier + second);
		}
		const auto edge = std::min(k, count - 1 - k);
		const auto gain = (edge < fade) ? (double(edge) / fade) : 1.;
		const auto sample = std::clamp(tone * gain * level * 32767., -32767., 32767.);
		out.push_back(int16_t(sample));
	}
}

void AppendSilence(std::vector<int16_t> &out, int ms) {
	out.insert(out.end(), size_t(ms * kRate / 1000), 0);
}

void AddChimeNote(
		std::vector<int16_t> &samples,
		double startSec,
		double freq,
		double level,
		double decayRate,
		double harmonic2 = 0.2,
		double harmonic3 = 0.05) {
	const auto from = int(startSec * kRate);
	for (auto i = from; i < int(samples.size()); ++i) {
		const auto t = double(i - from) / kRate;
		const auto env = std::min(t / 0.003, 1.) * std::exp(-t * decayRate);
		if (env < 0.0004) {
			break;
		}
		const auto val = env * level * (std::sin(2. * M_PI * freq * t)
			+ harmonic2 * std::sin(2. * M_PI * freq * 2.0 * t) * std::exp(-t * 16.)
			+ harmonic3 * std::sin(2. * M_PI * freq * 3.0 * t) * std::exp(-t * 24.));
		samples[i] = int16_t(std::clamp(samples[i] + val * 32767., -32767., 32767.));
	}
}

QByteArray EnsureCachedWav(const QString &fileStem, const QByteArray &wav) {
	Q_UNUSED(fileStem);
	return wav;
}

QString CachedWavPath(const QString &name) {
	return Core::CacheDir() + u"/sound_"_q + name + u"_v2.wav"_q;
}

bool ValidWavFile(const QString &path) {
	QFile f(path);
	if (!f.exists() || f.size() < 44 || !f.open(QIODevice::ReadOnly)) {
		return false;
	}
	const auto header = f.read(12);
	return header.size() == 12 && header.startsWith("RIFF") && header.mid(8, 4) == "WAVE";
}

QUrl MaterializeWavUrl(const QString &cacheKey, const QByteArray &wavData) {
	if (wavData.isEmpty()) {
		return QUrl();
	}
	const auto path = CachedWavPath(cacheKey);
	if (!ValidWavFile(path)) {
		QFile file(path);
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(wavData);
		}
	}
	return QUrl::fromLocalFile(path);
}

class QtSoundBackend final : public SoundBackend {
public:
	void playOnce(const QUrl &url, bool preview) override {
		if (url.isEmpty()) {
			return;
		}
		static auto player = [] {
			const auto result = new QMediaPlayer(qApp);
			const auto output = new QAudioOutput(result);
			output->setVolume(0.55f);
			result->setAudioOutput(output);
			QObject::connect(result, &QMediaPlayer::errorOccurred, result, [](QMediaPlayer::Error, const QString &err) {
				qWarning() << "[sound] playback error:" << err;
			});
			return QPointer<QMediaPlayer>(result);
		}();
		if (!player) {
			return;
		}
		if (const auto out = player->audioOutput()) {
			const auto pct = std::clamp(Settings().value(u"notifications/volume"_q, 100).toInt(), 0, 100);
			out->setVolume(0.55f * (pct / 100.f));
		}
		if (!preview && player->playbackState() == QMediaPlayer::PlayingState) {
			return;
		}
		if (preview && player->playbackState() == QMediaPlayer::PlayingState) {
			player->stop();
		}
		if (player->source() != url) {
			player->setSource(url);
		}
		player->setPosition(0);
		player->play();
	}

	void playLoop(const QUrl &url, double volume) override {
		stopLoop();
		if (url.isEmpty()) {
			return;
		}
		auto &effect = loopEffect();
		effect = new QSoundEffect(qApp);
		effect->setSource(url);
		effect->setLoopCount(QSoundEffect::Infinite);
		effect->setVolume(volume);
		effect->play();
	}

	void stopLoop() override {
		if (auto &effect = loopEffect()) {
			effect->stop();
			effect->deleteLater();
			effect = nullptr;
		}
	}

private:
	static QPointer<QSoundEffect> &loopEffect() {
		static auto effect = QPointer<QSoundEffect>();
		return effect;
	}
};

SoundBackend *&ActiveBackendOverride() {
	static SoundBackend *overridePtr = nullptr;
	return overridePtr;
}

SoundBackend &Backend() {
	if (auto *over = ActiveBackendOverride()) {
		return *over;
	}
	static QtSoundBackend qtBackend;
	return qtBackend;
}

struct DedupCache {
	QHash<QString, qint64> seenAt;
	std::deque<QString> order;
};

DedupCache &EventDedup() {
	static DedupCache cache;
	return cache;
}

bool IsDuplicateEvent(SoundEvent event, const QString &eventKey) {
	if (eventKey.isEmpty()) {
		return false;
	}
	const auto now = QDateTime::currentMSecsSinceEpoch();
	const auto fullKey = QString::number(int(event)) + u':' + eventKey;
	auto &dedup = EventDedup();
	if (const auto it = dedup.seenAt.constFind(fullKey); it != dedup.seenAt.cend()) {
		if (now - it.value() < kDedupWindowMs) {
			return true;
		}
	}
	while (int(dedup.order.size()) >= kMaxDedupEntries) {
		const auto oldest = dedup.order.front();
		dedup.order.pop_front();
		dedup.seenAt.remove(oldest);
	}
	dedup.order.push_back(fullKey);
	dedup.seenAt.insert(fullKey, now);
	return false;
}

bool IsSilentChoice(const QString &choice) {
	return choice.isEmpty() || choice == u"none"_q;
}

} // namespace

SoundPack CurrentSoundPack() {
	const auto raw = Settings().value(u"notifications/sound_pack"_q, u"telegram"_q).toString().toLower();
	if (raw == u"whatsapp"_q) return SoundPack::WhatsApp;
	if (raw == u"custom"_q) return SoundPack::Custom;
	return SoundPack::Telegram;
}

void SetCurrentSoundPack(SoundPack pack) {
	auto settings = Settings();
	const auto value = (pack == SoundPack::WhatsApp)
		? u"whatsapp"_q
		: (pack == SoundPack::Custom)
		? u"custom"_q
		: u"telegram"_q;
	settings.setValue(u"notifications/sound_pack"_q, value);
}

SoundPreferences LoadSoundPreferences() {
	const auto s = Settings();
	SoundPreferences prefs;
	prefs.pack = CurrentSoundPack();
	prefs.notificationsPaused = s.value(u"notifications/paused"_q, false).toBool();
	prefs.globalSoundEnabled = s.value(u"notifications/sound"_q, true).toBool();
	prefs.groupSounds = s.value(u"notifications/group_sounds"_q, true).toBool();

	prefs.telegramSound = s.value(u"notifications/message_sound"_q, u"telegram"_q).toString();
	prefs.telegramMentionSound = s.value(u"notifications/mention_sound"_q, u"pidgin-alert"_q).toString();
	prefs.telegramAudioSound = s.value(u"notifications/audio_sound"_q, u"telegram"_q).toString();
	prefs.telegramVideoSound = s.value(u"notifications/video_sound"_q, u"telegram"_q).toString();

	if (prefs.pack == SoundPack::WhatsApp) {
		// Fixed WhatsApp pack: exclusive WhatsApp sounds where unique, Telegram/synth for the rest.
		prefs.waBackgroundSound = u"wa-msg-incoming"_q;
		prefs.waCurrentSound = u"synth-current"_q;
		prefs.waMentionSound = u"wa-msg-incoming"_q;
		prefs.waAudioSound = u"wa-msg-incoming"_q;
		prefs.waVideoSound = u"wa-msg-incoming"_q;
		prefs.waInChatSounds = true;
		prefs.waOutgoingSound = true;
		prefs.waVoiceSendSound = true;
		prefs.waVoiceSeqSounds = true;
		prefs.waOutgoingChoice = u"synth-sent"_q;
		prefs.waVoiceSendChoice = u"synth-voice-send"_q;
		prefs.waVoiceSeqNextChoice = u"synth-voice-next"_q;
		prefs.waVoiceSeqEndChoice = u"synth-voice-end"_q;
		prefs.waCallRingtoneChoice = u"wa-call-incoming"_q;
		prefs.waCallHangupChoice = u"tg-call-end"_q;
	} else {
		prefs.waBackgroundSound = s.value(u"notifications/wa_message_sound"_q, u"wa-msg-incoming"_q).toString();
		prefs.waCurrentSound = s.value(u"notifications/wa_current_sound"_q, u"synth-current"_q).toString();
		prefs.waMentionSound = s.value(u"notifications/wa_mention_sound"_q, u"wa-msg-incoming"_q).toString();
		prefs.waAudioSound = s.value(u"notifications/wa_audio_sound"_q, u"wa-msg-incoming"_q).toString();
		prefs.waVideoSound = s.value(u"notifications/wa_video_sound"_q, u"wa-msg-incoming"_q).toString();
		prefs.waInChatSounds = s.value(u"notifications/wa_in_chat"_q, true).toBool();
		prefs.waOutgoingSound = s.value(u"notifications/wa_outgoing"_q, true).toBool();
		prefs.waVoiceSendSound = s.value(u"notifications/wa_voice_send"_q, true).toBool();
		prefs.waVoiceSeqSounds = s.value(u"notifications/wa_voice_seq"_q, true).toBool();
		prefs.waOutgoingChoice = s.value(u"notifications/wa_outgoing_sound"_q, u"synth-sent"_q).toString();
		prefs.waVoiceSendChoice = s.value(u"notifications/wa_voice_send_sound"_q, u"synth-voice-send"_q).toString();
		prefs.waVoiceSeqNextChoice = s.value(u"notifications/wa_voice_next_sound"_q, u"synth-voice-next"_q).toString();
		prefs.waVoiceSeqEndChoice = s.value(u"notifications/wa_voice_end_sound"_q, u"synth-voice-end"_q).toString();
		prefs.waCallRingtoneChoice = s.value(u"notifications/wa_call_ringtone"_q, u"wa-call-incoming"_q).toString();
		prefs.waCallHangupChoice = s.value(u"notifications/wa_call_hangup"_q, u"tg-call-end"_q).toString();
	}
	return prefs;
}

SoundResolution ResolveSoundEvent(
		const SoundEventContext &ctx,
		const SoundPreferences &prefs) {
	if (ctx.historySync) {
		return { false, {} };
	}

	const auto allowChoice = [](const QString &choice) -> SoundResolution {
		if (IsSilentChoice(choice)) {
			return { false, {} };
		}
		return { true, choice };
	};

	switch (ctx.event) {
	case SoundEvent::MsgIncomingBackground:
	case SoundEvent::MsgIncomingCurrent: {
		if (!prefs.globalSoundEnabled || prefs.notificationsPaused || ctx.chatMuted) {
			return { false, {} };
		}
		if (ctx.isGroup && ctx.messageKind != MessageAudioKind::Mention && !prefs.groupSounds) {
			return { false, {} };
		}
		const auto inActive = ctx.activeConversation && ctx.appFocused;
		if (prefs.pack == SoundPack::Telegram) {
			// Telegram suppresses sound & notifications for the actively focused chat.
			if (inActive || ctx.event == SoundEvent::MsgIncomingCurrent) {
				return { false, {} };
			}
			switch (ctx.messageKind) {
			case MessageAudioKind::Mention: return allowChoice(prefs.telegramMentionSound);
			case MessageAudioKind::Video: return allowChoice(prefs.telegramVideoSound);
			case MessageAudioKind::AudioOrVoice: return allowChoice(prefs.telegramAudioSound);
			case MessageAudioKind::Plain: return allowChoice(prefs.telegramSound);
			}
			return { false, {} };
		}
		// WhatsApp pack: distinguish active-chat messages vs background messages.
		if (inActive || ctx.event == SoundEvent::MsgIncomingCurrent) {
			if (!prefs.waInChatSounds) {
				return { false, {} };
			}
			return allowChoice(prefs.waCurrentSound);
		}
		switch (ctx.messageKind) {
		case MessageAudioKind::Mention: return allowChoice(prefs.waMentionSound);
		case MessageAudioKind::Video: return allowChoice(prefs.waVideoSound);
		case MessageAudioKind::AudioOrVoice: return allowChoice(prefs.waAudioSound);
		case MessageAudioKind::Plain: return allowChoice(prefs.waBackgroundSound);
		}
		return { false, {} };
	}

	case SoundEvent::MsgOutgoing:
		if (prefs.pack == SoundPack::Telegram
			|| !prefs.globalSoundEnabled
			|| prefs.notificationsPaused
			|| !prefs.waOutgoingSound) {
			return { false, {} };
		}
		return allowChoice(prefs.waOutgoingChoice);

	case SoundEvent::VoiceMsgOutgoing:
		if (prefs.pack == SoundPack::Telegram
			|| !prefs.globalSoundEnabled
			|| prefs.notificationsPaused
			|| !prefs.waVoiceSendSound) {
			return { false, {} };
		}
		return allowChoice(prefs.waVoiceSendChoice);

	case SoundEvent::VoiceSeqNext:
		if (prefs.pack == SoundPack::Telegram
			|| !prefs.globalSoundEnabled
			|| prefs.notificationsPaused
			|| !prefs.waVoiceSeqSounds) {
			return { false, {} };
		}
		return allowChoice(prefs.waVoiceSeqNextChoice);

	case SoundEvent::VoiceSeqEnd:
		if (prefs.pack == SoundPack::Telegram
			|| !prefs.globalSoundEnabled
			|| prefs.notificationsPaused
			|| !prefs.waVoiceSeqSounds) {
			return { false, {} };
		}
		return allowChoice(prefs.waVoiceSeqEndChoice);

	case SoundEvent::CallIncoming:
		if (prefs.pack == SoundPack::Telegram) {
			return { true, u"tg-call-incoming"_q };
		}
		return allowChoice(prefs.waCallRingtoneChoice);

	case SoundEvent::CallOutgoingRingback:
		if (prefs.pack == SoundPack::Telegram) {
			return { true, u"tg-call-outgoing"_q };
		}
		return { true, u"call-ringback"_q };

	case SoundEvent::CallBusy:
		if (prefs.pack == SoundPack::Telegram) {
			return { true, u"tg-call-busy"_q };
		}
		return SoundResolution{ true, u"call-busy"_q };

	case SoundEvent::CallWaiting:
		return SoundResolution{ true, u"call-waiting"_q };

	case SoundEvent::CallReconnecting:
		return SoundResolution{ true, u"call-reconnect"_q };

	case SoundEvent::CallConnect:
		return SoundResolution{ true, u"tg-call-connect"_q };

	case SoundEvent::CallEnd:
		if (!prefs.globalSoundEnabled) {
			return { false, {} };
		}
		if (prefs.pack == SoundPack::Telegram) {
			return { true, u"tg-call-end"_q };
		}
		return allowChoice(prefs.waCallHangupChoice);
	}
	return { false, {} };
}

void SetSoundBackendForTesting(SoundBackend *backend) {
	ActiveBackendOverride() = backend;
}

void ResetSoundDeduplicationForTesting() {
	EventDedup().seenAt.clear();
	EventDedup().order.clear();
}

bool TriggerSoundEvent(
		const SoundEventContext &ctx,
		const SoundPreferences *overridePrefs) {
	const auto prefs = overridePrefs ? *overridePrefs : LoadSoundPreferences();
	const auto resolved = ResolveSoundEvent(ctx, prefs);
	if (!resolved.play || IsSilentChoice(resolved.choice)) {
		return false;
	}
	if (IsDuplicateEvent(ctx.event, ctx.eventKey)) {
		return false;
	}
	const auto url = ResolveSoundUrl(resolved.choice);
	if (url.isEmpty()) {
		return false;
	}
	Backend().playOnce(url, false);
	return true;
}

QString MatchRingbackCountryCode(const QString &selfPhoneDigits) {
	return QString::fromLatin1(FindRingback(selfPhoneDigits).prefix);
}

QByteArray GenerateCallToneWav(CallToneKind kind, const QString &selfPhoneDigits) {
	std::vector<int16_t> samples;
	switch (kind) {
	case CallToneKind::Incoming: {
		samples.assign(int(kRate * 3.2), 0);
		for (const auto offset : { 0., 0.62 }) {
			AddChimeNote(samples, offset + 0.00, 659.25, 0.28, 7.0, 0., 0.25);
			AddChimeNote(samples, offset + 0.14, 783.99, 0.28, 7.0, 0., 0.25);
			AddChimeNote(samples, offset + 0.28, 1046.50, 0.30, 5.0, 0., 0.25);
		}
		return Wav(samples);
	}
	case CallToneKind::OutgoingRingback: {
		const auto &spec = FindRingback(selfPhoneDigits);
		int index = 0;
		for (const auto ms : spec.cadenceMs) {
			if (ms <= 0) {
				++index;
				continue;
			}
			if (index % 2 == 1) {
				AppendSilence(samples, ms);
			} else {
				AppendToneBurst(samples, spec.f1, spec.f2, spec.modulated, ms, 0.22);
			}
			++index;
		}
		return Wav(samples);
	}
	case CallToneKind::Busy: {
		// 480 + 620 Hz, 500ms on / 500ms off x 4 (adapted from whatSnap).
		for (auto cycle = 0; cycle < 4; ++cycle) {
			AppendToneBurst(samples, 480., 620., false, 500, 0.22, cycle * 1.0);
			AppendSilence(samples, 500);
		}
		return Wav(samples);
	}
	case CallToneKind::CallWaiting: {
		// 600 Hz, 150ms / 50ms / 150ms / 3000ms.
		AppendToneBurst(samples, 600., 0., false, 150, 0.24);
		AppendSilence(samples, 50);
		AppendToneBurst(samples, 600., 0., false, 150, 0.24);
		AppendSilence(samples, 3000);
		return Wav(samples);
	}
	case CallToneKind::Reconnecting: {
		// 480 Hz, 200ms / 200ms / 200ms / 3000ms.
		AppendToneBurst(samples, 480., 0., false, 200, 0.24);
		AppendSilence(samples, 200);
		AppendToneBurst(samples, 480., 0., false, 200, 0.24);
		AppendSilence(samples, 3000);
		return Wav(samples);
	}
	case CallToneKind::PoorConnection: {
		// Synthesized falling beep pair approximation (not official audio).
		AppendToneBurst(samples, 660., 0., false, 140, 0.22);
		AppendSilence(samples, 90);
		AppendToneBurst(samples, 440., 0., false, 180, 0.22);
		return Wav(samples);
	}
	}
	return {};
}

QByteArray GeneratePresetNotificationWav(const QString &choice) {
	if (choice == u"whatsapp"_q || choice == u"synth-bg"_q) {
		std::vector<int16_t> samples(int(kRate * 0.48), 0);
		AddChimeNote(samples, 0.00, 1174.66, 0.34, 15.0, 0.24, 0.08);
		AddChimeNote(samples, 0.085, 1567.98, 0.38, 9.5, 0.24, 0.08);
		return Wav(samples);
	}
	if (choice == u"synth-current"_q) {
		// Shorter, gentler soft-pop for focused active chat.
		const auto len = int(kRate * 0.14);
		std::vector<int16_t> samples(len, 0);
		double phase = 0.;
		for (auto i = 0; i < len; ++i) {
			const auto t = double(i) / kRate;
			const auto freq = 720. + 420. * std::clamp(t / 0.06, 0., 1.);
			phase += 2. * M_PI * freq / kRate;
			const auto env = std::min(t / 0.003, 1.) * std::exp(-t * 28.);
			samples[i] = int16_t(std::clamp(env * 0.30 * std::sin(phase) * 32767., -32767., 32767.));
		}
		return Wav(samples);
	}
	if (choice == u"synth-sent"_q) {
		// Crisp single outgoing ack tick (~80ms).
		const auto len = int(kRate * 0.085);
		std::vector<int16_t> samples(len, 0);
		double phase = 0.;
		for (auto i = 0; i < len; ++i) {
			const auto t = double(i) / kRate;
			const auto freq = 980. + 260. * std::clamp(t / 0.04, 0., 1.);
			phase += 2. * M_PI * freq / kRate;
			const auto env = std::min(t / 0.002, 1.) * std::exp(-t * 46.);
			samples[i] = int16_t(std::clamp(env * 0.28 * std::sin(phase) * 32767., -32767., 32767.));
		}
		return Wav(samples);
	}
	if (choice == u"synth-voice-send"_q) {
		std::vector<int16_t> samples(int(kRate * 0.26), 0);
		AddChimeNote(samples, 0.00, 880.00, 0.25, 20.0);
		AddChimeNote(samples, 0.06, 1318.51, 0.30, 14.0);
		return Wav(samples);
	}
	if (choice == u"synth-voice-next"_q) {
		std::vector<int16_t> samples(int(kRate * 0.16), 0);
		AddChimeNote(samples, 0.00, 1046.50, 0.24, 24.0, 0.12, 0.0);
		return Wav(samples);
	}
	if (choice == u"synth-voice-end"_q) {
		std::vector<int16_t> samples(int(kRate * 0.24), 0);
		AddChimeNote(samples, 0.00, 1046.50, 0.24, 20.0, 0.12, 0.0);
		AddChimeNote(samples, 0.07, 783.99, 0.22, 16.0, 0.10, 0.0);
		return Wav(samples);
	}
	if (choice == u"synth-hangup"_q) {
		std::vector<int16_t> samples(int(kRate * 0.26), 0);
		AddChimeNote(samples, 0.00, 622.25, 0.26, 16.0, 0.10, 0.0);
		AddChimeNote(samples, 0.08, 415.30, 0.26, 14.0, 0.10, 0.0);
		return Wav(samples);
	}
	if (choice == u"synth-ringtone"_q) {
		return GenerateCallToneWav(CallToneKind::Incoming);
	}
	if (choice == u"whatsapp-whistle"_q) {
		const auto len = int(kRate * 0.36);
		std::vector<int16_t> samples(len, 0);
		double phase = 0.;
		for (auto i = 0; i < len; ++i) {
			const auto t = double(i) / kRate;
			const auto glide = std::clamp((t - 0.055) / 0.065, 0., 1.);
			const auto smooth = glide * glide * (3. - 2. * glide);
			const auto freq = 1046.50 + (1479.98 - 1046.50) * smooth;
			phase += 2. * M_PI * freq / kRate;
			const auto env = std::min(t / 0.008, 1.) * std::exp(-std::max(t - 0.08, 0.) * 11.5);
			const auto val = env * 0.36 * (std::sin(phase) + 0.14 * std::sin(phase * 2.));
			samples[i] = int16_t(std::clamp(val * 32767., -32767., 32767.));
		}
		return Wav(samples);
	}
	if (choice == u"whatsapp-pop"_q) {
		const auto len = int(kRate * 0.10);
		std::vector<int16_t> samples(len, 0);
		double phase = 0.;
		for (auto i = 0; i < len; ++i) {
			const auto t = double(i) / kRate;
			const auto prog = std::clamp(t / 0.065, 0., 1.);
			const auto freq = 520. + 720. * prog * prog;
			phase += 2. * M_PI * freq / kRate;
			const auto env = std::min(t / 0.003, 1.) * std::exp(-t * 42.);
			samples[i] = int16_t(std::clamp(env * 0.42 * std::sin(phase) * 32767., -32767., 32767.));
		}
		return Wav(samples);
	}
	if (choice == u"whatsapp-audio"_q) {
		std::vector<int16_t> samples(int(kRate * 0.40), 0);
		AddChimeNote(samples, 0.00, 1318.51, 0.30, 18.0, 0.18, 0.0);
		AddChimeNote(samples, 0.075, 1760.00, 0.34, 12.0, 0.18, 0.0);
		return Wav(samples);
	}
	if (choice == u"whatsapp-video"_q) {
		std::vector<int16_t> samples(int(kRate * 0.52), 0);
		AddChimeNote(samples, 0.00, 880.00, 0.26, 15.0, 0.20, 0.0);
		AddChimeNote(samples, 0.07, 1108.73, 0.28, 13.0, 0.20, 0.0);
		AddChimeNote(samples, 0.14, 1318.51, 0.34, 8.5, 0.20, 0.0);
		return Wav(samples);
	}
	if (choice.startsWith(u"synth-alert-"_q)) {
		const auto num = std::clamp(choice.mid(12).toInt(), 1, 10);
		static constexpr double kAlertBaseFreqs[10] = {
			880.0, 987.77, 1046.50, 1174.66, 1318.51,
			783.99, 932.33, 1108.73, 1244.51, 1396.91,
		};
		const auto f1 = kAlertBaseFreqs[num - 1];
		const auto f2 = (num % 2 == 0) ? (f1 * 1.25) : (f1 * 1.5);
		std::vector<int16_t> samples(int(kRate * 0.42), 0);
		AddChimeNote(samples, 0.00, f1, 0.28, 14.0 + num * 0.4);
		if (num != 5 && num != 9) {
			AddChimeNote(samples, 0.09, f2, 0.32, 10.0 + num * 0.3);
		}
		return Wav(samples);
	}
	return {};
}

QUrl ResolveSoundUrl(const QString &choice) {
	if (IsSilentChoice(choice)) {
		return QUrl();
	}
	if (choice == u"telegram"_q) {
		return QUrl(u"qrc:/sounds/msg_incoming.mp3"_q);
	}
	if (choice == u"tg-call-incoming"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_call_incoming.mp3"_q);
	}
	if (choice == u"tg-call-outgoing"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_call_outgoing.mp3"_q);
	}
	if (choice == u"tg-call-connect"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_call_connect.mp3"_q);
	}
	if (choice == u"tg-call-end"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_call_end.mp3"_q);
	}
	if (choice == u"tg-call-busy"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_call_busy.mp3"_q);
	}
	if (choice == u"tg-group-call-start"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_group_call_start.mp3"_q);
	}
	if (choice == u"tg-group-call-connect"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_group_call_connect.mp3"_q);
	}
	if (choice == u"tg-group-call-end"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_group_call_end.mp3"_q);
	}
	if (choice == u"tg-group-call-allowed"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_group_call_allowed.mp3"_q);
	}
	if (choice == u"tg-group-call-rec"_q) {
		return QUrl(u"qrc:/sounds/telegram/Telegram_Resources_sounds_group_call_recording_start.mp3"_q);
	}
	if (choice == u"wa-msg-incoming"_q) {
		return QUrl(u"qrc:/sounds/whatsapp/Whatsapp_Resources_sounds_msg_incoming.ogg"_q);
	}
	if (choice == u"wa-call-incoming"_q) {
		return QUrl(u"qrc:/sounds/whatsapp/Whatsapp_Resources_sounds_call_incoming.ogg"_q);
	}
	if (choice == u"pidgin"_q) {
		return QUrl(u"qrc:/sounds/pidgin_receive.wav"_q);
	}
	if (choice == u"pidgin-alert"_q) {
		return QUrl(u"qrc:/sounds/pidgin_alert.wav"_q);
	}
	if (choice == u"call-ringtone-tg"_q || choice == u"synth-ringtone"_q) {
		return MaterializeWavUrl(u"call_ringtone"_q, GenerateCallToneWav(CallToneKind::Incoming));
	}
	if (choice == u"call-busy"_q) {
		return MaterializeWavUrl(u"call_busy"_q, GenerateCallToneWav(CallToneKind::Busy));
	}
	if (choice == u"call-waiting"_q) {
		return MaterializeWavUrl(u"call_waiting"_q, GenerateCallToneWav(CallToneKind::CallWaiting));
	}
	if (choice == u"call-reconnect"_q) {
		return MaterializeWavUrl(u"call_reconnect"_q, GenerateCallToneWav(CallToneKind::Reconnecting));
	}
	const auto wav = GeneratePresetNotificationWav(choice);
	if (!wav.isEmpty()) {
		return MaterializeWavUrl(choice, wav);
	}
	return QUrl::fromLocalFile(choice);
}

QString SoundName(const QString &choice) {
	if (choice == u"telegram"_q) return u"Telegram"_q;
	if (choice == u"wa-msg-incoming"_q) return u"WhatsApp Message"_q;
	if (choice == u"wa-call-incoming"_q) return u"WhatsApp Ringtone"_q;
	if (choice == u"tg-call-incoming"_q) return u"Telegram Ringtone"_q;
	if (choice == u"tg-call-outgoing"_q) return u"Telegram Ringback"_q;
	if (choice == u"tg-call-connect"_q) return u"Telegram Call Connect"_q;
	if (choice == u"tg-call-end"_q) return u"Telegram Call End"_q;
	if (choice == u"tg-call-busy"_q) return u"Telegram Call Busy"_q;
	if (choice == u"tg-group-call-start"_q) return u"Telegram Group Call Start"_q;
	if (choice == u"tg-group-call-connect"_q) return u"Telegram Group Call Connect"_q;
	if (choice == u"tg-group-call-end"_q) return u"Telegram Group Call End"_q;
	if (choice == u"tg-group-call-allowed"_q) return u"Telegram Group Call Allowed"_q;
	if (choice == u"tg-group-call-rec"_q) return u"Telegram Recording Start"_q;
	if (choice == u"whatsapp"_q || choice == u"synth-bg"_q) return u"Whatagram Chime"_q;
	if (choice == u"synth-current"_q) return u"Whatagram Soft Chime (In-Chat)"_q;
	if (choice == u"synth-sent"_q) return u"Whatagram Send Tick"_q;
	if (choice == u"synth-voice-send"_q) return u"Whatagram Voice Send"_q;
	if (choice == u"synth-voice-next"_q) return u"Whatagram Voice Next"_q;
	if (choice == u"synth-voice-end"_q) return u"Whatagram Voice End"_q;
	if (choice == u"synth-ringtone"_q) return u"Whatagram Ringtone"_q;
	if (choice == u"synth-hangup"_q) return u"Whatagram Hangup"_q;
	if (choice == u"whatsapp-whistle"_q) return u"Whatagram Whistle"_q;
	if (choice == u"whatsapp-pop"_q) return u"Whatagram Bubble"_q;
	if (choice == u"whatsapp-audio"_q) return u"Whatagram Audio Note"_q;
	if (choice == u"whatsapp-video"_q) return u"Whatagram Video Note"_q;
	if (choice == u"pidgin"_q) return u"Pidgin"_q;
	if (choice == u"pidgin-alert"_q) return u"Pidgin alert"_q;
	if (choice.startsWith(u"synth-alert-"_q)) {
		const auto n = std::clamp(choice.mid(12).toInt(), 1, 10);
		return u"Synthesized Alert %1"_q.arg(n);
	}
	if (IsSilentChoice(choice)) return u"None"_q;
	const auto slash = std::max(choice.lastIndexOf(u'/'), choice.lastIndexOf(u'\\'));
	return choice.mid(slash + 1);
}

QStringList AvailableSoundPresets(SoundPack pack) {
	if (pack == SoundPack::Telegram) {
		return {
			u"telegram"_q,
			u"pidgin"_q,
			u"pidgin-alert"_q,
			u"none"_q,
		};
	}
	return {
		u"wa-msg-incoming"_q,
		u"wa-call-incoming"_q,
		u"telegram"_q,
		u"tg-call-incoming"_q,
		u"tg-call-outgoing"_q,
		u"tg-call-connect"_q,
		u"tg-call-end"_q,
		u"tg-call-busy"_q,
		u"tg-group-call-start"_q,
		u"tg-group-call-connect"_q,
		u"tg-group-call-end"_q,
		u"tg-group-call-allowed"_q,
		u"tg-group-call-rec"_q,
		u"pidgin"_q,
		u"pidgin-alert"_q,
		u"none"_q,
	};
}

void PlaySound(const QString &choice, bool preview) {
	const auto url = ResolveSoundUrl(choice);
	if (url.isEmpty()) {
		return;
	}
	Backend().playOnce(url, preview);
}

void PlayCallTone(CallToneKind kind, const QString &selfPhoneDigits) {
	const auto prefs = LoadSoundPreferences();
	if (kind == CallToneKind::Incoming) {
		const auto res = ResolveSoundEvent({ .event = SoundEvent::CallIncoming }, prefs);
		if (res.play) {
			const auto url = ResolveSoundUrl(res.choice);
			if (!url.isEmpty()) {
				Backend().playLoop(url, 0.8);
				return;
			}
		}
	} else if (kind == CallToneKind::OutgoingRingback && prefs.pack == SoundPack::Telegram) {
		const auto url = ResolveSoundUrl(u"tg-call-outgoing"_q);
		if (!url.isEmpty()) {
			Backend().playLoop(url, 0.5);
			return;
		}
	} else if (kind == CallToneKind::Busy && prefs.pack == SoundPack::Telegram) {
		const auto url = ResolveSoundUrl(u"tg-call-busy"_q);
		if (!url.isEmpty()) {
			Backend().playLoop(url, 0.5);
			return;
		}
	}
	const auto wav = GenerateCallToneWav(kind, selfPhoneDigits);
	if (wav.isEmpty()) {
		StopCallTone();
		return;
	}
	const auto key = [&] {
		switch (kind) {
		case CallToneKind::Incoming: return u"call_incoming"_q;
		case CallToneKind::OutgoingRingback:
			return u"call_ringback_"_q + MatchRingbackCountryCode(selfPhoneDigits);
		case CallToneKind::Busy: return u"call_busy"_q;
		case CallToneKind::CallWaiting: return u"call_waiting"_q;
		case CallToneKind::Reconnecting: return u"call_reconnect"_q;
		case CallToneKind::PoorConnection: return u"call_poor"_q;
		}
		return u"call"_q;
	}();
	// Write fresh tone data so changes in self dialing code take effect immediately.
	const auto path = CachedWavPath(key);
	{
		QFile file(path);
		if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			file.write(wav);
		}
	}
	const auto volume = (kind == CallToneKind::Incoming) ? 0.8 : 0.5;
	if (kind == CallToneKind::PoorConnection) {
		Backend().playOnce(QUrl::fromLocalFile(path), false);
	} else {
		Backend().playLoop(QUrl::fromLocalFile(path), volume);
	}
}

void PlayCallTone(bool incoming, const QString &selfPhoneDigits) {
	PlayCallTone(incoming ? CallToneKind::Incoming : CallToneKind::OutgoingRingback, selfPhoneDigits);
}

void StopCallTone() {
	Backend().stopLoop();
}

} // namespace Window
