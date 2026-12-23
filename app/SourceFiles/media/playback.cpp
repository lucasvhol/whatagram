// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/playback.h"

#include <QtMultimedia/QtAudio>

#include <algorithm>
#include <cmath>

namespace Media {

double ValidSpeed(double speed) {
	return *std::min_element(kSpeeds.begin(), kSpeeds.end(), [&](double a, double b) {
		return std::abs(a - speed) < std::abs(b - speed);
	});
}

QString FormatSpeed(double speed) {
	return QString::number(speed) + u'x';
}

double NextSpeed(double speed) {
	return (speed < 1.) ? 1. : (speed < 1.5) ? 1.5 : (speed < 2.) ? 2. : 1.;
}

double StepSpeed(double speed, int direction) {
	const auto now = std::find(kSpeeds.begin(), kSpeeds.end(), ValidSpeed(speed));
	const auto index = int(now - kSpeeds.begin()) + direction;
	return kSpeeds[std::clamp(index, 0, int(kSpeeds.size()) - 1)];
}

QString FormatDuration(qint64 ms) {
	const auto total = std::max<qint64>(ms, 0) / 1000;
	const auto two = [](qint64 value) {
		return u"%1"_q.arg(value, 2, 10, QChar('0'));
	};
	const auto hours = total / 3600;
	const auto minutes = (total / 60) % 60;
	return (hours > 0)
		? (QString::number(hours) + u':' + two(minutes) + u':' + two(total % 60))
		: (QString::number(minutes) + u':' + two(total % 60));
}

float OutputVolume(double slider) {
	return QtAudio::convertVolume(
		float(std::clamp(slider, 0., 1.)),
		QtAudio::LogarithmicVolumeScale,
		QtAudio::LinearVolumeScale);
}

} // namespace Media
