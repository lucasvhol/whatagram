// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"
#include "window/main_menu_items.h"

#include "dialogs/category_editor.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/checkbox.h"
#include "settings/widgets/settings_previews.h"
#include "window/background.h"
#include "window/link_preview.h"
#include "window/feedback.h"
#include "window/group_boxes.h"
#include "window/translation.h"
#include "window/theme.h"

#include <QtCore/QTimer>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtWidgets/QFileDialog>

#include <tuple>
#include <utility>
#include <vector>

namespace Window {
namespace {

// A sample incoming bubble that replies to one of our messages, drawn
// with the chat's own colours so the choice below is seen at once.
class ReplyNamePreview final : public Ui::RpWidget {
public:
	explicit ReplyNamePreview(QWidget *parent) : RpWidget(parent) {
		resize(style::ConvertScale(396), bubbleHeight() + 2 * style::ConvertScale(6));
		SettingsChanges() | rpl::on_next([=] { update(); }, lifetime());
	}

private:
	[[nodiscard]] static int QuoteHeight() {
		const auto &pad = st::msgReplyPadding;
		return pad.top() + st::msgReplyNameFont->height + st::msgReplyTextFont->height + pad.bottom();
	}
	[[nodiscard]] static int bubbleHeight() {
		return 8 + QuoteHeight() + 5 + st::normalFont->height + 9;
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto name = ReplyShowsOwnName()
			? (OwnProfileName().isEmpty() ? u"Your name"_q : OwnProfileName())
			: u"You"_q;
		const auto quoted = u"See you at eight?"_q;
		const auto text = u"Yes, see you there"_q;
		const auto time = u"10:52"_q;
		const auto &pad = st::msgReplyPadding;
		const auto inner = std::max({
			st::msgReplyNameFont->width(name),
			st::msgReplyTextFont->width(quoted),
			st::normalFont->width(text) + 12 + st::msgDateFont->width(time) }) + pad.left() + pad.right();
		const auto quoteH = QuoteHeight();
		const auto bubble = QRect(
			0,
			style::ConvertScale(6),
			std::min(inner + 22, width()),
			bubbleHeight());
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgInBg);
		p.drawRoundedRect(bubble, 12, 12);
		const auto quote = QRect(bubble.x() + 11, bubble.y() + 8, bubble.width() - 22, quoteH);
		const auto accent = st::msgInReplyBarColor->c;
		auto bg = accent;
		bg.setAlphaF(0.12);
		p.setBrush(bg);
		p.drawRoundedRect(quote, st::msgReplyRadius, st::msgReplyRadius);
		auto clip = QPainterPath();
		clip.addRoundedRect(quote, st::msgReplyRadius, st::msgReplyRadius);
		p.setClipPath(clip);
		p.fillRect(quote.x(), quote.y(), st::msgReplyBarWidth, quote.height(), accent);
		p.setClipping(false);
		const auto x = quote.x() + pad.left();
		const auto w = quote.width() - pad.left() - pad.right();
		auto y = quote.y() + pad.top();
		p.setFont(st::msgReplyNameFont);
		p.setPen(accent);
		p.drawText(x, y + st::msgReplyNameFont->ascent, st::msgReplyNameFont->elided(name, w));
		y += st::msgReplyNameFont->height;
		p.setFont(st::msgReplyTextFont);
		p.setPen(st::historyTextInFg);
		p.drawText(x, y + st::msgReplyTextFont->ascent, st::msgReplyTextFont->elided(quoted, w));
		y = quote.bottom() + 1 + 5;
		p.setFont(st::normalFont);
		p.drawText(quote.x(), y + st::normalFont->ascent, text);
		p.setFont(st::msgDateFont);
		p.setPen(st::msgInDateFg);
		p.drawText(
			quote.right() + 1 - st::msgDateFont->width(time),
			y + st::normalFont->ascent,
			time);
	}
};

} // namespace

