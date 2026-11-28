// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/sound.h"

#include "core/application.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QSoundEffect>

#include <cmath>
#include <memory>

namespace Window {
namespace {

constexpr auto kRate = 44100;

QByteArray Wav(const std::vector<int16_t> &samples) {
	auto wav = QByteArray();
	const auto dataSize = int(samples.size() * 2);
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

// Incoming: a rising three-note marimba-like figure twice, then quiet.
// Outgoing: a soft 440 Hz tone for a second, then three of silence.
QByteArray CallTone(bool incoming) {
	const auto length = incoming ? 3.2 : 4.0;
	auto samples = std::vector<int16_t>(int(kRate * length));
	const auto note = [&](double start, double frequency, double level, double decayRate) {
		const auto from = int(start * kRate);
		for (auto i = from; i < int(samples.size()); ++i) {
			const auto t = double(i - from) / kRate;
			const auto envelope = std::min(t / 0.004, 1.) * std::exp(-t * decayRate);
			if (envelope < 0.0005) {
				break;
			}
			const auto value = envelope * level * (std::sin(2 * M_PI * frequency * t)
				+ 0.25 * std::sin(2 * M_PI * frequency * 3 * t) * std::exp(-t * 20));
			samples[i] = int16_t(std::clamp(samples[i] + value * 32767., -32767., 32767.));
		}
	};
	if (incoming) {
		for (const auto offset : { 0., 0.62 }) {
			note(offset + 0.00, 659.25, 0.28, 7.);
			note(offset + 0.14, 783.99, 0.28, 7.);
			note(offset + 0.28, 1046.50, 0.30, 5.);
		}
	} else {
		const auto toneLength = int(kRate * 1.0);
		for (auto i = 0; i < toneLength; ++i) {
			const auto t = double(i) / kRate;
			const auto fade = std::min({ t / 0.02, (1.0 - t) / 0.02, 1. });
			samples[i] = int16_t(fade * 0.12 * 32767 * std::sin(2 * M_PI * 440. * t));
		}
	}
	return Wav(samples);
}

// Owned by the application, so they go before it does (a QSoundEffect
// outliving QApplication hangs the exit).
QPointer<QSoundEffect> &CallToneEffect() {
	static auto effect = QPointer<QSoundEffect>();
	return effect;
}

} // namespace

void PlayCallTone(bool incoming) {
	StopCallTone();
	const auto path = Core::CacheDir() + (incoming ? u"/ringtone.wav"_q : u"/ringback.wav"_q);
	auto file = QFile(path);
	if (file.open(QIODevice::WriteOnly)) {
		file.write(CallTone(incoming));
	}
	auto &effect = CallToneEffect();
	effect = new QSoundEffect(qApp);
	effect->setSource(QUrl::fromLocalFile(path));
	effect->setLoopCount(QSoundEffect::Infinite);
	effect->setVolume(incoming ? 0.8 : 0.5);
	effect->play();
}

void StopCallTone() {
	if (auto &effect = CallToneEffect()) {
		effect->stop();
		effect->deleteLater();
		effect = nullptr;
	}
}

QString SoundName(const QString &choice) {
	if (choice == u"telegram"_q) {
		return u"Telegram"_q;
	} else if (choice == u"pidgin"_q) {
		return u"Pidgin"_q;
	} else if (choice == u"pidgin-alert"_q) {
		return u"Pidgin alert"_q;
	} else if (choice == u"none"_q || choice.isEmpty()) {
		return u"None"_q;
	}
	const auto slash = std::max(choice.lastIndexOf(u'/'), choice.lastIndexOf(u'\\'));
	return choice.mid(slash + 1);
}

void PlaySound(const QString &choice) {
	const auto url = (choice == u"telegram"_q)
		? QUrl(u"qrc:/sounds/msg_incoming.mp3"_q)
		: (choice == u"pidgin"_q)
		? QUrl(u"qrc:/sounds/pidgin_receive.wav"_q)
		: (choice == u"pidgin-alert"_q)
		? QUrl(u"qrc:/sounds/pidgin_alert.wav"_q)
		: (choice == u"none"_q || choice.isEmpty())
		? QUrl()
		: QUrl::fromLocalFile(choice);
	if (url.isEmpty()) {
		return;
	}
	// At Telegram Desktop's gentle volume.
	static auto player = [] {
		const auto result = new QMediaPlayer(qApp);
		const auto output = new QAudioOutput(result);
		output->setVolume(0.55f);
		result->setAudioOutput(output);
		return QPointer<QMediaPlayer>(result);
	}();
	if (!player) {
		return;
	} else if (player->playbackState() == QMediaPlayer::PlayingState) {
		return; // one sound for a burst of messages
	}
	if (player->source() != url) {
		player->setSource(url);
	}
	player->setPosition(0);
	player->play();
}

} // namespace Window
