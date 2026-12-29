// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/settings_preferences.h"

#include "core/application.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"

#include <QtCore/QDateTime>
#include <QtCore/QStandardPaths>
#include <QtGui/QAccessibilityHints>
#include <QtGui/QGuiApplication>
#include <QtGui/QStyleHints>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

#include <algorithm>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Window {
namespace {

rpl::event_stream<> &Changes() {
	static auto result = rpl::event_stream<>();
	return result;
}

// The built-in categories in their default order; the phone's lists
// ("label:<id>") go before Status.
const auto kBuiltinCategories = std::array{
	u"unread"_q,
	u"personal"_q,
	u"groups"_q,
	u"communities"_q,
	u"favorites"_q,
	u"channels"_q,
	u"status"_q,
};

// Before the order and hidden lists, each tab had its own switch
// ("dialogs/category_<name>"), and the phone's lists one between them.
void MigrateCategories(Core::SettingsFile &s) {
	if (s.contains(u"dialogs/category_hidden"_q)) {
		return;
	}
	auto hidden = QStringList();
	for (const auto &name : kBuiltinCategories) {
		auto key = u"dialogs/category_"_q + name;
		if (name == u"status"_q
			&& !s.contains(key)
			&& s.contains(u"dialogs/status_tab"_q)) {
			key = u"dialogs/status_tab"_q;
		}
		if (!s.value(key, true).toBool()) {
			hidden.push_back(name);
		}
	}
	if (!s.value(u"dialogs/category_labels"_q, true).toBool()) {
		s.setValue(u"dialogs/category_new_labels_hidden"_q, true);
	}
	s.setValue(u"dialogs/category_hidden"_q, hidden);
}

constexpr auto kPrivacyParts = std::array{ "previews", "messages", "media", "names", "avatars" };

} // namespace

namespace SettingsInternal {

Core::SettingsFile Settings() {
	return Core::SettingsFile();
}

bool Flag(const QString &key, bool fallback) {
	return Settings().value(key, fallback).toBool();
}

void SetBool(const QString &key, bool value) {
	auto settings = Settings();
	settings.setValue(key, value);
	Changes().fire({});
}

QString PrivacyValueName(const QString &value) {
	if (value == u"all"_q) return u"Everybody"_q;
	if (value == u"contacts"_q) return u"My contacts"_q;
	if (value == u"contact_blacklist"_q) return u"My contacts except\u2026"_q;
	if (value == u"none"_q) return u"Nobody"_q;
	if (value == u"match_last_seen"_q) return u"Same as last seen"_q;
	return value;
}

QString PrivacyPartKey(PrivacyPart part) {
	return u"privacy/screen_"_q + QString::fromLatin1(kPrivacyParts[int(part)]);
}

std::array<bool, 5> &PrivacyParts() {
	static auto value = [] {
		auto settings = Settings();
		auto result = std::array<bool, kPrivacyParts.size()>();
		for (auto i = 0; i != int(result.size()); ++i) {
			result[i] = settings.value(PrivacyPartKey(PrivacyPart(i)), true).toBool();
		}
		return result;
	}();
	return value;
}

PowerStatus ReadPowerStatus() {
	auto result = PowerStatus{};
#ifdef Q_OS_WIN
	SYSTEM_POWER_STATUS sps{};
	if (GetSystemPowerStatus(&sps)) {
		result.onBattery = (sps.ACLineStatus == 0);
		result.batterySaver = (sps.SystemStatusFlag & 1) != 0;
		if (sps.BatteryLifePercent <= 100) {
			result.percent = int(sps.BatteryLifePercent);
		}
	}
#endif
	return result;
}

void RepaintAll() {
	for (const auto widget : QApplication::allWidgets()) {
		widget->update();
	}
}

} // namespace SettingsInternal

using SettingsInternal::Settings;
using SettingsInternal::Flag;
using SettingsInternal::SetBool;

