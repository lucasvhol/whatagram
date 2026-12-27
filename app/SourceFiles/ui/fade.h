// SPDX-License-Identifier: GPL-3.0-or-later
//
// tdesktop's layer show / hide: boxes fade in over the dimmed window and
// fade out before they go.
#pragma once

#include "base/basic_types.h"

class QWidget;

namespace Ui::Whatagram {

// Keeps an overlay widget locked to its parent's rect across resize, maximize,
// restore, and DPI changes. Called automatically by FadeInLayer().
void BindOverlayGeometry(not_null<QWidget*> layer);
// After a layout pass raised a decoration (the chat card's corners, the
// split handle), puts the open overlays (BindOverlayGeometry layers: the
// settings, the main menu, boxes) back on top, in their own order.
void RaiseBoundOverlays(not_null<QWidget*> parent);
// The property it looks for: set it on a small widget over the content that
// keeps its own geometry (a toast, the update's progress).
inline constexpr auto kOverlayProperty = "whatagramGeometryBound";

// For an overlay that takes the focus: call the first one before focusing it,
// and the second one as it starts to close. If the focus is still in it, it
// goes back where it was. FadeInLayer() and FadeOutLayer() do both.
void RememberFocus(not_null<QWidget*> layer);
void ReturnFocus(not_null<QWidget*> layer);

// Call right after showing a box (an overlay over the main window) and before
// focusing it: the focus goes back where it was when the box closes.
void FadeInLayer(not_null<QWidget*> layer);

// Fades the box out, then hides and deletes it. A second call is ignored.
void FadeOutLayer(not_null<QWidget*> layer);

} // namespace Ui::Whatagram
