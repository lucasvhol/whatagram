// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/settings_previews.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"
#include "window/link_preview.h"

#include <QtCore/QTimer>

#include <utility>
#include <vector>

namespace Window {

void SettingsBox::buildPrivacyPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::PrivacyValueName;

	const auto value = [=](const QString &category) {
		return [=]() -> QString {
			const auto i = _privacy.find(category);
			if (i == _privacy.end()) {
				return u"\u2026"_q;
			} else if (category == u"timer"_q) {
				return Ui::Whatagram::TtlText(i->second.toInt());
			} else if (category == u"readreceipts"_q) {
				return (i->second == u"all"_q) ? u"On"_q : u"Off"_q;
			} else if (category == u"calladd"_q) {
				return (i->second == u"known"_q) ? u"Silence unknown"_q : u"Everybody"_q;
			}
			return PrivacyValueName(i->second);
		};
	};
	const auto open = [=](const QString &category) {
		return [=] {
			_privacyCategory = category;
			showPage(Page::PrivacyChoice, true);
		};
	};
	raw->addHeader(u"Security"_q);
	raw->addRow(&st::menuIconTimer, u"Auto-delete messages"_q, value(u"timer"_q), open(u"timer"_q));
	raw->setLastEntryId(u"privacy.auto_delete"_q);
	raw->addRow(&st::menuIconBlock, u"Blocked users"_q, [=] {
		const auto count = _core->blocklist().size();
		return count ? QString::number(count) : u"None"_q;
	}, [=] {
		openOver(_callbacks.showBlocked);
	});
	raw->setLastEntryId(u"privacy.blocked"_q);
	raw->addDivider();
	raw->addHeader(u"WhatsApp privacy"_q);
	raw->addDescription(u"Synchronized with your WhatsApp account and phone."_q);
	for (const auto &[category, title] : {
			std::pair{ u"last"_q, u"Last seen"_q },
			std::pair{ u"online"_q, u"Online"_q },
			std::pair{ u"profile"_q, u"Profile photo"_q },
			std::pair{ u"status"_q, u"About"_q },
			std::pair{ u"groupadd"_q, u"Groups"_q },
			std::pair{ u"calladd"_q, u"Calls"_q },
			std::pair{ u"readreceipts"_q, u"Read receipts"_q } }) {
		raw->addRow(nullptr, title, value(category), open(category));
	}
	raw->addDivider();
	raw->addHeader(u"On this computer"_q);
	raw->addDescription(u"Whatagram's own privacy settings; your phone's stay as they are."_q);
	raw->addRow(&st::menuIconGhost, u"Online, typing and receipts"_q, [] {
		return GhostMode() ? u"Ghost mode"_q : QString();
	}, [=] {
		showPage(Page::Activity, true);
	});
	raw->addRow(&st::menuIconScreenPrivacy, u"Screen privacy"_q, [] {
		return ScreenPrivacy() ? u"On"_q : u"Off"_q;
	}, [=] {
		showPage(Page::ScreenPrivacy, true);
	});
	raw->addRow(&st::menuIconLink, u"Link previews"_q, [] {
		return LinkPreviewsEnabled() ? u"On"_q : u"Off"_q;
	}, [=] {
		showPage(Page::LinkPreviews, true);
	});
	raw->addRow(&st::menuIconDeleteMe, u"Deleted messages"_q, [] {
		return KeepDeleted() ? u"Kept"_q : u"Removed"_q;
	}, [=] {
		showPage(Page::DeletedMessages, true);
	});
}

