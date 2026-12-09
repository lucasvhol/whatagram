// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/sticker_player.h"

#include <QtCore/private/qzipreader_p.h>

#include <rlottie.h>

namespace Ui::Whatagram {
namespace {

constexpr auto kMinDelay = 20; // ms; WebP frames claiming 0 play at ~50 fps

} // namespace

QByteArray StickerPlayer::LottieJson(const QByteArray &bytes) {
	if (!bytes.startsWith("PK\x03\x04")) {
		return QByteArray();
	}
	auto buffer = QBuffer();
	buffer.setData(bytes);
	if (!buffer.open(QIODevice::ReadOnly)) {
		return QByteArray();
	}
	auto zip = QZipReader(&buffer);
	if (!zip.isReadable()) {
		return QByteArray();
	}
	// WhatsApp's layout: animation/animation.json (plus a signature); any
	// other JSON inside as a fallback.
	auto json = zip.fileData(u"animation/animation.json"_q);
	if (json.isEmpty()) {
		for (const auto &info : zip.fileInfoList()) {
			if (info.isFile && info.filePath.endsWith(u".json"_q) && !info.filePath.contains(u"secondary"_q)) {
				json = zip.fileData(info.filePath);
				break;
			}
		}
	}
	return json;
}

StickerPlayer::StickerPlayer(const QByteArray &bytes, QSize size)
: _size(size) {
	if (const auto json = LottieJson(bytes); !json.isEmpty()) {
		_lottie = rlottie::Animation::loadFromData(json.toStdString(), std::string(), std::string(), false);
		if (_lottie) {
			_lottieFrames = _lottie->totalFrame();
			_frameRate = std::max(_lottie->frameRate(), 1.);
			_animated = (_lottieFrames > 1);
			renderLottie();
		}
		return;
	}
	_bytes = bytes;
	_buffer = std::make_unique<QBuffer>(&_bytes);
	_buffer->open(QIODevice::ReadOnly);
	_reader = std::make_unique<QImageReader>(_buffer.get());
	_animated = _reader->supportsAnimation() && _reader->imageCount() != 1;
	readWebp();
}

StickerPlayer::~StickerPlayer() = default;

bool StickerPlayer::animated() const {
	return _animated;
}

const QImage &StickerPlayer::frame() const {
	return _frame;
}

void StickerPlayer::readWebp() {
	auto image = _reader->read();
	if (image.isNull()) {
		// The end: start over (a fresh reader rewinds the animation).
		_buffer->seek(0);
		_reader = std::make_unique<QImageReader>(_buffer.get());
		image = _reader->read();
	}
	if (image.isNull()) {
		_animated = false;
		return;
	}
	_delay = std::max(_reader->nextImageDelay(), kMinDelay);
	_frame = image.scaled(_size, Qt::KeepAspectRatio, Qt::SmoothTransformation)
		.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

void StickerPlayer::renderLottie() {
	if (!_lottie) {
		return;
	}
	auto image = QImage(_size, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto surface = rlottie::Surface(
		reinterpret_cast<uint32_t*>(image.bits()),
		size_t(image.width()),
		size_t(image.height()),
		size_t(image.bytesPerLine()));
	_lottie->renderSync(_lottieFrame, surface);
	_frame = std::move(image);
}

bool StickerPlayer::advance(int64_t now) {
	if (!_animated) {
		return false;
	}
	if (!_nextAt) {
		_nextAt = now + (_lottie ? int64_t(1000. / _frameRate) : _delay);
		return false;
	} else if (now < _nextAt) {
		return false;
	}
	if (_lottie) {
		// Skip frames when late, to keep the animation's own pace.
		const auto step = std::max<int64_t>(1, int64_t((now - _nextAt) * _frameRate / 1000.) + 1);
		_lottieFrame = (_lottieFrame + step) % std::max<size_t>(_lottieFrames, 1);
		renderLottie();
		_nextAt = now + int64_t(1000. / _frameRate);
	} else {
		readWebp();
		_nextAt = now + _delay;
	}
	return true;
}

} // namespace Ui::Whatagram
