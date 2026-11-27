// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/send_files.h"

#include <QtCore/QBuffer>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QMimeDatabase>
#include <QtGui/QImageReader>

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

QString PendingFile::displayName() const {
	return path.isEmpty() ? u"image.jpg"_q : QFileInfo(path).fileName();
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

} // namespace History
