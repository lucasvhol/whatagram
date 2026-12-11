// SPDX-License-Identifier: GPL-3.0-or-later
//
// Automatic media download (tdesktop's / WhatsApp's "auto-download"
// settings): which kinds download on their own when they come into view,
// separately for private chats and groups. Videos and files only up to a
// size limit; larger ones wait for a click.
#pragma once

#include "bridge/bridge.h"

#include <optional>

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

// The first-run wizard's simple choice over the eight switches above.
enum class Preset {
	PhotosAndVoice, // WhatsApp's defaults, in private chats and groups
	PrivateEverything, // all kinds in private chats (up to kSizeLimit);
	                   // groups keep photos and voice messages
	Nothing, // every download waits for a click
};
void ApplyPreset(Preset preset);
// The preset the switches match, if any (otherwise set in Settings).
[[nodiscard]] std::optional<Preset> CurrentPreset();

// Whether this media downloads on its own (stickers always do).
[[nodiscard]] bool Allowed(Bridge::Kind kind, int64_t size, bool group);

} // namespace Window::AutoDownload
