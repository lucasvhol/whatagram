// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the Status viewer puts things: a frame in the shape of the photo or
// video, and who comes after whom. Plain functions, tested on their own.
#pragma once

#include <QtCore/QRect>
#include <QtCore/QSize>
#include <QtCore/QString>

#include <vector>

namespace Window {

// Pixels at 100%: the viewer scales them.
struct StatusMetrics {
	int top = 16; // above the frame
	int bottom = 72; // under it: the reply field or the viewers
	int margin = 12; // at its sides, without arrows
	int arrows = 72; // at its sides, with them
	int arrowsFrom = 560; // the window's width that has room for arrows
	int minWidth = 340; // the name and the buttons fit
	int minHeight = 360;
	int maxWidth = 1280;
	int closeSize = 52; // the X in the window's corner
};

// The media's shape: the size its sender stated, the other way around when
// the thumbnail (always upright) says so, or the thumbnail's own when the
// two don't agree at all. Empty when nothing is known.
[[nodiscard]] QSize StatusMediaShape(QSize stated, QSize thumbnail);

[[nodiscard]] bool StatusArrowsFit(int windowWidth, const StatusMetrics &metrics);

// The most a photo or video can take in this window.
[[nodiscard]] QSize StatusLargestFrame(QSize window, const StatusMetrics &metrics);

// The frame: as large as fits in the media's shape, no smaller than its
// controls need. Text and voice (an empty shape) get a phone's portrait.
[[nodiscard]] QRect StatusFrame(QSize window, QSize shape, const StatusMetrics &metrics);

// Where media goes inside its frame: all of it, or centered with the
// backdrop at two sides.
[[nodiscard]] QRect StatusMediaRect(QSize frame, QSize media);

// Whoever comes `step` after `current` in the order the viewer opened with,
// skipping those with nothing left to show. Not the list's order now:
// there, a person moves down as soon as all of theirs is seen.
[[nodiscard]] const QString *StatusNeighbour(
	const std::vector<QString> &order,
	const std::vector<QString> &available,
	const QString &current,
	int step);

// The Status popup's cards, in columns. Pixels at 100%, as above.
struct StatusGridMetrics {
	int side = 18; // beside the cards
	int gap = 12; // between them
	int card = 176; // a card's width, when the window has room
	int minCard = 144; // narrower than this, one column less instead
	int minColumns = 3;
	int maxColumns = 5;
};

// The width that shows the largest section (this many cards) well.
[[nodiscard]] int StatusGridWidth(int cards, const StatusGridMetrics &metrics);
[[nodiscard]] int StatusGridColumns(int width, const StatusGridMetrics &metrics);
// A section's card: they all have the same size and fill the width.
[[nodiscard]] QRect StatusGridCard(int index, int top, int width, const StatusGridMetrics &metrics);
// Where an arrow key goes from an item: left and right in order, up and
// down to the nearest row. Empty rects are skipped; `from` when there is
// nothing that way.
[[nodiscard]] int StatusGridStep(const std::vector<QRect> &items, int from, Qt::Key key);

} // namespace Window
