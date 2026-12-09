// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/audio_player.h"

#include "core/application.h"
#include "media/audio_output.h"
#include "ui/helpers.h"

#include <QtCore/QSettings>
#include <QtCore/QUrl>
#include <QtMultimedia/QMediaMetaData>

namespace Media {
namespace {

// Telegram's speed menu.
constexpr auto kSpeeds = std::array{ 0.5, 1., 1.25, 1.5, 1.75, 2. };

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

} // namespace

AudioPlayer::AudioPlayer() {
	ApplyOutputDevice(&_output);
	_player.setAudioOutput(&_output);
	const auto settings = Settings();
	_speed = settings.value(u"media/speed"_q, 1.).toDouble();
	if (!ranges::contains(kSpeeds, _speed)) {
		_speed = 1.;
	}
	_volume = std::clamp(settings.value(u"media/volume"_q, 1.).toDouble(), 0., 1.);
	_muted = settings.value(u"media/muted"_q, false).toBool();
	_output.setVolume(float(_volume));
	_output.setMuted(_muted);
	connect(&_player, &QMediaPlayer::positionChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::durationChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::playbackStateChanged, this, [=] { _updates.fire({}); });
	connect(&_player, &QMediaPlayer::metaDataChanged, this, [=] {
		if (!_track) {
			return;
		}
		const auto meta = _player.metaData();
		const auto title = meta.stringValue(QMediaMetaData::Title).trimmed();
		auto artist = meta.stringValue(QMediaMetaData::ContributingArtist).trimmed();
		if (artist.isEmpty()) {
			artist = meta.stringValue(QMediaMetaData::Author).trimmed();
		}
		if (artist.isEmpty()) {
			artist = meta.stringValue(QMediaMetaData::AlbumArtist).trimmed();
		}
		const auto album = meta.stringValue(QMediaMetaData::AlbumTitle).trimmed();
		auto cover = meta.value(QMediaMetaData::CoverArtImage).value<QImage>();
		auto changed = false;
		if (!title.isEmpty() && _track->trackTitle != title) {
			_track->trackTitle = title;
			changed = true;
		}
		if (!artist.isEmpty() && _track->trackArtist != artist) {
			_track->trackArtist = artist;
			changed = true;
		}
		if (!album.isEmpty() && _track->trackAlbum != album) {
			_track->trackAlbum = album;
			changed = true;
		}
		if (!cover.isNull() && _track->coverArt.isNull()) {
			_track->coverArt = cover;
			changed = true;
		}
		if (changed) {
			_updates.fire({});
		}
	});
	connect(&_player, &QMediaPlayer::mediaStatusChanged, this, [=](QMediaPlayer::MediaStatus status) {
		if ((status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia)
			&& _pendingSeek >= 0.
			&& _player.duration() > 0) {
			_player.setPosition(qint64(_pendingSeek * _player.duration()));
			_pendingSeek = -1.;
			_updates.fire({});
		} else if (status == QMediaPlayer::EndOfMedia && _track) {
			const auto ended = *_track;
			stop();
			_finished.fire_copy(ended);
		} else if (status == QMediaPlayer::InvalidMedia && _track) {
			const auto msg = _player.errorString();
			stop();
			if (!msg.isEmpty()) {
				_errors.fire_copy(msg);
			} else {
				_errors.fire_copy(u"Unsupported or unreadable audio stream."_q);
			}
		} else if (_track) {
			_updates.fire({});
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
	_stream.reset();
}

void AudioPlayer::play(Track track, const QByteArray &bytes, const QString &mime, double startAt) {
	_player.stop();
	_player.setSourceDevice(nullptr);
	_stream.reset();
	_buffer.close();
	_buffer.setData(bytes);
	_buffer.open(QIODevice::ReadOnly);
	startSource(std::move(track), &_buffer, mime, startAt);
}

void AudioPlayer::playStream(
		Track track,
		std::unique_ptr<QIODevice> stream,
		const QString &mime,
		double startAt,
		const QString &fileName) {
	if (!stream) {
		return;
	}
	_player.stop();
	_player.setSourceDevice(nullptr);
	_buffer.close();
	_stream = std::move(stream);
	startSource(std::move(track), _stream.get(), mime, startAt, fileName);
}

void AudioPlayer::startSource(
		Track track,
		QIODevice *device,
		const QString &mime,
		double startAt,
		const QString &fileName) {
	_track = std::move(track);
	RefreshOutputDevice(&_output); // the Speakers setting may have changed
	const auto hintMime = (!mime.isEmpty())
		? mime
		: (_track->kind == Bridge::Kind::Voice)
		? u"audio/ogg"_q
		: u"audio/mp4"_q;
	_player.setSourceDevice(device, Ui::Whatagram::MediaHintUrl(hintMime, fileName));
	_pendingSeek = (startAt > 0.) ? std::clamp(startAt, 0., 0.999) : -1.;
	applySpeed();
	_output.setVolume(float(_volume));
	_output.setMuted(_muted);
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
	_stream.reset();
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
	_updates.fire({});
}

void AudioPlayer::setVolume(double volume) {
	_volume = std::clamp(volume, 0., 1.);
	_muted = (_volume <= 0.);
	_output.setVolume(float(_volume));
	_output.setMuted(_muted);
	auto settings = Settings();
	settings.setValue(u"media/volume"_q, _volume);
	settings.setValue(u"media/muted"_q, _muted);
	_updates.fire({});
}

void AudioPlayer::setMuted(bool muted) {
	_muted = muted;
	if (!_muted && _volume <= 0.) {
		_volume = 0.5;
	}
	_output.setVolume(float(_volume));
	_output.setMuted(_muted);
	auto settings = Settings();
	settings.setValue(u"media/volume"_q, _volume);
	settings.setValue(u"media/muted"_q, _muted);
	_updates.fire({});
}

double AudioPlayer::volume() const {
	return _volume;
}

bool AudioPlayer::muted() const {
	return _muted;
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

bool AudioPlayer::buffering() const {
	const auto status = _player.mediaStatus();
	return _track.has_value()
		&& (status == QMediaPlayer::BufferingMedia
			|| status == QMediaPlayer::StalledMedia
			|| status == QMediaPlayer::LoadingMedia);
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
