// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where the main window was: its size and place when not maximized, and
// whether it was maximized. Kept in settings.ini between runs.
#pragma once

#include <QtCore/QRect>
#include <QtCore/QSize>

#include <optional>
#include <vector>

namespace Window {

struct WindowPlacement {
	QRect normal; // not maximized, without the system's frame
	bool maximized = false;

	friend bool operator==(const WindowPlacement &, const WindowPlacement &) = default;
};

[[nodiscard]] std::optional<WindowPlacement> SavedWindowPlacement();
void SaveWindowPlacement(const WindowPlacement &placement);

// `wanted` as it can be shown on `screens` (their free areas) now: left
// alone while its top edge can be reached, else moved (and shrunk, if need
// be) into the screen it was mostly on. An empty rect when it is on none of
// them any more (a screen was unplugged): the default place is used then.
[[nodiscard]] QRect FitWindowPlacement(
	QRect wanted,
	const std::vector<QRect> &screens,
	QSize minimum);

} // namespace Window
