// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/settings_search.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/widgets/fields/input_field.h"
#include "window/seasonal.h"
#include "window/theme.h"
#include "window/tray.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>

#include <utility>
#include <vector>

namespace Window {
namespace {

// The sections, in the one order both layouts show them.
struct Section {
	SettingsBox::Page page = SettingsBox::Page::Main;
	const style::icon *icon = nullptr;
	QString id; // its festive icon's (FestiveSettingsSections)
	QString title;
	QString group; // the first of a group carries its name
};

[[nodiscard]] const std::vector<Section> &Sections() {
	using Page = SettingsBox::Page;
	static const auto result = std::vector<Section>{
		{ Page::Appearance, &st::menuIconPalette, u"appearance"_q, u"Appearance"_q, u"Personalization"_q },
		{ Page::Chats, &st::menuIconChatBubble, u"chats"_q, u"Chats"_q },
		{ Page::Messaging, &st::menuIconEdit, u"writing"_q, u"Writing and translation"_q },
		{ Page::Status, &st::menuIconStatus, u"status"_q, u"Status"_q },
		{ Page::ChatList, &st::menuIconChatList, u"chat_list"_q, u"Chat list and menu"_q },
		{ Page::Notifications, &st::menuIconNotifications, u"notifications"_q, u"Notifications and sounds"_q },
		{ Page::Privacy, &st::menuIconLock, u"privacy"_q, u"Privacy and security"_q, u"Privacy and data"_q },
		{ Page::Data, &st::menuIconStorage, u"data"_q, u"Data and storage"_q },
		{ Page::SpeakersAndCamera, &st::settingsIconDevices, u"devices"_q, u"Calls and devices"_q },
		{ Page::BatteryAndAnimations, &st::menuIconPowerUsage, u"battery"_q, u"Battery and animations"_q, u"Application"_q },
		{ Page::Advanced, &st::menuIconManage, u"advanced"_q, u"Advanced"_q },
	};
	return result;
}

// The last added row's festive icon, while a pack is on.
void AddFestiveIcon(not_null<SettingsPage*> page, MenuIconPack pack, const QString &id) {
	page->setLastFestiveIcon(FestiveSettingsIconResource(pack, id, [](const QString &path) {
		return QFile::exists(path);
	}));
}

} // namespace

void SettingsBox::addSearchResults(not_null<SettingsPage*> raw, const QString &query, bool navigation) {
	const auto matches = Settings::SearchSettings(query);
	for (const auto &match : matches) {
		const auto *entry = match.entry;
		const auto sec = entry->section;
		const auto page = entry->page;
		const auto targetId = entry->targetId;
		const auto custom = entry->customAction;
		const auto open = [=] {
			if (custom) {
				custom(*this);
			} else {
				navigateToSetting(page, targetId);
			}
		};
		if (navigation) {
			// The column is narrow: the page it is on says enough.
			const auto last = sec.section(u" > "_q, -1);
			raw->addNavigation(
				entry->icon,
				entry->title,
				nullptr,
				open,
				(last == entry->title) ? sec.section(u" > "_q, 0, 0) : last);
		} else {
			raw->addRow(entry->icon, entry->title, [sec] { return sec; }, open);
		}
	}
	if (matches.empty()) {
		raw->addDescription(u"No matching settings."_q);
	}
}

void SettingsBox::buildNavigation(not_null<SettingsPage*> raw) {
	if (const auto query = _search->getLastText().trimmed(); !query.isEmpty()) {
		addSearchResults(raw, query, true);
		return;
	}
	raw->addNavigationCover([=] { return _profile; }, [=] {
		return _profile.jid.isEmpty() ? QByteArray() : _core->pictureBytes(_profile.jid);
	}, [=] { openProfile(); });
	const auto pack = Theme::CurrentSettingsIconPack();
	auto first = true;
	for (const auto &section : Sections()) {
		if (!section.group.isEmpty() && !std::exchange(first, false)) {
			raw->addNavigationLine();
		}
		const auto page = section.page;
		raw->addNavigation(section.icon, section.title, [=] {
			return SectionOf(_page) == page;
		}, [=] {
			// From a sub-page this leads back to the section's own.
			if (_page != page) {
				showPage(page, SectionOf(_page) != page);
			}
		});
		AddFestiveIcon(raw, pack, section.id);
	}
	raw->addNavigation(&st::menuIconShortcut, u"Keyboard shortcuts"_q, nullptr, [=] {
		openShortcuts();
	});
	AddFestiveIcon(raw, pack, u"shortcuts"_q);
	raw->addNavigation(&st::menuIconInfo, u"About Whatagram"_q, [=] {
		return _page == Page::About;
	}, [=] {
		showPage(Page::About, true);
	});
	AddFestiveIcon(raw, pack, u"about"_q);
}

void SettingsBox::buildMainPage(not_null<SettingsPage*> raw) {
	const auto query = _searchExpanded ? _search->getLastText().trimmed() : QString();
	if (!query.isEmpty()) {
		addSearchResults(raw, query, false);
		return;
	}
	raw->addCover([=] { return _profile; }, [=] {
		return _profile.jid.isEmpty() ? QByteArray() : _core->pictureBytes(_profile.jid);
	}, _callbacks.showProfile);
	const auto pack = Theme::CurrentSettingsIconPack();
	for (const auto &section : Sections()) {
		if (!section.group.isEmpty()) {
			raw->addDivider();
			raw->addHeader(section.group);
		}
		const auto page = section.page;
		raw->addRow(section.icon, section.title, nullptr, [=] {
			showPage(page, true);
		});
		AddFestiveIcon(raw, pack, section.id);
	}
	raw->addRow(&st::menuIconShortcut, u"Keyboard shortcuts"_q, nullptr, [=] {
		openShortcuts();
	});
	AddFestiveIcon(raw, pack, u"shortcuts"_q);
	// About stands apart, last: the app itself, not one of its settings.
	raw->addDivider();
	raw->addFeaturedRow([=](QPainter &p, QRect rect) {
		p.drawPixmap(rect, AppIcon().pixmap(rect.size(), raw->devicePixelRatioF()));
	}, u"About Whatagram"_q, [] {
		return QCoreApplication::applicationVersion();
	}, [=] {
		showPage(Page::About, true);
	});
}

} // namespace Window