bool NotificationPreview() {
	return Settings().value(u"notifications/preview"_q, true).toBool();
}

int SavedScale() {
	return Settings().value(u"ui/scale"_q, 0).toInt();
}

bool SendWithEnter() {
	return Settings().value(u"chats/send_enter"_q, true).toBool();
}

bool SendTypingStatus() {
	return Settings().value(u"chats/send_typing"_q, true).toBool()
		&& !(GhostMode() && GhostHidesTyping());
}

QString MessageSound() {
	return Settings().value(u"notifications/message_sound"_q, u"telegram"_q).toString();
}

QString MentionSound() {
	return Settings().value(u"notifications/mention_sound"_q, u"pidgin-alert"_q).toString();
}

QString AudioSound() {
	return Settings().value(u"notifications/audio_sound"_q, u"telegram"_q).toString();
}

QString VideoSound() {
	return Settings().value(u"notifications/video_sound"_q, u"telegram"_q).toString();
}

bool GroupSounds() {
	return Settings().value(u"notifications/group_sounds"_q, true).toBool();
}

bool NotificationSound() {
	return Settings().value(u"notifications/sound"_q, true).toBool();
}

rpl::producer<> SettingsChanges() {
	return Changes().events();
}

void NotifySettingsChanged() {
	Changes().fire({});
}

ArchivePlace ArchiveDisplay() {
	const auto value = Settings().value(u"dialogs/archive"_q, 0).toInt();
	return (value == 1) ? ArchivePlace::Collapsed
		: (value == 2) ? ArchivePlace::MainMenu
		: (value == 3) ? ArchivePlace::TopButton
		: (value == 4) ? ArchivePlace::Compact
		: ArchivePlace::List;
}

int SavedDialogsWidth() {
	return Settings().value(u"ui/dialogs_width"_q, 0).toInt();
}

void SaveDialogsWidth(int width) {
	auto settings = Settings();
	settings.setValue(u"ui/dialogs_width"_q, width);
}

int SavedInfoColumnWidth() {
	return Settings().value(u"ui/info_column_width"_q, 0).toInt();
}

void SaveInfoColumnWidth(int width) {
	auto settings = Settings();
	settings.setValue(u"ui/info_column_width"_q, width);
}

bool DesktopNotifications() { return Flag(u"notifications/desktop"_q, true); }
bool NotifyAllAccounts() { return Flag(u"notifications/all_accounts"_q, true); }
bool NotifyPrivateChats() { return Flag(u"notifications/private"_q, true); }
bool NotifyGroups() { return Flag(u"notifications/groups"_q, true); }
bool NotifyReactions() { return Flag(u"notifications/reactions"_q, true); }
bool NotifyShowName() { return Flag(u"notifications/show_name"_q, true); }
bool FlashTaskbar() { return Flag(u"notifications/flash"_q, true); }
bool AcceptCallsHere() { return Flag(u"calls/accept"_q, true); }
int NotifyCorner() { return std::clamp(Settings().value(u"notifications/corner"_q, 0).toInt(), 0, 3); }
int NotifyMaxShown() { return std::clamp(Settings().value(u"notifications/count"_q, 3).toInt(), 1, 5); }
bool BadgeIncludesMuted() { return Flag(u"badge/muted"_q, false); }
bool BadgeCountsMessages() { return Flag(u"badge/messages"_q, true); }
bool TitleCounter() { return Flag(u"badge/title"_q, true); }
bool TaskbarCounter() { return Flag(u"badge/taskbar"_q, false); }
void SetTaskbarCounter(bool enabled) { SetBool(u"badge/taskbar"_q, enabled); }
TrayTooltipStyle TrayTooltip() {
	return TrayTooltipStyle(std::clamp(Settings().value(u"badge/tray_tooltip"_q, 0).toInt(), 0, 2));
}
void SetTrayTooltip(TrayTooltipStyle style) {
	auto settings = Settings();
	settings.setValue(u"badge/tray_tooltip"_q, int(style));
	Changes().fire({});
}
AppIconStyle SelectedAppIcon() {
	return (Settings().value(u"appearance/app_icon"_q).toString() == u"kawaii"_q)
		? AppIconStyle::Kawaii
		: AppIconStyle::Standard;
}
void SetSelectedAppIcon(AppIconStyle style) {
	{
		auto settings = Settings();
		settings.setValue(
			u"appearance/app_icon"_q,
			(style == AppIconStyle::Kawaii) ? u"kawaii"_q : u"standard"_q);
	}
	Changes().fire({});
}
bool StartMinimized() { return Flag(u"advanced/start_minimized"_q, false); }
bool AutoCheckUpdates() { return Flag(u"advanced/auto_update"_q, true); }
bool CloseToTray() { return Flag(u"advanced/close_to_tray"_q, true); }
bool AnimationsEnabled() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
	const auto systemEnabled = QGuiApplication::styleHints()->accessibility()->motionPreference()
		!= Qt::MotionPreference::ReducedMotion;
