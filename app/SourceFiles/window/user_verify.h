// SPDX-License-Identifier: GPL-3.0-or-later
//
// Asks the person at the computer to prove it is them (Windows Hello:
// PIN, fingerprint or face), as the locked chats folder requires.
#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>

class QWidget;

namespace Window {

enum class VerifyResult {
	Verified,
	Canceled,
	// Windows Hello is not set up (or is disabled) on this computer.
	NotAvailable,
	Failed,
};

// Shows the system prompt over `window`; `done` runs on the main thread.
void VerifyUser(QWidget *window, const QString &message, Fn<void(VerifyResult)> done);

} // namespace Window
