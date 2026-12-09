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

// The animation profile (Settings > Advanced > Animation style), fixed for
// the process (a change applies after a restart):
// - Whatagram: Whatagram's own transitions.
// - Telegram: Telegram Desktop's behavior wherever Whatagram diverged —
//   cached-snapshot layer fades (tdesktop LayerStackWidget, 200 ms), and
//   immediate state changes where tdesktop has no animation.
void SetTelegramAnimationProfile(bool telegram);
[[nodiscard]] bool TelegramAnimationProfile();

// Call right after showing a box (an overlay over the main window).
void FadeInLayer(not_null<QWidget*> layer);

// Fades the box out, then hides and deletes it. A second call is ignored.
void FadeOutLayer(not_null<QWidget*> layer);

} // namespace Ui::Whatagram
