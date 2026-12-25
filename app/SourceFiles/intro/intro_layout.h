// SPDX-License-Identifier: GPL-3.0-or-later
//
// Geometry shared by the first-run wizard's personalization steps (3-6):
// one centred column that the header, the content and the footer all
// line up on, and the small painted pieces drawn in it (the step
// progress, section headers with an optional description).
#pragma once

#include <QtCore/QRect>
#include <QtCore/QSize>
#include <QtCore/QString>

#include <vector>

class QPainter;

namespace Intro {

enum class Stage;

// A row of the pages with one centred column (Welcome, Link, Sync,
// Complete): its height and the space above it.
struct PageRow {
	int height = 0;
	int skip = 0;
};
// The top of each row in a page `available` high. The page sits a little
// above the middle; short of room, the space between the rows shrinks (to
// a third) before anything runs past the margin.
[[nodiscard]] std::vector<int> StackPageRows(
	int available,
	int margin,
	const std::vector<PageRow> &rows);
// The side of the QR code's card: what the other rows leave.
[[nodiscard]] int QrCardSide(
	int available,
	int margin,
	const std::vector<PageRow> &others,
	int least,
	int most);

// Where the personalization chrome goes in a wizard of `size`. Nothing
// here depends on the stage, so the header and footer stay put between
// steps.
struct PrefsChrome {
	QRect column; // the shared column: x and width (y 0, full height)
	QRect header; // the header band inside the column
	QRect progress; // the step segments
	QRect title;
	QRect subtitle;
	QRect viewport; // the scrolled content's area (full width)
	QRect footer; // the footer band inside the column
};
[[nodiscard]] PrefsChrome ComputePrefsChrome(QSize size);

// A step's content width inside the column: every step uses the whole
// column for now, so the content's edges line up with the header's and
// the footer's. A step that needs more room would widen here.
[[nodiscard]] int PrefsContentWidth(Stage stage, const PrefsChrome &chrome);

// The content's top inside the viewport: content that fits sits a bit
// above the middle (40% of the free space above, 60% below), taller
// content starts at the top and scrolls.
[[nodiscard]] int BalancedContentTop(int natural, int viewport);
// The scrolled widget's height for `natural` content: the viewport's
// when it fits (nothing to scroll), else the content with its margins.
[[nodiscard]] int BalancedContentHeight(int natural, int viewport);

// The footer's controls in `footer`: Back's label at its left edge (the
// flat button sticking out by its `backInset` padding), Continue at its
// right edge and Skip just left of Continue, centred vertically.
struct PrefsFooter {
	QRect back;
	QRect skip;
	QRect primary;
};
[[nodiscard]] PrefsFooter ComputePrefsFooter(
	QRect footer,
	QSize back,
	int backInset,
	QSize skip,
	QSize primary);

// The step segments: `current` (0-based) of `count`.
void PaintStepProgress(QPainter &p, QRect rect, int current, int count);

// A section's header above its controls: the title and, when given, a
// wrapped description under it. Takes SectionHeaderHeight() vertically,
// including the skip down to the controls.
[[nodiscard]] int SectionHeaderHeight(int width, const QString &description);
void PaintSectionHeader(
	QPainter &p,
	QRect rect,
	const QString &title,
	const QString &description);

} // namespace Intro