#else
	const auto systemEnabled = true;
#endif
	return Flag(u"advanced/animations"_q, systemEnabled);
}
int DoubleClickAction() { return std::clamp(Settings().value(u"chats/double_click"_q, 1).toInt(), 0, 2); }

bool SendStatusViewReceipts() { return Flag(u"privacy/status_view_receipts"_q, true); }
bool GhostMode() { return Flag(u"privacy/ghost"_q, false); }
bool GhostHidesTyping() { return Flag(u"privacy/ghost_typing"_q, true); }
bool SendRecordingStatus() { return !(GhostMode() && GhostHidesTyping()); }
bool ReceivedLinkPreviews() { return Flag(u"privacy/received_link_previews"_q, false) && !GhostMode(); }
bool ScreenPrivacy() { return Flag(u"privacy/screen"_q, false); }
bool CleanOldMedia() { return Flag(u"data/clean_old"_q, false); }
bool PrivateGroupReads() { return Flag(u"privacy/private_group_reads"_q, false); }
bool ModernLook() { return Flag(u"appearance/modern"_q, false); }
bool NativeWindowFrame() { return Flag(u"advanced/native_window_frame"_q, false); }
bool CategoryBarShown() { return Flag(u"dialogs/category_bar"_q, true); }
bool CallEchoSuppression() { return Flag(u"calls/echo_suppression"_q, true); }

QStringList CategoryOrder(const QStringList &labels) {
	auto s = Settings();
	auto order = s.value(u"dialogs/category_order"_q).toStringList();
	// Built-ins added after the order was saved go to their default place.
	for (auto i = 0; i != int(kBuiltinCategories.size()); ++i) {
		const auto &name = kBuiltinCategories[i];
		if (order.contains(name)) {
			continue;
		}
		auto at = int(order.size());
		for (auto j = i + 1; j != int(kBuiltinCategories.size()); ++j) {
			if (const auto next = order.indexOf(kBuiltinCategories[j]); next >= 0) {
				at = next;
				break;
			}
		}
		order.insert(at, name);
	}
	// New lists from the phone go before Status (or at the end).
	for (const auto &label : labels) {
		const auto key = u"label:"_q + label;
		if (!order.contains(key)) {
			const auto status = order.indexOf(u"status"_q);
			order.insert((status == order.size() - 1) ? status : order.size(), key);
		}
	}
	return order;
}

void SetCategoryOrder(const QStringList &order) {
	auto s = Settings();
	s.setValue(u"dialogs/category_order"_q, order);
	Changes().fire({});
}

