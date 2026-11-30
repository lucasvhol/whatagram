// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"

class QWidget;
class QString;

namespace Bridge {
class Core;
} // namespace Bridge

namespace Window {

void ShowChatNotifications(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

} // namespace Window
