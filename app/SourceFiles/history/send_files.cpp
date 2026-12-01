// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/send_files.h"

#include "ui/helpers.h"
#include <QtCore/QBuffer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QMimeDatabase>
#include <QtCore/QPointer>
#include <QtCore/QThreadPool>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtCore/QEventLoop>
#include <QtCore/QTimer>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>

#include <memory>

namespace History {
namespace {

// tdesktop's photo limits (Storage::kPhotoMaxSide-like) and WhatsApp's.
constexpr auto kPhotoMaxSide = 1600;
constexpr auto kPhotoQuality = 87;
constexpr auto kThumbnailSide = 100;
constexpr auto kThumbnailQuality = 60;
constexpr auto kMaxFileBytes = qint64(200) * 1024 * 1024;

QByteArray Jpeg(const QImage &image, int quality) {
	auto result = QByteArray();
	auto buffer = QBuffer(&result);
	buffer.open(QIODevice::WriteOnly);
	// JPEG has no alpha: flatten onto white, as WhatsApp does.
	auto flat = QImage(image.size(), QImage::Format_RGB32);
	flat.fill(Qt::white);
	{
		auto p = QPainter(&flat);
		p.drawImage(0, 0, image);
	}
	flat.save(&buffer, "JPG", quality);
	return result;
}

struct VideoProbe {
	QImage frame;
	int duration = 0; // seconds
};

// First frame and duration, via Qt Multimedia (muted, waits up to 4 s).
VideoProbe ProbeVideo(const QString &path) {
	auto result = VideoProbe();
	auto player = QMediaPlayer();
	auto sink = QVideoSink();
	auto loop = QEventLoop();
	player.setVideoSink(&sink);
	QObject::connect(&sink, &QVideoSink::videoFrameChanged, &loop, [&](const QVideoFrame &frame) {
		if (result.frame.isNull() && frame.isValid()) {
			result.frame = frame.toImage();
			if (!result.frame.isNull()) {
				loop.quit();
			}
		}
	});
	QObject::connect(&player, &QMediaPlayer::errorOccurred, &loop, [&] { loop.quit(); });
	QTimer::singleShot(4000, &loop, [&] { loop.quit(); });
	player.setSource(QUrl::fromLocalFile(path));
	player.play();
	loop.exec();
	result.duration = int(player.duration() / 1000);
	player.stop();
	return result;
}

QImage ReadImage(const PendingFile &file) {
	if (!file.image.isNull()) {
		return file.image;
	}
	auto reader = QImageReader(file.path);
	reader.setAutoTransform(true); // EXIF rotation
	return reader.read();
}

} // namespace

bool PendingFile::isImage() const {
	if (!image.isNull()) {
		return true;
	}
	const auto format = QImageReader::imageFormat(path).toLower();
	// Animated GIFs would lose their animation; send those as files.
	return format == "jpeg" || format == "jpg" || format == "png"
		|| format == "bmp" || format == "webp";
}

bool PendingFile::isVideo() const {
	if (path.isEmpty()) {
		return false;
	}
	const auto mime = QMimeDatabase().mimeTypeForFile(path).name();
	return mime == u"video/mp4"_q
		|| mime == u"video/quicktime"_q
		|| mime == u"video/webm"_q
		|| mime == u"video/x-matroska"_q
		|| mime == u"video/x-msvideo"_q;
}

bool PendingFile::isAudio() const {
	if (path.isEmpty()) {
		return false;
	}
	const auto mime = QMimeDatabase().mimeTypeForFile(path).name();
	return Ui::Telezap::IsAudioFile(mime, path);
}

QString PendingFile::displayName() const {
	return path.isEmpty() ? u"image.jpg"_q : QFileInfo(path).fileName();
}

qint64 PendingFile::byteSize() const {
	return path.isEmpty() ? qint64(image.sizeInBytes()) : QFileInfo(path).size();
}

void ProbeMediaAsync(
		not_null<QObject*> context,
		const QString &path,
		Fn<void(QImage frame, int durationSecs)> done) {
	if (path.isEmpty()) {
		done({}, 0);
		return;
	}
	struct State {
		QVideoSink sink;
		QMediaPlayer player;
		QImage frame;
		int duration = 0;
		bool finished = false;
	};
	auto state = std::make_shared<State>();
	const auto weak = std::weak_ptr(state);
	const auto audio = PendingFile{ .path = path }.isAudio();
	QPointer<QObject> guard(context.get());
	const auto finish = [weak, guard, done = std::move(done)] {
		const auto state = weak.lock();
		if (!state || state->finished) {
			return;
		}
		state->finished = true;
		state->duration = std::max(int(state->player.duration() / 1000), state->duration);
		QTimer::singleShot(0, &state->player, [state, guard, done] {
			state->player.stop();
			state->player.setVideoSink(nullptr);
			if (guard) {
				done(state->frame, state->duration);
			}
		});
	};
	state->player.setVideoSink(&state->sink);
	QObject::connect(&state->sink, &QVideoSink::videoFrameChanged, &state->player, [weak, finish](const QVideoFrame &frame) {
		if (const auto state = weak.lock(); state && !state->finished && state->frame.isNull() && frame.isValid()) {
			state->frame = frame.toImage();
			if (!state->frame.isNull() && state->player.duration() > 0) {
				finish();
			}
		}
	});
	QObject::connect(&state->player, &QMediaPlayer::durationChanged, &state->player, [weak, finish, audio](qint64 d) {
		if (const auto state = weak.lock(); state && !state->finished) {
			state->duration = int(d / 1000);
			if (d > 0 && (audio || !state->frame.isNull())) {
				finish();
			}
		}
	});
	QObject::connect(&state->player, &QMediaPlayer::errorOccurred, &state->player, [finish] {
		finish();
	});
	QTimer::singleShot(3500, context.get(), [state, finish] {
		finish();
	});
	state->player.setSource(QUrl::fromLocalFile(path));
	if (!state->finished) {
		state->player.play();
	}
}

std::vector<PendingFile> PendingFromPaths(const QStringList &paths) {
	auto result = std::vector<PendingFile>();
	for (const auto &path : paths) {
		if (QFileInfo(path).isFile()) {
			result.push_back({ .path = path });
		}
	}
	return result;
}

Bridge::Core::OutgoingMedia Prepare(
		const PendingFile &file,
		bool compress,
		QString *error) {
	auto result = Bridge::Core::OutgoingMedia();
	if (compress && file.isImage()) {
		auto image = ReadImage(file);
		if (image.isNull()) {
			*error = u"Could not read the image."_q;
			return result;
		}
		if (std::max(image.width(), image.height()) > kPhotoMaxSide) {
			image = image.scaled(kPhotoMaxSide, kPhotoMaxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		}
		result.kind = Bridge::Kind::Image;
		result.bytes = Jpeg(image, kPhotoQuality);
		result.mime = u"image/jpeg"_q;
		result.width = image.width();
		result.height = image.height();
		result.thumbnail = Jpeg(
			image.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation),
			kThumbnailQuality);
		result.fileName = file.displayName();
		return result;
	}
	if (compress && file.isVideo()) {
		auto f = QFile(file.path);
		if (f.size() > kMaxFileBytes) {
			*error = u"Files up to 200 MB can be sent."_q;
			return result;
		}
		if (!f.open(QIODevice::ReadOnly)) {
			*error = u"Could not read "_q + file.displayName();
			return result;
		}
		const auto probe = ProbeVideo(file.path);
		result.kind = Bridge::Kind::Video;
		result.bytes = f.readAll();
		const auto mime = QMimeDatabase().mimeTypeForFile(file.path).name();
		result.mime = (mime == u"video/webm"_q || mime == u"video/quicktime"_q) ? mime : u"video/mp4"_q;
		result.fileName = file.displayName();
		result.duration = probe.duration;
		if (!probe.frame.isNull()) {
			result.width = probe.frame.width();
			result.height = probe.frame.height();
			result.thumbnail = Jpeg(
				probe.frame.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation),
				kThumbnailQuality);
		}
		return result;
	}
	if (compress && file.isAudio()) {
		auto f = QFile(file.path);
		if (f.size() > kMaxFileBytes) {
			*error = u"Files up to 200 MB can be sent."_q;
			return result;
		}
		if (!f.open(QIODevice::ReadOnly)) {
			*error = u"Could not read "_q + file.displayName();
			return result;
		}
		result.kind = Bridge::Kind::Audio;
		result.bytes = f.readAll();
		result.mime = QMimeDatabase().mimeTypeForFile(file.path).name();
		result.fileName = file.displayName();
		return result;
	}
	result.kind = Bridge::Kind::Document;
	result.fileName = file.displayName();
	if (!file.path.isEmpty()) {
		auto f = QFile(file.path);
		if (f.size() > kMaxFileBytes) {
			*error = u"Files up to 200 MB can be sent."_q;
			return result;
		}
		if (!f.open(QIODevice::ReadOnly)) {
			*error = u"Could not read "_q + result.fileName;
			return result;
		}
		result.bytes = f.readAll();
		result.mime = QMimeDatabase().mimeTypeForFile(file.path).name();
		if (file.isImage()) {
			const auto image = ReadImage(file);
			if (!image.isNull()) {
				result.thumbnail = Jpeg(
					image.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation),
					kThumbnailQuality);
			}
		}
	} else {
		// A pasted image sent as a file: PNG keeps it lossless.
		auto buffer = QBuffer(&result.bytes);
		buffer.open(QIODevice::WriteOnly);
		file.image.save(&buffer, "PNG");
		result.mime = u"image/png"_q;
		result.fileName = u"image.png"_q;
	}
	return result;
}

