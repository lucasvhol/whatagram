// SPDX-License-Identifier: GPL-3.0-or-later
//
// The incoming message sound (Telegram Desktop's default) and the call
// tones (synthesized).
#pragma once

namespace Window {

void PlayNotificationSound();

// Calls: a ringtone for an incoming call, a ringback tone while ours
// rings; both repeat until stopped.
void PlayCallTone(bool incoming);
void StopCallTone();

} // namespace Window
