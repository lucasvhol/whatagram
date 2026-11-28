// SPDX-License-Identifier: GPL-3.0-or-later
//
// The incoming message sound (Telegram Desktop's default) and the call
// tones (synthesized).
#pragma once

#include <QtCore/QString>

namespace Window {

// A notification sound by its setting: "telegram", "pidgin",
// "pidgin-alert", "none", or a file's path. One at a time.
void PlaySound(const QString &choice);
// Its name for the settings.
[[nodiscard]] QString SoundName(const QString &choice);

// Calls: a ringtone for an incoming call, a ringback tone while ours
// rings; both repeat until stopped.
void PlayCallTone(bool incoming);
void StopCallTone();

} // namespace Window
