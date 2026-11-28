// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/sound.h"

#include "core/application.h"

#include <QtCore/QFile>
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

} // namespace

void PlayNotificationSound() {
	static auto effect = [] {
		const auto path = Core::CacheDir() + u"/notify.wav"_q;
		auto file = QFile(path);
		if (file.open(QIODevice::WriteOnly)) {
			file.write(Chime());
		}
		auto result = std::make_unique<QSoundEffect>();
		result->setSource(QUrl::fromLocalFile(path));
		result->setVolume(0.7);
		return result;
	}();
	if (!effect->isPlaying()) {
		effect->play();
	}
}

} // namespace Window
