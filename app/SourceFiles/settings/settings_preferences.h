// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"
#include "core/application.h"

#include <QtCore/QByteArray>
#include <QtCore/QSettings>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <array>
#include <cstdint>
#include <utility>
#include <vector>

namespace Window {

// Persisted options read elsewhere.
[[nodiscard]] bool NotificationPreview();
[[nodiscard]] int NotificationVolume(); // 0..100
[[nodiscard]] QString DownloadPath();
[[nodiscard]] bool AskDownloadPath();
[[nodiscard]] int SavedScale(); // percent; 0 = automatic
[[nodiscard]] bool SendWithEnter(); // off: Ctrl+Enter sends
[[nodiscard]] bool SendTypingStatus();
[[nodiscard]] bool NotificationSound();
// ZapFast's choices: a sound for messages, one for mentions and replies to
// us; group messages may stay quiet unless they mention us.
[[nodiscard]] QString MessageSound();
[[nodiscard]] QString MentionSound();
[[nodiscard]] QString AudioSound();
[[nodiscard]] QString VideoSound();
[[nodiscard]] bool GroupSounds();
// Where the "Archived chats" folder shows (tdesktop's choices).
enum class ArchivePlace {
	List, // a full row on top of the chat list
	Collapsed, // a slim row on top
	MainMenu, // only in the main menu
	TopButton, // a small button next to the search field
	Compact, // the slim row with an icon, its title under the names
};
[[nodiscard]] ArchivePlace ArchiveDisplay();
// How our own messages are named where they are quoted: "You", or our
// profile name as Telegram does.
[[nodiscard]] bool ReplyShowsOwnName();
// Our profile name, once the account has reported it (kept for the session).
void SetOwnProfileName(const QString &name);
[[nodiscard]] QString OwnProfileName();
// The label for our own messages in a reply: the name, or "You".
[[nodiscard]] QString OwnReplyName();
// Telegram's layout: every message on the left (else ours on the right).
[[nodiscard]] bool MessagesOnLeft();
// Extra space between messages in a chat, in pixels (0: default).
[[nodiscard]] int MessageSpacing();

// tdesktop's notification options.
[[nodiscard]] bool DesktopNotifications();
// Other linked accounts stay connected and notify (Telegram's option).
[[nodiscard]] bool NotifyAllAccounts();
[[nodiscard]] bool NotifyPrivateChats();
[[nodiscard]] bool NotifyGroups();
[[nodiscard]] bool NotifyReactions(); // to our messages
[[nodiscard]] bool NotifyShowName();
[[nodiscard]] bool FlashTaskbar();
[[nodiscard]] bool AcceptCallsHere();
// Popups: 0 bottom right, 1 bottom left, 2 top right, 3 top left.
[[nodiscard]] int NotifyCorner();
[[nodiscard]] int NotifyMaxShown(); // 1..5
// The unread counter (tray and title).
[[nodiscard]] bool BadgeIncludesMuted();
[[nodiscard]] bool BadgeCountsMessages(); // else chats
[[nodiscard]] bool TitleCounter();
[[nodiscard]] bool TaskbarCounter();
// The tray icon's tooltip with unread messages.
enum class TrayTooltipStyle {
	Unread, // "Whatagram — 18 unread"
	Count, // "Whatagram (18)"
	NameOnly, // "Whatagram"
};
[[nodiscard]] TrayTooltipStyle TrayTooltip();
void SetTrayTooltip(TrayTooltipStyle style);
// Advanced.
[[nodiscard]] bool StartMinimized();
[[nodiscard]] bool AutoCheckUpdates();
[[nodiscard]] bool CloseToTray();
[[nodiscard]] bool AnimationsEnabled();
[[nodiscard]] bool EffectiveAnimationsEnabled();
[[nodiscard]] bool StickerAnimationsEnabled();
[[nodiscard]] bool GifAnimationsEnabled();
[[nodiscard]] bool ChatEffectsAnimationsEnabled();
[[nodiscard]] bool ReduceAnimationsOnBattery();
[[nodiscard]] QByteArray SelectedAudioOutputId();
[[nodiscard]] QByteArray SelectedAudioInputId();
[[nodiscard]] QByteArray SelectedCameraId();
// Double-click on a message: 0 nothing, 1 reply, 2 react with a heart.
[[nodiscard]] int DoubleClickAction();
// zapfastX's ghost mode: never tell WhatsApp we are online.
[[nodiscard]] bool SendStatusViewReceipts();
[[nodiscard]] bool GhostMode();
// Ghost mode also sends no typing or recording indicator (default on).
[[nodiscard]] bool GhostHidesTyping();
// "Recording audio..." may be shown to the chat (off in a typing-hiding ghost mode).
[[nodiscard]] bool SendRecordingStatus();
// Fetch previews for links other people sent. Off by default and in ghost
// mode: the fetch shows the link's site our IP address and when we looked.
[[nodiscard]] bool ReceivedLinkPreviews();
// zapfastX: messages others delete for everyone. 0 gone (WhatsApp's way),
// 1 kept and marked deleted, 2 kept but covered until pointed at, 3 kept
// but folded to one line until clicked (zapfastX 0023).
[[nodiscard]] int KeepDeleted();
// zapfast-plus: statuses their sender deletes stay, marked deleted.
[[nodiscard]] bool KeepDeletedStatuses();
// zapfastX's screen privacy: chats and messages covered until pointed at.
enum class PrivacyPart { Previews, Messages, Media, Names, Avatars };
[[nodiscard]] bool ScreenPrivacy();
[[nodiscard]] bool ScreenPrivacyHides(PrivacyPart part);
[[nodiscard]] bool FormatAsYouType();
// Messages start with a capital letter as the first one is typed.
[[nodiscard]] bool CapitalizeFirstLetter();
[[nodiscard]] bool SyncGroupReadsWithoutReceipts();
// zapfastX: remove media downloaded more than three months ago.
[[nodiscard]] bool CleanOldMedia();
// zapfastX: reading a group sends it no read receipts.
[[nodiscard]] bool PrivateGroupReads();
// zapfastX's Modern look: flat rounder bubbles, the chat in a card.
[[nodiscard]] bool ModernLook();
[[nodiscard]] bool NativeWindowFrame();
// Chat list & categories (All chats is permanent fallback when bar is shown).
[[nodiscard]] bool CategoryBarShown();
// Calls: suppress the echo of the other side coming back through the mic.
[[nodiscard]] bool CallEchoSuppression();
// Animation style: Telegram Desktop's behavior instead of Whatagram's own
// transitions (read at startup; a change applies after a restart).
[[nodiscard]] bool TelegramAnimationStyle();
// Telegram style: the top of a settings/info layer in a window this tall.
[[nodiscard]] int TelegramLayerTop(int windowHeight);
// The Settings layer's width, which pages that slide in from Settings
// (My Account) share so the card doesn't jump at the end of the slide.
[[nodiscard]] int SettingsLayerWidth();
// Chat list categories, by key: "unread", "personal", "groups",
// "communities", "favorites", "channels", "status", and "label:<id>" for
// each of the phone's custom lists. All chats is always first.
[[nodiscard]] QStringList CategoryOrder(const QStringList &labels);
void SetCategoryOrder(const QStringList &order);
[[nodiscard]] bool CategoryShown(const QString &key);
void SetCategoryShown(const QString &key, bool shown);
struct CategoryInfo {
	QString key;
	QString title;
	bool shown = true; // chosen to show
	bool available = true; // has anything to show (Favorites needs some)
};
[[nodiscard]] std::vector<CategoryInfo> Categories(
	const std::vector<std::pair<QString, QString>> &labels,
	bool favorites);
[[nodiscard]] bool StatusTabShown();
// Status turned off as a whole: no tab, menu item or rings.
[[nodiscard]] bool StatusEnabled();
// The rings on photos of contacts with an unseen Status.
[[nodiscard]] bool StatusRingsShown();
// "View status" in the menu of a chat whose contact has a Status.
[[nodiscard]] bool StatusInChatMenu();
// ZF15: a subgroup's community tag on its chat-list row (on by default).
[[nodiscard]] bool CommunityTagsShown();
// A photo or video the phone no longer has: a one-line note instead of a
// full-size "unavailable" tile (on by default).
[[nodiscard]] bool CompactMissingMedia();
// Photos and videos one person sends in a row show as one album.
[[nodiscard]] bool GroupMediaSentTogether();
// Small notices for downloads that failed (not for files the phone no
// longer has; on by default).
[[nodiscard]] bool DownloadNotices();
[[nodiscard]] bool AutoSidebarResize();
// Stickers with sound show their speaker and can play (on by default).
[[nodiscard]] bool StickerSounds();
// Whether a main menu entry is shown (each can be turned off).
[[nodiscard]] bool MainMenuItemShown(const QString &key);
void SetMainMenuItemShown(const QString &key, bool shown);

// Typed setters for the switches the wizard and Settings share: each
// writes its settings.ini key and fires SettingsChanges().
void SetSendWithEnter(bool enabled);
void SetCapitalizeFirstLetter(bool enabled);
void SetMessagesOnLeft(bool enabled);
void SetCategoryBarShown(bool shown);
void SetDesktopNotifications(bool enabled);
void SetNotificationSound(bool enabled);
void SetNotificationPreview(bool enabled);
void SetTaskbarCounter(bool enabled);

// The tray's "Disable notifications" (tdesktop's): no popups, no sound.
[[nodiscard]] bool NotificationsPaused();
[[nodiscard]] int64_t NotificationsPausedUntil(); // 0 = indefinite or not paused
void SetNotificationsPaused(bool paused);
void SetNotificationsPausedUntil(int64_t untilSecs);
void SetScreenPrivacy(bool on);
// The chat list's width as the user dragged it (0: automatic).
[[nodiscard]] int SavedDialogsWidth();
void SaveDialogsWidth(int width);
// The info column's width as the user dragged it (0: its default).
[[nodiscard]] int SavedInfoColumnWidth();
void SaveInfoColumnWidth(int width);
void SetArchiveDisplay(ArchivePlace place);
enum class GroupSenderDisplay : int {
	Both = 0,
	NameOnly = 1,
	NumberOnly = 2,
};
enum class GroupSenderLayout : int {
	Split = 0,
	Inline = 1,
};
[[nodiscard]] GroupSenderDisplay GroupSenderNameMode();
void SetGroupSenderNameMode(GroupSenderDisplay mode);
[[nodiscard]] GroupSenderLayout GroupSenderNumberLayout();
void SetGroupSenderNumberLayout(GroupSenderLayout layout);
[[nodiscard]] bool GroupSenderUnknownRight();
void SetGroupSenderUnknownRight(bool enabled);
enum class UnsavedNameStyle : int {
	Plain = 0,
	Tilde = 1,
	Italic = 2,
	TildeItalic = 3,
};
[[nodiscard]] UnsavedNameStyle GroupUnsavedNameStyle();
void SetGroupUnsavedNameStyle(UnsavedNameStyle style);
// Fires when one of the above changes.
[[nodiscard]] rpl::producer<> SettingsChanges();
void NotifySettingsChanged();

namespace SettingsInternal {

[[nodiscard]] Core::SettingsFile Settings();
[[nodiscard]] bool Flag(const QString &key, bool fallback);
void SetBool(const QString &key, bool value);
[[nodiscard]] QString PrivacyValueName(const QString &value);
[[nodiscard]] QString PrivacyPartKey(PrivacyPart part);
[[nodiscard]] std::array<bool, 5> &PrivacyParts();

struct PowerStatus {
	bool onBattery = false;
	bool batterySaver = false;
	int percent = -1;
};
[[nodiscard]] PowerStatus ReadPowerStatus();
void RepaintAll();

} // namespace SettingsInternal
} // namespace Window