bool CategoryShown(const QString &key) {
	auto s = Settings();
	MigrateCategories(s);
	if (key == u"status"_q && !StatusEnabled()) {
		return false;
	}
	if (s.value(u"dialogs/category_hidden"_q).toStringList().contains(key)) {
		return false;
	}
	if (key.startsWith(u"label:"_q)
		&& s.value(u"dialogs/category_new_labels_hidden"_q, false).toBool()) {
		// The phone's lists were hidden as a whole: only those shown
		// one by one since then.
		return s.value(u"dialogs/category_shown_labels"_q).toStringList().contains(key);
	}
	return true;
}

void SetCategoryShown(const QString &key, bool shown) {
	auto s = Settings();
	MigrateCategories(s);
	auto hidden = s.value(u"dialogs/category_hidden"_q).toStringList();
	hidden.removeAll(key);
	if (!shown) {
		hidden.push_back(key);
	}
	s.setValue(u"dialogs/category_hidden"_q, hidden);
	if (key.startsWith(u"label:"_q)) {
		auto labels = s.value(u"dialogs/category_shown_labels"_q).toStringList();
		labels.removeAll(key);
		if (shown) {
			labels.push_back(key);
		}
		s.setValue(u"dialogs/category_shown_labels"_q, labels);
	}
	Changes().fire({});
}

std::vector<CategoryInfo> Categories(
		const std::vector<std::pair<QString, QString>> &labels,
		bool favorites) {
	auto ids = QStringList();
	for (const auto &[id, name] : labels) {
		ids.push_back(id);
	}
	auto result = std::vector<CategoryInfo>();
	for (const auto &key : CategoryOrder(ids)) {
		auto info = CategoryInfo{ .key = key, .shown = CategoryShown(key) };
		if (key.startsWith(u"label:"_q)) {
			const auto id = key.mid(6);
			const auto i = ranges::find(labels, id, &std::pair<QString, QString>::first);
			if (i == end(labels)) {
				continue; // deleted on the phone
			}
			info.title = i->second;
		} else if (key == u"unread"_q) {
			info.title = u"Unread"_q;
		} else if (key == u"personal"_q) {
			info.title = u"Personal"_q;
		} else if (key == u"groups"_q) {
			info.title = u"Groups"_q;
		} else if (key == u"communities"_q) {
			info.title = u"Communities"_q;
		} else if (key == u"favorites"_q) {
			info.title = u"Favorites"_q;
			info.available = favorites;
		} else if (key == u"channels"_q) {
			info.title = u"Channels"_q;
		} else if (key == u"status"_q) {
			info.title = u"Status"_q;
			info.available = StatusEnabled();
		} else {
			continue;
		}
		result.push_back(std::move(info));
	}
	return result;
}

bool StatusEnabled() { return Flag(u"status/enabled"_q, true); }
bool StatusRingsShown() {
	return StatusEnabled() && Flag(u"dialogs/status_rings"_q, true);
}
bool StatusInChatMenu() {
	return StatusEnabled() && Flag(u"status/chat_menu"_q, true);
}
bool DownloadNotices() { return Flag(u"data/download_notices"_q, true); }
bool CompactMissingMedia() { return Flag(u"data/compact_missing_media"_q, true); }
bool GroupMediaSentTogether() { return Flag(u"chats/group_media"_q, true); }
bool CommunityTagsShown() { return Flag(u"dialogs/community_tags"_q, true); }
bool StatusTabShown() {
	return CategoryShown(u"status"_q);
}
bool AutoSidebarResize() { return Flag(u"dialogs/auto_sidebar_resize"_q, true); }
bool StickerSounds() { return Flag(u"stickers/sounds"_q, true); }
bool MainMenuItemShown(const QString &key) {
	if (key == u"status"_q && !StatusEnabled()) {
		return false;
	}
	// Until chosen: no second way in for what has its own tab, and the
	// shortcuts list stays in Settings.
	const auto byDefault = (key == u"shortcuts"_q)
		? false
		: (key == u"status"_q || key == u"communities"_q)
		? !(CategoryBarShown() && CategoryShown(key))
		: true;
	return Flag(u"menu/show_"_q + key, byDefault);
}
void SetMainMenuItemShown(const QString &key, bool shown) {
	SetBool(u"menu/show_"_q + key, shown);
}