void PrepareBatchAsync(
		not_null<QObject*> context,
		std::vector<PendingFile> files,
		bool compress,
		Fn<void(std::vector<Bridge::Core::OutgoingMedia> items, QStringList errors)> done) {
	struct ProbeInfo {
		QImage frame;
		int duration = 0;
	};
	struct Shared {
		std::vector<PendingFile> files;
		bool compress = true;
		std::vector<ProbeInfo> probes;
		int pendingProbes = 0;
		QPointer<QObject> context;
		Fn<void(std::vector<Bridge::Core::OutgoingMedia>, QStringList)> done;
	};
	auto shared = std::make_shared<Shared>();
	shared->files = std::move(files);
	shared->compress = compress;
	shared->probes.resize(shared->files.size());
	shared->context = context;
	shared->done = std::move(done);

	const auto startWorker = [shared] {
		QThreadPool::globalInstance()->start([shared] {
			auto items = std::vector<Bridge::Core::OutgoingMedia>();
			auto errors = QStringList();
			for (auto i = 0; i != int(shared->files.size()); ++i) {
				const auto &file = shared->files[i];
				auto error = QString();
				auto media = Bridge::Core::OutgoingMedia();
				const auto asMedia = file.isAudio() ? !file.audioAsFile : shared->compress;
				if (asMedia && (file.isVideo() || file.isAudio())) {
					auto f = QFile(file.path);
					if (f.size() > kMaxFileBytes) {
						error = u"Files up to 200 MB can be sent."_q;
					} else if (!f.open(QIODevice::ReadOnly)) {
						error = u"Could not read "_q + file.displayName();
					} else {
						const auto &probe = shared->probes[i];
						media.bytes = f.readAll();
						media.fileName = file.displayName();
						const auto mime = QMimeDatabase().mimeTypeForFile(file.path).name();
						if (file.isVideo()) {
							media.kind = Bridge::Kind::Video;
							media.mime = mime.startsWith(u"video/"_q) || mime == u"application/x-matroska"_q ? mime : u"video/mp4"_q;
							media.duration = probe.duration;
							if (!probe.frame.isNull()) {
								media.width = probe.frame.width();
								media.height = probe.frame.height();
								media.thumbnail = Jpeg(
									probe.frame.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation),
									kThumbnailQuality);
							}
						} else {
							media.kind = Bridge::Kind::Audio;
							media.mime = mime;
							media.duration = probe.duration;
						}
					}
				} else {
					media = Prepare(file, asMedia, &error);
				}
				if (!error.isEmpty() || media.bytes.isEmpty()) {
					errors.push_back(error.isEmpty() ? (u"Could not read "_q + file.displayName()) : error);
					continue;
				}
				items.push_back(std::move(media));
			}
			if (const auto ctx = shared->context) {
				QMetaObject::invokeMethod(ctx, [shared, items = std::move(items), errors = std::move(errors)]() mutable {
					if (shared->context) {
						shared->done(std::move(items), errors);
					}
				}, Qt::QueuedConnection);
			}
		});
	};

	for (const auto &file : shared->files) {
		if ((file.isAudio() && !file.audioAsFile) || (compress && file.isVideo())) {
			++shared->pendingProbes;
		}
	}
	if (shared->pendingProbes == 0) {
		startWorker();
		return;
	}
	for (auto i = 0; i != int(shared->files.size()); ++i) {
		const auto &file = shared->files[i];
		if ((!file.isAudio() || file.audioAsFile) && (!compress || !file.isVideo())) {
			continue;
		}
		ProbeMediaAsync(context, file.path, [shared, i, startWorker](QImage frame, int duration) {
			shared->probes[i] = { std::move(frame), duration };
			if (--shared->pendingProbes == 0) {
				startWorker();
			}
		});
	}
}

} // namespace History
