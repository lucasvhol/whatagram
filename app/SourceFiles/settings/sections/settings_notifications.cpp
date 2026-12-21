// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "core/application.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/widgets/popup_menu.h"
#include "window/feedback.h"
#include "window/sound.h"

#include <QtGui/QCursor>

namespace Window {
namespace {

QString SoundPackSummary() {
	if (!NotificationSound()) {
		return u"Off"_q;
	}
	switch (CurrentSoundPack()) {
	case SoundPack::WhatagramDay: return u"Ocean"_q;
	case SoundPack::WhatagramNight: return u"Ethereal"_q;
	case SoundPack::Telegram: return u"Telegram"_q;
	case SoundPack::Custom: return u"Custom"_q;
	}
	return u"Telegram"_q;
}

} // namespace

void SettingsBox::buildNotificationsPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addHeader(u"Notifications for chats"_q);
	raw->addToggle(&st::menuIconProfile, u"Private chats"_q, [] { return NotifyPrivateChats(); }, [](bool on) {
		SetBool(u"notifications/private"_q, on);
	});
	raw->addToggle(&st::menuIconGroups, u"Groups"_q, [] { return NotifyGroups(); }, [](bool on) {
		SetBool(u"notifications/groups"_q, on);
	});
	raw->addDescription(u"Muted chats stay quiet either way; mute or unmute one from its menu."_q);
	if (Core::Accounts().size() > 1) {
		raw->addDivider();
		raw->addHeader(u"Accounts"_q);
		raw->addToggle(&st::menuIconAddAccount, u"Notifications from all accounts"_q, [] { return NotifyAllAccounts(); }, [=](bool on) {
			SetBool(u"notifications/all_accounts"_q, on);
			if (_callbacks.allAccountsChanged) {
				_callbacks.allAccountsChanged(on);
			}
		});
		raw->setLastEntryId(u"notifications.all_accounts"_q);
		raw->addDescription(u"Your other accounts stay connected, so their new messages notify you and show in the main menu. When off, other accounts connect only when you switch to them (from the next launch)."_q);
	}
	raw->addDivider();
	raw->addHeader(u"Notifications and sounds"_q);
	raw->addToggle(&st::menuIconNotifications, u"Desktop notifications"_q, [] { return DesktopNotifications(); }, [](bool on) {
		SetBool(u"notifications/desktop"_q, on);
	});
	raw->setLastEntryId(u"notifications.desktop"_q);
	raw->addToggle(&st::menuIconDockBounce, u"Flash the taskbar icon"_q, [] { return FlashTaskbar(); }, [](bool on) {
		SetBool(u"notifications/flash"_q, on);
	});
	raw->addToggle(&st::menuIconUnmute, u"Allow sound"_q, [] { return NotificationSound(); }, [=](bool on) {
		SetBool(u"notifications/sound"_q, on);
		rebuild();
	});
	raw->addRow(&st::menuIconSoundOn, u"Sounds"_q, [] { return SoundPackSummary(); }, [=] {
		showPage(Page::Sounds, true);
	});
	raw->addDivider();
	raw->addHeader(u"Notification preview"_q);
	raw->addToggle(nullptr, u"Show sender name"_q, [] { return NotifyShowName(); }, [](bool on) {
		SetBool(u"notifications/show_name"_q, on);
	});
	raw->addToggle(nullptr, u"Show message text"_q, [] { return NotificationPreview(); }, [](bool on) {
		SetNotificationPreview(on);
	});
	raw->setLastEntryId(u"notifications.preview"_q);
	raw->addDivider();
	raw->addHeader(u"Badge counter"_q);
	raw->setLastEntryId(u"notifications.badge"_q);
	const auto badgeChanged = [=] {
		if (_callbacks.badgeChanged) {
			_callbacks.badgeChanged();
		}
	};
	raw->addToggle(nullptr, u"Include muted chats"_q, [] { return BadgeIncludesMuted(); }, [=](bool on) {
		SetBool(u"badge/muted"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Count unread messages"_q, [] { return BadgeCountsMessages(); }, [=](bool on) {
		SetBool(u"badge/messages"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Show the count in the window title"_q, [] { return TitleCounter(); }, [=](bool on) {
		SetBool(u"badge/title"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Show the count on the taskbar icon"_q, [] { return TaskbarCounter(); }, [=](bool on) {
		SetBool(u"badge/taskbar"_q, on);
		badgeChanged();
	});
	raw->addDivider();
	const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
	raw->addHeader(u"Notification style"_q);
	raw->addToggle(nullptr, u"Use Windows notifications"_q, [=] {
		return _callbacks.nativeNotifications();
	}, [=](bool native) {
		_callbacks.setNativeNotifications(native);
		rebuild();
	}, hasTray);
	if (!hasTray || !_callbacks.nativeNotifications()) {
		raw->addHeader(u"Location on the screen"_q);
		raw->setLastEntryId(u"notifications.corner"_q);
		raw->addCorners([] { return NotifyCorner(); }, [](int corner) {
			auto settings = Settings();
			settings.setValue(u"notifications/corner"_q, corner);
			NotifySettingsChanged();
		});
		raw->addHeader(u"Maximum shown at once"_q);
		raw->addSlider({ 1, 2, 3, 4, 5 }, [] { return NotifyMaxShown(); }, [](int count) {
			auto settings = Settings();
			settings.setValue(u"notifications/count"_q, count);
			NotifySettingsChanged();
		}, false);
	}
	raw->addDivider();
	raw->addHeader(u"In-app messages"_q);
	raw->addRow(&st::menuIconShowInChat, u"Position"_q, [] {
		return FeedbackPositionName(CurrentFeedbackPosition());
	}, [=] {
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto current = CurrentFeedbackPosition();
		for (auto i = 0; i <= int(FeedbackPosition::TopRight); ++i) {
			const auto position = FeedbackPosition(i);
			_menu->addAction(FeedbackPositionName(position), [=] {
				SetFeedbackPosition(position);
				NotifySettingsChanged();
				update();
				ShowFeedbackToast(this, u"Messages appear here now."_q);
			}, (position == current) ? &st::menuIconChecked : nullptr);
		}
		_menu->popup(QCursor::pos());
	});
	raw->addToggle(nullptr, u"See-through"_q, [] { return FeedbackTranslucent(); }, [=](bool on) {
		SetFeedbackTranslucent(on);
		NotifySettingsChanged();
		ShowFeedbackToast(this, on ? u"Messages are see-through."_q : u"Messages are solid."_q);
	});
	raw->addDescription(u"Errors and confirmations show here for a few seconds. Clicks always pass through them to what is underneath."_q);
}

} // namespace Window