void SetSendWithEnter(bool enabled) { SetBool(u"chats/send_enter"_q, enabled); }
void SetCapitalizeFirstLetter(bool enabled) { SetBool(u"chats/capitalize_first"_q, enabled); }
void SetMessagesOnLeft(bool enabled) { SetBool(u"chats/all_left"_q, enabled); }
void SetCategoryBarShown(bool shown) { SetBool(u"dialogs/category_bar"_q, shown); }
void SetDesktopNotifications(bool enabled) { SetBool(u"notifications/desktop"_q, enabled); }
void SetNotificationSound(bool enabled) { SetBool(u"notifications/sound"_q, enabled); }
void SetNotificationPreview(bool enabled) { SetBool(u"notifications/preview"_q, enabled); }
bool NotificationsPaused() {
	const auto s = Settings();
	const auto paused = s.value(u"notifications/paused"_q, false).toBool();
	if (!paused) {
		return false;
	}
	const auto until = s.value(u"notifications/paused_until"_q, 0).toLongLong();
	if (until > 0 && QDateTime::currentSecsSinceEpoch() >= until) {
		auto mutableSettings = Settings();
		mutableSettings.setValue(u"notifications/paused"_q, false);
		mutableSettings.remove(u"notifications/paused_until"_q);
		Changes().fire({});
		return false;
	}
	return true;
}

int64_t NotificationsPausedUntil() {
	return NotificationsPaused()
		? Settings().value(u"notifications/paused_until"_q, 0).toLongLong()
		: 0;
}

void SetNotificationsPaused(bool paused) {
	auto s = Settings();
	s.setValue(u"notifications/paused"_q, paused);
	if (!paused) {
		s.remove(u"notifications/paused_until"_q);
	}
	Changes().fire({});
}

void SetNotificationsPausedUntil(int64_t untilSecs) {
	auto s = Settings();
	s.setValue(u"notifications/paused"_q, true);
	if (untilSecs > 0) {
		s.setValue(u"notifications/paused_until"_q, qlonglong(untilSecs));
	} else {
		s.remove(u"notifications/paused_until"_q);
	}
	Changes().fire({});
}

void SetScreenPrivacy(bool on) {
	SetBool(u"privacy/screen"_q, on);
}

bool ScreenPrivacyHides(PrivacyPart part) {
	return SettingsInternal::PrivacyParts()[int(part)];
}

bool CapitalizeFirstLetter() {
	return Flag(u"chats/capitalize_first"_q, false);
}

bool CheckSpelling() {
	return Flag(u"chats/check_spelling"_q, true);
}

bool FormatAsYouType() {
	return Flag(u"chats/format_as_you_type"_q, false);
}

bool SyncGroupReadsWithoutReceipts() {
	return Flag(u"privacy/sync_group_reads_without_receipts"_q, false);
}

bool KeepDeletedStatuses() { return Flag(u"privacy/keep_deleted_statuses"_q, false); }

int KeepDeleted() { return std::clamp(Settings().value(u"chats/keep_deleted"_q, 0).toInt(), 0, 3); }

int MessageSpacing() {
	return std::clamp(Settings().value(u"chats/message_spacing"_q, 0).toInt(), 0, 16);
}

namespace {

QString &OwnProfileNameRef() {
	static auto result = QString();
	return result;
}

} // namespace

bool ReplyShowsOwnName() {
	return Settings().value(u"chats/reply_own_name"_q, false).toBool();
}

void SetOwnProfileName(const QString &name) {
	const auto clean = name.trimmed();
	if (OwnProfileNameRef() != clean) {
		OwnProfileNameRef() = clean;
		if (ReplyShowsOwnName()) {
			Changes().fire({});
		}
	}
}

QString OwnProfileName() {
	return OwnProfileNameRef();
}

