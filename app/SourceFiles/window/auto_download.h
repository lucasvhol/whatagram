// SPDX-License-Identifier: GPL-3.0-or-later
//
// Automatic media download (tdesktop's / WhatsApp's "auto-download"
// settings): which kinds download on their own when they come into view,
// separately for private chats and groups. Videos and files only up to a
// size limit; larger ones wait for a click.
#pragma once

#include "bridge/bridge.h"

namespace Window::AutoDownload {

enum class Type {
	Photos,
	Voice,
	Videos,
	Files,
};

inline constexpr auto kSizeLimit = int64_t(16) * 1024 * 1024;

[[nodiscard]] bool Enabled(Type type, bool group);
void SetEnabled(Type type, bool group, bool enabled);

// Whether this media downloads on its own (stickers always do).
[[nodiscard]] bool Allowed(Bridge::Kind kind, int64_t size, bool group);

} // namespace Window::AutoDownload
