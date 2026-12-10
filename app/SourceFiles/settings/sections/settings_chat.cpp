// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "dialogs/category_editor.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"
#include "ui/widgets/checkbox.h"
#include "window/background.h"
#include "window/link_preview.h"
#include "window/theme.h"

#include <QtCore/QTimer>
#include <QtWidgets/QFileDialog>

#include <tuple>
#include <utility>
#include <vector>

namespace Window {

void SettingsBox::buildChatsPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::Flag;
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addHeader(u"Message layout"_q);
	raw->setLastEntryId(u"chats.layout"_q);
	raw->addDescription(u"Choose how messages are arranged in chats."_q);
	raw->addWidgets({
		new Ui::Whatagram::MessageLayoutCards(
			raw,
			[] { return MessagesOnLeft(); },
			[](bool allLeft) { SetBool(u"chats/all_left"_q, allLeft); },
			SettingsChanges()),
	}, 396, 0);
	raw->addHeader(u"Space between messages"_q);
	raw->setLastEntryId(u"chats.spacing"_q);
	raw->addSlider({ 0, 2, 4, 6, 8, 12, 16 }, [] {
		return MessageSpacing();
	}, [](int spacing) {
		auto settings = Settings();
		settings.setValue(u"chats/message_spacing"_q, spacing);
		NotifySettingsChanged();
	}, false);
	raw->addDescription(u"Extra pixels between messages in a chat. 0 is the default."_q);
	raw->addDivider();
	raw->addHeader(u"Messaging"_q);
	raw->addRadio(u"Send with Enter"_q, [] { return SendWithEnter(); }, [] {
		SetBool(u"chats/send_enter"_q, true);
	});
	raw->setLastEntryId(u"chats.send_enter"_q);
	raw->addRadio(u"Send with Ctrl+Enter"_q, [] { return !SendWithEnter(); }, [] {
		SetBool(u"chats/send_enter"_q, false);
	});
	raw->addToggle(nullptr, u"Format as you type"_q, FormatAsYouType, [](bool on) {
		SetBool(u"chats/format_as_you_type"_q, on);
	});
	raw->setLastEntryId(u"chats.format"_q);
	raw->addToggle(nullptr, u"Capitalize first letter"_q, CapitalizeFirstLetter, [](bool on) {
		SetBool(u"chats/capitalize_first"_q, on);
	});
	raw->setLastEntryId(u"chats.capitalize"_q);
	raw->addDivider();
	raw->addHeader(u"Message interactions"_q);
	raw->setLastEntryId(u"chats.double_click"_q);
	for (const auto &[value, text] : {
			std::pair{ 1, u"Double-click to reply"_q },
			std::pair{ 2, u"Double-click to react with \u2764\uFE0F"_q },
			std::pair{ 0, u"Double-click does nothing"_q } }) {
		raw->addRadio(text, [value = value] { return DoubleClickAction() == value; }, [value = value] {
			auto settings = Settings();
			settings.setValue(u"chats/double_click"_q, value);
			NotifySettingsChanged();
		});
	}
	raw->addDivider();
	raw->addHeader(u"Chat list & categories"_q);
	raw->addToggle(&st::menuIconChatBubble, u"Show category bar"_q, [] { return CategoryBarShown(); }, [=](bool on) {
		SetBool(u"dialogs/category_bar"_q, on);
		rebuild();
	});
	raw->setLastEntryId(u"chats.category_bar"_q);
	if (CategoryBarShown()) {
		raw->addRow(&st::menuIconTagFilter, u"Chat categories"_q, nullptr, [=] {
			showPage(Page::Categories, true);
		});
		raw->addToggle(&st::menuIconShowInChat, u"Fit sidebar to categories automatically"_q, [] { return AutoSidebarResize(); }, [](bool on) {
			SetBool(u"dialogs/auto_sidebar_resize"_q, on);
		});
		raw->addDescription(u"Choose and reorder the tabs over the chat list. Tabs that don't fit go into the \u22EF menu; double-click the sidebar's edge to fit them all."_q);
	} else {
		raw->addDescription(u"Category tabs are hidden; All chats is shown."_q);
	}
	raw->addDivider();
	raw->addHeader(u"Archived chats"_q);
	raw->setLastEntryId(u"chats.archive"_q);
	for (const auto &[place, text] : {
			std::pair{ ArchivePlace::List, u"Show in the chat list"_q },
			std::pair{ ArchivePlace::Collapsed, u"Collapsed in the chat list"_q },
			std::pair{ ArchivePlace::TopButton, u"A button next to search"_q },
			std::pair{ ArchivePlace::MainMenu, u"Move to the main menu"_q } }) {
		raw->addRadio(text, [place = place] { return ArchiveDisplay() == place; }, [place = place] {
			SetArchiveDisplay(place);
		});
	}
	raw->addDivider();
	raw->addHeader(u"Status"_q);
	raw->addToggle(&st::menuIconStatus, u"Use Status"_q, [] { return StatusEnabled(); }, [=](bool on) {
		SetBool(u"status/enabled"_q, on);
		rebuild();
	});
	raw->setLastEntryId(u"chats.status"_q);
	if (StatusEnabled()) {
		raw->addToggle(nullptr, u"Green rings on photos"_q, [] {
			return Flag(u"dialogs/status_rings"_q, true);
		}, [](bool on) {
			SetBool(u"dialogs/status_rings"_q, on);
		});
		raw->addDescription(u"The ring around a contact's photo when they post a Status."_q);
	} else {
		raw->addDescription(u"Status is hidden everywhere: no tab, no menu item, no rings on photos."_q);
	}
	raw->addDivider();
	raw->addRow(&st::menuIconCustomize, u"Main menu"_q, nullptr, [=] {
		showPage(Page::MainMenu, true);
	});
	raw->addRow(&st::menuIconShortcut, u"Keyboard Shortcuts"_q, nullptr, [=] {
		closeAnd(_callbacks.showShortcuts);
	});
}

