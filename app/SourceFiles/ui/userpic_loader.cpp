// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/userpic_loader.h"

#include <QtCore/QBuffer>
#include <QtCore/QMetaObject>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

namespace Ui::Whatagram {

QImage DecodeCircleUserpic(const QByteArray &bytes, int pixels) {
	pixels = std::max(pixels, 1);
	if (bytes.isEmpty()) {
		return {};
	}
	auto buffer = QBuffer();
	buffer.setData(bytes);
	buffer.open(QIODevice::ReadOnly);
	auto reader = QImageReader(&buffer);
	reader.setAutoTransform(true);
	// Decode near the drawn size (in steps of 64, so a few sizes share a
	// decode), never the full picture.
	const auto step = (pixels + 63) / 64 * 64;
	const auto size = reader.size();
	if (size.isValid()) {
		const auto scaled = size.scaled(step, step, Qt::KeepAspectRatioByExpanding).expandedTo(QSize(1, 1));
		if (scaled.width() < size.width() && scaled.height() < size.height()) {
			reader.setScaledSize(scaled);
		}
	}
	const auto image = reader.read();
	if (image.isNull()) {
		return {};
	}
	auto circle = QImage(pixels, pixels, QImage::Format_ARGB32_Premultiplied);
	circle.fill(Qt::transparent);
	{
		auto q = QPainter(&circle);
		q.setRenderHint(QPainter::Antialiasing);
		q.setRenderHint(QPainter::SmoothPixmapTransform);
		auto path = QPainterPath();
		path.addEllipse(QRectF(0, 0, pixels, pixels));
		q.setClipPath(path);
		q.drawImage(
			QRect(0, 0, pixels, pixels),
			image.scaled(pixels, pixels, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
	}
	return circle;
}

UserpicLoader::UserpicLoader(
	Bytes bytes,
	std::function<void(const QString &id)> loaded,
	qint64 budget,
	int threads)
: _bytes(std::move(bytes))
, _loaded(std::move(loaded))
, _cache(budget) {
	_pool.setMaxThreadCount(std::max(threads, 1));
	// Long-lived: no thread start per avatar.
	_pool.setExpiryTimeout(-1);
}

UserpicLoader::~UserpicLoader() {
	_pool.clear();
	_pool.waitForDone();
}

const QPixmap *UserpicLoader::find(const QString &id, int pixels) {
	return _cache.find({ id, pixels });
}

bool UserpicLoader::missing(const QString &id) const {
	return _missing.contains(id);
}

void UserpicLoader::request(const QString &id, int pixels, qreal ratio, QByteArray memory) {
	const auto key = Key{ id, pixels };
	if (id.isEmpty() || pixels <= 0 || _missing.contains(id) || _cache.contains(key) || _pending.contains(key)) {
		return;
	}
	++_loadsStarted;
	const auto generation = _generation[id];
	_pending.emplace(key, generation);
	const auto bytes = _bytes;
	const auto context = &_context;
	_pool.start([=, this, memory = std::move(memory)] {
		const auto data = memory.isEmpty() && bytes ? bytes(id) : memory;
		auto image = DecodeCircleUserpic(data, pixels);
		// The loader outlives every task (its destructor waits for them).
		QMetaObject::invokeMethod(context, [=, this, image = std::move(image)]() mutable {
			finished(id, pixels, ratio, generation, std::move(image));
		}, Qt::QueuedConnection);
	});
}

void UserpicLoader::finished(const QString &id, int pixels, qreal ratio, quint64 generation, QImage image) {
	if (const auto i = _pending.find({ id, pixels }); i != _pending.end() && i->second == generation) {
		_pending.erase(i);
	}
	if (_generation[id] != generation) {
		return; // forgotten meanwhile: the next paint asks again
	}
	if (image.isNull()) {
		_missing.insert(id);
	} else {
		const auto cost = image.sizeInBytes();
		auto pixmap = QPixmap::fromImage(std::move(image));
		pixmap.setDevicePixelRatio(ratio > 0. ? ratio : 1.);
		_cache.insert({ id, pixels }, std::move(pixmap), cost);
	}
	if (_loaded) {
		_loaded(id);
	}
}

void UserpicLoader::forget(const QString &id) {
	++_generation[id];
	_missing.erase(id);
	_cache.eraseIf([&](const Key &key) { return key.first == id; });
	std::erase_if(_pending, [&](const auto &entry) { return entry.first.first == id; });
}

void UserpicLoader::waitForIdle() {
	_pool.waitForDone();
}

qint64 UserpicLoader::bytes() const {
	return _cache.bytes();
}

int UserpicLoader::pending() const {
	return int(_pending.size());
}

int UserpicLoader::loadsStarted() const {
	return _loadsStarted;
}

} // namespace Ui::Whatagram