// What others learn while you use Whatagram: online, typing, receipts.
void SettingsBox::buildActivityPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	raw->addHeader(u"Online and typing"_q);
	raw->addToggle(nullptr, u"Ghost mode"_q, [] { return GhostMode(); }, [=](bool on) {
		SetBool(u"privacy/ghost"_q, on);
		if (on) {
			_core->setActive(false);
		}
		rebuild();
	});
	raw->setLastEntryId(u"privacy.ghost"_q);
	raw->addToggle(nullptr, u"Hide typing in ghost mode"_q, [] { return GhostHidesTyping(); }, [](bool on) {
		SetBool(u"privacy/ghost_typing"_q, on);
	}, GhostMode());
	raw->setLastEntryId(u"privacy.ghost_typing"_q);
	raw->addDescription(u"You never appear online, even while Whatagram is open. With Hide typing in ghost mode on, typing and recording indicators aren't sent either. Read receipts have their own settings."_q);
	raw->addToggle(nullptr, u"Show when I'm typing"_q, [] { return SendTypingStatus(); }, [](bool on) {
		SetBool(u"chats/send_typing"_q, on);
	});
	raw->setLastEntryId(u"privacy.typing"_q);
	raw->addDivider();
	raw->addHeader(u"Read receipts in groups"_q);
	raw->addToggle(nullptr, u"Read groups privately"_q, [] { return PrivateGroupReads(); }, [=](bool on) {
		SetBool(u"privacy/private_group_reads"_q, on);
		_core->setPrivateGroupReads(on);
	});
	raw->setLastEntryId(u"privacy.group_reads"_q);
	raw->addToggle(nullptr, u"Sync group reads when read receipts are off"_q, SyncGroupReadsWithoutReceipts, [=](bool on) {
		SetBool(u"privacy/sync_group_reads_without_receipts"_q, on);
		_core->setSyncGroupReads(on);
	});
	raw->addDescription(u"WhatsApp always sends read receipts in groups, even with yours off. With Read groups privately on, reading a group here tells nobody, and your phone keeps it unread. With your read receipts off, groups you read stay unread on your phone unless Sync group reads is on, which marks them read there without telling anyone."_q);
	raw->addDivider();
	raw->addHeader(u"Status"_q);
	raw->addToggle(nullptr, u"Send status view receipts"_q, [] { return SendStatusViewReceipts(); }, [](bool on) {
		SetBool(u"privacy/status_view_receipts"_q, on);
	});
	raw->setLastEntryId(u"privacy.status_views"_q);
	raw->addDescription(u"Off: people whose Status you open aren't told that you saw it."_q);
}

void SettingsBox::buildScreenPrivacyPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::PrivacyPartKey;
	using SettingsInternal::PrivacyParts;
	using SettingsInternal::SetBool;

	raw->addDescription(u"Chats and messages stay covered until you point at them, for people looking over your shoulder."_q);
	raw->addStretched(new ScreenPrivacyPreview(raw));
	raw->addToggle(nullptr, u"Screen privacy"_q, [] { return ScreenPrivacy(); }, [=](bool on) {
		SetScreenPrivacy(on);
		rebuild();
	});
	raw->setLastEntryId(u"privacy.screen"_q);
	if (ScreenPrivacy()) {
		for (const auto &[part, title] : {
				std::pair{ PrivacyPart::Previews, u"Hide chat previews"_q },
				std::pair{ PrivacyPart::Messages, u"Hide messages"_q },
				std::pair{ PrivacyPart::Media, u"Hide media"_q },
				std::pair{ PrivacyPart::Names, u"Hide names"_q },
				std::pair{ PrivacyPart::Avatars, u"Hide avatars"_q } }) {
			raw->addToggle(nullptr, title, [=] { return ScreenPrivacyHides(part); }, [=](bool on) {
				PrivacyParts()[int(part)] = on;
				SetBool(PrivacyPartKey(part), on);
			});
		}
	}
	raw->addDescription(u"Ctrl+Shift+H turns it on and off."_q);
}

void SettingsBox::buildLinkPreviewsPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addToggle(nullptr, u"Link previews"_q, [] { return LinkPreviewsEnabled(); }, [](bool on) {
		SetLinkPreviewsEnabled(on);
		NotifySettingsChanged();
	});
	raw->setLastEntryId(u"privacy.link_previews"_q);
	raw->addDescription(u"Making a link preview fetches the page from this computer, which shows your IP address to that site."_q);
	raw->addToggle(nullptr, u"Preview links in received messages"_q, [] { return Settings().value(u"privacy/received_link_previews"_q, false).toBool(); }, [](bool on) {
		SetBool(u"privacy/received_link_previews"_q, on);
		NotifySettingsChanged();
	});
	raw->setLastEntryId(u"privacy.received_link_previews"_q);
	raw->addDescription(u"Off: links other people send are never fetched. On: whoever sent a link can learn your IP address and when you opened the chat. Always off in ghost mode."_q);
}