void SettingsBox::buildChatsPage(not_null<SettingsPage*> raw) {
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
	raw->addStretched(new MessageSpacingPreview(raw));
	raw->addSlider({ 0, 2, 4, 6, 8, 12, 16 }, [] {
		return MessageSpacing();
	}, [](int spacing) {
		auto settings = Settings();
		settings.setValue(u"chats/message_spacing"_q, spacing);
		NotifySettingsChanged();
	}, false);
	raw->addDescription(u"Extra room between messages. Messages one person sends in a row get half of it."_q);
	raw->addToggle(nullptr, u"Group photos sent together"_q, [] { return GroupMediaSentTogether(); }, [](bool on) {
		SetBool(u"chats/group_media"_q, on);
	});
	raw->setLastEntryId(u"chats.group_media"_q);
	raw->addDescription(u"Photos and videos someone sends in a row, within a minute of each other, show as one album. Albums sent from WhatsApp are always grouped."_q);
	raw->addDivider();
	raw->addRow(&st::menuIconGroups, u"Names in group chats"_q, [] {
		switch (GroupSenderNameMode()) {
		case GroupSenderDisplay::NameOnly: return u"Name"_q;
		case GroupSenderDisplay::NumberOnly: return u"Phone number"_q;
		default: return u"Name and number"_q;
		}
	}, [=] {
		showPage(Page::SenderNames, true);
	});
	raw->addDivider();
	raw->addHeader(u"Replies to your messages"_q);
	raw->setLastEntryId(u"chats.reply_own_name"_q);
	raw->addDescription(u"How your own messages are named when someone replies to them."_q);
	raw->addStretched(new ReplyNamePreview(raw));
	raw->addRadio(u"You"_q, [] { return !ReplyShowsOwnName(); }, [] {
		SetBool(u"chats/reply_own_name"_q, false);
	});
	raw->addRadio(u"Your profile name"_q, [] { return ReplyShowsOwnName(); }, [] {
		SetBool(u"chats/reply_own_name"_q, true);
	});
	raw->addDivider();
	raw->addHeader(u"Double click"_q);
	raw->setLastEntryId(u"chats.double_click"_q);
	raw->addDescription(u"What double-clicking a message does."_q);
	raw->addStretched(new DoubleClickPreview(raw));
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
}

void SettingsBox::buildSenderNamesPage(not_null<SettingsPage*> raw) {
	raw->addHeader(u"What to show"_q);
	raw->setLastEntryId(u"chats.group_sender_display"_q);
	raw->addDescription(u"How group messages identify their senders. Saved contacts keep their contact name unless Phone number only is selected."_q);
	raw->addWidgets({
		new Ui::Whatagram::GroupSenderPreview(
			raw,
			[] {
				const auto unsaved = GroupUnsavedNameStyle();
				return Ui::Whatagram::GroupSenderPreviewState{
					.mode = int(GroupSenderNameMode()),
					.split = (GroupSenderNumberLayout() == GroupSenderLayout::Split),
					.unknownRight = GroupSenderUnknownRight(),
					.tilde = (unsaved == UnsavedNameStyle::Tilde || unsaved == UnsavedNameStyle::TildeItalic),
					.italic = (unsaved == UnsavedNameStyle::Italic || unsaved == UnsavedNameStyle::TildeItalic),
				};
			},
			SettingsChanges()),
	}, 396, 0);
	for (const auto &[mode, text] : {
			std::pair{ GroupSenderDisplay::Both, u"Name and phone number"_q },
			std::pair{ GroupSenderDisplay::NameOnly, u"Name only"_q },
			std::pair{ GroupSenderDisplay::NumberOnly, u"Phone number only"_q } }) {
		raw->addRadio(text, [mode = mode] { return GroupSenderNameMode() == mode; }, [=] {
			SetGroupSenderNameMode(mode);
			rebuild();
		});
	}
	raw->addHeader(u"Unsaved contacts"_q);
	raw->addDescription(u"Names of people not in your contacts come from their WhatsApp profile. Choose how to set them apart."_q);
	for (const auto &[style, text] : {
			std::pair{ UnsavedNameStyle::Tilde, u"Tilde prefix"_q },
			std::pair{ UnsavedNameStyle::Italic, u"Italic"_q },
			std::pair{ UnsavedNameStyle::TildeItalic, u"Tilde prefix and italic"_q },
			std::pair{ UnsavedNameStyle::Plain, u"None"_q } }) {
		raw->addRadio(text, [style = style] { return GroupUnsavedNameStyle() == style; }, [style = style] {
			SetGroupUnsavedNameStyle(style);
		});
	}
	// Only "Name and phone number" shows both, so only it has a layout.
	if (GroupSenderNameMode() == GroupSenderDisplay::Both) {
		raw->addHeader(u"Phone number layout"_q);
		raw->addToggle(nullptr, u"Right-align phone numbers"_q, [] {
			return GroupSenderNumberLayout() == GroupSenderLayout::Split;
		}, [](bool split) {
			SetGroupSenderNumberLayout(split ? GroupSenderLayout::Split : GroupSenderLayout::Inline);
		});
		raw->addToggle(nullptr, u"Show \"Unknown\" when a sender has no name"_q, [] {
			return GroupSenderUnknownRight();
		}, [](bool on) {
			SetGroupSenderUnknownRight(on);
		});
	}
}

