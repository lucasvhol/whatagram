// SPDX-License-Identifier: GPL-3.0-or-later
//
// The voice note / audio player (tdesktop's Media::Player, reduced). One per
// window: playback survives switching chats, and the player bar above the
// chat controls it. Plays decrypted bytes from memory; speed changes keep
// the pitch (Qt's pitch compensation).
#pragma once

#include "bridge/bridge.h"

#include <QtCore/QBuffer>
#include <QtCore/QObject>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>

#include <optional>

namespace Media {

struct Track {
	QString chat;
	QString id;
	QString title; // who sent it ("You" for ours)
	int64_t ts = 0;
	int64_t seq = 0;
	Bridge::Kind kind = Bridge::Kind::Voice;
	bool fromMe = false;
};

class AudioPlayer final : public QObject {
public:
	AudioPlayer();
	~AudioPlayer();

	// Starts `track` from `bytes` (Opus in Ogg for voice notes), optionally
	// at a fraction of its length.
	void play(Track track, const QByteArray &bytes, const QString &mime, double startAt = 0.);
	void toggle();
	void pause();
	void stop();
	void seek(double fraction);
	// 1x -> 1.5x -> 2x -> 1x (remembered between runs).
	void cycleSpeed();
	void setSpeed(double speed);
	[[nodiscard]] static std::vector<double> Speeds();

	[[nodiscard]] const std::optional<Track> &track() const;
	[[nodiscard]] bool playing() const;
	[[nodiscard]] double progress() const; // 0..1
	[[nodiscard]] qint64 positionMs() const;
	[[nodiscard]] qint64 durationMs() const;
	[[nodiscard]] double speed() const;

	// Position, state, track or speed changed.
	[[nodiscard]] rpl::producer<> updates() const;
	// The track played to its end (it is already stopped).
	[[nodiscard]] rpl::producer<Track> finished() const;
	[[nodiscard]] rpl::producer<QString> errors() const;

private:
	void applySpeed();

	QMediaPlayer _player;
	QAudioOutput _output;
	QBuffer _buffer;
	std::optional<Track> _track;
	double _speed = 1.;
	double _pendingSeek = -1.; // applied once the media is loaded
	rpl::event_stream<> _updates;
	rpl::event_stream<Track> _finished;
	rpl::event_stream<QString> _errors;
};

} // namespace Media
