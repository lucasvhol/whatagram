// SPDX-License-Identifier: GPL-3.0-or-later
//
// Which speakers playback uses: the device chosen in Settings > Speakers and
// Camera, or the current system default.
#pragma once

#include "base/basic_types.h"

class QAudioOutput;

namespace Media {

// Points an output at the chosen device and keeps it there when Windows'
// devices change (a QAudioOutput otherwise stays on the device it was
// created with).
void ApplyOutputDevice(not_null<QAudioOutput*> output);

// Re-reads the setting for one output (no change tracking).
void RefreshOutputDevice(not_null<QAudioOutput*> output);

} // namespace Media
