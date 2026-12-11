// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "window/communities_model.h"

namespace Window::Communities {

// The core's community rows as the model's (one FFI read: call it on
// events, never in paint).
[[nodiscard]] std::vector<Community> Load(not_null<Bridge::Core*> core);

// Chats the list shows, with their unread counts (locked and left ones are
// not in it).
[[nodiscard]] std::map<QString, int> VisibleUnread(not_null<Bridge::Core*> core);

} // namespace Window::Communities