// Writing a message: how it is sent, what the field does, translation.
void SettingsBox::buildMessagingPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	raw->addHeader(u"Sending"_q);
	raw->addDescription(u"How a message is sent, and what the field does as you type."_q);
	raw->addStretched(new ComposerPreview(raw));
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
	raw->addToggle(nullptr, u"Check spelling"_q, CheckSpelling, [](bool on) {
		SetBool(u"chats/check_spelling"_q, on);
	});
	raw->setLastEntryId(u"chats.spelling"_q);
	raw->addDescription(u"Spelling is checked on this computer, in the languages you have in Windows. Right-click an underlined word to correct it."_q);
	raw->addDivider();
	{
		// Translation (from zapfast-plus): off until chosen, asked first.
		namespace T = Translation;
		raw->addHeader(u"Translation"_q);
		raw->setLastEntryId(u"chats.translation"_q);
		raw->addRadio(u"Off"_q, [] { return T::CurrentProvider() == T::Provider::Off; }, [] {
			T::SetProvider(T::Provider::Off);
		});
		raw->addRadio(u"Google Translate"_q, [] { return T::CurrentProvider() == T::Provider::Google; }, [=] {
			if (T::CurrentProvider() == T::Provider::Google) {
				return;
			}
			T::ConfirmProvider(this, T::Provider::Google, [] { T::SetProvider(T::Provider::Google); });
			NotifySettingsChanged();
		});
		raw->addRadio(u"My LibreTranslate server…"_q, [] { return T::CurrentProvider() == T::Provider::Libre; }, [=] {
			Ui::CreateChild<InputBox>(
				this,
				u"LibreTranslate server"_q,
				u"Address, like https://translate.example.org"_q,
				T::LibreServer(),
				u"Next"_q,
				[=](QString url) {
					const auto server = T::NormalizeServer(url);
					if (server.isEmpty()) {
						ShowFeedbackToast(window(), u"That is not a web address (https://…)."_q, FeedbackCategory::Action, FeedbackSeverity::Warning);
						return;
					}
					T::ConfirmProvider(this, T::Provider::Libre, [=] {
						T::SetLibreServer(server);
						T::SetProvider(T::Provider::Libre);
					});
				});
			NotifySettingsChanged();
		});
		raw->addRow(nullptr, u"Translate to"_q, [] {
			const auto code = T::TargetLanguage();
			return code.isEmpty() ? u"This computer's language"_q : T::LanguageName(code);
		}, [=] {
			Ui::CreateChild<InputBox>(
				this,
				u"Translate to"_q,
				u"Language code, like en, pt or es (empty: this computer's)"_q,
				T::TargetLanguage(),
				u"Save"_q,
				[](QString code) { T::SetTargetLanguage(code.left(8)); });
		});
		raw->addDescription(u"Adds Translate to a message's menu. The text of each message you translate is sent to the service you pick; nothing is sent otherwise."_q);
	}
}

void SettingsBox::buildStatusPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::Flag;
	using SettingsInternal::SetBool;

	raw->addStretched(new StatusPreview(raw));
	raw->addToggle(&st::menuIconStatus, u"Use Status"_q, [] { return StatusEnabled(); }, [=](bool on) {
		SetBool(u"status/enabled"_q, on);
		rebuild();
	});
	raw->setLastEntryId(u"chats.status"_q);
	if (StatusEnabled()) {
		raw->addToggle(nullptr, u"Rings on photos"_q, [] {
			return Flag(u"dialogs/status_rings"_q, true);
		}, [](bool on) {
			SetBool(u"dialogs/status_rings"_q, on);
		});
		raw->addDescription(u"The ring around a contact's photo while they have a Status you haven't seen. It goes away once you've seen everything, until they post again."_q);
		raw->addToggle(nullptr, u"View status from a chat's menu"_q, [] {
			return Flag(u"status/chat_menu"_q, true);
		}, [](bool on) {
			SetBool(u"status/chat_menu"_q, on);
		});
		raw->addDescription(u"Right-click a chat to open that contact's Status, without going through everyone else's."_q);
	} else {
		raw->addDescription(u"Status is hidden everywhere: no tab, no menu item, no rings on photos."_q);
	}
}

