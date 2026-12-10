// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"
#include "ui/style/style_core_icon.h"
#include "window/settings_box.h"

#include <QtCore/QString>

#include <vector>

namespace Window::Settings {

struct SearchEntry {
	QString id;
	QString title;
	QString section;
	QString keywords;
	SettingsBox::Page page = SettingsBox::Page::Main;
	QString targetId;
	const style::icon *icon = nullptr;
	int depth = 1;
	Fn<bool()> available;
	Fn<void(SettingsBox&)> customAction;
};

[[nodiscard]] const std::vector<SearchEntry> &AllSearchEntries();

} // namespace Window::Settings
