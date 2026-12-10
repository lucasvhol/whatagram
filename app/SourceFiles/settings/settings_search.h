// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "settings/settings_registry.h"

#include <QtCore/QString>

#include <vector>

namespace Window::Settings {

struct SearchMatch {
	const SearchEntry *entry = nullptr;
	int score = 0;
};

[[nodiscard]] std::vector<SearchMatch> SearchSettings(const QString &query);

} // namespace Window::Settings
