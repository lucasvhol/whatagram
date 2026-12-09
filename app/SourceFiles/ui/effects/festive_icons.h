// SPDX-License-Identifier: GPL-3.0-or-later
//
// Painting the festive menu icons (window/seasonal.h's MenuIconPack): alpha
// masks bundled at 1x, 2x and 3x, tinted with one color the way Telegram
// Android tints its drawer icons (PorterDuff SRC_IN) and lib_ui tints a
// style::icon. Decoded and scaled once per resource and device size, tinted
// once per color; a paint is a single drawImage.
#pragma once

#include <QtCore/QRect>
#include <QtCore/QString>
#include <QtGui/QColor>
#include <QtGui/QImage>

class QPainter;

namespace Ui {

// The mask for `resource` (a FestiveMenuIconResource path) at `deviceSize`
// pixels: the bundled scale that fits (an exact one as is, else the next
// larger one box-filtered down); null when the files are missing or broken.
[[nodiscard]] QImage FestiveIconMask(const QString &resource, int deviceSize);

// The tinted icon in `target` (logical pixels, the standard icon's own
// size and place). False, painting nothing, when the resource can't be
// loaded: the caller paints the standard icon instead.
bool PaintFestiveIcon(
	QPainter &p,
	const QString &resource,
	QRect target,
	QColor color);

// Drops every cached mask and tinted image (tests; the caches are small
// and keyed by size and color, so a palette change needs nothing).
void ClearFestiveIconCache();
[[nodiscard]] int FestiveIconCacheSize();

} // namespace Ui
