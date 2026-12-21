// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/settings_search.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/widgets/fields/input_field.h"
#include "window/tray.h"

#include <QtCore/QCoreApplication>

#include <vector>

namespace Window {
void SettingsBox::buildMainPage(not_null<SettingsPage*> raw) {
	const auto query = (_searchExpanded && _search) ? _search->getLastText().trimmed() : QString();
	if (!query.isEmpty()) {
		const auto matches = Settings::SearchSettings(query);
		for (const auto &match : matches) {
			const auto *entry = match.entry;
			const auto sec = entry->section;
			const auto page = entry->page;
			const auto targetId = entry->targetId;
			const auto custom = entry->customAction;
			raw->addRow(entry->icon, entry->title, [sec] { return sec; }, [=] {
				if (custom) {
					custom(*this);
				} else {
					navigateToSetting(page, targetId);
				}
			});
		}
		if (matches.empty()) {
			raw->addDescription(u"No matching settings."_q);
		}
		return;
	}
	raw->addCover([=] { return _profile; }, [=] {
		return _profile.jid.isEmpty() ? QByteArray() : _core->pictureBytes(_profile.jid);
	}, _callbacks.showProfile);
	raw->addRow(&st::menuIconProfile, u"My Account"_q, nullptr, [=] {
		_callbacks.showProfile();
	});
	raw->addDivider();
	raw->addHeader(u"Personalization"_q);
	raw->addRow(&st::menuIconPalette, u"Appearance"_q, nullptr, [=] {
		showPage(Page::Appearance, true);
	});
	raw->addRow(&st::menuIconChatBubble, u"Chat Settings"_q, nullptr, [=] {
		showPage(Page::Chats, true);
	});
	raw->addRow(&st::menuIconChatList, u"Chat List and Menu"_q, nullptr, [=] {
		showPage(Page::ChatList, true);
	});
	raw->addRow(&st::menuIconNotifications, u"Notifications and Sounds"_q, nullptr, [=] {
		showPage(Page::Notifications, true);
	});
	raw->addDivider();
	raw->addHeader(u"Preferences"_q);
	raw->addRow(&st::menuIconDownload, u"Data and Storage"_q, nullptr, [=] {
		showPage(Page::Data, true);
	});
	raw->addRow(&st::menuIconVideoCall, u"Calls and Devices"_q, nullptr, [=] {
		showPage(Page::SpeakersAndCamera, true);
	});
	raw->addRow(&st::menuIconLock, u"Privacy and Security"_q, nullptr, [=] {
		_core->fetchPrivacy();
		showPage(Page::Privacy, true);
	});
	raw->addDivider();
	raw->addHeader(u"Application"_q);
	raw->addRow(&st::menuIconManage, u"Advanced"_q, nullptr, [=] {
		showPage(Page::Advanced, true);
	});
	raw->addRow(&st::menuIconShortcut, u"Keyboard Shortcuts"_q, nullptr, [=] {
		closeAnd(_callbacks.showShortcuts);
	});
	raw->addRow(&st::menuIconPowerUsage, u"Battery and Animations"_q, nullptr, [=] {
		showPage(Page::BatteryAndAnimations, true);
	});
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
