// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat wallpaper: a soft gradient (default; Whatagram's own colors, darker in
// night mode), plain, or an image the user picks, with optional theme-aware
// doodle pattern overlays (Follow Theme, None, Forest Doodles, Ocean Doodles).
// Drawn fixed behind the message list, as tdesktop draws its background.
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

enum class PatternMode {
	FollowTheme,
	None,
	ForestDoodles,
	OceanDoodles,
	ChristmasDoodles,
	// Only through Follow Theme, with the other festive themes.
	NewYearDoodles,
	ValentineDoodles,
	HalloweenDoodles,
};

[[nodiscard]] Mode CurrentMode();
void SetMode(Mode mode);
// Copies the image into Whatagram's data folder; false if unreadable.
bool SetImage(const QString &path);

[[nodiscard]] PatternMode CurrentPattern();
[[nodiscard]] PatternMode EffectivePattern();
void SetPattern(PatternMode mode);
[[nodiscard]] int PatternIntensity(); // 15..100 (default 35)
void SetPatternIntensity(int intensity);
[[nodiscard]] int PatternScale(); // 75..150 percent (default 100)
void SetPatternScale(int scale);
void ResetPatternDefaults();
// How much the user's own image is blurred: 0 (sharp, default)..100.
[[nodiscard]] int ImageBlur();
void SetImageBlur(int blur);

// Paints the part `clip` of a background covering `viewport` (both in the
// painter's coordinates). The background does not move with scrolling:
// pass the visible area as `viewport`.
void Paint(QPainter &p, QRect viewport, QRect clip);

// A small preview of one mode (the settings' background tiles); an
// image not chosen yet shows as empty.
void PaintPreview(QPainter &p, QRect rect, Mode mode);
void PaintPatternPreview(
	QPainter &p,
	QRect rect,
	Mode bgMode,
	PatternMode pattern,
	int intensity = -1,
	int scale = -1);
[[nodiscard]] bool HasImage();

} // namespace Window::Background