// The chat list and what surrounds it: the category tabs, the archive
// row, community tags and the main menu.
void SettingsBox::buildChatListPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::Flag;
	using SettingsInternal::SetBool;

	raw->addHeader(u"Chat list and categories"_q);
	raw->addToggle(&st::menuIconChatBubble, u"Show category bar"_q, [] { return CategoryBarShown(); }, [=](bool on) {
		SetBool(u"dialogs/category_bar"_q, on);
		rebuild();
	});
	raw->setLastEntryId(u"chats.category_bar"_q);
	if (CategoryBarShown()) {
		raw->addRow(&st::menuIconTagFilter, u"Chat categories"_q, nullptr, [=] {
			showPage(Page::Categories, true);
		});
		raw->addToggle(&st::menuIconExpand, u"Fit sidebar to categories"_q, [] { return AutoSidebarResize(); }, [](bool on) {
			SetBool(u"dialogs/auto_sidebar_resize"_q, on);
		});
		raw->addDescription(u"Choose and reorder the tabs over the chat list. Tabs that don't fit go into a menu after the last one; double-click the sidebar's edge to fit them all."_q);
	} else {
		raw->addDescription(u"Category tabs are hidden; All chats is shown."_q);
	}
	raw->addDivider();
	raw->addHeader(u"Archived chats"_q);
	raw->setLastEntryId(u"chats.archive"_q);
	raw->addDescription(u"Choose where the Archived chats folder appears. In the chat list, it shows under All chats."_q);
	raw->addStretched(new ArchivePlacementPreview(raw));
	const auto compact = [] {
		return (ArchiveDisplay() == ArchivePlace::Collapsed)
			|| (ArchiveDisplay() == ArchivePlace::Compact);
	};
	for (const auto &[place, text] : {
			std::pair{ ArchivePlace::List, u"Top of the chat list"_q },
			std::pair{ ArchivePlace::Collapsed, u"Top of the chat list, compact"_q },
			std::pair{ ArchivePlace::TopButton, u"Next to the search bar"_q },
			std::pair{ ArchivePlace::MainMenu, u"Main menu"_q } }) {
		raw->addRadio(text, [=, place = place] {
			return (place == ArchivePlace::Collapsed) ? compact() : (ArchiveDisplay() == place);
		}, [=, place = place] {
			if (place == ArchivePlace::Collapsed && compact()) {
				return; // keeps the icon choice
			}
			SetArchiveDisplay(place);
			rebuild();
		});
	}
	if (compact()) {
		raw->addToggle(nullptr, u"Show the archive icon"_q, [] {
			return ArchiveDisplay() == ArchivePlace::Compact;
		}, [](bool on) {
			SetArchiveDisplay(on ? ArchivePlace::Compact : ArchivePlace::Collapsed);
		});
	}
	raw->addDivider();
	raw->addHeader(u"Communities"_q);
	raw->setLastEntryId(u"chats.community_tags"_q);
	raw->addToggle(&st::communityMenuIcon, u"Show community tags"_q, [] {
		return CommunityTagsShown();
	}, [](bool on) {
		SetBool(u"dialogs/community_tags"_q, on);
	});
	raw->addDescription(u"The small tag with the community's name on a group's row in the chat list."_q);
	raw->addStretched(new CommunityTagPreview(raw));
	raw->addDivider();
	raw->addHeader(u"Main menu"_q);
	raw->setLastEntryId(u"chats.main_menu_row"_q);
	raw->addRow(&st::menuIconCustomize, u"Main menu shortcuts"_q, nullptr, [=] {
		showPage(Page::MainMenu, true);
	});
}

void SettingsBox::buildCategoriesPage(not_null<SettingsPage*> raw) {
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
	raw->addDescription(u"Right-click the tabs over the chat list to show or hide them quickly."_q);
}

void SettingsBox::buildMainMenuPage(not_null<SettingsPage*> raw) {
	raw->addHeader(u"Main menu shortcuts"_q);
	raw->addDescription(u"Choose which shortcuts appear in the main menu. You can also right-click an item in the menu to hide it."_q);
	for (const auto &item : CustomizableMainMenuItems()) {
		const auto key = item.key;
		raw->addToggle(item.icon, item.settingsLabel, [key] { return MainMenuItemShown(key); }, [key](bool on) {
			SetMainMenuItemShown(key, on);
		});
	}
}

} // namespace Window
