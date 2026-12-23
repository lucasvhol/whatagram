// SPDX-License-Identifier: GPL-3.0-or-later
//
// The voice note / audio player (tdesktop's Media::Player, reduced). One per
// window: playback survives switching chats, and the player bar above the
// chat controls it. Plays decrypted bytes from memory; speed changes keep
// the pitch (Qt's pitch compensation).
#pragma once

#include "bridge/bridge.h"

#include <QtCore/QBuffer>
#include <QtCore/QIODevice>
#include <QtCore/QObject>
#include <QtGui/QImage>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>

#include <memory>
#include <optional>

namespace Media {

struct Track {
	QString chat;
	QString id;
	QString title; // who sent it ("You" for ours) or filename
	QString trackTitle; // ID3/tag title when present
	QString trackArtist; // ID3/tag artist when present
	QString trackAlbum; // ID3/tag album when present
	QImage coverArt; // embedded cover art when present
	int64_t ts = 0;
	int64_t seq = 0;
	Bridge::Kind kind = Bridge::Kind::Voice;
	bool fromMe = false;
};

class AudioPlayer final : public QObject {
public:
	AudioPlayer();
	~AudioPlayer();

	// Starts `track` from `bytes` (e.g. local voice recording preview),
	// optionally at a fraction of its length.
	void play(Track track, const QByteArray &bytes, const QString &mime, double startAt = 0.);
	// Streams `track` chunk-by-chunk from `stream` (encrypted cache), without buffering full audio.
	void playStream(
		Track track,
		std::unique_ptr<QIODevice> stream,
		const QString &mime,
		double startAt = 0.,
		const QString &fileName = {});
	void toggle();
	void pause();
	void stop();
	void seek(double fraction);
	// 1x -> 1.5x -> 2x -> 1x (remembered between runs).
	void cycleSpeed();
	void setSpeed(double speed);
	// The slider's position. saveVolume() when it is let go.
	void setVolume(double volume);
	void saveVolume();
	void setMuted(bool muted);
	[[nodiscard]] double volume() const;
	[[nodiscard]] bool muted() const;

	[[nodiscard]] const std::optional<Track> &track() const;
	[[nodiscard]] bool playing() const;
	[[nodiscard]] bool buffering() const;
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
	void startSource(
		Track track,
		QIODevice *device,
		const QString &mime,
		double startAt,
		const QString &fileName = {});
	void applySpeed();
	void applyVolume();

	QMediaPlayer _player;
	QAudioOutput _output;
	QBuffer _buffer;
	std::unique_ptr<QIODevice> _stream;
	std::optional<Track> _track;
	double _speed = 1.;
	double _volume = 1.;
	bool _muted = false;
	double _pendingSeek = -1.; // applied once the media is loaded
	rpl::event_stream<> _updates;
	rpl::event_stream<Track> _finished;
	rpl::event_stream<QString> _errors;
};

} // namespace Media
