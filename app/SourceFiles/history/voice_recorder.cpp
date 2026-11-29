// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/voice_recorder.h"

#include "media/waveform.h"

#include <cmath>

#include <QtMultimedia/QAudioFormat>
#include <QtMultimedia/QAudioSource>
#include <QtMultimedia/QMediaDevices>
#include <QtMultimedia/QAudioDevice>

#include <ogg/ogg.h>
#include <opus/opus.h>

#include <cstring>
#include <random>
#include <vector>

namespace History {
namespace {

constexpr auto kRate = 48000; // Opus' native rate; WhatsApp sends 48 kHz mono
constexpr auto kFrame = 960; // 20 ms
constexpr auto kBitrate = 32000;
constexpr auto kMaxPacket = 4000;

void PutLe16(std::vector<unsigned char> &out, uint16_t v) {
	out.push_back(v & 0xFF);
	out.push_back(v >> 8);
}

void PutLe32(std::vector<unsigned char> &out, uint32_t v) {
	for (auto i = 0; i != 4; ++i) {
		out.push_back((v >> (8 * i)) & 0xFF);
	}
}

} // namespace

struct VoiceRecorder::Encoder {
	OpusEncoder *opus = nullptr;
	ogg_stream_state stream{};
	bool streamReady = false;
	int preSkip = 0;
	int64_t granule = 0; // 48 kHz samples written, incl. pre-skip
	int64_t packetNo = 0;
	QByteArray out;
	std::vector<int16_t> pcm; // 48 kHz mono, waiting for a full frame
	int64_t samples = 0; // recorded so far (duration)
	// RMS of every 20 ms, for the waveform sent with the note.
	std::vector<double> levels;
	double levelSum = 0.;
	int levelCount = 0;
	// Input conversion: device format → 48 kHz mono.
	QAudioFormat format;
	double resamplePos = 0.;

	~Encoder() {
		if (opus) {
			opus_encoder_destroy(opus);
		}
		if (streamReady) {
			ogg_stream_clear(&stream);
		}
	}

	void writePages(bool flush) {
		ogg_page page;
		while (flush ? ogg_stream_flush(&stream, &page) : ogg_stream_pageout(&stream, &page)) {
			out.append(reinterpret_cast<const char*>(page.header), page.header_len);
			out.append(reinterpret_cast<const char*>(page.body), page.body_len);
		}
	}

	void packet(const unsigned char *data, long size, bool bos, bool eos) {
		ogg_packet p{};
		p.packet = const_cast<unsigned char*>(data);
		p.bytes = size;
		p.b_o_s = bos ? 1 : 0;
		p.e_o_s = eos ? 1 : 0;
		p.granulepos = granule;
		p.packetno = packetNo++;
		ogg_stream_packetin(&stream, &p);
	}

	bool init(QString *error) {
		auto err = 0;
		opus = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
		if (err != OPUS_OK || !opus) {
			*error = u"The voice encoder could not start."_q;
			return false;
		}
		opus_encoder_ctl(opus, OPUS_SET_BITRATE(kBitrate));
		opus_int32 lookahead = 0;
		opus_encoder_ctl(opus, OPUS_GET_LOOKAHEAD(&lookahead));
		preSkip = int(lookahead);
		auto serial = std::random_device()();
		ogg_stream_init(&stream, int(serial & 0x7FFFFFFF));
		streamReady = true;

		// RFC 7845: identification header, then comment header, each on
		// its own page.
		auto head = std::vector<unsigned char>();
		for (const auto c : std::string_view("OpusHead")) {
			head.push_back(c);
		}
		head.push_back(1); // version
		head.push_back(1); // channels
		PutLe16(head, uint16_t(preSkip));
		PutLe32(head, kRate);
		PutLe16(head, 0); // output gain
		head.push_back(0); // mapping family
		packet(head.data(), long(head.size()), true, false);
		writePages(true);

		auto tags = std::vector<unsigned char>();
		for (const auto c : std::string_view("OpusTags")) {
			tags.push_back(c);
		}
		const auto vendor = std::string_view("Whatagram");
		PutLe32(tags, uint32_t(vendor.size()));
		for (const auto c : vendor) {
			tags.push_back(c);
		}
		PutLe32(tags, 0); // no comments
		packet(tags.data(), long(tags.size()), false, false);
		writePages(true);
		granule = preSkip;
		return true;
	}

