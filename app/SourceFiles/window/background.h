// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat wallpaper: a soft gradient (default; Telezap's own colors, darker in
// night mode), plain, or an image the user picks. Drawn fixed behind the
// message list, as tdesktop draws its background.
#pragma once

#include <QtCore/QRect>
#include <QtCore/QString>

class QPainter;

namespace Window::Background {

enum class Mode {
	Gradient,
	Plain,
	Image,
};

[[nodiscard]] Mode CurrentMode();
void SetMode(Mode mode);
// Copies the image into Telezap's data folder; false if unreadable.
bool SetImage(const QString &path);

// Paints the part `clip` of a background covering `viewport` (both in the
// painter's coordinates). The background does not move with scrolling:
// pass the visible area as `viewport`.
void Paint(QPainter &p, QRect viewport, QRect clip);

// A small preview of one mode (the settings' background tiles); an
// image not chosen yet shows as empty.
void PaintPreview(QPainter &p, QRect rect, Mode mode);
[[nodiscard]] bool HasImage();

} // namespace Window::Background
