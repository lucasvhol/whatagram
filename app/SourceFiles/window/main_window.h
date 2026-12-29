// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "window/notification_content.h"
#include "window/window_placement.h"

#include "bridge/bridge.h"
#include "dialogs/selection_bar.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"
#include "base/weak_ptr.h"
#include "window/feedback.h"

#include <QtCore/QPointer>
#include <QtCore/QSet>
#include <QtCore/QTimer>

#include <deque>
#include <map>
#include <memory>

namespace Ui {
class SeasonalEffect;
class InputField;
class LinkButton;
class ElasticScroll;
class IconButton;
class PopupMenu;
class RpWindow;
} // namespace Ui

namespace Dialogs {
enum class Folder;
class List;
class FilterTabs;
class SearchResults;
} // namespace Dialogs

namespace History {
class Widget;
} // namespace History

namespace Intro {
class Widget;
} // namespace Intro

namespace Window {
class UpdateChecker;

class ArchiveButton;
class ArchiveSlide;

class InfoBox;
class StatusList;
class StatusLayer;
class CommunitiesList;
class CommunityOverview;
class CommunityJoins;
class InfoColumn;
class SharedMediaBox;
class MediaView;
enum class SharedKind;
class CallPanel;
class SettingsBox;
class ProfileBox;

class ForwardBox;

class Tray;
class Notifications;
struct NotificationData;

class MainWindow final : public Ui::RpWidget {
public:
	explicit MainWindow(not_null<Bridge::Core*> core);
	~MainWindow();

	[[nodiscard]] Ui::RpWindow *shell() const { return _shell.get(); }

