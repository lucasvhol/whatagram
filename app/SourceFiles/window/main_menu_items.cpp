// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_menu_items.h"

#include "styles/style_whatagram.h"

namespace Window {

const std::vector<MainMenuItem> &MainMenuItems() {
	using C = MainMenuCondition;
	static const auto result = std::vector<MainMenuItem>{
		{ u"accounts"_q, u"accounts"_q, QString(), u"Other accounts"_q, &st::menuIconProfile, C::OtherAccounts, 0 },
		{ u"add_account"_q, u"add_account"_q, u"Add account"_q, u"Add account"_q, &st::menuIconAddAccount, C::FreeAccountSlot, 0 },
		{ u"archived"_q, QString(), u"Archived chats"_q, u"Archived chats"_q, &st::menuIconArchive, C::ArchiveInMenu, 1 },
		{ u"locked"_q, u"locked"_q, u"Locked chats"_q, u"Locked chats"_q, &st::menuIconLock, C::LockedChats, 1 },
		{ u"new_chat"_q, u"new_chat"_q, u"New chat"_q, u"New chat"_q, &st::menuIconNewChat, C::None, 2 },
		{ u"new_group"_q, u"new_group"_q, u"New group"_q, u"New group"_q, &st::menuIconGroups, C::None, 2 },
		{ u"new_channel"_q, u"new_channel"_q, u"New channel"_q, u"New channel"_q, &st::menuIconChannel, C::None, 2 },
		{ u"join"_q, u"join"_q, u"Join group or channel"_q, u"Join group or channel"_q, &st::menuIconLink, C::None, 2 },
		{ u"status"_q, u"status"_q, u"Status"_q, u"Status"_q, &st::menuIconStatus, C::None, 3 },
		{ u"communities"_q, u"communities"_q, u"Communities"_q, u"Communities"_q, &st::communityMenuIcon, C::None, 3 },
		{ u"calls"_q, u"calls"_q, u"Calls"_q, u"Calls"_q, &st::menuIconPhone, C::None, 3 },
		{ u"starred"_q, u"starred"_q, u"Starred messages"_q, u"Starred messages"_q, &st::menuIconStar, C::None, 3 },
		{ u"settings"_q, QString(), u"Settings"_q, u"Settings"_q, &st::menuIconSettings, C::None, 4 },
		{ u"shortcuts"_q, u"shortcuts"_q, u"Keyboard shortcuts"_q, u"Keyboard shortcuts"_q, &st::menuIconShortcuts, C::None, 4 },
	};
	return result;
}

std::vector<MainMenuItem> CustomizableMainMenuItems() {
	auto result = std::vector<MainMenuItem>();
	for (const auto &item : MainMenuItems()) {
		if (!item.key.isEmpty()) {
			result.push_back(item);
		}
	}
	return result;
}

QString MainMenuConditionHint(MainMenuCondition condition) {
	switch (condition) {
	case MainMenuCondition::OtherAccounts:
		return u"When you have other accounts"_q;
	case MainMenuCondition::FreeAccountSlot:
		return u"While you can add an account"_q;
	case MainMenuCondition::LockedChats:
		return u"When some chats are locked"_q;
	case MainMenuCondition::ArchiveInMenu:
		return u"When the archive is kept in the menu"_q;
	case MainMenuCondition::None:
		break;
	}
	return QString();
}

} // namespace Window