void SettingsBox::buildCategoriesPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	raw->addHeader(u"Category tabs"_q);
	raw->addDescription(u"Switch a tab on or off, or drag it by its handle to change the order. All chats always comes first."_q);
	const auto core = _core;
	raw->addWidgets({ new Dialogs::CategoryEditor(raw, [=] {
		auto labels = std::vector<std::pair<QString, QString>>();
		for (const auto &label : core->labels()) {
			if (label.custom()) {
				labels.emplace_back(label.id, label.name);
			}
		}
		return Categories(labels, !core->favoriteChats().isEmpty());
	}, st::settingsPadding) }, 0, 0);
	raw->addDivider();
	raw->addToggle(&st::menuIconShowInChat, u"Fit sidebar to categories automatically"_q, [] { return AutoSidebarResize(); }, [](bool on) {
		SetBool(u"dialogs/auto_sidebar_resize"_q, on);
	});
	raw->addDescription(u"Right-click the tabs over the chat list to show or hide them quickly."_q);
}

void SettingsBox::buildMainMenuPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	raw->addHeader(u"Main menu shortcuts"_q);
	raw->addDescription(u"Choose which shortcuts appear in the main menu. You can also right-click an item in the menu to hide it."_q);
	for (const auto &[key, label, icon] : {
		std::tuple{ u"accounts"_q, u"Other accounts"_q, &st::menuIconProfile },
		std::tuple{ u"add_account"_q, u"Add Account"_q, &st::menuIconAddAccount },
		std::tuple{ u"locked"_q, u"Locked Chats"_q, &st::menuIconLock },
		std::tuple{ u"new_chat"_q, u"New Chat"_q, &st::menuIconNewChat },
		std::tuple{ u"new_group"_q, u"New Group"_q, &st::menuIconGroups },
		std::tuple{ u"new_channel"_q, u"New Channel"_q, &st::menuIconChannel },
		std::tuple{ u"join"_q, u"Join Group"_q, &st::menuIconLink },
		std::tuple{ u"status"_q, u"Status"_q, &st::menuIconStatus },
		std::tuple{ u"communities"_q, u"Communities"_q, &st::menuIconGroups },
		std::tuple{ u"starred"_q, u"Favorites"_q, &st::menuIconStar },
		std::tuple{ u"shortcuts"_q, u"Keyboard Shortcuts"_q, &st::menuIconShortcuts },
	}) {
		raw->addToggle(icon, label, [key] { return MainMenuItemShown(key); }, [key](bool on) {
			SetBool(u"menu/show_"_q + key, on);
		});
	}
}

} // namespace Window
