// SPDX-License-Identifier: GPL-3.0-or-later
//
// Voice note waveforms: loudness bars 0..100. WhatsApp usually sends 64 of
// them with the note; when it does not (or for older notes), they are
// computed once from the audio and kept for this run.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <functional>
#include <memory>
#include <vector>

class QIODevice;

namespace Media::Waveform {

inline constexpr auto kBars = 64;

// The bars for message `key`: `sent` when non-empty, else computed from
// `load()` in the background (`ready` is called when done; empty until
// then, and when the audio can't be decoded).
[[nodiscard]] QByteArray Get(
	const QString &key,
	const QByteArray &sent,
	std::function<std::unique_ptr<QIODevice>()> load,
	std::function<void()> ready);

// Bars from loudness levels (RMS of consecutive slices).
[[nodiscard]] QByteArray FromLevels(const std::vector<double> &levels);

// Bars from 16-bit mono samples (used for our own recordings too).
[[nodiscard]] QByteArray FromSamples(const qint16 *samples, qsizetype count);

} // namespace Media::Waveform
