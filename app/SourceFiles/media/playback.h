// SPDX-License-Identifier: GPL-3.0-or-later
//
// What every player shares: the speeds, how they are written, their menu,
// how times are written and how the volume slider maps to loudness.
#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>

#include <array>

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Media {

inline constexpr auto kSpeeds = std::array{ 0.5, 1., 1.25, 1.5, 1.75, 2. };

// The nearest speed we offer (a stored value may be anything).
[[nodiscard]] double ValidSpeed(double speed);
// "1x", "1.25x".
[[nodiscard]] QString FormatSpeed(double speed);
// A click on the speed: 1x, 1.5x, 2x and back, as on WhatsApp.
[[nodiscard]] double NextSpeed(double speed);
// One step slower (-1) or faster (1) in the full list.
[[nodiscard]] double StepSpeed(double speed, int direction);
// The full list, with the current speed checked.
void FillSpeedMenu(
	not_null<Ui::PopupMenu*> menu,
	double current,
	Fn<void(double)> chosen);

// "0:07", "12:34", "1:02:03".
[[nodiscard]] QString FormatDuration(qint64 ms);

// Loudness for a slider position (0..1). Hearing is logarithmic: with a
// linear volume most of the slider sounds almost the same.
[[nodiscard]] float OutputVolume(double slider);

} // namespace Media