void SettingsBox::buildDeletedMessagesPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addHeader(u"Messages deleted for everyone"_q);
	raw->setLastEntryId(u"privacy.keep_deleted"_q);
	raw->addStretched(new DeletedMessagePreview(raw));
	for (const auto &[value, text] : {
			std::pair{ 0, u"Remove them, as WhatsApp does"_q },
			std::pair{ 1, u"Keep them, marked deleted"_q },
			std::pair{ 2, u"Keep them, hidden until you hover"_q },
			std::pair{ 3, u"Keep them, folded to one line"_q } }) {
		raw->addRadio(text, [value = value] { return KeepDeleted() == value; }, [=, value = value] {
			auto settings = Settings();
			settings.setValue(u"chats/keep_deleted"_q, value);
			_core->setKeepDeleted(value);
			NotifySettingsChanged();
		});
	}
	raw->addDescription(u"Only what others delete from now on can be kept; what you delete is always removed. Photos and voice messages are kept if they were downloaded before the deletion."_q);
	raw->addToggle(nullptr, u"Keep statuses deleted by their sender"_q, [] { return KeepDeletedStatuses(); }, [=](bool on) {
		SetBool(u"privacy/keep_deleted_statuses"_q, on);
		_core->setKeepDeletedStatus(on);
	});
	raw->setLastEntryId(u"privacy.keep_deleted_statuses"_q);
	raw->addDescription(u"A status deleted after it reached this computer stays, marked Deleted, until it would have expired."_q);
}

void SettingsBox::buildPrivacyChoicePage(not_null<SettingsPage*> raw) {
	const auto category = _privacyCategory;
	const auto current = [=] {
		const auto i = _privacy.find(category);
		return (i == _privacy.end()) ? QString() : i->second;
	};
	const auto choose = [=](const QString &value) {
		return [=] {
			if (current() == value) {
				QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
				return;
			}
			if (category == u"timer"_q) {
				_core->setDefaultTimer(value.toInt());
			} else {
				_core->setPrivacy(category, value);
			}
			_privacy[category] = value;
			QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
		};
	};
	auto options = std::vector<std::pair<QString, QString>>();
	auto header = QString();
	auto about = QString();
	if (category == u"timer"_q) {
		header = u"Default message timer"_q;
		for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
			options.push_back({ QString::number(secs), Ui::Whatagram::TtlText(secs) });
		}
		about = u"New chats you start will have disappearing messages on, for this long."_q;
	} else if (category == u"online"_q) {
		header = u"Who can see when I'm online"_q;
		options = { { u"all"_q, u"Everybody"_q }, { u"match_last_seen"_q, u"Same as last seen"_q } };
	} else if (category == u"calladd"_q) {
		header = u"Who can call me"_q;
		options = { { u"all"_q, u"Everybody"_q }, { u"known"_q, u"Silence unknown callers"_q } };
		about = u"Calls from numbers you don't know are silenced; they still show in the chat and in notifications."_q;
	} else if (category == u"readreceipts"_q) {
		header = u"Read receipts"_q;
		options = { { u"all"_q, u"On"_q }, { u"none"_q, u"Off"_q } };
		about = u"Off: you won't send or receive read receipts. They are always sent in groups."_q;
	} else {
		header = (category == u"last"_q)
			? u"Who can see my last seen"_q
			: (category == u"profile"_q)
			? u"Who can see my profile photo"_q
			: (category == u"status"_q)
			? u"Who can see my About"_q
			: u"Who can add me to groups"_q;
		options = { { u"all"_q, u"Everybody"_q }, { u"contacts"_q, u"My contacts"_q } };
		if (current() == u"contact_blacklist"_q) {
			options.push_back({ u"contact_blacklist"_q, u"My contacts except\u2026"_q });
		}
		if (category != u"groupadd"_q) {
			options.push_back({ u"none"_q, u"Nobody"_q });
		}
		about = (current() == u"contact_blacklist"_q)
			? u"The people left out are chosen on your phone: Settings \u2192 Privacy."_q
			: u"To leave out particular people, choose \u201CMy contacts except\u2026\u201D on your phone; Whatagram shows and keeps it."_q;
	}
	raw->addHeader(header);
	for (const auto &[value, text] : options) {
		raw->addRadio(text, [=, value = value] { return current() == value; }, choose(value));
	}
	if (!about.isEmpty()) {
		raw->addDescription(about);
	}
}

} // namespace Window
