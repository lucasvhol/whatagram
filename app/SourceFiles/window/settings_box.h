// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings. In a wide window: the sections and the search on the left, the
// open section on the right, its sub-pages sliding in there. In a narrow
// one (tdesktop's Settings layer): a main page with our profile on top and
// one row per section; sections slide in over it.
#pragma once

#include "bridge/bridge.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/sound_pack_selector.h"
#include "window/seasonal.h"
#include "window/sound.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"

#include <QtCore/QMargins>
#include <QtCore/QPointer>
#include <QtCore/QSize>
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

struct SettingsCallbacks {
	std::function<bool()> nativeNotifications;
	std::function<void(bool)> setNativeNotifications;
	std::function<bool()> hasTray;
	std::function<void()> badgeChanged;
	// The tray's unread count and whether it is all in muted chats.
	std::function<std::pair<int, bool>()> trayUnread;
	std::function<void(bool on)> allAccountsChanged;
	std::function<void()> showBlocked;
	std::function<void()> showPrivacy;
	std::function<void()> showProfile;
	std::function<void()> showShortcuts;
	std::function<void()> showLogout;
	std::function<void(QWidget *toastHost)> checkForUpdates;
	std::function<void(bool on)> setAutoUpdate;
};

// tdesktop's on/off switch, drawn in `track` (`on` 0..1, animated).
[[nodiscard]] QMargins ToggleOverhang();
[[nodiscard]] QSize ToggleOuterSize();
void PaintToggle(QPainter &p, QRectF track, double on);

class SettingsPage;

class SettingsBox final : public Ui::RpWidget {
public:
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
		Appearance,
		Themes,
		Background,
		Seasonal,
		ChatList, // the chat list, its tabs and archive row, the main menu
		Sounds,
		StorageUsage,
		About,
		SenderNames, // how group messages name their senders
		Messaging, // sending, formatting, translation
		Status,
		Activity, // what others see: online, typing, receipts
		ScreenPrivacy,
		LinkPreviews,
		DeletedMessages,
	};

	SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks);

	// Screenshots: 0 main, 1 notifications, 2 chats, 3 data, 4 appearance.
	void debugPage(int page);
	// Screenshots: open a registry entry's page and highlight it, as search does.
	void debugEntry(Page page, const QString &targetId);
	// Settings > Chat List and Menu > Main menu.
	void openMainMenuSettings();
	// Settings > Chat List and Menu > Chat categories.
	void openCategorySettings();
	// Screenshots: a real click at this height of the page.
	void debugClick(int y);
	void openPrivacy();
	void openProfile();
	void openShortcuts();
	void navigateToSetting(Page page, const QString &targetId = QString());
	[[nodiscard]] bool navigationBusy() const { return _sliding; }
	// Sections beside the open page (see above).
	[[nodiscard]] bool wide() const { return _wide; }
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
	void showMoreMenu();
	[[nodiscard]] Page parentPage() const;
	// The section a page belongs to, and the page it opens from (Main for
	// the sections themselves).
	[[nodiscard]] static Page SectionOf(Page page);
	[[nodiscard]] static Page ParentOf(Page page);
	[[nodiscard]] bool backShown() const;
	[[nodiscard]] bool wantsWide() const;
	void updateWide();
	// The wide window's two sides.
	[[nodiscard]] QRect navigationRect() const;
	[[nodiscard]] QRect paneRect() const;
	[[nodiscard]] int pageWidth() const;
	void setContent(Page page);
	void refreshNavigation();
	// A season, a theme or the option can bring or take away the icons.
	void refreshFestiveIcons();
	void buildNavigation(not_null<SettingsPage*> page);
	void addSearchResults(not_null<SettingsPage*> page, const QString &query, bool navigation);
	void layoutWide();
	void placeSearch(QRect band, bool shown);
	void paintWide(QPainter &p, QRect panel);
	void slidePane(QPixmap from, bool slide, bool forward);
	// Another dialog on top of the wide window; the narrow one closes first.
	void openOver(Fn<void()> callback);
	void keepFocusAfter(QWidget *dialog);
	[[nodiscard]] QString pageTitle() const;
	QString _privacyCategory;
	std::map<QString, QString> _privacy;
	[[nodiscard]] int panelHeight() const;
	[[nodiscard]] static QString PageTitle(Page page);
	void showPage(Page page, bool forward);
	void revealAndHighlightTarget(const QString &targetId);
	[[nodiscard]] object_ptr<SettingsPage> buildPage(Page page);
	void buildMainPage(not_null<SettingsPage*> page);
	void buildAppearancePage(not_null<SettingsPage*> page);
	void buildThemesPage(not_null<SettingsPage*> page);
	void buildBackgroundPage(not_null<SettingsPage*> page);
	void buildSeasonalPage(not_null<SettingsPage*> page);
	void buildNotificationsPage(not_null<SettingsPage*> page);
	void buildSoundsPage(not_null<SettingsPage*> page);
	void buildSoundChoicePage(not_null<SettingsPage*> page);
	void buildChatsPage(not_null<SettingsPage*> page);
	void buildChatListPage(not_null<SettingsPage*> page);
	void buildDataPage(not_null<SettingsPage*> page);
	void buildStorageUsagePage(not_null<SettingsPage*> page);
	void buildAdvancedPage(not_null<SettingsPage*> page);
	void buildPrivacyPage(not_null<SettingsPage*> page);
	void buildPrivacyChoicePage(not_null<SettingsPage*> page);
	void buildDevicesPage(not_null<SettingsPage*> page);
	void buildPerformancePage(not_null<SettingsPage*> page);
	void buildMainMenuPage(not_null<SettingsPage*> page);
	void buildCategoriesPage(not_null<SettingsPage*> page);
	void buildAboutPage(not_null<SettingsPage*> page);
	void buildSenderNamesPage(not_null<SettingsPage*> page);
	void buildMessagingPage(not_null<SettingsPage*> page);
	void buildStatusPage(not_null<SettingsPage*> page);
	void buildActivityPage(not_null<SettingsPage*> page);
	void buildScreenPrivacyPage(not_null<SettingsPage*> page);
	void buildLinkPreviewsPage(not_null<SettingsPage*> page);
	void buildDeletedMessagesPage(not_null<SettingsPage*> page);
	void layout();
	void setSearchExpanded(bool expanded);
	void restart();
	void close();
	void closeAnd(Fn<void()> callback);

	const not_null<Bridge::Core*> _core;
	SettingsCallbacks _callbacks;
	Page _page = Page::Main;
	std::vector<Page> _history;
	bool _wide = false;
	MenuIconPack _festivePack = MenuIconPack::Standard;
	object_ptr<Ui::ElasticScroll> _navigationScroll;
	QPointer<SettingsPage> _navigation;
	// The arrow keys move in the sections, not in the page.
	bool _navigationKeys = true;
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
	QString _pendingTargetId;
	// Telegram style: tdesktop's SlideWrap when a page changes in place.
	void startReveal(QPixmap fromContent, int fromHeight);
	Ui::Animations::Simple _reveal;
	int _revealFrom = 0;
	int _revealTo = 0;
	QPointer<QWidget> _revealOverlay;
};

} // namespace Window
