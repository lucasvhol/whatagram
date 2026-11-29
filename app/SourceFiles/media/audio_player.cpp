// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/audio_player.h"

#include "core/application.h"

#include <QtCore/QSettings>
#include <QtCore/QUrl>

namespace Media {
namespace {

// Telegram's speed menu.
constexpr auto kSpeeds = std::array{ 0.5, 1., 1.25, 1.5, 1.75, 2. };

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

} // namespace

AudioPlayer::AudioPlayer() {
	_player.setAudioOutput(&_output);
	_speed = Settings().value(u"media/speed"_q, 1.).toDouble();
	if (!ranges::contains(kSpeeds, _speed)) {
		_speed = 1.;
	}
	connect(&_player, &QMediaPlayer::positionChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::durationChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::playbackStateChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::mediaStatusChanged, this, [=](QMediaPlayer::MediaStatus status) {
		if ((status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)
			&& _pendingSeek >= 0.
			&& _player.duration() > 0) {
			_player.setPosition(qint64(_pendingSeek * _player.duration()));
			_pendingSeek = -1.;
		} else if (status == QMediaPlayer::EndOfMedia && _track) {
			const auto ended = *_track;
			stop();
			_finished.fire_copy(ended);
		}
	});
	connect(&_player, &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &text) {
		stop();
		_errors.fire_copy(text);
	});
}

AudioPlayer::~AudioPlayer() {
	_player.stop();
	_player.setSourceDevice(nullptr);
}

void AudioPlayer::play(Track track, const QByteArray &bytes, const QString &mime, double startAt) {
	_player.stop();
	_player.setSourceDevice(nullptr);
	_buffer.close();
	_track = std::move(track);
	_buffer.setData(bytes);
	_buffer.open(QIODevice::ReadOnly);
	// WhatsApp voice notes are Opus in Ogg; the URL hint picks the demuxer.
	const auto ogg = mime.contains(u"ogg"_q) || (_track->kind == Bridge::Kind::Voice);
	_player.setSourceDevice(&_buffer, QUrl(ogg ? u"telezap:voice.ogg"_q : u"telezap:audio.m4a"_q));
	_pendingSeek = (startAt > 0.) ? std::clamp(startAt, 0., 0.999) : -1.;
	applySpeed();
	_player.play();
	_updates.fire({});
}

void AudioPlayer::applySpeed() {
	if (_player.pitchCompensationAvailability()
		!= QMediaPlayer::PitchCompensationAvailability::Unavailable) {
		_player.setPitchCompensation(true);
	}
	_player.setPlaybackRate(_speed);
}

void AudioPlayer::toggle() {
	if (!_track) {
		return;
	} else if (_player.playbackState() == QMediaPlayer::PlayingState) {
		_player.pause();
	} else {
		_player.play();
	}
}

void AudioPlayer::pause() {
	if (_player.playbackState() == QMediaPlayer::PlayingState) {
		_player.pause();
	}
}

void AudioPlayer::stop() {
	_player.stop();
	_player.setSourceDevice(nullptr);
	_buffer.close();
	_track.reset();
	_pendingSeek = -1.;
	_updates.fire({});
}

void AudioPlayer::seek(double fraction) {
	if (!_track) {
		return;
	}
	fraction = std::clamp(fraction, 0., 0.999);
	if (_player.duration() > 0) {
		_player.setPosition(qint64(fraction * _player.duration()));
	} else {
		_pendingSeek = fraction;
	}
	if (_player.playbackState() != QMediaPlayer::PlayingState) {
		_player.play();
	}
}

void AudioPlayer::setSpeed(double speed) {
	if (!ranges::contains(kSpeeds, speed) || speed == _speed) {
		return;
	}
	_speed = speed;
	Settings().setValue(u"media/speed"_q, _speed);
	applySpeed();
	_updates.fire({});
}

std::vector<double> AudioPlayer::Speeds() {
	return { kSpeeds.begin(), kSpeeds.end() };
}

void AudioPlayer::cycleSpeed() {
	const auto i = ranges::find(kSpeeds, _speed);
	_speed = (i == kSpeeds.end() || i + 1 == kSpeeds.end()) ? kSpeeds.front() : *(i + 1);
	Settings().setValue(u"media/speed"_q, _speed);
	applySpeed();
	_updates.fire({});
}

const std::optional<Track> &AudioPlayer::track() const {
	return _track;
}

bool AudioPlayer::playing() const {
	return _track && (_player.playbackState() == QMediaPlayer::PlayingState);
}

double AudioPlayer::progress() const {
	const auto duration = _player.duration();
	return (_track && duration > 0)
		? std::clamp(double(_player.position()) / duration, 0., 1.)
		: 0.;
}

qint64 AudioPlayer::positionMs() const {
	return _track ? _player.position() : 0;
}

qint64 AudioPlayer::durationMs() const {
	return _track ? _player.duration() : 0;
}

double AudioPlayer::speed() const {
	return _speed;
}

rpl::producer<> AudioPlayer::updates() const {
	return _updates.events();
}

rpl::producer<Track> AudioPlayer::finished() const {
	return _finished.events();
}

rpl::producer<QString> AudioPlayer::errors() const {
	return _errors.events();
}

} // namespace Media
