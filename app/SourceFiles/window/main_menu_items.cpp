// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_menu_items.h"

#include "styles/style_whatagram.h"

namespace Window {

const std::vector<MainMenuItem> &MainMenuItems() {
	using C = MainMenuCondition;
	static const auto result = std::vector<MainMenuItem>{
		{ u"profile"_q, QString(), u"My Profile"_q, u"My Profile"_q, &st::menuIconProfile },
		{ u"accounts"_q, u"accounts"_q, QString(), u"Other accounts"_q, &st::menuIconProfile, C::OtherAccounts },
		{ u"add_account"_q, u"add_account"_q, u"Add Account"_q, u"Add Account"_q, &st::menuIconAddAccount, C::FreeAccountSlot },
		{ u"archived"_q, QString(), u"Archived Chats"_q, u"Archived Chats"_q, &st::menuIconArchive, C::ArchiveInMenu },
		{ u"locked"_q, u"locked"_q, u"Locked Chats"_q, u"Locked Chats"_q, &st::menuIconLock, C::LockedChats },
		{ u"new_chat"_q, u"new_chat"_q, u"New Chat"_q, u"New Chat"_q, &st::menuIconNewChat },
		{ u"new_group"_q, u"new_group"_q, u"New Group"_q, u"New Group"_q, &st::menuIconGroups },
		{ u"new_channel"_q, u"new_channel"_q, u"New Channel"_q, u"New Channel"_q, &st::menuIconChannel },
		{ u"join"_q, u"join"_q, u"Join Group or Channel"_q, u"Join Group or Channel"_q, &st::menuIconLink },
		{ u"status"_q, u"status"_q, u"Status"_q, u"Status"_q, &st::menuIconStatus },
		{ u"communities"_q, u"communities"_q, u"Communities"_q, u"Communities"_q, &st::menuIconGroups },
		{ u"starred"_q, u"starred"_q, u"Favorites"_q, u"Favorites"_q, &st::menuIconStar },
		{ u"settings"_q, QString(), u"Settings"_q, u"Settings"_q, &st::menuIconSettings },
		{ u"shortcuts"_q, u"shortcuts"_q, u"Keyboard Shortcuts"_q, u"Keyboard Shortcuts"_q, &st::menuIconShortcuts },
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