QString OwnReplyName() {
	const auto name = OwnProfileName();
	return (ReplyShowsOwnName() && !name.isEmpty()) ? name : u"You"_q;
}

bool MessagesOnLeft() {
	return Settings().value(u"chats/all_left"_q, false).toBool();
}

void SetArchiveDisplay(ArchivePlace place) {
	auto settings = Settings();
	settings.setValue(u"dialogs/archive"_q, int(place));
	Changes().fire({});
}

int NotificationVolume() {
	return std::clamp(Settings().value(u"notifications/volume"_q, 100).toInt(), 0, 100);
}

QString DownloadPath() {
	const auto saved = Settings().value(u"data/download_path"_q).toString().trimmed();
	if (!saved.isEmpty()) {
		return saved;
	}
	return QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
}

bool AskDownloadPath() {
	return Settings().value(u"data/ask_download_path"_q, true).toBool();
}

bool StickerAnimationsEnabled() {
	return Settings().value(u"animations/stickers"_q, true).toBool();
}

bool GifAnimationsEnabled() {
	return Settings().value(u"animations/gifs"_q, true).toBool();
}

bool ChatEffectsAnimationsEnabled() {
	return Settings().value(u"animations/chat_effects"_q, true).toBool();
}

bool ReduceAnimationsOnBattery() {
	return Settings().value(u"advanced/reduce_on_battery"_q, true).toBool();
}

bool EffectiveAnimationsEnabled() {
	if (!AnimationsEnabled()) {
		return false;
	}
	if (ReduceAnimationsOnBattery() && SettingsInternal::ReadPowerStatus().batterySaver) {
		return false;
	}
	return true;
}

QByteArray SelectedAudioOutputId() {
	return QByteArray::fromHex(Settings().value(u"audio/output_device_id"_q).toByteArray());
}

QByteArray SelectedAudioInputId() {
	return QByteArray::fromHex(Settings().value(u"audio/input_device_id"_q).toByteArray());
}

QByteArray SelectedCameraId() {
	return QByteArray::fromHex(Settings().value(u"video/camera_id"_q).toByteArray());
}

GroupSenderDisplay GroupSenderNameMode() {
	const auto v = Settings().value(u"chats/group_sender_display"_q, 0).toInt();
	return (v >= 0 && v <= 2) ? static_cast<GroupSenderDisplay>(v) : GroupSenderDisplay::Both;
}

void SetGroupSenderNameMode(GroupSenderDisplay mode) {
	auto s = Settings();
	s.setValue(u"chats/group_sender_display"_q, int(mode));
	Changes().fire({});
}

GroupSenderLayout GroupSenderNumberLayout() {
	const auto v = Settings().value(u"chats/group_sender_layout"_q, 0).toInt();
	return (v >= 0 && v <= 1) ? static_cast<GroupSenderLayout>(v) : GroupSenderLayout::Split;
}

void SetGroupSenderNumberLayout(GroupSenderLayout layout) {
	auto s = Settings();
	s.setValue(u"chats/group_sender_layout"_q, int(layout));
	Changes().fire({});
}

bool GroupSenderUnknownRight() {
	return Settings().value(u"chats/group_sender_unknown_right"_q, false).toBool();
}

void SetGroupSenderUnknownRight(bool enabled) {
	auto s = Settings();
	s.setValue(u"chats/group_sender_unknown_right"_q, enabled);
	Changes().fire({});
}

UnsavedNameStyle GroupUnsavedNameStyle() {
	const auto v = Settings().value(u"chats/group_unsaved_name_style"_q, 1).toInt();
	return (v >= 0 && v <= 3) ? static_cast<UnsavedNameStyle>(v) : UnsavedNameStyle::Tilde;
}

void SetGroupUnsavedNameStyle(UnsavedNameStyle style) {
	auto s = Settings();
	s.setValue(u"chats/group_unsaved_name_style"_q, int(style));
	Changes().fire({});
}

} // namespace Window
