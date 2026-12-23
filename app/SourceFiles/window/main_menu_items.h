// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/style/style_core_types.h"

#include <QtCore/QString>

#include <vector>


namespace Window {

// When an entry is in the side menu besides its own show/hide setting.
enum class MainMenuCondition {
	None,
	OtherAccounts, // one row per other logged-in account
	FreeAccountSlot, // fewer accounts than the limit
	LockedChats, // some chats are locked
	ArchiveInMenu, // Archive shown in the menu and not empty
};

// One side menu entry. The table is the menu's order, and Settings and
// the first-run wizard list the customizable ones from it.
struct MainMenuItem {
	// Stable action id (festive icon manifest).
	QString id;
	// Show/hide setting (menu/show_<key>); empty: not customizable.
	QString key;
	// The menu's text.
	QString label;
	// The text in Settings and the wizard.
	QString settingsLabel;
	const style::icon *icon = nullptr;
	MainMenuCondition condition = MainMenuCondition::None;
	// Entries of one group stand together, a line between groups.
	int group = 0;
};

[[nodiscard]] const std::vector<MainMenuItem> &MainMenuItems();

// The ones with a setting, in menu order.
[[nodiscard]] std::vector<MainMenuItem> CustomizableMainMenuItems();

// A short note for conditional entries ("When you have other accounts"),
// empty for the rest.
[[nodiscard]] QString MainMenuConditionHint(MainMenuCondition condition);

} // namespace Window
