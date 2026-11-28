// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/sound.h"

#include "core/application.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtCore/QUrl>
#include <QtCore/QtEndian>
#include <QtMultimedia/QSoundEffect>

#include <cmath>
#include <memory>

namespace Window {
namespace {

constexpr auto kRate = 44100;

// Two sine notes (E6 then A6) with soft attack and exponential decay.
QByteArray Chime() {
	const auto notes = std::array<std::pair<double, double>, 2>{ {
		{ 1318.51, 0.00 },
		{ 1760.00, 0.09 },
	} };
	const auto length = 0.42;
	const auto count = int(kRate * length);
	auto samples = std::vector<int16_t>(count);
	for (auto i = 0; i != count; ++i) {
		const auto t = double(i) / kRate;
		auto value = 0.;
		for (const auto &[frequency, start] : notes) {
			const auto local = t - start;
			if (local < 0.) {
				continue;
			}
			const auto attack = std::min(local / 0.006, 1.);
			const auto decay = std::exp(-local * 9.);
			// A quiet octave overtone makes it less of a pure beep.
			value += attack * decay * (std::sin(2 * M_PI * frequency * local)
				+ 0.18 * std::sin(4 * M_PI * frequency * local));
		}
		samples[i] = int16_t(std::clamp(value * 0.32, -1., 1.) * 32767);
	}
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
	u16(1); // PCM
	u16(1); // mono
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

void PlayNotificationSound() {
	static auto effect = [] {
		const auto path = Core::CacheDir() + u"/notify.wav"_q;
		auto file = QFile(path);
		if (file.open(QIODevice::WriteOnly)) {
			file.write(Chime());
		}
		const auto result = new QSoundEffect(qApp);
		result->setSource(QUrl::fromLocalFile(path));
		result->setVolume(0.7);
		return QPointer<QSoundEffect>(result);
	}();
	if (!effect) {
		return;
	}
	if (!effect->isPlaying()) {
		effect->play();
	}
}

} // namespace Window
