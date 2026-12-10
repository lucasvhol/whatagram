// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>

namespace Window {

enum class SharedKind {
	Photos,
	Videos,
	Gifs,
	Files,
	Links,
	Audio,
	Voice,
	Polls,
	CommonGroups,
	Media,
};

[[nodiscard]] QString SharedTitle(SharedKind kind);

} // namespace Window