	void encodeFrames(bool last) {
		unsigned char buffer[kMaxPacket];
		while (int(pcm.size()) >= kFrame || (last && !pcm.empty())) {
			if (int(pcm.size()) < kFrame) {
				pcm.resize(kFrame, 0); // pad the final frame with silence
			}
			const auto size = opus_encode(opus, pcm.data(), kFrame, buffer, kMaxPacket);
			pcm.erase(pcm.begin(), pcm.begin() + kFrame);
			if (size < 0) {
				continue;
			}
			granule += kFrame;
			const auto eos = last && pcm.empty();
			packet(buffer, size, false, eos);
			writePages(eos);
		}
	}

	// Converts device PCM to 48 kHz mono int16 (downmix, linear resample).
	void push(const char *data, qsizetype bytes) {
		const auto channels = std::max(format.channelCount(), 1);
		const auto frameBytes = format.bytesPerFrame();
		if (frameBytes <= 0) {
			return;
		}
		const auto frames = bytes / frameBytes;
		const auto sampleAt = [&](qsizetype frame) {
			auto sum = 0.;
			for (auto c = 0; c != channels; ++c) {
				const auto p = data + frame * frameBytes + c * format.bytesPerSample();
				switch (format.sampleFormat()) {
				case QAudioFormat::Int16: {
					int16_t v;
					std::memcpy(&v, p, 2);
					sum += v / 32768.;
				} break;
				case QAudioFormat::Int32: {
					int32_t v;
					std::memcpy(&v, p, 4);
					sum += v / 2147483648.;
				} break;
				case QAudioFormat::Float: {
					float v;
					std::memcpy(&v, p, 4);
					sum += v;
				} break;
				case QAudioFormat::UInt8:
					sum += (uint8_t(*p) - 128) / 128.;
					break;
				default:
					break;
				}
			}
			return sum / channels;
		};
		const auto step = double(format.sampleRate()) / kRate;
		while (resamplePos < frames) {
			const auto i = qsizetype(resamplePos);
			const auto t = resamplePos - i;
			const auto a = sampleAt(i);
			const auto b = (i + 1 < frames) ? sampleAt(i + 1) : a;
			const auto v = std::clamp(a + (b - a) * t, -1., 1.);
			pcm.push_back(int16_t(v * 32767));
			++samples;
			levelSum += v * v;
			if (++levelCount == kRate / 50) {
				levels.push_back(std::sqrt(levelSum / levelCount));
				levelSum = 0.;
				levelCount = 0;
			}
			resamplePos += step;
		}
		resamplePos -= frames;
	}
};

VoiceRecorder::VoiceRecorder() = default;

VoiceRecorder::~VoiceRecorder() {
	cancel();
}

bool VoiceRecorder::start(QString *error) {
	cancel();
	const auto device = QMediaDevices::defaultAudioInput();
	if (device.isNull()) {
		*error = u"No microphone found."_q;
		return false;
	}
	auto format = QAudioFormat();
	format.setSampleRate(kRate);
	format.setChannelCount(1);
	format.setSampleFormat(QAudioFormat::Int16);
	if (!device.isFormatSupported(format)) {
		format = device.preferredFormat(); // converted in Encoder::push
	}
	_encoder = std::make_unique<Encoder>();
	_encoder->format = format;
	if (!_encoder->init(error)) {
		_encoder = nullptr;
		return false;
	}
	_source = std::make_unique<QAudioSource>(device, format);
	_input = _source->start();
	if (!_input) {
		*error = u"Could not open the microphone."_q;
		_source = nullptr;
		_encoder = nullptr;
		return false;
	}
	connect(_input, &QIODevice::readyRead, this, [=] { readAvailable(); });
	return true;
}

void VoiceRecorder::readAvailable() {
	if (!_input || !_encoder) {
		return;
	}
	const auto data = _input->readAll();
	_encoder->push(data.constData(), data.size());
	_encoder->encodeFrames(false);
}

VoiceRecorder::Result VoiceRecorder::finish() {
	auto result = Result();
	if (!_encoder) {
		return result;
	}
	readAvailable();
	if (_source) {
		_source->stop();
	}
	_encoder->encodeFrames(true);
	result.durationMs = int(_encoder->samples * 1000 / kRate);
	result.waveform = Media::Waveform::FromLevels(_encoder->levels);
	result.ogg = std::move(_encoder->out);
	_input = nullptr;
	_source = nullptr;
	_encoder = nullptr;
	return result;
}

void VoiceRecorder::cancel() {
	if (_source) {
		_source->stop();
	}
	_input = nullptr;
	_source = nullptr;
	_encoder = nullptr;
}

bool VoiceRecorder::recording() const {
	return _encoder != nullptr;
}

int VoiceRecorder::elapsedMs() const {
	return _encoder ? int(_encoder->samples * 1000 / kRate) : 0;
}

} // namespace History
