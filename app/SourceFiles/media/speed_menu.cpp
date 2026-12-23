// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/playback.h"

#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"

#include <cmath>

namespace Media {

void FillSpeedMenu(
		not_null<Ui::PopupMenu*> menu,
		double current,
		Fn<void(double)> chosen) {
	for (const auto speed : kSpeeds) {
		menu->addAction(
			(speed == 1.) ? u"Normal"_q : FormatSpeed(speed),
			[=] { chosen(speed); },
			(std::abs(speed - current) < 0.01) ? &st::menuIconChecked : nullptr);
	}
}

} // namespace Media
