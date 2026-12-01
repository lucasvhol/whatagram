// SPDX-License-Identifier: GPL-3.0-or-later
//
// Day / night themes. The night palette is tdesktop's own night theme
// (vendored colors, see third_party/Resources/PROVENANCE.md), applied to
// lib_ui's palette the way tdesktop's Window::Theme applies a theme file.
#pragma once

#include <QtCore/QString>
#include <QtGui/QColor>

#include <optional>

namespace Window::Theme {

enum class Kind {
	Day,
	Night, // tdesktop's night theme
	Green, // tdesktop's night theme in WhatsApp's green
	WhatsAppDark, // WhatsApp's own dark colors (the default)
	WhatsAppLight, // WhatsApp's own light colors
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
void RefreshAppearance();

// The chat area's plain color for WhatsApp's themes (none for the others,
// which draw their own gradient).
[[nodiscard]] std::optional<QColor> ChatBackground();
// WCAG 2.1 contrast ratio between two opaque colors (1.0..21.0).
[[nodiscard]] double ContrastRatio(QColor a, QColor b);

} // namespace Window::Theme
