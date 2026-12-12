// SPDX-License-Identifier: GPL-3.0-or-later
//
// The tiny JPEG a WhatsApp media message carries, blurred the way
// WhatsApp and Telegram show media that is not downloaded yet.
#pragma once

#include <QtGui/QColor>
#include <QtGui/QImage>

class QString;

namespace Ui::Whatagram {

// Embedded thumbnails are at most this big on their longer side; larger
// ones are the server's sharp thumbnail and are drawn as they are.
inline constexpr auto kBlurThumbnailMaxSide = 100;

[[nodiscard]] bool ShouldBlurThumbnail(const QImage &thumbnail);

// A soft version of `thumbnail` (same size). Cheap: a few box-blur passes
// over at most 100x100 pixels.
[[nodiscard]] QImage BlurThumbnail(const QImage &thumbnail);

// For media WhatsApp sent without any preview (most photos on linked
// devices): a soft, blurred-photo-like wash around `base`, the same for
// the same `seed` (a message id), drawn scaled up over the whole tile.
// Small (16x12) and cached, so cheap to call from paint.
[[nodiscard]] QImage PlaceholderBlur(const QString &seed, QColor base);

} // namespace Ui::Whatagram
