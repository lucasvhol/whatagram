// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings (tdesktop's Settings section as a layer): a main page with our
// profile on top and one row per section; sections slide in over it.
#pragma once

#include "bridge/bridge.h"
#include "window/sound.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"

#include <QtCore/QPointer>
#include <QtGui/QPixmap>

#include <functional>
#include <memory>
#include <vector>

namespace Ui {
class ElasticScroll;
class IconButton;
class InputField;
class PopupMenu;
class RadiobuttonGroup;
} // namespace Ui

namespace Window {

class SoundPackSelector final : public Ui::RpWidget {
public:
	SoundPackSelector(
		QWidget *parent,
		bool includeCustom = true,
		Fn<void()> onChanged = {});
	~SoundPackSelector() override;

	[[nodiscard]] int naturalHeight() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Item {
		SoundPack pack;
		QString title;
		bool previewable = true;
	};
	[[nodiscard]] QRect rowRect(int index) const;
	[[nodiscard]] QRect previewRect(int index) const;
	[[nodiscard]] int rowAt(QPoint pos) const;
	[[nodiscard]] bool overPreviewAt(int index, QPoint pos) const;

	std::vector<Item> _items;
	Fn<void()> _onChanged;
	std::optional<SoundPack> _previewing;
	int _overRow = -1;
	bool _overPreview = false;
	int _pressedRow = -1;
	bool _pressedPreview = false;
};

struct SettingsCallbacks {
	std::function<bool()> nativeNotifications;
	std::function<void(bool)> setNativeNotifications;
	std::function<bool()> hasTray;
	std::function<void()> badgeChanged;
	std::function<void(bool on)> allAccountsChanged;
	std::function<void()> showBlocked;
	std::function<void()> showPrivacy;
	std::function<void()> showProfile;
	std::function<void()> showShortcuts;
	std::function<void()> showLogout;
};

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
};
[[nodiscard]] ArchivePlace ArchiveDisplay();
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
// Advanced.
[[nodiscard]] bool StartMinimized();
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
// zapfastX: messages others delete for everyone. 0 gone (WhatsApp's way),
// 1 kept and marked deleted, 2 kept but covered until pointed at.
[[nodiscard]] int KeepDeleted();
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
// The order of every category, with the phone's lists (ids) placed in it.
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
// Every category after All chats in the chosen order, given the phone's
// custom lists as (id, name).
[[nodiscard]] std::vector<CategoryInfo> Categories(
	const std::vector<std::pair<QString, QString>> &labels,
	bool favorites);
[[nodiscard]] bool StatusTabShown();
// Status turned off as a whole: no tab, menu item or rings.
[[nodiscard]] bool StatusEnabled();
// The rings on photos of contacts with an unseen Status.
[[nodiscard]] bool StatusRingsShown();
[[nodiscard]] bool AutoSidebarResize();
// Stickers with sound show their speaker and can play (on by default).
[[nodiscard]] bool StickerSounds();
// Whether a main menu entry is shown (each can be turned off).
[[nodiscard]] bool MainMenuItemShown(const QString &key);
void SetMainMenuItemShown(const QString &key, bool shown);
// The tray's "Disable notifications" (tdesktop's): no popups, no sound.
[[nodiscard]] bool NotificationsPaused();
[[nodiscard]] int64_t NotificationsPausedUntil(); // 0 = indefinite or not paused
void SetNotificationsPaused(bool paused);
void SetNotificationsPausedUntil(int64_t untilSecs);
void SetScreenPrivacy(bool on);
// The chat list's width as the user dragged it (0: automatic).
[[nodiscard]] int SavedDialogsWidth();
void SaveDialogsWidth(int width);
void SetArchiveDisplay(ArchivePlace place);
// Fires when one of the above changes.
[[nodiscard]] rpl::producer<> SettingsChanges();
void NotifySettingsChanged();

// tdesktop's on/off switch, drawn in `track` (`on` 0..1, animated).
void PaintToggle(QPainter &p, QRectF track, double on);

