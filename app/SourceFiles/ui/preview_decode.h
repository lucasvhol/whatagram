// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF7: decoding a media preview from the cache's stream at about the size
// it is drawn, without reading big files into memory.
#pragma once

#include "ui/image_cache.h"

#include <QtCore/QSize>
#include <QtGui/QImage>

class QIODevice;

namespace Ui::Whatagram {

// Decodes `stream` scaled toward `target` (fit inside with `contain`,
// cover otherwise; the caller crops). Reads from the stream directly; a
// JPEG (which failed over the cache's streaming device) or a failed
// stream decode is retried in memory, but only for files up to
// `memoryCap` bytes: a larger one gives a null image and its thumbnail
// stays.
[[nodiscard]] QImage DecodePreviewImage(
	QIODevice &stream,
	QSize target,
	bool contain,
	qint64 memoryCap = kMaxInMemoryPreviewBytes);

} // namespace Ui::Whatagram
