// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/preview_decode.h"

#include <QtCore/QBuffer>
#include <QtCore/QDebug>
#include <QtCore/QIODevice>
#include <QtGui/QImageReader>

namespace Ui::Whatagram {
namespace {

void ScaleReader(QImageReader &reader, QSize target, bool contain) {
	const auto size = reader.size();
	if (!size.isValid() || target.isEmpty()) {
		return;
	}
	// reader.size() is before EXIF rotation; the scaled size is too.
	const auto rotated = (reader.transformation() & QImageIOHandler::TransformationRotate90);
	const auto box = rotated ? target.transposed() : target;
	// Contain: fit inside the box. Cover: fill it (the crop follows),
	// so neither side ends up smaller than the bubble and blurry.
	const auto scaled = size.scaled(
		box,
		contain ? Qt::KeepAspectRatio : Qt::KeepAspectRatioByExpanding
	).expandedTo(QSize(1, 1));
	if (scaled.width() < size.width() && scaled.height() < size.height()) {
		reader.setScaledSize(scaled);
	}
}

QImage Decode(QIODevice &device, QSize target, bool contain) {
	auto reader = QImageReader(&device);
	reader.setAutoTransform(true);
	ScaleReader(reader, target, contain);
	return reader.read();
}

} // namespace

QImage DecodePreviewImage(QIODevice &stream, QSize target, bool contain, qint64 memoryCap) {
	const auto total = stream.isSequential() ? qint64(-1) : stream.size();
	const auto rewind = [&] {
		return stream.isSequential() || stream.seek(0);
	};
	if (!rewind()) {
		return {};
	}
	auto format = QImageReader::imageFormat(&stream);
	const auto jpeg = (format == "jpeg" || format == "jpg");
	const auto fits = (total >= 0 && total <= memoryCap);
	if (!jpeg || !fits) {
		if (!rewind()) {
			return {};
		}
		auto image = Decode(stream, target, contain);
		if (!image.isNull() || !fits) {
			return image;
		}
	}
	// In memory: what streaming could not decode (every JPEG from the
	// cache's device did not), for files small enough to hold.
	if (!rewind()) {
		return {};
	}
	auto bytes = stream.readAll();
	if (bytes.size() != total) {
		qWarning() << "media preview: read" << bytes.size() << "of" << total;
	}
	auto buffer = QBuffer(&bytes);
	buffer.open(QIODevice::ReadOnly);
	return Decode(buffer, target, contain);
}

} // namespace Ui::Whatagram
