// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/waveform.h"

#include <QtCore/QCache>
#include <QtCore/QIODevice>
#include <QtCore/QSet>
#include <QtMultimedia/QAudioDecoder>

#include <cmath>
#include <vector>

namespace Media::Waveform {
namespace {

constexpr auto kMaxCachedWaveforms = 512;
constexpr auto kMaxFailedWaveforms = 256;

QCache<QString, QByteArray> Cache(kMaxCachedWaveforms);
QSet<QString> Failed;
QSet<QString> Running;

// Loudest slice = 100 (as WhatsApp scales its bars).
QByteArray Normalize(const std::vector<double> &levels) {
	auto result = QByteArray(kBars, char(0));
	if (levels.empty()) {
		return result;
	}
	auto bars = std::vector<double>(kBars, 0.);
	for (auto i = 0; i != kBars; ++i) {
		const auto from = levels.size() * i / kBars;
		const auto till = std::max(levels.size() * (i + 1) / kBars, from + 1);
		auto sum = 0.;
		for (auto j = from; j != till && j < levels.size(); ++j) {
			sum += levels[j];
		}
		bars[i] = sum / double(till - from);
	}
	const auto peak = *std::max_element(bars.begin(), bars.end());
	for (auto i = 0; i != kBars; ++i) {
		result[i] = char(peak > 0. ? std::lround(bars[i] * 100. / peak) : 0);
	}
	return result;
}

// Decodes in the background, collecting the RMS of every decoded buffer.
class Job final : public QObject {
public:
	Job(QString key, std::unique_ptr<QIODevice> stream, std::function<void()> ready)
	: _key(std::move(key))
	, _stream(std::move(stream))
	, _ready(std::move(ready)) {
		auto format = QAudioFormat();
		format.setSampleFormat(QAudioFormat::Int16);
		format.setChannelCount(1);
		format.setSampleRate(16000);
		_decoder.setAudioFormat(format);
		_decoder.setSourceDevice(_stream.get());
		connect(&_decoder, &QAudioDecoder::bufferReady, this, [=] { read(); });
		connect(&_decoder, &QAudioDecoder::finished, this, [=] { done(true); });
		connect(&_decoder, qOverload<QAudioDecoder::Error>(&QAudioDecoder::error), this, [=] { done(false); });
		_decoder.start();
	}

private:
	void read() {
		while (_decoder.bufferAvailable()) {
			const auto buffer = _decoder.read();
			const auto format = buffer.format();
			const auto frames = buffer.frameCount();
			const auto channels = std::max(format.channelCount(), 1);
			if (!frames) {
				continue;
			}
			auto sum = 0.;
			if (format.sampleFormat() == QAudioFormat::Int16) {
				const auto data = buffer.constData<qint16>();
				for (auto i = 0; i != frames * channels; ++i) {
					const auto v = data[i] / 32768.;
					sum += v * v;
				}
			} else if (format.sampleFormat() == QAudioFormat::Float) {
				const auto data = buffer.constData<float>();
				for (auto i = 0; i != frames * channels; ++i) {
					sum += double(data[i]) * data[i];
				}
			} else {
				continue;
			}
			_levels.push_back(std::sqrt(sum / double(frames * channels)));
		}
	}

	void done(bool ok) {
		if (_finished) {
			return;
		}
		_finished = true;
		_decoder.stop();
		Running.remove(_key);
		if (ok && !_levels.empty()) {
			Cache.insert(_key, new QByteArray(Normalize(_levels)));
		} else {
			if (Failed.size() >= kMaxFailedWaveforms) {
				Failed.clear();
			}
			Failed.insert(_key);
		}
		if (_ready) {
			_ready();
		}
		deleteLater();
	}

	const QString _key;
	const std::unique_ptr<QIODevice> _stream;
	const std::function<void()> _ready;
	QAudioDecoder _decoder;
	std::vector<double> _levels;
	bool _finished = false;
};

} // namespace

QByteArray Get(
		const QString &key,
		const QByteArray &sent,
		std::function<std::unique_ptr<QIODevice>()> load,
		std::function<void()> ready) {
	if (!sent.isEmpty()) {
		return sent;
	} else if (const auto cached = Cache.object(key)) {
		return *cached;
	} else if (Failed.contains(key) || Running.contains(key) || !load) {
		return {};
	}
	auto stream = load();
	if (!stream) {
		return {};
	}
	Running.insert(key);
	new Job(key, std::move(stream), std::move(ready));
	return {};
}

QByteArray FromLevels(const std::vector<double> &levels) {
	return Normalize(levels);
}

QByteArray FromSamples(const qint16 *samples, qsizetype count) {
	// About 20 ms slices at 48 kHz.
	constexpr auto kSlice = 960;
	auto levels = std::vector<double>();
	levels.reserve(count / kSlice + 1);
	for (qsizetype from = 0; from < count; from += kSlice) {
		const auto till = std::min(from + kSlice, count);
		auto sum = 0.;
		for (auto i = from; i != till; ++i) {
			const auto v = samples[i] / 32768.;
			sum += v * v;
		}
		levels.push_back(std::sqrt(sum / double(till - from)));
	}
	return Normalize(levels);
}

} // namespace Media::Waveform
