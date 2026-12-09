// SPDX-License-Identifier: GPL-3.0-or-later
//
// Plays an animated sticker: an animated WebP (decoded a frame at a time
// with Qt's WebP reader) or WhatsApp's Lottie sticker (a ".was" ZIP with
// animation/animation.json, rendered with rlottie, as tdesktop's
// lib_lottie does). Holds one frame, at the size it is shown.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QBuffer>
#include <QtGui/QImage>
#include <QtGui/QImageReader>

#include <memory>

namespace rlottie {
class Animation;
} // namespace rlottie

namespace Ui::Whatagram {

class StickerPlayer final {
public:
	// `size`: device pixels the frames are drawn at.
	StickerPlayer(const QByteArray &bytes, QSize size);
	~StickerPlayer();

	// More than one frame to show.
	[[nodiscard]] bool animated() const;
	// A Lottie sticker (only this player can draw it).
	[[nodiscard]] bool lottie() const { return _lottie != nullptr; }
	// Moves on to the frame due at `now` (ms); true if it changed.
	bool advance(int64_t now);
	[[nodiscard]] const QImage &frame() const;

	// A ".was" Lottie sticker's animation JSON (empty if not one).
	[[nodiscard]] static QByteArray LottieJson(const QByteArray &bytes);

private:
	void readWebp();
	void renderLottie();

	QSize _size;
	QImage _frame;
	int64_t _nextAt = 0;
	// WebP.
	QByteArray _bytes;
	std::unique_ptr<QBuffer> _buffer;
	std::unique_ptr<QImageReader> _reader;
	int _delay = 0;
	// Lottie.
	std::unique_ptr<rlottie::Animation> _lottie;
	size_t _lottieFrame = 0;
	size_t _lottieFrames = 0;
	double _frameRate = 30.;
	bool _animated = false;
};

} // namespace Ui::Whatagram
