// SPDX-License-Identifier: GPL-3.0-or-later
//
// tdesktop's layer show / hide: boxes fade in over the dimmed window and
// fade out before they go.
#pragma once

#include "base/basic_types.h"

class QWidget;

namespace Ui::Telezap {

// Call right after showing a box (an overlay over the main window).
void FadeInLayer(not_null<QWidget*> layer);

// Fades the box out, then hides and deletes it. A second call is ignored.
void FadeOutLayer(not_null<QWidget*> layer);

} // namespace Ui::Telezap
