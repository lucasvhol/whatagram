// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/gif_player.h"

#include "ui/helpers.h"

#include <QtCore/QMutex>
#include <QtCore/QThread>
#include <QtCore/QUrl>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <crl/crl_on_main.h>

#include <atomic>

namespace Media {

struct GifPlayer::Shared {
	std::atomic<bool> failed = false;
	std::atomic<bool> closed = false;
	QMutex mutex;
	QImage frame; // guarded, as the two below
	QSize wanted;
	bool waiting = false; // `frame` wasn't painted yet
};

class GifPlayer::Worker final : public QObject {
public:
	Worker(
		std::shared_ptr<Shared> shared,
		std::unique_ptr<QIODevice> stream,
		QUrl hint,
		Fn<void()> arrived)
	: _shared(std::move(shared))
	, _stream(std::move(stream))
	, _hint(std::move(hint))
	, _arrived(std::move(arrived)) {
	}

	~Worker() {
		if (_player) {
			_sink->disconnect(this);
			_player->disconnect(this);
			_player->stop();
			_player->setSourceDevice(nullptr);
		}
	}

	void start() {
		if (_shared->closed) {
			return; // scrolled past before its turn came
		}
		_stream->moveToThread(QThread::currentThread());
		_sink = std::make_unique<QVideoSink>();
		_player = std::make_unique<QMediaPlayer>();
		_player->setVideoSink(_sink.get()); // and no audio output: silent
		_player->setLoops(QMediaPlayer::Infinite);
		connect(_sink.get(), &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
			show(frame);
		});
		connect(_player.get(), &QMediaPlayer::errorOccurred, this, [=] { _shared->failed = true; });
		_player->setSourceDevice(_stream.get(), _hint);
		_player->play();
	}

	void setPlaying(bool playing) {
		if (!_player) {
			return;
		} else if (playing) {
			_player->play();
		} else {
			_player->pause();
		}
	}

private:
	void show(const QVideoFrame &frame) {
		if (!frame.isValid() || _shared->closed) {
			return;
		}
		const auto wanted = [&]() -> std::optional<QSize> {
			const auto lock = QMutexLocker(&_shared->mutex);
			return _shared->waiting ? std::nullopt : std::make_optional(_shared->wanted);
		}();
		if (!wanted) {
			return; // nobody painted the last one: this one can go
		}
		auto image = frame.toImage();
		if (image.isNull()) {
			return;
		}
		if (!wanted->isEmpty() && image.width() > wanted->width() && image.height() > wanted->height()) {
			image = image.scaled(*wanted, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		}
		{
			const auto lock = QMutexLocker(&_shared->mutex);
			_shared->frame = std::move(image);
			_shared->waiting = true;
		}
		_arrived();
	}

	const std::shared_ptr<Shared> _shared;
	const std::unique_ptr<QIODevice> _stream; // outlives the player
	const QUrl _hint;
	const Fn<void()> _arrived;
	std::unique_ptr<QVideoSink> _sink;
	std::unique_ptr<QMediaPlayer> _player;

};

GifPlayer::GifPlayer(std::unique_ptr<QIODevice> stream, const QString &mime, Fn<void()> updated)
: _shared(std::make_shared<Shared>()) {
	static const auto Thread = Ui::Whatagram::StartPlayerThread(u"gifs"_q);
	stream->moveToThread(nullptr);
	const auto guard = QPointer<QObject>(this);
	_worker = new Worker(_shared, std::move(stream), Ui::Whatagram::MediaHintUrl(mime), [=] {
		crl::on_main([=] {
			if (guard) {
				updated();
			}
		});
	});
	_worker->moveToThread(Thread);
	connect(Thread, &QThread::finished, _worker.data(), &QObject::deleteLater);
	QMetaObject::invokeMethod(_worker.data(), [worker = _worker.data()] { worker->start(); }, Qt::QueuedConnection);
}

GifPlayer::~GifPlayer() {
	_shared->closed = true;
	if (_worker) {
		_worker->deleteLater(); // closes the file there
	}
}

void GifPlayer::setPlaying(bool playing) {
	if (_playing != playing && _worker) {
		_playing = playing;
		QMetaObject::invokeMethod(_worker.data(), [worker = _worker.data(), playing] {
			worker->setPlaying(playing);
		}, Qt::QueuedConnection);
	}
}

bool GifPlayer::failed() const {
	return _shared->failed;
}

const QImage &GifPlayer::frame(QSize size) {
	const auto lock = QMutexLocker(&_shared->mutex);
	_shared->wanted = size;
	if (std::exchange(_shared->waiting, false)) {
		_frame = std::move(_shared->frame);
	}
	return _frame;
}

} // namespace Media
