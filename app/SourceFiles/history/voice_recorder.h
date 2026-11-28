// SPDX-License-Identifier: GPL-3.0-or-later
//
// Voice note recorder: microphone PCM (Qt Multimedia) encoded to Opus with
// libopus and wrapped in Ogg with libogg, all in memory. WhatsApp voice
// notes are Opus-in-Ogg; Qt's FFmpeg build has no Opus encoder, so this
// does what tdesktop does: encode with libopus itself.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QObject>

#include <memory>

class QAudioSource;
class QIODevice;

namespace History {

class VoiceRecorder final : public QObject {
public:
	VoiceRecorder();
	~VoiceRecorder();

	// False (with `error`) when no microphone or encoder is available.
	bool start(QString *error);
	struct Result {
		QByteArray ogg;
		int durationMs = 0;
		QByteArray waveform; // loudness bars 0..100, sent with the note
	};
	// Stops and returns the finished Ogg Opus file.
	Result finish();
	void cancel();
	[[nodiscard]] bool recording() const;
	[[nodiscard]] int elapsedMs() const;

private:
	struct Encoder;
	void readAvailable();

	std::unique_ptr<QAudioSource> _source;
	QIODevice *_input = nullptr;
	std::unique_ptr<Encoder> _encoder;
};

} // namespace History