class SettingsPage;

class SettingsBox final : public Ui::RpWidget {
public:
	SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks);

	// Screenshots: 0 main, 1 notifications, 2 chats, 3 data, 4 appearance.
	void debugPage(int page);
	// Settings > Chat Settings > Main menu.
	void openMainMenuSettings();
	// Settings > Chat Settings > Chat categories.
	void openCategorySettings();
	// Screenshots: a real click at this height of the page.
	void debugClick(int y);
	void openPrivacy();
	[[nodiscard]] bool navigationBusy() const { return _sliding; }
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] static QPixmap CapturePage(QWidget *page, QRect panel);
	static void PaintPageSurface(QPainter &p, QWidget *page, QRect panel);
	static void SlidePages(QWidget *parent, QPixmap from, QPixmap to, bool forward, Fn<void()> done);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	bool eventFilter(QObject *object, QEvent *event) override;

private:
	enum class Page {
		Main,
		Notifications,
		Chats,
		Data,
		Advanced,
		Privacy,
		PrivacyChoice, // one setting's options (_privacyCategory)
		SoundChoice, // _soundTarget selects which notification sound is edited
		SpeakersAndCamera,
		BatteryAndAnimations,
		MainMenu, // which items the main menu shows
		Categories, // the chat list's category tabs: which, in what order
	};
	enum class SoundTarget {
		IncomingMessage,
		IncomingCall,
		CallRingback,
		CallBusy,
		CallConnected,
		CallEnded,
	};
	SoundTarget _soundTarget = SoundTarget::IncomingMessage;
	bool _callSoundsExpanded = false;
	bool _allSoundsExpanded = false;
	// Rebuilds the page in place (a choice changed what it shows).
	void rebuild();
	// Appearance > Seasonal effects (Phase 10G).
	void addSeasonalSection(not_null<SettingsPage*> page);
	void checkForUpdates();
	bool _checkingForUpdates = false;
	void showMoreMenu();
	[[nodiscard]] Page parentPage() const;
	[[nodiscard]] QString pageTitle() const;
	QString _privacyCategory;
	std::map<QString, QString> _privacy;
	[[nodiscard]] int panelHeight() const;
	[[nodiscard]] static QString PageTitle(Page page);
	void showPage(Page page, bool forward);
	[[nodiscard]] object_ptr<SettingsPage> buildPage(Page page);
	void layout();
	void setSearchExpanded(bool expanded);
	void restart();
	void close();
	void closeAnd(Fn<void()> callback);

	const not_null<Bridge::Core*> _core;
	SettingsCallbacks _callbacks;
	Page _page = Page::Main;
	object_ptr<Ui::ElasticScroll> _scroll;
	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::IconButton> _searchClear;
	QPointer<SettingsPage> _content;
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _searchToggle;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::IconButton> _more;
	Ui::Animations::Simple _searchAnim;
	bool _searchExpanded = false;
	// The search field's surface: where it shows (clipped while the bar
	// opens) and its hover and focus states.
	void paintSearchSurface(QPainter &p);
	QRect _searchBand;
	bool _searchOver = false;
	bool _searchFocused = false;
	Ui::Animations::Simple _searchOverAnimation;
	Ui::Animations::Simple _searchFocusAnimation;
	base::unique_qptr<Ui::PopupMenu> _menu;
	std::shared_ptr<Ui::RadiobuttonGroup> _scaleGroup;
	std::shared_ptr<Ui::RadiobuttonGroup> _backgroundGroup;
	int _scaleAtStart = 0;
	Bridge::Profile _profile;

	bool _sliding = false;
	// Telegram style: tdesktop's SlideWrap when a page changes in place.
	void startReveal(QPixmap fromContent, int fromHeight);
	Ui::Animations::Simple _reveal;
	int _revealFrom = 0;
	int _revealTo = 0;
	QPointer<QWidget> _revealOverlay;
};

} // namespace Window
