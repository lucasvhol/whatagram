// SPDX-License-Identifier: GPL-3.0-or-later
//
// Day / night themes. The night palette is tdesktop's own night theme
// (vendored colors, see third_party/Resources/PROVENANCE.md), applied to
// lib_ui's palette the way tdesktop's Window::Theme applies a theme file.
#pragma once

#include <QtCore/QString>

namespace Window::Theme {

enum class Kind {
	Day,
	Night, // tdesktop's night theme
	Green, // tdesktop's night theme in WhatsApp's green (the default)
};

[[nodiscard]] Kind Current();
// Applies and remembers the choice; repaints every window.
void SetCurrent(Kind kind);

// Night or Green.
[[nodiscard]] bool NightMode();
// Day, or back to the last dark theme.
void SetNightMode(bool night);
// At startup, before the first window shows.
void ApplySaved();

} // namespace Window::Theme