	void openChat(const QString &chat);
	// GRP-01: communities and their groups (open or join).
	void showCommunities();
	// ZF11: a community's overview in the chat area.
	void showCommunityOverview(const QString &community);
	void debugCommunityPreview(const QString &group);
	void debugCommunitySwitcher();
	void hideCommunityOverview();
	void showNewGroup();
	// CH-02: a channel we own.
	void showNewChannel();
	void showMainMenu();
	void showStatus();
	// WhatsApp's Export chat (as text).
	void exportChat(const QString &chat, const QString &title);
	void exportChatTo(const QString &chat, const QString &path);
	void debugInfoColumn();
	// Quits for real (closing only hides to the tray).
	void quit();
	// The other linked accounts, connected for notifications.
	void startBackgroundAccounts();
	InfoBox *showInfo(const QString &chat);
	[[nodiscard]] bool wideForInfo() const;
	void toggleInfoColumn(const QString &chat);
	void showInfoColumn(const QString &chat);
	MediaView *openMediaView(
		const QString &chat,
		const Bridge::Message &message,
		uint32_t categoryMask = 0,
		SharedMediaBox *fromShared = nullptr);
	void showBlocked();
	void showProfile();
	void showShortcuts();
	void showCall(const Bridge::CallState &state);
	void debugCall(const QString &state);
	void debugCallShot(const QString &path);
	void debugSettingsPage(int page);
	void debugSettingsEntry(const QString &id);
	void debugOnboardingStep(int step, bool withQr = false);
	void debugHistoryPage();
	void debugHistoryScroll(int delta);
	void debugHeldTargets();
	void debugSettingsClick(int y);
	void debugSchedule(int which);
	void debugOnline(const QString &chat);
	void debugTrayMenu() { showTrayMenu(mapToGlobal(QPoint(200, 200))); }
	void setupShortcuts();
	void showPrivacy();
	void debugInfoAction(const QString &name);
	void showJoinGroup(const QString &link);
	// Whether the tray can hold the app (so the window may start hidden).
	[[nodiscard]] bool hasTray() const;
	// Opened again while running (from the tray, say): show this window.
	// False while quitting, when the new launch should wait and start.
	bool activateFromAnotherLaunch();
	void openChatAt(const QString &chat, const QString &messageId);
	void debugShowEmojiPanel();
	void debugShowMessageMenu(const QString &id);
	void debugReact(const QString &id, const QString &emoji);
	void debugExportChat(const QString &chat, const QString &path);
	void debugSelectLast(int count);
	void debugRingTest();
	void debugLockChat(const QString &chat);
	void debugMainMenu();
	void debugReportBox(const QString &chat);
	void debugOpenLocked(const QString &chat);
	void debugSelectText(const QString &id);
	void debugStarred();
	void debugCalls();
	void debugSelectChats(int count, const QString &action = QString());
	void debugJumpToDate();
	// "-": the Status list; a JID: that contact's statuses.
	void debugStatus(const QString &sender);
	void debugPollBox();
	void debugEventBox();
	void debugReactionNotify(const Bridge::Incoming &reaction, const QString &path);
	void debugShowReactors(const QString &emoji);
	void debugBackgroundNotify(int account, const QString &chat, const QString &id, const QString &path);
	void debugChatSearch(const QString &query);
	void debugFilter(int filter);
	void debugChatMenu(const QString &chat, const QString &action = QString());
	void confirmClearChat(const QString &chat, const QString &title);
	void confirmDeleteChat(const QString &chat, const QString &title);
	void debugMessageInfo(const QString &id);
	void debugScrollBottom();
	void debugType(const QString &text);
	void debugReplyToLast();
	void debugShowArchive();
	void debugSendFiles(const QStringList &paths);
	void debugShowStickers();
	void debugNotify(const QString &path);
	void debugSearch(const QString &query);
	void debugSettings() { showSettings(); }
	void debugNewChat(const QString &query);
	void debugInfo();
	void debugPlayVoice(const QString &id);
	void debugJumpToMessage(const QString &id);
	void debugRecord(bool preview);
	void debugViewMedia(const QString &id);
	void debugForwardLast();
	// Over 100: the "Installing" state.
	void debugUpdateProgress(int percent);

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void changeEvent(QEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void closeEvent(QCloseEvent *e) override;
	void dragEnterEvent(QDragEnterEvent *e) override;
	void dragLeaveEvent(QDragLeaveEvent *e) override;
	void dropEvent(QDropEvent *e) override;
	bool eventFilter(QObject *object, QEvent *event) override;

private:
	void showIntro();
	void showMain();
	void setArchiveMode(bool archive);
	void setFolder(Dialogs::Folder folder);
	// `chat`: opened once the account is shown (a notification's).
	void offerRelinkAfterRemoteLogout();
	void switchAccount(int id, const QString &chat = QString());
	void notifyBackground(const Bridge::BackgroundIncoming &incoming);
	[[nodiscard]] QString accountLabel(int id) const;
	void setupAccountBack();
	void addAccount();
	void confirmReportChat(const QString &id, const QString &title, bool group);
	// Windows Hello, then the folder of chats locked on the phone.
	void openLockedChats();
	// Closes the open chat if it is locked and the folder is not open.
	void closeHiddenLockedChat();
	// `inChat`: from the open chat's top bar (adds its calls).
	void showChatMenu(const Bridge::Chat &chat, QPoint globalPosition, bool inChat = false);
	void showTrayMenu(QPoint position);
	base::unique_qptr<Ui::PopupMenu> _trayMenu;
	QPointer<QWidget> _sideMenu; // one at a time (and one seasonal layer)
	void startCall(const QString &chat, bool video);
	void forwardMessage(const QString &chat, const QString &id);
	void forwardMessages(const QString &chat, const QStringList &ids);
	void showAndActivate();
	void applySearch();
	void updateSearchVisibility();
	void openConversation(const QString &chat, const QString &messageId);
	void showSettings();
	// The sidebar width that shows every category tab.
	[[nodiscard]] int categoriesFitWidth() const;
	void animateDialogsWidth(int wanted);
	// Settings > Chat Settings > Chat categories.
	void showCategoryEditor();
	void openSharedMedia(const QString &chat, SharedKind kind, InfoBox *profile = nullptr);
	ForwardBox *showNewChat();
	void clearSearch();
	void updateUnread();
	void flushNotifications();
	NotificationPolicy _notificationPolicy;
	// A popup's title and text for a chat's newest message; `complete` is
	// false while the title or the message itself has not arrived yet.
	[[nodiscard]] NotificationData popupData(const Bridge::Incoming &one, bool *complete) const;
	// The message for a notification (read only when its text is shown).
	[[nodiscard]] std::optional<NotificationMessage> notificationMessage(
		const std::optional<Bridge::Chat> &info,
		const Bridge::Incoming &one) const;
	void refreshIncompletePopups(const QString &chat = QString());
	void updateGeometries();
	void refreshSeasonalOverlays();
	void positionSeasonalOverlays();
	QPointer<Ui::SeasonalEffect> _listEffect;
	QPointer<Ui::SeasonalEffect> _chatEffect;
	[[nodiscard]] int feedbackStatusHeight() const;
	void applyStatusView(const PersistentStatusView &view);
	void beginSettling();
	void endSettling();
	void queueSettledMessages(const Bridge::MessagesChanged &update);
	void flushSettledMessages();
	void showFeedback(const ToastRequest &request);
	[[nodiscard]] rpl::producer<int> feedbackBottomInset() const;

	const not_null<Bridge::Core*> _core;
	std::unique_ptr<Ui::RpWindow> _shell;
	object_ptr<Intro::Widget> _intro;
	Ui::LinkButton *_accountBack = nullptr; // on the intro while adding an account
	object_ptr<Dialogs::FilterTabs> _filterTabs;
	// Dragging the chat list's edge (tdesktop): any width, or photos only.
	object_ptr<Ui::RpWidget> _resizeHandle = { nullptr };
	// Modern look: rounds the chat's card (paints the corners outside it).
	object_ptr<Ui::RpWidget> _cardCorners = { nullptr };
	int _dialogsWidthWanted = 0;
	Ui::Animations::Simple _dialogsWidthAnimation;
	int _dialogsWidthAnimationFrom = 0;
	[[nodiscard]] int dialogsWidth() const;
	// The info column's width: as dragged, within what the window allows.
	[[nodiscard]] int infoColumnWidth() const;
	[[nodiscard]] bool narrowDialogs() const;
	// Too narrow for the list and a chat side by side: one at a time.
	[[nodiscard]] bool oneColumn() const;
	// No chat open. `gone`: the chat was deleted, forget the place in it.
	void closeConversation(bool gone = false);
	// The chat list is about to be used: with one column, it has to show.
	void showListColumn();
	void updateMinimumSize();
	void showCalls();
	// Several chats selected in the list: the bar over its header.
	void refreshSelectionBar();
	void selectionAction(Dialogs::SelectionBar::Action action);
	object_ptr<Dialogs::SelectionBar> _selectionBar = { nullptr };
	void setupResizeHandle();
	object_ptr<Ui::ElasticScroll> _dialogsScroll;
	QPointer<Dialogs::List> _dialogs;
	object_ptr<Ui::ElasticScroll> _statusScroll;
	QPointer<StatusList> _statusList;
	QPointer<StatusLayer> _statusLayer;
	object_ptr<Ui::ElasticScroll> _communitiesScroll;
	QPointer<CommunitiesList> _communitiesList;
	QPointer<CommunityOverview> _overview;
	std::shared_ptr<CommunityJoins> _communityJoins;
	void setupCommunities();
	void showCommunityGroupPreview(const QString &community, const QString &group);
	void requestNewCommunity();
	void requestNewCommunityGroup(const QString &community, const QString &name);
	base::unique_qptr<Ui::PopupMenu> _chatMenu;
	base::unique_qptr<Ui::PopupMenu> _mainMenu;
	std::unique_ptr<Tray> _tray;
	UpdateChecker *_updater = nullptr;
	std::unique_ptr<Notifications> _notifications;
	std::map<QString, Bridge::Incoming> _incompletePopups; // by chat
	bool _nativeNotifications = false;
	bool _quitting = false;
	crl::time _quitStarted = 0;
	bool _quitComplete = false;
	bool _restartAfterQuit = false;
	QString _installAfterQuit; // a verified update's installer
	bool _loggingOut = false; // our own Log out (it restarts by itself)
	bool _remoteLogoutAsked = false; // once per run
	QTimer _quitPoll;
	void finishQuit();
	// Where the window is, saved a moment after it moves.
	void restorePlacement();
	void savePlacement();
	WindowPlacement _placement;
	QTimer _placementTimer;
	// New messages are batched briefly, so a burst is one notification.
	struct DeferredNotify {
		Bridge::Incoming item;
		int64_t firstSeen = 0;
	};
	[[nodiscard]] bool isNotificationReady(const Bridge::Incoming &one) const;
	QTimer _notifyBatch;
	QTimer _notifyRetry;
	std::vector<Bridge::Incoming> _pendingNotify;
	std::vector<DeferredNotify> _deferredNotify;
	// Notified messages, oldest first in the order: the oldest are forgotten
	// one at a time, so a late duplicate never notifies twice.
	std::set<QString> _dispatchedNotifyKeys;
	std::deque<QString> _dispatchedNotifyOrder;
	object_ptr<History::Widget> _history;
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _menuButton;
	// Archived chats as a button next to search (one of the folder's places).
	object_ptr<ArchiveButton> _archiveButton = { nullptr };
	QPointer<ArchiveSlide> _archiveSlide;
	void updateArchiveButton();
	rpl::variable<QString> _searchPlaceholder;
	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::IconButton> _searchClear;
	object_ptr<Ui::ElasticScroll> _searchScroll;
	bool _searchingShown = false;
	bool _statusShown = false;
	int _syncProgress = 0;
	QPointer<Dialogs::SearchResults> _results;
	QPointer<QWidget> _searchReturnFocus;
	QTimer _searchTimer;
	QTimer _refreshChats;
	FeedbackController _feedback;
	PersistentStatusView _statusView;
	// The strip under the chat list: a passing "Connecting..." is never
	// shown, and the strip opens and closes smoothly.
	PersistentStatusView _statusPending;
	QTimer _statusDelay;
	Ui::Animations::Simple _statusHeightAnimation;
	// Catching up after start or a reconnect: updates arrive in bursts, so
	// the list and the open chat take them in fewer, calmer steps, and
	// routine messages and repeated sounds stay out of the way.
	bool _settling = true;
	bool _settleSoundPlayed = false;
	QTimer _settleCap;
	QTimer _settleFlush;
	std::map<QString, QStringList> _settleMessages;
	QSet<QString> _settleReloads;
	FeedbackToast _feedbackToast;
	rpl::variable<int> _feedbackWindowInset = 0;
	rpl::variable<int> _feedbackStatusInset = 0;
	bool _mainShown = false;
	QPointer<InfoBox> _debugInfo;
	QPointer<InfoColumn> _infoColumn;
	bool _infoColumnWanted = false;
	int _infoWidth = 0; // as dragged; 0: SavedInfoColumnWidth() or the default
	QPointer<CallPanel> _callPanel;
	QPointer<SettingsBox> _debugSettings;
	QPointer<ProfileBox> _profileBox;
};

} // namespace Window
