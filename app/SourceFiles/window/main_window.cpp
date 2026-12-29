// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_window.h"

#include "window/main_menu_items.h"
#include "ui/wa_markup.h"
#include "window/notification_content.h"
#include "window/user_verify.h"

#include <QtCore/QElapsedTimer>
#include <QtGui/QDesktopServices>
#include "window/auto_download.h"

#include "dialogs/dialogs_list.h"
#include "history/history_widget.h"
#include "intro/intro_widget.h"
#include "window/chat_notifications_box.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/effects/slide_animation.h"
#include "ui/ui_utility.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/rp_window.h"
#include "window/forward_box.h"
#include "window/media_view.h"
#include "window/photo_view.h"
#include "window/tray.h"
#include "window/seasonal.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/fade.h"
#include "dialogs/search_results.h"
#include "dialogs/filter_tabs.h"
#include "ui/widgets/fields/input_field.h"
#include "window/notifications.h"
#include "settings/settings_registry.h"
#include "window/settings_box.h"
#include "window/update_checker.h"
#include "window/update_progress.h"
#include "window/info_box.h"
#include "window/shared_media_box.h"
#include "window/background.h"
#include "window/theme.h"
#include "window/calls_box.h"
#include "window/starred_box.h"
#include "window/status_box.h"
#include "window/poll_box.h"
#include "window/confirm_box.h"
#include "window/group_boxes.h"
#include "window/blocked_box.h"
#include "window/communities_box.h"
#include "window/communities_list.h"
#include "window/community_overview.h"
#include "window/community_group_preview.h"
#include "window/community_joins.h"
#include "window/communities_data.h"
#include "window/account_boxes.h"
#include "window/sound.h"
#include "window/main_menu.h"
#include "window/call_panel.h"
#include <QtGui/QScreen>
#include <QtGui/QShortcut>
#include "core/application.h"
#include "ui/widgets/menu/menu.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "window/message_info_box.h"
#include "core/application.h"

#include <QtCore/QSettings>
#include <QtGui/QPainterPath>
#include <QtCore/QDebug>
#include <QtCore/QProcess>

#include <QtGui/QCloseEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>
#include "ui/qt_object_factory.h"

#include <QtCore/QDateTime>
#include <QtCore/QRegularExpression>
#include <QtCore/QFile>
#include <QtCore/QStandardPaths>
#include <QtWidgets/QFileDialog>
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

namespace Window {
namespace {

// A notification of another account: "account:N|jid".
const auto kBackgroundChatPrefix = u"account:%1|"_q;

[[nodiscard]] std::pair<int, QString> ParseBackgroundChat(const QString &chat) {
	if (!chat.startsWith(u"account:"_q)) {
		return { 0, QString() };
	}
	const auto bar = chat.indexOf(u'|');
	const auto id = chat.mid(8, bar - 8).toInt();
	return (bar > 8 && id > 0) ? std::pair{ id, chat.mid(bar + 1) } : std::pair{ 0, QString() };
}


// History sync can change the chat list many times a second; repaint at most
// this often.
constexpr auto kChatsRefreshDelay = 80;
// While catching up after start or a reconnect (see `_settling`).
constexpr auto kSettleChatsMs = 450;
constexpr auto kSettleMessagesMs = 200;
constexpr auto kSettleCapMs = 15000;
// The status strip under the chat list.
[[nodiscard]] int StatusLineHeight() {
	return style::ConvertScale(26);
}
constexpr auto kStatusShowDelay = 1200;
constexpr auto kStatusSlideMs = 160;
// The window's place is saved once it has stopped moving for this long.
constexpr auto kPlacementSaveDelayMs = 500;
// Quitting: messages not sent by now are worth a word.
constexpr auto kQuitHintDelayMs = 1500;

[[nodiscard]] int StatusLines(const PersistentStatusView &view) {
	return int(!view.text.isEmpty()) + int(!view.syncText.isEmpty());
}
// WhatsApp allows three pinned chats.
constexpr auto kMaxPinned = 3;

class ChatNotificationsAction final : public Ui::Menu::Action {
public:
	ChatNotificationsAction(
		not_null<Ui::PopupMenu*> popup,
		const QString &text,
		Fn<void()> callback,
		const style::icon *icon)
	: Action(
		popup->menu(),
		popup->st().menu,
		Ui::Menu::CreateAction(popup->menu().get(), text, std::move(callback)),
		icon,
		icon)
	, _menu(popup->menu()) {
	}

protected:
	void mousePressEvent(QMouseEvent *e) override {
		// A new left click can select an item without moving the minimum
		// distance used to ignore release of the button that opened the menu.
		_pressedAtOpeningPoint = (e->button() == Qt::LeftButton)
			&& !_menu->hasMouseMoved(e->globalPosition().toPoint());
		if (_pressedAtOpeningPoint) {
			e->accept();
			return;
		}
		Action::mousePressEvent(e);
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton && std::exchange(_pressedAtOpeningPoint, false)) {
			e->accept();
			if (rect().contains(e->position().toPoint())) {
				setClicked();
			}
			return;
		}
		Action::mouseReleaseEvent(e);
	}

private:
	const not_null<Ui::Menu::Menu*> _menu;
	bool _pressedAtOpeningPoint = false;
};

} // namespace

// The archive folder as a small button: its icon, with the unread count.
class ArchiveButton final : public Ui::IconButton {
public:
	explicit ArchiveButton(QWidget *parent)
	: IconButton(parent, st::dialogsArchiveButton) {
	}

	void setUnread(int unread) {
		if (_unread != unread) {
			_unread = unread;
			update();
		}
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		IconButton::paintEvent(e);
		if (_unread <= 0) {
			return;
		}
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto text = (_unread > 99) ? u"99+"_q : QString::number(_unread);
		const auto font = st::dialogsArchiveButtonBadgeFont;
		const auto h = font->height + 2;
		const auto w = std::max(font->width(text) + 8, h);
		// On the icon's lower right corner, cut out of it by a ring.
		const auto rect = QRect(width() / 2 + 3, height() / 2 + 1, w, h);
		p.setPen(QPen(st::dialogsBg, 3.));
		p.setBrush(st::dialogsUnreadBgMuted);
		p.drawRoundedRect(QRectF(rect).adjusted(-0.5, -0.5, 0.5, 0.5), h / 2., h / 2.);
		p.setPen(st::dialogsUnreadFg);
		p.setFont(font);
		p.drawText(rect, Qt::AlignCenter, text);
	}

private:
	int _unread = 0;
};

class ArchiveSlide final : public Ui::RpWidget {
public:
	ArchiveSlide(QWidget *parent, QRect rect, QPixmap from, QPixmap to, bool opening)
	: RpWidget(parent) {
		setGeometry(rect);
		setAttribute(Qt::WA_TransparentForMouseEvents);
		_slide.setSnapshots(std::move(from), std::move(to));
		_slide.start(!opening, [=] {
			if (_slide.animating()) {
				update();
			} else {
				hide();
				deleteLater();
			}
		}, 220);
		show();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::dialogsBg);
		_slide.paintFrame(p, 0, 0, width());
	}

private:
	Ui::SlideAnimation _slide;
};

MainWindow::MainWindow(not_null<Bridge::Core*> core)
: RpWidget(nullptr)
, _core(core)
, _shell(std::make_unique<Ui::RpWindow>())
, _intro(this)
, _filterTabs(this)
, _dialogsScroll(this, st::dialogsScrollArea)
, _statusScroll(this, st::dialogsScrollArea)
, _communitiesScroll(this, st::dialogsScrollArea)
, _history(this, core)
, _back(this, st::dialogsBack)
, _menuButton(this, st::dialogsMenu)
, _searchPlaceholder(u"Search"_q)
, _search(
	this,
	st::dialogsSearchField,
	Ui::InputField::Mode::SingleLine,
	_searchPlaceholder.value())
, _searchClear(this, st::dialogsSearchClear)
, _searchScroll(this, st::dialogsScrollArea) {
	_results = _searchScroll->setOwnedWidget(
		object_ptr<Dialogs::SearchResults>(_searchScroll.data(), core));
	_results->show(); // ElasticScroll shows only widgets it reparents.
	setParent(_shell->body());
	show();
	_shell->setNativeFrame(NativeWindowFrame());
	_shell->installEventFilter(this);
	_shell->body()->sizeValue() | rpl::on_next([=](QSize size) {
		setGeometry(0, 0, size.width(), size.height());
	}, lifetime());
	style::PaletteChanged() | rpl::on_next([=] {
		_shell->setNativeFrame(NativeWindowFrame());
		// A festive theme picked by hand can bring its effect (and a
		// regular one take it away). After this palette change is
		// delivered: the effects themselves are listening to it.
		crl::on_main(this, [=] { refreshSeasonalOverlays(); });
	}, lifetime());
	// Under the outer window: that is what window() gives every widget here.
	FeedbackController::Install(_shell.get(), &_feedback);
	_feedback.setToastSink([=](const ToastRequest &request) {
		showFeedback(request);
	});
	_statusDelay.setSingleShot(true);
	connect(&_statusDelay, &QTimer::timeout, [=] { applyStatusView(_statusPending); });
	_feedback.setStatusSink([=](const PersistentStatusView &view) {
		_statusPending = view;
		const auto grows = StatusLines(view) > StatusLines(_statusView);
		if (grows && !view.errorTone) {
			// Most "Connecting..." and sync lines are gone within a moment.
			if (!_statusDelay.isActive()) {
				_statusDelay.start(kStatusShowDelay);
			}
		} else {
			_statusDelay.stop();
			applyStatusView(view);
		}
	});
	_settleCap.setSingleShot(true);
	connect(&_settleCap, &QTimer::timeout, [=] { endSettling(); });
	_settleCap.start(kSettleCapMs);
	_settleFlush.setSingleShot(true);
	connect(&_settleFlush, &QTimer::timeout, [=] { flushSettledMessages(); });
	_menuButton->setClickedCallback([=] { showMainMenu(); });
	setupResizeHandle();
	_cardCorners.create(this);
	_cardCorners->setAttribute(Qt::WA_TransparentForMouseEvents);
	_cardCorners->paintRequest() | rpl::on_next([=] {
		// The window's color outside the rounded card, and a hairline on it.
		auto p = QPainter(_cardCorners.data());
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(_cardCorners->rect());
		const auto radius = qreal(st::modernCardRadius);
		auto outside = QPainterPath();
		outside.addRect(r);
		auto card = QPainterPath();
		card.addRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
		p.fillPath(outside.subtracted(card), st::dialogsBg);
		auto edge = st::shadowFg->c;
		p.setPen(QPen(edge, 1.));
		p.setBrush(Qt::NoBrush);
		p.drawPath(card);
	}, _cardCorners->lifetime());
	_cardCorners->hide();
	SettingsChanges() | rpl::on_next([=] {
		_shell->setNativeFrame(NativeWindowFrame());
		updateGeometries();
	}, lifetime());
	_core->setKeepDeleted(KeepDeleted());
	_core->setKeepDeletedStatus(KeepDeletedStatuses());
	_core->setPrivateGroupReads(PrivateGroupReads());
	const auto syncExtraPreferences = [=] {
		using Type = AutoDownload::Type;
		auto mask = uint32_t(0);
		for (const auto group : { false, true }) {
			const auto bit = group ? 2 : 0;
			if (AutoDownload::Enabled(Type::Photos, group)) mask |= 1u << bit;
			if (AutoDownload::Enabled(Type::Voice, group)) mask |= 2u << bit;
		}
		_core->setArrivalDownloads(mask);
		_core->setSyncGroupReads(SyncGroupReadsWithoutReceipts());
	};
	syncExtraPreferences();
	const auto cleanIfEnabled = [=] {
		if (CleanOldMedia()) {
			_core->cleanOldMedia();
		}
	};
	QTimer::singleShot(30000, this, cleanIfEnabled);
	const auto cleanupTimer = new QTimer(this);
	connect(cleanupTimer, &QTimer::timeout, this, cleanIfEnabled);
	cleanupTimer->start(60 * 60 * 1000);
	SettingsChanges() | rpl::on_next([=] {
		syncExtraPreferences();
		cleanIfEnabled();
	}, lifetime());
	_core->sendActivity() | rpl::on_next([=](bool active) {
		// Tests: sends that take this long, ms.
		static const auto delay = (qEnvironmentVariable("WHATAGRAM_DEBUG_HOOKS") == u"1"_q)
			? qEnvironmentVariableIntValue("WHATAGRAM_QUIT_DELAY")
			: 0;
		if (_quitting && delay > 0 && crl::now() - _quitStarted < delay) {
			return;
		}
		if (_quitting && !active && !_history->preparingAttachments()) {
			finishQuit();
		}
	}, lifetime());
	connect(&_quitPoll, &QTimer::timeout, this, [=] { _core->querySendActivity(); });
	_archiveButton.create(this);
	_archiveButton->setToolTip(u"Archived chats"_q);
	_archiveButton->setClickedCallback([=] { setArchiveMode(true); });
	_archiveButton->hide();
	SettingsChanges() | rpl::on_next([=] {
		updateArchiveButton();
		updateUnread();
	}, lifetime());
	_menuButton->hide();
	_searchScroll->hide();
	_search->hide();
	_searchClear->hide();
	_searchClear->setClickedCallback([=] {
		clearSearch();
		_search->setFocus();
	});
	_searchTimer.setSingleShot(true);
	connect(&_searchTimer, &QTimer::timeout, [=] { applySearch(); });
	_search->rawTextEdit()->installEventFilter(this);
	connect(qApp, &QApplication::focusChanged, this, [=](QWidget *previous, QWidget *current) {
		if (current && _search->isAncestorOf(current)
			&& previous && isAncestorOf(previous) && !_search->isAncestorOf(previous)) {
			_searchReturnFocus = previous;
		}
	});
	_search->changes() | rpl::on_next([=] {
		const auto hasText = !_search->getLastText().isEmpty();
		_searchClear->setVisible(hasText && _search->isVisibleTo(this));
		if (hasText) {
			_searchClear->raise();
		}
		_searchTimer.start(250);
	}, lifetime());
	_search->cancelled() | rpl::on_next([=] {
		clearSearch();
		if (_searchReturnFocus && _searchReturnFocus->isVisible()) {
			_searchReturnFocus->setFocus();
		}
	}, lifetime());
	_search->submits() | rpl::on_next([=] {
		applySearch();
		if (_searchScroll->isVisible()) {
			_results->chooseSelection();
		}
	}, lifetime());
	_results->chosen() | rpl::on_next([=](Dialogs::SearchChosen chosen) {
		if (chosen.messageId.isEmpty()) {
			openChat(chosen.chat);
		} else {
			openChatAt(chosen.chat, chosen.messageId);
		}
	}, lifetime());
	_back->hide();
	_back->setClickedCallback([=] {
		// ZF15: in a community, the arrow goes back to the communities.
		if (_dialogs->folder() == Dialogs::Folder::Communities
			&& _communitiesList
			&& _communitiesList->back()) {
			return;
		}
		setArchiveMode(false);
	});
	_shell->setWindowIcon(AppIcon());
	_core->setEchoSuppression(CallEchoSuppression());
	_core->setCallDevices(SelectedAudioInputId(), SelectedAudioOutputId());
	SettingsChanges() | rpl::on_next([=] {
		_core->setCallDevices(SelectedAudioInputId(), SelectedAudioOutputId());
	}, lifetime());
	const auto refreshAppIcon = [=] {
		RefreshAppIconSource();
		const auto icon = AppIcon();
		qApp->setWindowIcon(icon);
		_shell->setWindowIcon(icon);
		if (_tray) {
			_tray->refreshIcon();
		}
	};
	// Phase 10G: the seasonal icon follows the date and its preference.
	SeasonalChanges() | rpl::on_next([=] {
		refreshSeasonalOverlays();
		refreshAppIcon();
	}, lifetime());
	// The icon chosen in Settings applies at once.
	SettingsChanges() | rpl::on_next([=, shown = std::make_shared<AppIconStyle>(SelectedAppIcon())] {
		if (*shown != SelectedAppIcon()) {
			*shown = SelectedAppIcon();
			refreshAppIcon();
		}
	}, lifetime());
	refreshSeasonalOverlays();
	_nativeNotifications = Core::SettingsFile()
		.value(u"notifications/native"_q, false).toBool();
	_notifications = std::make_unique<Notifications>(Notifications::Callbacks{
		.open = [=](const QString &chat) {
			if (const auto [account, jid] = ParseBackgroundChat(chat); account) {
				switchAccount(account, jid);
				return;
			}
			showAndActivate();
			openChat(chat);
		},
		.reply = [=](const QString &chat, const QString &text) {
			if (const auto [account, jid] = ParseBackgroundChat(chat); account) {
				_core->backgroundReply(account, jid, text);
				return;
			}
			_core->sendText(chat, text);
			_core->markRead(chat);
		},
	});
	if (Tray::Available()) {
		_tray = std::make_unique<Tray>(
			[=] { showAndActivate(); },
			[=](QPoint position) { showTrayMenu(position); });
		// Closing the window keeps Whatagram in the tray (tdesktop's default).
		qApp->setQuitOnLastWindowClosed(false);
	}
	_notifyBatch.setSingleShot(true);
	connect(&_notifyBatch, &QTimer::timeout, [=] { flushNotifications(); });
	// Popups already open follow the notification privacy settings when
	// they get more private (names or message text hidden).
	// The taskbar badge follows its switch at once (Settings, or the
	// first-run wizard's step 4).
	SettingsChanges() | rpl::on_next([=, shown = std::make_shared<bool>(TaskbarCounter())] {
		if (*shown != TaskbarCounter()) {
			*shown = TaskbarCounter();
			updateUnread();
		}
	}, lifetime());
	_notificationPolicy = CurrentNotificationPolicy();
	SettingsChanges() | rpl::on_next([=] {
		const auto now = CurrentNotificationPolicy();
		if (now == _notificationPolicy) {
			return;
		}
		_notificationPolicy = now;
		if (_notifications) {
			_notifications->restrict(now);
		}
	}, lifetime());
	_notifyRetry.setSingleShot(true);
	connect(&_notifyRetry, &QTimer::timeout, [=] { flushNotifications(); });
	_core->chatsChanged() | rpl::on_next([=] {
		if (!_deferredNotify.empty()) {
			flushNotifications();
		}
	}, lifetime());
	_core->identityChanged() | rpl::on_next([=](const std::pair<QString, QString> &identity) {
		const auto &[jid, alias] = identity;
		Ui::Whatagram::ForgetUserpic(jid);
		if (!alias.isEmpty()) {
			Ui::Whatagram::ForgetUserpic(alias);
		}
		if (!alias.isEmpty() && _history->chat() == alias) {
			// SY S3: the open chat stays open, at the same place.
			_history->adoptAlias(alias, jid);
			openChat(jid);
		} else if (_history->chat() == jid) {
			_core->fetchPicture(jid);
		}
		_dialogs->update();
	}, lifetime());
	_core->messagesChanged() | rpl::on_next([=] {
		if (!_deferredNotify.empty()) {
			flushNotifications();
		}
	}, lifetime());
	_updater = new UpdateChecker(this, feedbackBottomInset(), [=](const QString &installer) {
		_installAfterQuit = installer;
		quit();
	});
	_updater->startAutoCheck();
	// ZF7: `bytes` runs on the avatar pool: the stored picture only (the
	// core reads it on its own connection); the in-memory full picture is
	// read here, on the GUI thread.
	const auto pictures = _core;
	Ui::Whatagram::SetUserpicSource({
		.bytes = [pictures](const QString &jid) { return pictures->storedPictureBytes(jid); },
		.request = [=](const QString &jid) { _core->fetchPicture(jid); },
		.memory = [=](const QString &jid) { return _core->cachedFullPicture(jid); },
		.repaint = [=] {
			for (const auto widget : QApplication::topLevelWidgets()) {
				if (widget->isVisible()) {
					widget->update();
				}
			}
		},
	});
	_core->pictureChanged() | rpl::on_next([=](QString jid) {
		Ui::Whatagram::ForgetUserpic(jid);
		_dialogs->update();
		_results->update();
		_history->update();
	}, lifetime());
	_core->backgroundIncoming() | rpl::on_next([=](Bridge::BackgroundIncoming incoming) {
		notifyBackground(incoming);
	}, lifetime());
	_core->incoming() | rpl::on_next([=](Bridge::Incoming incoming) {
		_pendingNotify.push_back(incoming);
		if (!_notifyBatch.isActive()) {
			_notifyBatch.start(200);
		}
	}, lifetime());
	_shell->setTitle(u"Whatagram"_q);
	// Not the login screen's larger one yet: a window left narrow stays so.
	_shell->setMinimumSize(QSize(st::windowMinWidth, st::windowMinHeight));
	restorePlacement();

	_dialogs = _dialogsScroll->setOwnedWidget(
		object_ptr<Dialogs::List>(_dialogsScroll.data(), core));
	// The phone's custom lists, as (id, name): its own lists (Unread,
	// Groups, Communities...) are the built-in categories instead.
	const auto customLabels = [=] {
		auto labels = std::vector<std::pair<QString, QString>>();
		for (const auto &label : _core->labels()) {
			if (label.custom()) {
				labels.emplace_back(label.id, label.name);
			}
		}
		return labels;
	};
	const auto applyCategories = [=] {
		auto tabs = std::vector<Dialogs::FilterTabs::Category>();
		const auto favorites = !_core->favoriteChats().isEmpty();
		for (const auto &info : Categories(customLabels(), favorites)) {
			if (info.shown && info.available) {
				tabs.push_back({ info.key, info.title });
			}
		}
		_filterTabs->setCategories(std::move(tabs));
		if (!CategoryBarShown() && _filterTabs->active() != Dialogs::Filter::All) {
			_filterTabs->setActive(Dialogs::Filter::All);
		}
		updateGeometries();
	};
	_core->chatsChanged() | rpl::on_next(applyCategories, lifetime());
	_filterTabs->setUnreadCounter([=](const std::vector<std::pair<Dialogs::Filter, QString>> &filters) {
		return Dialogs::UnreadChatsIn(_core, _dialogs->unreadChats(), filters);
	});
	_filterTabs->menuRequests() | rpl::on_next([=](QPoint position) {
		// Choose the tabs right here (also in Settings > Chat list).
		_chatMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto favorites = !_core->favoriteChats().isEmpty();
		for (const auto &info : Categories(customLabels(), favorites)) {
			if (!info.available) {
				continue;
			}
			const auto key = info.key;
			const auto shown = info.shown;
			_chatMenu->addAction(
				info.title,
				[=] { SetCategoryShown(key, !shown); },
				shown ? &st::menuIconChecked : nullptr);
		}
		_chatMenu->addSeparator();
		_chatMenu->addAction(u"Edit categories…"_q, [=] {
			showCategoryEditor();
		}, &st::menuIconCustomize);
		_chatMenu->popup(position);
	}, lifetime());
	applyCategories();
	_statusList = _statusScroll->setOwnedWidget(
		object_ptr<StatusList>(_statusScroll.data(), this, core));
	_statusList->show();
	_statusScroll->hide();
	setupCommunities();
	const auto refreshStatusDot = [=] { _filterTabs->setStatusUnseen(HasUnseenStatuses(_core)); };
	_core->statusesChanged() | rpl::on_next(refreshStatusDot, lifetime());
	refreshStatusDot();
	Window::SettingsChanges() | rpl::on_next([=] {
		applyCategories();
		updateGeometries();
	}, lifetime());
	_filterTabs->changes() | rpl::on_next([=](Dialogs::Filter filter) {
		const auto status = (filter == Dialogs::Filter::Status);
		if (!status) {
			_dialogs->setFilter(filter, _filterTabs->labelId(filter));
			_dialogsScroll->scrollToY(0);
		}
		updateGeometries();
	}, lifetime());
	_dialogs->selectionChanges() | rpl::on_next([=] {
		refreshSelectionBar();
	}, lifetime());
	_dialogs->chosen() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());
	_dialogs->fileDrops() | rpl::on_next([=](std::pair<QString, std::vector<History::PendingFile>> drop) {
		openChat(drop.first);
		_history->showSendFiles(std::move(drop.second));
	}, lifetime());
	setAcceptDrops(true);
	_dialogs->archiveChosen() | rpl::on_next([=] {
		setArchiveMode(true);
	}, lifetime());
	_dialogs->archiveMenuRequests() | rpl::on_next([=](QPoint position) {
		// tdesktop's archive folder menu.
		_chatMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto collapsed = (ArchiveDisplay() == ArchivePlace::Collapsed)
			|| (ArchiveDisplay() == ArchivePlace::Compact);
		_chatMenu->addAction(collapsed ? u"Expand"_q : u"Collapse"_q, [=] {
			SetArchiveDisplay(collapsed ? ArchivePlace::List : ArchivePlace::Collapsed);
		}, collapsed ? &st::menuIconExpand : &st::menuIconCollapse);
		_chatMenu->addAction(u"Move to main menu"_q, [=] {
			SetArchiveDisplay(ArchivePlace::MainMenu);
			_feedback.notify(
				u"Archived chats moved to the main menu. Settings \u2192 Chat list and menu brings them back."_q,
				FeedbackCategory::Action,
				FeedbackSeverity::RoutineInfo);
		}, &st::menuIconArchive);
		_chatMenu->popup(position);
	}, lifetime());
	_dialogs->contextRequests() | rpl::on_next([=](Dialogs::ChatContextRequest request) {
		if (const auto chat = _core->chat(request.chatId)) {
			showChatMenu(*chat, request.globalPosition);
		}
	}, lifetime());
	_history->showMessageRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, lifetime());
	_history->chatRequests() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, lifetime());
	_history->profileRequests() | rpl::on_next([=](QString jid) {
		const auto my = _core->myJid();
		auto sameMe = false;
		if (!my.isEmpty()) {
			const auto user = [](const QString &j) { return j.section(u'@', 0, 0).section(u':', 0, 0); };
			sameMe = (jid == my) || (user(jid) == user(my));
		}
		if (sameMe) {
			showProfile();
		} else {
			showInfo(jid);
		}
	}, lifetime());
	_history->communityOpens() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());
	_history->communityOverviewRequests() | rpl::on_next([=](QString community) {
		showCommunityOverview(community);
	}, lifetime());
	_history->closeRequests() | rpl::on_next([=] {
		closeConversation();
	}, lifetime());
	_history->infoRequests() | rpl::on_next([=](QString chat) {
		// tdesktop: a third column on wide windows, a box otherwise.
		if (wideForInfo()) {
			toggleInfoColumn(chat);
		} else {
			showInfo(chat);
		}
	}, lifetime());
	_history->moreRequests() | rpl::on_next([=](QPoint position) {
		if (const auto info = _core->chat(_history->chat())) {
			showChatMenu(*info, position, true);
		}
	}, lifetime());
	_history->phoneRequests() | rpl::on_next([=](QString digits) {
		// WhatsApp: a number in a message opens a chat with it.
		const auto jid = digits + u"@s.whatsapp.net"_q;
		if (_core->chat(jid)) {
			openChat(jid);
		} else {
			showNewChat()->setQuery(u"+"_q + digits);
		}
	}, lifetime());
	_history->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		startCall(request.first, request.second);
	}, lifetime());
	_core->calls() | rpl::on_next([=](Bridge::CallState state) {
		showCall(state);
	}, lifetime());
	_history->viewRequests() | rpl::on_next([=](Bridge::Message message) {
		const auto chat = _history->chat();
		const auto view = openMediaView(chat, message);
		view->setAlbumResolver([=](const QString &id) {
			return (_history->chat() == chat) ? _history->albumIds(id) : std::vector<QString>();
		});
	}, lifetime());
	_history->forwardManyRequests() | rpl::on_next([=](std::pair<QString, QStringList> what) {
		forwardMessages(what.first, what.second);
	}, lifetime());
	_history->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> what) {
		forwardMessage(what.first, what.second);
	}, lifetime());
	_core->errors() | rpl::on_next([=](QString text) {
		_feedback.reportError(text);
	}, lifetime());
	const auto applyNoticePolicy = [=] {
		// Quiet: the photo itself shows the state; a notice is only a hint.
		_feedback.setMediaNoticePolicy({
			.enabled = DownloadNotices(),
			.quietGone = true,
			.cooldownMs = 120 * 1000,
			.severity = FeedbackSeverity::RoutineInfo,
		});
	};
	applyNoticePolicy();
	SettingsChanges() | rpl::on_next(applyNoticePolicy, lifetime());
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &failed) {
		_feedback.reportMediaDownloadFailed(failed.chat, failed.id, failed.permanent);
	}, lifetime());
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"logout"_q) {
			if (!status.ok) {
				_feedback.reportError(status.text);
			} else {
				// Through quit(): with the tray on, a bare QCoreApplication::quit()
				// can be refused, and pending sends still get their drain.
				_restartAfterQuit = true;
				quit();
			}
		} else if (status.kind == u"phone_sync"_q) {
			_feedback.setPhoneSyncState(status.active, status.ok, status.text);
		} else if (status.kind == u"notice"_q) {
			_feedback.notify(status.text, FeedbackCategory::Action, FeedbackSeverity::RoutineInfo);
		} else if (status.kind == u"message_recovery"_q) {
			if (!status.active) {
				endSettling();
			}
			const auto progress = status.ok ? 100 : std::min(_syncProgress, 99);
			_syncProgress = progress;
			_feedback.setHistorySyncProgress(status.active ? progress : 100);
			_intro->setSyncProgress(progress, _dialogs->count());
		}
	}, lifetime());
	_core->outgoingAcks() | rpl::on_next([=](const Bridge::OutgoingAck &ack) {
		Window::TriggerSoundEvent({
			.event = ack.isVoice ? Window::SoundEvent::VoiceMsgOutgoing : Window::SoundEvent::MsgOutgoing,
			.eventKey = u"out:"_q + ack.chat + u':' + ack.id,
		});
	}, lifetime());
	_core->openChatRequests() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());
	_core->fullPictures() | rpl::on_next([=](const Bridge::FullPicture &pic) {
		if (!pic.bytes.isEmpty() && pic.jid == _core->myJid()) {
			Ui::Whatagram::ForgetUserpic(pic.jid);
			Ui::Whatagram::PrewarmUserpic(pic.jid, st::mainMenuPhotoSize, devicePixelRatioF());
		}
	}, lifetime());
	if (const auto me = _core->myJid(); !me.isEmpty()) {
		_core->fetchProfile();
		_core->fetchFullPicture(me);
		Ui::Whatagram::PrewarmUserpic(me, st::mainMenuPhotoSize, devicePixelRatioF());
	}
	setupShortcuts();
	// chat.whatsapp.com links in messages: offer to join.
	Core::SetUrlHandler([=](const QString &url) {
		const auto parsed = QUrl(url);
		const auto host = parsed.host().toLower();
		if ((host == u"whatsapp.com"_q || host == u"www.whatsapp.com"_q)
			&& parsed.path().startsWith(u"/channel/"_q)
			&& parsed.path().size() > 9) {
			// CH-02: a channel link in a message offers to follow it.
			Ui::CreateChild<ConfirmBox>(
				this,
				u"Follow channel"_q,
				u"Follow this channel? Its posts appear under Channels."_q,
				u"Follow"_q,
				[=] { _core->joinGroup(url); },
				false);
			return true;
		}
		if (parsed.host().compare(u"chat.whatsapp.com"_q, Qt::CaseInsensitive) != 0
			|| parsed.path().size() < 2) {
			return false;
		}
		const auto code = parsed.path().mid(1);
		Ui::CreateChild<ConfirmBox>(
			this,
			u"Join group"_q,
			u"Join the group from this invite link?"_q,
			u"Join"_q,
			[=] { _core->joinGroup(code); },
			false);
		return true;
	});

	_refreshChats.setSingleShot(true);
	connect(&_refreshChats, &QTimer::timeout, [=] {
		if (_dialogs->folder() == Dialogs::Folder::Locked && _core->lockedSummary().count == 0) {
			setFolder(Dialogs::Folder::None);
		}
		_dialogs->refresh();
		if (CategoryBarShown()) {
			_filterTabs->refreshUnread();
		}
		updateUnread();
		updateArchiveButton();
		if (!Intro::OnboardingCompleted() && !_mainShown) {
			_intro->setSyncProgress(_syncProgress, _dialogs->count());
		} else if (!_mainShown && _dialogs->count() > 0) {
			showMain();
		}
	});

	_intro->completed() | rpl::on_next([=] {
		showMain();
	}, lifetime());
	_intro->retryClicks() | rpl::on_next([=] {
		_intro->setStatus(u"Reconnecting…"_q);
		_core->syncWithPhone();
	}, lifetime());
	_intro->phonePairingSubmits() | rpl::on_next([=](QString phone) {
		_core->pairWithCode(phone);
	}, lifetime());
	_intro->phonePairingCancelled() | rpl::on_next([=] {
		_core->cancelPairCode();
	}, lifetime());
	_core->linkUpdates() | rpl::on_next([=](Bridge::LinkUpdate update) {
		using Bridge::Link;
		switch (update.state) {
		case Link::Starting:
			_feedback.setConnectionState(ConnectionKind::Starting);
			break;
		case Link::Qr:
			showIntro();
			_intro->setQr(update.payload);
			break;
		case Link::PairCode:
			showIntro();
			_intro->setStage(Intro::Stage::Auth);
			_intro->setPairCode(update.payload);
			break;
		case Link::PairError:
			if (_intro->phoneEntryShown() || _intro->pairCodeShown()) {
				_intro->showPhoneEntryMode();
			}
			_intro->setAuthError(update.payload);
			break;
		case Link::Connecting:
			_feedback.setConnectionState(ConnectionKind::Connecting);
			if (!Intro::OnboardingCompleted()) {
				if (_intro->stage() < Intro::Stage::Sync) {
					_intro->setStage(Intro::Stage::Sync);
				}
				showIntro();
			} else {
				_intro->setStatus(u"Linked. Loading your chats…"_q);
				showMain();
			}
			break;
		case Link::Connected:
			beginSettling();
			_feedback.setConnectionState(ConnectionKind::Connected);
			_history->connectionRestored();
			if (!Intro::OnboardingCompleted()) {
				if (_intro->stage() < Intro::Stage::Sync) {
					_intro->setStage(Intro::Stage::Sync);
				}
				_intro->setSyncProgress(_syncProgress, _dialogs->count());
				showIntro();
			} else {
				showMain();
			}
			_core->fetchProfile();
			if (const auto me = _core->myJid(); !me.isEmpty()) {
				_core->fetchPicture(me);
				_core->fetchFullPicture(me);
				Ui::Whatagram::PrewarmUserpic(me, st::mainMenuPhotoSize, devicePixelRatioF());
			}
			break;
		case Link::Disconnected:
			_feedback.setConnectionState(ConnectionKind::WaitingNetwork);
			_history->connectionLost();
			break;
		case Link::LoggedOut:
			_feedback.setConnectionState(ConnectionKind::LoggedOut);
			_history->connectionLost();
			if (!Intro::OnboardingCompleted()) {
				_intro->setStage(Intro::Stage::Auth);
				_intro->setAuthError(u"This linked session was signed out."_q);
				showIntro();
			}
			if (!_loggingOut) {
				// Removed on the phone or expired: the session in this
				// folder is dead, and a restart would only reopen it.
				offerRelinkAfterRemoteLogout();
			}
			break;
		case Link::Failed:
			_feedback.setConnectionState(ConnectionKind::Failed, update.payload);
			_history->connectionLost();
			_intro->setAuthError(update.payload);
			break;
		}
	}, lifetime());
	_core->chatsChanged() | rpl::on_next([=] {
		if (!_refreshChats.isActive()) {
			_refreshChats.start(_settling ? kSettleChatsMs : kChatsRefreshDelay);
		}
		if (!_incompletePopups.empty()) {
			refreshIncompletePopups();
		}
	}, lifetime());
	_core->messagesChanged() | rpl::on_next([=](Bridge::MessagesChanged update) {
		if (_incompletePopups.contains(update.chat)) {
			refreshIncompletePopups(update.chat);
		}
		if (_settling) {
			queueSettledMessages(update);
		} else {
			_history->messagesChanged(update);
		}
		QStringList failed;
		for (const auto &id : update.ids) {
			if (_feedback.hasMediaFailure(update.chat, id)) {
				failed.push_back(id);
			}
		}
		if (!failed.isEmpty()) {
			for (const auto &message : _core->messagesById(update.chat, failed)) {
				if (message.media && message.media->cached) {
					_feedback.clearMediaFailure(update.chat, message.id);
				}
			}
		}
	}, lifetime());
	_core->typing() | rpl::on_next([=](Bridge::Typing update) {
		_history->typing(update);
		_dialogs->typing(update);
	}, lifetime());
	_core->presence() | rpl::on_next([=](Bridge::Presence update) {
		_history->presence(update);
		_dialogs->setOnline(update.chat, update.online);
	}, lifetime());
	_core->syncProgress() | rpl::on_next([=](int progress) {
		_syncProgress = progress;
		_feedback.setHistorySyncProgress(progress);
		_intro->setSyncProgress(progress, _dialogs->count());
	}, lifetime());

	// Cached chats render immediately, before the network is up.
	_dialogs->refresh();
	updateUnread();
	const auto hasSavedStep = Core::SettingsFile()
		.contains(u"onboarding/step"_q);
	if (!Intro::OnboardingCompleted() && _dialogs->count() > 0 && !hasSavedStep) {
		// Existing authenticated installation: skip onboarding automatically.
		Intro::SetOnboardingCompleted(true);
	}
	if (!Intro::OnboardingCompleted()) {
		const auto saved = Intro::SavedOnboardingStage();
		_intro->setStage((_dialogs->count() > 0 && saved < Intro::Stage::Sync) ? Intro::Stage::MakeItYours : saved);
		showIntro();
	} else if (_dialogs->count() > 0) {
		showMain();
	} else {
		_dialogsScroll->hide();
		_history->hide();
	}
	setupAccountBack();
}

void MainWindow::showIntro() {
	_mainShown = false;
	_dialogs->clearSelection(); // its bar would stay above the login
	updateMinimumSize();
	_intro->show();
	_intro->raise();
	setupAccountBack();
	_dialogsScroll->hide();
	_searchScroll->hide();
	_search->hide();
	_history->hide();
	hideCommunityOverview();
	updateGeometries();
}

void MainWindow::showMain() {
	if (_mainShown) {
		return;
	}
	_mainShown = true;
	updateMinimumSize();
	_intro->hide();
	_dialogsScroll->show();
	_search->setVisible(!_dialogs->archiveMode());
	if (!_history->chat().isEmpty()) {
		_history->show();
	}
	_dialogs->refresh();
	updateArchiveButton();
	updateGeometries();
}

void MainWindow::showSettings() {
	if (_profileBox) {
		return;
	}
	if (_debugSettings && _debugSettings->navigationBusy()) {
		return;
	}
	if (_debugSettings && _debugSettings->isVisible()
		&& !_debugSettings->testAttribute(Qt::WA_TransparentForMouseEvents)) {
		_debugSettings->raise();
		return;
	}
	_debugSettings = Ui::CreateChild<SettingsBox>(this, _core, SettingsCallbacks{
		.nativeNotifications = [=] { return _nativeNotifications; },
		.setNativeNotifications = [=](bool native) {
			_nativeNotifications = native;
			auto settings = Core::SettingsFile();
			settings.setValue(u"notifications/native"_q, native);
		},
		.hasTray = [=] { return _tray != nullptr; },
		.badgeChanged = [=] { updateUnread(); },
		.trayUnread = [=] {
			return _tray
				? std::pair{ _tray->unread(), _tray->muted() }
				: std::pair{ 0, false };
		},
		.allAccountsChanged = [=](bool on) {
			if (on) {
				startBackgroundAccounts();
			}
		},
		.showBlocked = [=] { showBlocked(); },
		.showPrivacy = [=] { showPrivacy(); },
		.showProfile = [=] { showProfile(); },
		.showShortcuts = [=] { showShortcuts(); },
		.showLogout = [=] {
			Ui::CreateChild<ConfirmBox>(
				this,
				u"Log out"_q,
				u"Log out of WhatsApp on this computer? Your chats stay on your phone. Whatagram deletes its copy of your chats, media and account data here (your settings stay), and you will need to link it again."_q,
				u"Log out"_q,
				[=] {
					_loggingOut = true;
					_core->logout();
					_feedback.notify(
						u"Logging out\u2026"_q,
						FeedbackCategory::Action,
						FeedbackSeverity::RoutineInfo);
				});
		},
		.checkForUpdates = [=](QWidget *toastHost) {
			if (_updater) {
				_updater->checkNow(toastHost);
			}
		},
		.setAutoUpdate = [=](bool on) {
			if (_updater) {
				_updater->setAutoCheckEnabled(on);
			}
		},
	});
}

void MainWindow::applySearch() {
	_searchTimer.stop();
	if (_results->setQuery(_search->getLastText().trimmed())) {
		_searchScroll->scrollToY(0);
	}
	updateSearchVisibility();
}

void MainWindow::updateSearchVisibility() {
	const auto searching = _search->isVisibleTo(this) && _results->hasQuery();
	const auto status = _filterTabs->isVisibleTo(this)
		&& _filterTabs->active() == Dialogs::Filter::Status;
	const auto changed = (_searchingShown != searching) || (_statusShown != status);
	const auto canAnimate = changed && _mainShown && isVisible() && !anim::Disabled();
	const auto area = _dialogsScroll->geometry();
	auto from = (canAnimate && !area.isEmpty())
		? Ui::GrabWidget(this, area, st::dialogsBg->c)
		: QPixmap();
	_searchingShown = searching;
	_statusShown = status;
	_searchScroll->setVisible(searching);
	_dialogsScroll->setVisible(!searching && !status && _mainShown
		&& _dialogs->folder() != Dialogs::Folder::Communities);
	_statusScroll->setVisible(!searching && status);
	_communitiesScroll->setVisible(
		_mainShown && _dialogs->folder() == Dialogs::Folder::Communities);
	if (!from.isNull()) {
		auto to = Ui::GrabWidget(this, area, st::dialogsBg->c);
		// Cross-fade via an ephemeral fade overlay over the sidebar list area.
		const auto overlay = Ui::CreateChild<Ui::RpWidget>(this);
		overlay->setGeometry(area);
		overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
		const auto anim = std::make_shared<Ui::Animations::Simple>();
		const auto fromPix = std::make_shared<QPixmap>(std::move(from));
		const auto toPix = std::make_shared<QPixmap>(std::move(to));
		overlay->paintRequest() | rpl::on_next([=](QRect) {
			auto p = QPainter(overlay);
			const auto t = anim->value(1.);
			p.drawPixmap(0, 0, *fromPix);
			p.setOpacity(t);
			p.drawPixmap(0, 0, *toPix);
		}, overlay->lifetime());
		overlay->show();
		overlay->raise();
		anim->start([=] {
			overlay->update();
			if (!anim->animating()) {
				overlay->hide();
				overlay->deleteLater();
			}
		}, 0., 1., 140, anim::easeOutCirc);
	}
}

bool MainWindow::eventFilter(QObject *object, QEvent *event) {
	if (object == _shell.get()) {
		if (event->type() == QEvent::Close) {
			closeEvent(static_cast<QCloseEvent*>(event));
			return !event->isAccepted();
		} else if (event->type() == QEvent::Move
			|| event->type() == QEvent::Resize
			|| event->type() == QEvent::WindowStateChange) {
			// Not at once: Windows moves the window before it tells that it
			// was maximized.
			_placementTimer.start();
		} else if (event->type() == QEvent::Hide && _placementTimer.isActive()) {
			savePlacement();
		} else if (event->type() == QEvent::ActivationChange) {
			_core->setActive(_shell->isActiveWindow() && !GhostMode());
			if (_shell->isActiveWindow()) {
				if (const auto chat = _history->chat(); !chat.isEmpty()) {
					_core->markRead(chat);
				}
			}
		}
	} else if (_search && object == _search->rawTextEdit() && event->type() == QEvent::KeyPress) {
		const auto key = static_cast<QKeyEvent*>(event);
		if (key->modifiers() == Qt::NoModifier
			&& (key->key() == Qt::Key_Up || key->key() == Qt::Key_Down)
			&& !_search->getLastText().trimmed().isEmpty()) {
			applySearch();
			if (const auto row = _results->moveSelection(key->key() == Qt::Key_Down ? 1 : -1)) {
				_searchScroll->scrollToY(row->top(), row->bottom() + 1);
			}
			return true;
		}
	}
	return RpWidget::eventFilter(object, event);
}

void MainWindow::clearSearch() {
	_search->clear();
	_searchTimer.stop();
	applySearch();
}

void MainWindow::openChatAt(const QString &chat, const QString &messageId) {
	openConversation(chat, messageId);
}

bool MainWindow::oneColumn() const {
	const auto photosOnly = (_dialogsWidthWanted > 0)
		&& (_dialogsWidthWanted <= st::dialogsNarrowWidth);
	const auto list = photosOnly ? st::dialogsNarrowWidth : st::dialogsMinWidth;
	return width() < list + st::dialogsChatMinWidth;
}

void MainWindow::closeConversation(bool gone) {
	hideCommunityOverview();
	_dialogs->setActive(QString());
	if (_communitiesList) {
		_communitiesList->setActive(QString());
	}
	if (gone) {
		_history->showChat(QString(), QString(), false);
		_history->hide();
	} else {
		_history->closeChat();
	}
	updateGeometries();
	if (_search->isVisibleTo(this)) {
		_search->setFocus();
	}
}

void MainWindow::showListColumn() {
	if (oneColumn() && (!_history->isHidden() || (_overview && !_overview->isHidden()))) {
		closeConversation();
	}
}

void MainWindow::updateMinimumSize() {
	_shell->setMinimumSize(QSize(
		_mainShown ? st::windowMinWidth : st::windowIntroMinWidth,
		st::windowMinHeight));
}

int MainWindow::dialogsWidth() const {
	if (oneColumn()) {
		return width();
	}
	// The chat keeps room for itself.
	const auto most = std::max(width() - st::dialogsChatMinWidth, st::dialogsMinWidth);
	const auto categoryMin = (CategoryBarShown() && AutoSidebarResize() && _filterTabs)
		? _filterTabs->requiredWidth()
		: 0;
	const auto automatic = std::clamp(
		std::max(width() / 3, categoryMin),
		st::dialogsMinWidth,
		std::min(std::max(st::dialogsWidth, categoryMin), most));
	if (_dialogsWidthAnimation.animating()) {
		// Double-click on the edge: easing to the width that fits.
		const auto target = (_dialogsWidthWanted > 0)
			? std::clamp(_dialogsWidthWanted, st::dialogsMinWidth, most)
			: automatic;
		return anim::interpolate(
			_dialogsWidthAnimationFrom,
			target,
			_dialogsWidthAnimation.value(1.));
	}
	if (_dialogsWidthWanted <= 0) {
		return automatic;
	} else if (_dialogsWidthWanted <= st::dialogsNarrowWidth) {
		return st::dialogsNarrowWidth;
	}
	// A width dragged by hand is kept even if the tabs don't all fit:
	// the rest go into the tabs' "more" menu.
	return std::clamp(_dialogsWidthWanted, st::dialogsMinWidth, most);
}

int MainWindow::categoriesFitWidth() const {
	const auto most = std::max(width() - st::dialogsChatMinWidth, st::dialogsMinWidth);
	const auto wanted = (CategoryBarShown() && _filterTabs) ? _filterTabs->requiredWidth() : 0;
	return std::clamp(std::max(wanted, st::dialogsWidth), st::dialogsMinWidth, most);
}

void MainWindow::animateDialogsWidth(int wanted) {
	const auto from = dialogsWidth();
	_dialogsWidthWanted = wanted;
	SaveDialogsWidth(wanted);
	_dialogsWidthAnimation.stop();
	_dialogsWidthAnimationFrom = from;
	_dialogsWidthAnimation.start(
		[=] { updateGeometries(); update(); },
		0.,
		1.,
		200,
		anim::easeOutCirc);
	updateGeometries();
}

bool MainWindow::narrowDialogs() const {
	return dialogsWidth() <= st::dialogsNarrowWidth;
}

void MainWindow::setupResizeHandle() {
	_dialogsWidthWanted = SavedDialogsWidth();
	_resizeHandle.create(this);
	_resizeHandle->setCursor(Qt::SplitHCursor);
	struct Drag {
		bool active = false;
		int from = 0;
		int width = 0;
	};
	const auto drag = std::make_shared<Drag>();
	_resizeHandle->events() | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::MouseButtonPress) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			if (m->button() == Qt::LeftButton) {
				_dialogsWidthAnimation.stop();
				*drag = { true, int(m->globalPosition().x()), dialogsWidth() };
			}
		} else if (type == QEvent::MouseMove && drag->active) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			const auto wanted = drag->width + int(m->globalPosition().x()) - drag->from;
			// Below the narrowest list it snaps to photos only.
			const auto snap = (st::dialogsMinWidth + st::dialogsNarrowWidth) / 2;
			_dialogsWidthWanted = (wanted < snap) ? st::dialogsNarrowWidth : std::max(wanted, st::dialogsMinWidth);
			updateGeometries();
		} else if (type == QEvent::MouseButtonRelease && drag->active) {
			drag->active = false;
			SaveDialogsWidth(_dialogsWidthWanted);
		} else if (type == QEvent::MouseButtonDblClick) {
			// Fit every category tab; again, back to the automatic width.
			const auto fit = categoriesFitWidth();
			const auto fitted = (_dialogsWidthWanted > 0)
				&& (std::abs(dialogsWidth() - fit) <= 1);
			animateDialogsWidth(fitted ? 0 : fit);
		}
	}, _resizeHandle->lifetime());
}

void MainWindow::openChat(const QString &chat) {
	openConversation(chat, QString());
}

void MainWindow::openConversation(const QString &chat, const QString &messageId) {
	if (!_core->lockedVisible() && _core->chatLocked(chat)) {
		// A locked chat opens only from the unlocked folder.
		openLockedChats();
		return;
	}
	if (_core->communitySummary(chat)) {
		// ZF11: a community parent is never a chat; it opens as its overview.
		showCommunityOverview(chat);
		return;
	}
	hideCommunityOverview();
	const auto info = _core->chat(chat);
	auto title = info ? info->title : _core->chatTitle(chat); // no chat yet: a contact
	if (title.isEmpty()) {
		title = Ui::Whatagram::FallbackTitle(chat);
	}
	const auto group = info && (info->kind == 1);
	_dialogs->setActive(chat);
	if (_communitiesList) {
		_communitiesList->setActive(chat);
	}
	_history->showChat(chat, title, group, messageId);
	updateGeometries();
}

void MainWindow::debugMainMenu() {
	showMainMenu();
}

void MainWindow::debugLockChat(const QString &chat) {
	_core->setLocked(chat, true);
}

void MainWindow::debugOpenLocked(const QString &chat) {
	_core->setLockedVisible(true);
	setFolder(Dialogs::Folder::Locked);
	if (!chat.isEmpty()) {
		openChat(chat);
	}
}

void MainWindow::debugReplyToLast() {
	_history->debugReplyToLast();
}

MainWindow::~MainWindow() {
	// ZF7: the avatar pool calls into the core; stop it first.
	Ui::Whatagram::SetUserpicSource({});
	FeedbackController::Uninstall(_shell.get());
	if (parentWidget()) {
		setParent(nullptr);
	}
}

bool MainWindow::hasTray() const {
	return _tray != nullptr;
}

void MainWindow::restorePlacement() {
	_placementTimer.setSingleShot(true);
	_placementTimer.setInterval(kPlacementSaveDelayMs);
	connect(&_placementTimer, &QTimer::timeout, this, [=] { savePlacement(); });
	_shell->resize(st::windowDefaultWidth, st::windowDefaultHeight);
	const auto saved = SavedWindowPlacement();
	if (!saved) {
		return;
	}
	auto screens = std::vector<QRect>();
	for (const auto screen : QGuiApplication::screens()) {
		screens.push_back(screen->availableGeometry());
	}
	const auto fit = FitWindowPlacement(saved->normal, screens, _shell->minimumSize());
	if (fit.isEmpty()) {
		return;
	}
	_placement = { fit, saved->maximized };
	// The widget's own geometry, as saved: the shell's setGeometry is about
	// what is inside its title bar.
	_shell->QWidget::setGeometry(fit);
	if (saved->maximized) {
		_shell->setWindowState(_shell->windowState() | Qt::WindowMaximized);
	}
}

void MainWindow::savePlacement() {
	_placementTimer.stop();
	const auto state = _shell->windowState();
	if (state & (Qt::WindowMinimized | Qt::WindowFullScreen)) {
		return;
	}
	_placement.maximized = bool(state & Qt::WindowMaximized);
	if (!_placement.maximized) {
		_placement.normal = _shell->geometry();
	}
	SaveWindowPlacement(_placement);
}

void MainWindow::showAndActivate() {
	if (_shell->isMinimized()) {
		// Not showNormal(): a maximized window comes back maximized.
		_shell->setWindowState(_shell->windowState() & ~Qt::WindowMinimized);
	}
	_shell->show();
	_shell->raise();
	_shell->activateWindow();
}

bool MainWindow::activateFromAnotherLaunch() {
	if (_quitting) {
		return false;
	}
	showAndActivate();
	return true;
}

void MainWindow::quit() {
	if (_quitting) {
		return;
	}
	_quitting = true;
	_quitStarted = crl::now();
	_shell->hide();
	_quitPoll.start(250);
	QTimer::singleShot(kQuitHintDelayMs, this, [=] {
		if (_quitComplete) {
			return;
		}
		// The window is gone but the app is not: say why.
		qWarning() << "quit: waiting for messages to be sent";
		if (_tray) {
			_tray->showHint(
				u"Sending your last messages"_q,
				u"Whatagram closes when they are sent, within a minute at most."_q);
		}
	});
	_core->querySendActivity();
	QTimer::singleShot(60000, this, [=] { finishQuit(); });
}

void MainWindow::finishQuit() {
	if (_quitComplete) {
		return;
	}
	_quitComplete = true;
	_quitPoll.stop();
	_shell->close();
	// The installer replaces the files once this process is gone, then
	// starts the new version (whatagram.iss: /RESTARTAPPLICATIONS).
	const auto installing = !_installAfterQuit.isEmpty()
		&& QProcess::startDetached(_installAfterQuit, {
			u"/SILENT"_q,
			u"/CLOSEAPPLICATIONS"_q,
			u"/RESTARTAPPLICATIONS"_q,
		});
	if (!installing && !_installAfterQuit.isEmpty()) {
		qWarning() << "update: could not start the installer";
		_restartAfterQuit = true;
	}
	if (!installing
		&& _restartAfterQuit
		&& !QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q })) {
		qWarning() << "could not restart Whatagram";
	}
	QCoreApplication::quit();
}

void MainWindow::closeEvent(QCloseEvent *e) {
	if (!_quitComplete) {
		if (_tray && CloseToTray() && !_quitting) {
			_shell->hide();
		} else if (!_quitting) {
			QTimer::singleShot(0, this, [=] { quit(); });
		}
		e->ignore();
		return;
	}
	RpWidget::closeEvent(e);
}

void MainWindow::updateUnread() {
	// Unread messages in chats that are not muted (tdesktop's counter).
	// tdesktop's badge options: muted chats or not, messages or chats.
	// Muted unread shows as tdesktop's gray badge when nothing else is.
	const auto includeMuted = BadgeIncludesMuted();
	const auto totals = _core->unreadTotals(BadgeCountsMessages());
	const auto unmuted = totals.unmuted;
	const auto mutedCount = totals.muted;
	const auto count = unmuted + (includeMuted ? mutedCount : 0);
	const auto onlyMuted = !unmuted;
	const auto badgeCount = count ? count : mutedCount;
	_shell->setTitle((count > 0 && TitleCounter()) ? u"Whatagram (%1)"_q.arg(count) : u"Whatagram"_q);
	if (_tray) {
		_tray->setUnread(badgeCount, onlyMuted);
	}
	SetTaskbarBadge(_shell.get(), TaskbarCounter() ? badgeCount : 0, onlyMuted);
}

NotificationData MainWindow::popupData(const Bridge::Incoming &one, bool *complete) const {
	const auto &chat = one.chat;
	const auto info = _core->chat(chat);
	const auto named = info && !info->title.isEmpty();
	const auto title = named ? info->title : Ui::Whatagram::FallbackTitle(chat);
	const auto policy = CurrentNotificationPolicy();
	const auto content = BuildNotificationContent(policy, title, [&] {
		return notificationMessage(info, one);
	});
	*complete = (named || !policy.showName)
		&& (content.messageRead || !policy.showText);
	return {
		.chat = chat,
		.title = content.title,
		.text = content.text,
		.namelessTitle = content.namelessTitle,
		.namelessText = content.namelessText,
	};
}

std::optional<NotificationMessage> MainWindow::notificationMessage(
		const std::optional<Bridge::Chat> &info,
		const Bridge::Incoming &one) const {
	const auto rows = _core->messagesById(one.chat, { one.id });
	if (rows.empty()) {
		return std::nullopt;
	}
	const auto &m = rows.front();
	// Disappearing content stays out of the notification centre.
	const auto expiring = (m.expiresAt > 0);
	if (!one.emoji.isEmpty()) {
		auto result = NotificationMessage{ .text = Bridge::ReactionText(
			one.emoji,
			expiring ? Bridge::Kind::Unsupported : m.kind,
			expiring ? QString() : Ui::Whatagram::WhatsAppPlain(_core->withNames(m.text))) };
		if (info && info->kind == 1) {
			const auto name = _core->chatTitle(one.reactor);
			result.sender = name.isEmpty() ? Ui::Whatagram::FallbackTitle(one.reactor) : name;
		}
		return result;
	}
	auto result = NotificationMessage{
		.text = expiring ? u"New message"_q : _core->withNames(m.text),
		.kindLabel = expiring ? QString() : Bridge::KindLabel(m.kind),
	};
	if (info && info->kind == 1) {
		result.sender = m.senderName.isEmpty()
			? Ui::Whatagram::FallbackTitle(m.sender)
			: m.senderName;
	}
	return result;
}

void MainWindow::refreshIncompletePopups(const QString &chat) {
	for (auto i = _incompletePopups.begin(); i != _incompletePopups.end();) {
		if (!chat.isEmpty() && i->first != chat) {
			++i;
			continue;
		}
		auto complete = true;
		_notifications->refresh(popupData(i->second, &complete));
		i = complete ? _incompletePopups.erase(i) : std::next(i);
	}
}

bool MainWindow::isNotificationReady(const Bridge::Incoming &one) const {
	const auto needName = NotifyShowName();
	const auto needPreview = NotificationPreview();
	if (!needName && !needPreview) {
		return true;
	}
	const auto info = _core->chat(one.chat);
	if (needName && (!info || info->title.isEmpty())) {
		return false;
	}
	const auto rows = _core->messagesById(one.chat, { one.id });
	if (rows.empty()) {
		return false;
	}
	if (!one.emoji.isEmpty()) {
		return true;
	}
	const auto &m = rows.front();
	if (needPreview && m.kind == Bridge::Kind::Text && m.text.isEmpty()) {
		return false;
	}
	if (needName && info && info->kind == 1 && m.senderName.isEmpty() && !m.sender.isEmpty()) {
		return false;
	}
	return true;
}

void MainWindow::flushNotifications() {
	const auto now = crl::now();
	const auto keyOf = [](const Bridge::Incoming &one) {
		const auto message = one.chat + u':' + one.id;
		return one.emoji.isEmpty() ? message : (message + u':' + one.reactor + u':' + one.emoji);
	};
	auto combined = std::exchange(_deferredNotify, {});
	for (auto &one : std::exchange(_pendingNotify, {})) {
		const auto key = keyOf(one);
		const auto already = ranges::any_of(combined, [&](const DeferredNotify &d) {
			return keyOf(d.item) == key;
		});
		if (!already && !_dispatchedNotifyKeys.contains(key)) {
			combined.push_back({ std::move(one), now });
		}
	}
	const auto reading = isActiveWindow() && isVisible() && !_shell->isMinimized();
	if (NotificationsPaused()) {
		// The tray's "Disable notifications": no popups and no sound.
		return;
	}
	// Chats of a kind turned off in Settings or muted stay quiet.
	std::erase_if(combined, [&](const DeferredNotify &d) {
		const auto group = d.item.chat.endsWith(u"@g.us"_q);
		return (group ? !NotifyGroups() : !NotifyPrivateChats())
			|| (!d.item.emoji.isEmpty() && !NotifyReactions())
			|| _core->chatMuted(d.item.chat);
	});
	if (combined.empty()) {
		return;
	}
	constexpr auto kMaxNotifyDeferMs = int64_t(800);
	auto pending = std::vector<Bridge::Incoming>();
	for (auto &d : combined) {
		if (isNotificationReady(d.item) || (now - d.firstSeen >= kMaxNotifyDeferMs)) {
			const auto key = keyOf(d.item);
			if (_dispatchedNotifyKeys.insert(key).second) {
				_dispatchedNotifyOrder.push_back(key);
				if (_dispatchedNotifyOrder.size() > 2048) {
					_dispatchedNotifyKeys.erase(_dispatchedNotifyOrder.front());
					_dispatchedNotifyOrder.pop_front();
				}
			}
			pending.push_back(std::move(d.item));
		} else {
			_deferredNotify.push_back(std::move(d));
		}
	}
	if (!_deferredNotify.empty() && !_notifyRetry.isActive()) {
		_notifyRetry.start(120);
	}
	if (pending.empty()) {
		return;
	}
	// Split incoming events into active-chat vs background-chat:
	// - Desktop popups & taskbar flash apply only to non-focused / background events.
	// - Sound eligibility is decided centrally by Window::TriggerSoundEvent() per active sound pack
	//   (Telegram suppresses active-chat sound; WhatsApp plays in-chat sound when enabled).
	auto popupPending = std::vector<Bridge::Incoming>();
	auto activePending = std::vector<Bridge::Incoming>();
	for (const auto &one : pending) {
		if (reading && one.chat == _history->chat()) {
			// A reaction shows up right there: no sound for it.
			if (one.emoji.isEmpty()) {
				activePending.push_back(one);
			}
		} else {
			popupPending.push_back(one);
		}
	}
	if (!popupPending.empty() && FlashTaskbar() && !isActiveWindow()) {
		QApplication::alert(this);
	}
	const auto dispatchSoundFor = [&](const std::vector<Bridge::Incoming> &list, bool activeChat) {
		if (list.empty()) {
			return;
		}
		// A backlog arriving at once sounds once, not once per chat.
		if (_settling) {
			if (_settleSoundPlayed) {
				return;
			}
			_settleSoundPlayed = true;
		}
		auto mention = false;
		auto video = false;
		auto audio = false;
		auto isGroup = false;
		QString chosenId;
		QString chosenChat;
		for (const auto &one : list) {
			const auto chatGroup = one.chat.endsWith(u"@g.us"_q);
			if (one.emoji.isEmpty() && _core->mentionsMe(one.chat, one.id)) {
				mention = true;
				isGroup = chatGroup;
				chosenChat = one.chat;
				chosenId = one.id;
			} else if (!chatGroup || GroupSounds()) {
				const auto rows = one.emoji.isEmpty()
					? _core->messagesById(one.chat, { one.id })
					: std::vector<Bridge::Message>();
				if (!rows.empty()) {
					const auto &m = rows.front();
					if (m.kind == Bridge::Kind::Video) {
						video = true;
					} else if (m.kind == Bridge::Kind::Voice
						|| m.kind == Bridge::Kind::Audio
						|| (m.media && Ui::Whatagram::IsAudioMedia(*m.media))) {
						audio = true;
					}
				}
				if (chosenId.isEmpty()) {
					isGroup = chatGroup;
					chosenChat = one.chat;
					chosenId = keyOf(one).mid(one.chat.size() + 1);
				}
			}
		}
		if (chosenId.isEmpty()) {
			return;
		}
		const auto msgKind = mention
			? Window::MessageAudioKind::Mention
			: video
			? Window::MessageAudioKind::Video
			: audio
			? Window::MessageAudioKind::AudioOrVoice
			: Window::MessageAudioKind::Plain;
		Window::TriggerSoundEvent({
			.event = activeChat
				? Window::SoundEvent::MsgIncomingCurrent
				: Window::SoundEvent::MsgIncomingBackground,
			.messageKind = msgKind,
			.isGroup = isGroup,
			.activeConversation = activeChat,
			.appFocused = reading,
			.chatMuted = false,
			.historySync = false,
			.eventKey = u"msg:"_q + chosenChat + u':' + chosenId,
		});
	};
	if (!popupPending.empty()) {
		dispatchSoundFor(popupPending, false);
	} else if (!activePending.empty()) {
		dispatchSoundFor(activePending, true);
	}
	if (popupPending.empty() || !DesktopNotifications()) {
		return;
	}
	if (!_nativeNotifications || !_tray) {
		// Telegram-style popups: one per chat, its newest message.
		auto order = QStringList();
		auto counts = std::map<QString, int>();
		auto newest = std::map<QString, Bridge::Incoming>();
		for (const auto &one : popupPending) {
			if (!counts.contains(one.chat)) {
				order.push_back(one.chat);
			}
			++counts[one.chat];
			newest[one.chat] = one;
		}
		for (const auto &chat : order) {
			auto complete = true;
			_notifications->show(popupData(newest[chat], &complete));
			if (complete) {
				_incompletePopups.erase(chat);
			} else {
				// Shown after the 800 ms wait without its name or preview:
				// filled in when they arrive (refreshIncompletePopups).
				_incompletePopups[chat] = newest[chat];
			}
		}
		return;
	}
	auto chats = QStringList();
	for (const auto &one : popupPending) {
		if (!chats.contains(one.chat)) {
			chats.push_back(one.chat);
		}
	}
	const auto &last = popupPending.back();
	const auto info = _core->chat(last.chat);
	const auto title = (info && !info->title.isEmpty())
		? info->title
		: Ui::Whatagram::FallbackTitle(last.chat);
	// The newest message, without counts (as Telegram).
	const auto content = BuildNotificationContent(
		CurrentNotificationPolicy(),
		title,
		[&] { return notificationMessage(info, last); });
	const auto chat = last.chat;
	_tray->notify(content.title, content.text, [=] {
		showAndActivate();
		openChat(chat);
	});
}

void MainWindow::setArchiveMode(bool archive) {
	setFolder(archive ? Dialogs::Folder::Archive : Dialogs::Folder::None);
}

void MainWindow::openLockedChats() {
	if (_dialogs->folder() == Dialogs::Folder::Locked) {
		return;
	}
	VerifyUser(this, u"Open your locked chats in Whatagram"_q, crl::guard(this, [=](VerifyResult result) {
		switch (result) {
		case VerifyResult::Verified:
			_core->setLockedVisible(true);
			showListColumn();
			setFolder(Dialogs::Folder::Locked);
			break;
		case VerifyResult::Canceled:
			break;
		case VerifyResult::NotAvailable:
			Ui::CreateChild<ConfirmBox>(
				this,
				u"Locked chats"_q,
				u"Locked chats open with Windows Hello (PIN, fingerprint or face). Set up a PIN in Windows Settings › Accounts › Sign-in options, then try again."_q,
				u"Open Settings"_q,
				[] { QDesktopServices::openUrl(QUrl(u"ms-settings:signinoptions"_q)); });
			break;
		case VerifyResult::Failed:
			_feedback.notify(
				u"Could not check it's you. Try again."_q,
				FeedbackCategory::Action,
				FeedbackSeverity::RoutineInfo);
			break;
		}
	}));
}

void MainWindow::closeHiddenLockedChat() {
	const auto chat = _history->chat();
	if (!chat.isEmpty() && !_core->lockedVisible() && _core->chatLocked(chat)) {
		closeConversation();
	}
}

void MainWindow::hideEvent(QHideEvent *e) {
	// Hidden to the tray: locked chats lock again.
	if (_dialogs->folder() == Dialogs::Folder::Locked) {
		setFolder(Dialogs::Folder::None);
	}
	RpWidget::hideEvent(e);
}

void MainWindow::setFolder(Dialogs::Folder folder) {
	if (_dialogs->folder() == folder) {
		return;
	}
	const auto archive = (folder != Dialogs::Folder::None);
	if (folder != Dialogs::Folder::Locked && _core->lockedVisible()) {
		_core->setLockedVisible(false);
		closeHiddenLockedChat();
	}
	const auto sidebar = QRect(0, 0, dialogsWidth(), height() - feedbackStatusHeight());
	const auto covered = oneColumn() && (!_history->isHidden() || (_overview && !_overview->isHidden()));
	const auto animate = _mainShown && isVisible() && !covered && !anim::Disabled();
	// Opened from the main menu, the panel is still closing over the list:
	// keep it out of both snapshots and above the slide, or it is baked in
	// and slides away with the list.
	const auto menu = (_sideMenu && _sideMenu->isVisible()) ? _sideMenu.data() : nullptr;
	const auto grab = [&] {
		if (menu) {
			menu->hide();
		}
		auto result = Ui::GrabWidget(this, sidebar, st::dialogsBg->c);
		if (menu) {
			menu->show();
		}
		return result;
	};
	auto from = animate ? grab() : QPixmap();
	delete _archiveSlide.data();
	clearSearch();
	_search->setVisible(!archive && _mainShown);
	_menuButton->setVisible(!archive && _mainShown);
	_dialogs->setFolder(folder);
	_dialogsScroll->scrollToY(0);
	_back->setVisible(archive && _mainShown);
	updateGeometries();
	update(0, 0, dialogsWidth(), st::dialogsHeaderHeight);
	updateArchiveButton();
	if (!from.isNull() && sidebar.size() == QSize(dialogsWidth(), height() - feedbackStatusHeight())) {
		auto to = grab();
		_archiveSlide = Ui::CreateChild<ArchiveSlide>(this, sidebar, std::move(from), std::move(to), archive);
		if (menu) {
			menu->raise();
		}
	}
}

void MainWindow::showTrayMenu(QPoint position) {
	_trayMenu = base::make_unique_q<Ui::PopupMenu>(nullptr, st::popupMenuWithIcons);
	_trayMenu->addAction(u"Open Whatagram"_q, [=] {
		showAndActivate();
	}, &st::menuIconShowWindow);

	const auto paused = NotificationsPaused();
	if (paused) {
		const auto until = NotificationsPausedUntil();
		const auto label = (until > 0)
			? u"Resume notifications (until %1)"_q.arg(
				QLocale().toString(QDateTime::fromSecsSinceEpoch(until), QLocale::ShortFormat))
			: u"Resume notifications"_q;
		_trayMenu->addAction(label, [=] {
			SetNotificationsPaused(false);
		}, &st::menuIconUnmute);
	} else {
		auto pauseMenu = std::make_unique<Ui::PopupMenu>(_trayMenu.get(), st::popupMenuWithIcons);
		const auto now = [=] { return QDateTime::currentSecsSinceEpoch(); };
		pauseMenu->addAction(u"For 30 minutes"_q, [=] {
			SetNotificationsPausedUntil(now() + 30 * 60);
		});
		pauseMenu->addAction(u"For 1 hour"_q, [=] {
			SetNotificationsPausedUntil(now() + 3600);
		});
		pauseMenu->addAction(u"For 8 hours"_q, [=] {
			SetNotificationsPausedUntil(now() + 8 * 3600);
		});
		pauseMenu->addAction(u"Until manually resumed"_q, [=] {
			SetNotificationsPausedUntil(0);
		});
		_trayMenu->addAction(u"Pause notifications"_q, std::move(pauseMenu), &st::menuIconMute);
	}

	_trayMenu->addAction(u"Settings"_q, [=] {
		showAndActivate();
		showSettings();
	}, &st::menuIconSettings);
	_trayMenu->addSeparator();
	_trayMenu->addAction(u"Quit Whatagram"_q, [=] { quit(); }, &st::menuIconQuit);
	_trayMenu->popup(position);
}

void MainWindow::startCall(const QString &chat, bool video) {
	if (_callPanel && !_callPanel->isHidden()) {
		if (_callPanel->isMinimized()) {
			_callPanel->showNormal();
		}
		_callPanel->activateWindow();
		return;
	}
	if (chat.endsWith(u"@g.us"_q)) {
		// As WhatsApp: ringing a whole group is confirmed first.
		const auto info = _core->chat(chat);
		const auto title = info ? info->title : u"this group"_q;
		Ui::CreateChild<ConfirmBox>(
			this,
			video ? u"Start group video call?"_q : u"Start group call?"_q,
			u"Everyone in %1 will be called."_q.arg(title),
			u"Call"_q,
			[=] { _core->startCall(chat, video); },
			false);
		return;
	}
	_core->startCall(chat, video);
}

void MainWindow::showChatMenu(const Bridge::Chat &chat, QPoint globalPosition, bool inChat) {
	_chatMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto id = chat.id;
	if (chat.kind == 0 && StatusInChatMenu() && HasStatuses(_core, id)) {
		_chatMenu->addAction(u"View status"_q, [=] {
			Ui::CreateChild<StatusViewer>(this, _core, id, StatusViewer::Range::OneContact);
		}, &st::menuIconStatus);
	}
	if (!inChat && !narrowDialogs()) {
		_chatMenu->addAction(u"Select"_q, [=] {
			_dialogs->toggleSelected(id);
		}, &st::menuIconSelect);
	}
	const auto folder = _dialogs->folder();
	const auto archived = (folder == Dialogs::Folder::Locked)
		? chat.archived
		: (folder == Dialogs::Folder::Archive);
	const auto regular = (chat.kind == 0 || chat.kind == 1);
	if (inChat) {
		// The open chat's own: what it is, finding and picking messages.
		_chatMenu->addAction((chat.kind == 1)
			? u"Group info"_q
			: id.endsWith(u"@newsletter"_q)
			? u"Channel info"_q
			: u"Contact info"_q, [=] {
			if (_infoColumnWanted && _infoColumn && _infoColumn->chat() == id) {
				return; // already beside the chat
			} else if (wideForInfo()) {
				toggleInfoColumn(id);
			} else {
				showInfo(id);
			}
		}, &st::menuIconInfo);
		_chatMenu->addAction(u"Search"_q, [=] {
			_history->showSearch();
		}, &st::menuIconSearch);
		_chatMenu->addAction(u"Jump to date"_q, [=] {
			_history->showJumpToDate();
		}, &st::menuIconCalendar);
		_chatMenu->addAction(u"Select messages"_q, [=] {
			_history->startSelecting();
		}, &st::menuIconSelect);
		if (regular) {
			auto timerMenu = std::make_unique<Ui::PopupMenu>(_chatMenu.get(), st::popupMenuWithIcons);
			for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
				timerMenu->addAction(
					Ui::Whatagram::TtlText(secs),
					[=] { _core->setEphemeral(id, secs); },
					(secs == chat.ephemeral) ? &st::menuIconChecked : nullptr);
			}
			_chatMenu->addAction(u"Disappearing messages"_q, std::move(timerMenu), &st::menuIconTimer);
		}
		_chatMenu->addSeparator();
	}
	if (!archived) {
		if (chat.localPinned) {
			_chatMenu->addAction(u"Unpin"_q, [=] {
				_core->setLocalPinned(id, false);
			}, &st::menuIconUnpin);
		} else {
			_chatMenu->addAction(chat.pinned ? u"Unpin"_q : u"Pin"_q, [=, pinned = chat.pinned] {
				if (!pinned) {
					const auto chats = _core->chats(false, 0, 100000);
					const auto count = ranges::count_if(chats, &Bridge::Chat::pinned);
					if (count >= kMaxPinned) {
						// WhatsApp's limit: pin it here instead.
						_core->setLocalPinned(id, true);
						_feedback.notify(
							u"WhatsApp allows 3 pinned chats, so this one is pinned on this computer only."_q,
							FeedbackCategory::Action,
							FeedbackSeverity::RoutineInfo);
						return;
					}
				}
				_core->setPinned(id, !pinned);
			}, chat.pinned ? &st::menuIconUnpin : &st::menuIconPin);
			// No separate "Pin on this computer only": past WhatsApp's
			// limit "Pin" already pins the chat here.
		}
	}
	_chatMenu->addAction(base::make_unique_q<ChatNotificationsAction>(
		_chatMenu,
		u"Notifications…"_q,
		[=] { ShowChatNotifications(this, _core, id); },
		chat.muted ? &st::menuIconUnmute : &st::menuIconMute));
	if (chat.unread > 0 || chat.markedUnread) {
		const auto onlyMarked = (chat.unread == 0);
		_chatMenu->addAction(u"Mark as read"_q, [=] {
			if (onlyMarked) {
				_core->markUnread(id, false);
			} else {
				_core->markRead(id);
			}
		}, &st::menuIconMarkRead);
	} else {
		_chatMenu->addAction(u"Mark as unread"_q, [=] {
			_core->markUnread(id, true);
		}, &st::menuIconMarkUnread);
	}
	_chatMenu->addAction(archived ? u"Unarchive"_q : u"Archive"_q, [=] {
		_core->setArchived(id, !archived);
	}, archived ? &st::menuIconUnarchive : &st::menuIconArchive);
	if (regular) {
		// WhatsApp's Favorites list, the same as on the phone.
		const auto favorite = _core->favoriteChats().contains(id);
		_chatMenu->addAction(favorite ? u"Remove from favorites"_q : u"Add to favorites"_q, [=] {
			_core->setFavoriteChat(id, !favorite);
		}, favorite ? &st::menuIconUnfave : &st::menuIconFave);
	}
	{
		// WhatsApp labels (FOLD-01), as a submenu: checked ones are on this
		// chat. The predefined lists (Unread, Groups, Favorites) are
		// categories, not labels a chat can be put in.
		auto labelMenu = std::make_unique<Ui::PopupMenu>(_chatMenu.get(), st::popupMenuWithIcons);
		auto any = false;
		for (const auto &label : _core->labels()) {
			if (!label.custom() || label.name.isEmpty()) {
				continue;
			}
			any = true;
			const auto labelId = label.id;
			const auto on = _core->labelChats(labelId).contains(id);
			labelMenu->addAction(
				label.name,
				[=] { _core->setChatLabel(id, labelId, !on); },
				on ? &st::menuIconChecked : nullptr);
		}
		if (any) {
			_chatMenu->addAction(u"Label"_q, std::move(labelMenu), &st::menuIconTagFilter);
		}
	}
	const auto title = chat.title.isEmpty() ? Ui::Whatagram::FallbackTitle(id) : chat.title;
	// Rarely used actions live in "More", so the menu stays short.
	auto moreMenu = std::make_unique<Ui::PopupMenu>(_chatMenu.get(), st::popupMenuWithIcons);
	const auto more = moreMenu.get();
	if (chat.kind == 0 || chat.kind == 1) {
		// Chat lock (synced with the phone): the chat moves into the
		// locked folder, which opens with Windows Hello.
		const auto locked = (folder == Dialogs::Folder::Locked);
		more->addAction(locked ? u"Unlock chat"_q : u"Lock chat"_q, [=] {
			_core->setLocked(id, !locked);
			if (!locked) {
				if (_history->chat() == id) {
					closeConversation();
				}
				_feedback.notify(
					u"Chat locked. Open it from Locked chats in the main menu."_q,
					FeedbackCategory::Action,
					FeedbackSeverity::RoutineInfo);
			}
		}, &st::menuIconLock);
	}
	if (inChat && (chat.kind == 0 || chat.kind == 1)) {
		more->addAction(u"Load older messages from phone"_q, [=] {
			if (_history->chat() == id) {
				_history->requestOlderFromPhone();
			}
		}, &st::menuIconSync);
	}
	if (chat.kind == 1) {
		// GRP-02: link the group to a community, or unlink it.
		const auto linked = _core->communityOf(id);
		if (!linked.first.isEmpty()) {
			const auto community = linked.first;
			more->addAction(u"Remove from community"_q, [=] {
				_core->linkCommunityGroup(community, id, false);
			}, &st::communityMenuIcon);
		} else {
			auto seen = QStringList();
			auto submenu = std::make_unique<Ui::PopupMenu>(_chatMenu.get(), st::popupMenuWithIcons);
			for (const auto &row : _core->communityGroups()) {
				if (seen.contains(row.community)) {
					continue;
				}
				seen.push_back(row.community);
				const auto community = row.community;
				submenu->addAction(
					row.communityName.isEmpty() ? u"Community"_q : row.communityName,
					[=] { _core->linkCommunityGroup(community, id, true); });
			}
			if (!seen.isEmpty()) {
				_chatMenu->addAction(u"Add to community"_q, std::move(submenu), &st::communityMenuIcon);
			}
		}
	}
	if (id.endsWith(u"@newsletter"_q)) {
		// CH-02: what our role in the channel allows.
		const auto role = _core->channelRole(id);
		if (role >= 1) {
			_chatMenu->addAction(u"Edit channel"_q, [=] {
				Ui::CreateChild<ChannelBox>(
					this,
					u"Edit channel"_q,
					title,
					_core->channelAbout(id),
					u"Save"_q,
					[=](QString name, QString description) {
						_core->channelOp(id, Bridge::Core::ChannelOp::Edit, name, description);
					});
			}, &st::menuIconEdit);
		}
	}
	if (chat.kind == 0 || chat.kind == 1) {
		const auto group = (chat.kind == 1);
		more->addAction(u"Report"_q, [=] {
			confirmReportChat(id, title, group);
		}, &st::menuIconReport);
	}
	more->addAction(u"Export chat"_q, [=] { exportChat(id, title); }, &st::menuIconExport);
	more->addAction(u"Clear history"_q, [=] { confirmClearChat(id, title); }, &st::menuIconClear);
	_chatMenu->addAction(u"More"_q, std::move(moreMenu), &st::menuIconMore);
	_chatMenu->addSeparator();
	if (id.endsWith(u"@newsletter"_q)) {
		const auto role = _core->channelRole(id);
		if (role == 2) {
			Ui::Menu::CreateAddActionCallback(_chatMenu)({
				.text = u"Delete channel"_q,
				.handler = [=] {
					Ui::CreateChild<ConfirmBox>(
						this,
						u"Delete channel"_q,
						u"Delete %1 for everyone? Its followers lose it and its updates. This can't be undone."_q.arg(title),
						u"Delete"_q,
						[=] { _core->channelOp(id, Bridge::Core::ChannelOp::Delete); },
						true);
				},
				.icon = &st::menuIconDeleteAttention,
				.isAttention = true,
			});
		} else {
			_chatMenu->addAction(u"Unfollow channel"_q, [=] {
				Ui::CreateChild<ConfirmBox>(
					this,
					u"Unfollow channel"_q,
					u"Unfollow %1? You will stop getting its updates."_q.arg(title),
					u"Unfollow"_q,
					[=] { _core->channelOp(id, Bridge::Core::ChannelOp::Unfollow); },
					true);
			}, &st::menuIconLeave);
		}
	}
	Ui::Menu::CreateAddActionCallback(_chatMenu)({
		.text = u"Delete chat"_q,
		.handler = [=] { confirmDeleteChat(id, title); },
		.icon = &st::menuIconDeleteAttention,
		.isAttention = true,
	});
	_chatMenu->popup(globalPosition);
}

void MainWindow::confirmClearChat(const QString &chat, const QString &title) {
	Ui::CreateChild<ConfirmBox>(
		this,
		u"Clear history"_q,
		u"Delete all messages in the chat with %1? Starred messages are kept. This also clears it on your phone."_q.arg(title),
		u"Clear history"_q,
		[=] { _core->clearChat(chat); });
}

void MainWindow::confirmReportChat(const QString &id, const QString &title, bool group) {
	// WhatsApp's report: the last messages go to WhatsApp; leaving (or
	// blocking) and deleting the chat is offered and on by default.
	Ui::CreateChild<ConfirmBox>(
		this,
		group ? u"Report this group?"_q : u"Report %1?"_q.arg(title),
		group
			? u"The last 5 messages in this group will be sent to WhatsApp. No one in the group will be notified."_q
			: u"The last 5 messages from this contact will be sent to WhatsApp. They won't be notified."_q,
		group ? u"Exit group and delete chat"_q : u"Block contact and delete chat"_q,
		true,
		u"Report"_q,
		[=](bool andLeave) {
			_core->report(id);
			if (!andLeave) {
				return;
			}
			if (group) {
				_core->leaveGroup(id);
			} else {
				_core->setBlocked(id, true);
			}
			_core->deleteChat(id);
			if (_history->chat() == id) {
				closeConversation(true);
			}
		});
}

void MainWindow::debugReportBox(const QString &chat) {
	const auto info = _core->chat(chat);
	confirmReportChat(chat, info ? info->title : chat, info && info->kind == 1);
}

void MainWindow::confirmDeleteChat(const QString &chat, const QString &title) {
	Ui::CreateChild<ConfirmBox>(
		this,
		u"Delete chat"_q,
		u"Delete the chat with %1 and all its messages? This also deletes it on your phone."_q.arg(title),
		u"Delete chat"_q,
		[=] {
			_core->deleteChat(chat);
			if (_history->chat() == chat) {
				closeConversation(true);
			}
		});
}

void MainWindow::exportChat(const QString &chat, const QString &title) {
	const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
	auto name = u"WhatsApp Chat with "_q + title;
	name.replace(QRegularExpression(u"[\\\\/:*?\"<>|]"_q), u"_"_q);
	const auto path = QFileDialog::getSaveFileName(this, u"Export chat"_q, folder + u'/' + name + u".txt"_q, u"Text (*.txt)"_q);
	if (!path.isEmpty()) {
		exportChatTo(chat, path);
	}
}

// WhatsApp's "Export chat" text: "dd/MM/yyyy, HH:mm - Name: text", media as
// "<Media omitted>", oldest first.
void MainWindow::exportChatTo(const QString &chat, const QString &path) {
	const auto rows = _core->messagesBefore(chat, std::nullopt, 1000000);
	auto out = QString();
	auto exported = 0;
	for (const auto &m : rows) {
		if (m.kind == Bridge::Kind::Revoked || m.kind == Bridge::Kind::ViewOnce || m.expiresAt > 0) {
			continue;
		}
		const auto when = QDateTime::fromSecsSinceEpoch(m.ts).toString(u"dd/MM/yyyy, HH:mm"_q) + u" - "_q;
		if (m.kind == Bridge::Kind::Notice) {
			out += when + _core->plainText(m) + u'\n'; // nobody wrote it
			++exported;
			continue;
		}
		const auto who = m.fromMe
			? (_core->chatTitle(m.sender).isEmpty() ? u"You"_q : _core->chatTitle(m.sender))
			: !m.senderName.isEmpty()
			? m.senderName
			: !_core->chatTitle(m.sender).isEmpty()
			? _core->chatTitle(m.sender)
			: Ui::Whatagram::FallbackTitle(m.sender);
		auto text = _core->plainText(m);
		if (m.media) {
			text = m.text.isEmpty() ? u"<Media omitted>"_q : (u"<Media omitted> "_q + text);
		} else if (m.poll) {
			text = u"POLL:\n"_q + text;
			for (auto i = 0; i != int(m.poll->options.size()); ++i) {
				const auto votes = (i < int(m.poll->counts.size())) ? m.poll->counts[i] : 0;
				text += u"\nOPTION: %1 (%2)"_q.arg(
					m.poll->options[i],
					(votes == 1) ? u"1 vote"_q : u"%1 votes"_q.arg(votes));
			}
		}
		out += when + who + u": "_q + text + u'\n';
		++exported;
	}
	auto file = QFile(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(out.toUtf8()) < 0) {
		_feedback.notify(u"Could not save the file."_q, FeedbackCategory::Storage, FeedbackSeverity::Warning);
		return;
	}
	_feedback.notify(u"Exported %1 messages."_q.arg(exported), FeedbackCategory::Storage, FeedbackSeverity::RoutineInfo);
}

void MainWindow::showStatus() {
	if (StatusTabShown() && _filterTabs->isVisibleTo(this)) {
		showListColumn();
		if (_statusLayer) {
			_statusLayer->dismiss();
		}
		clearSearch();
		_filterTabs->setActive(Dialogs::Filter::Status);
		_statusList->setFocus(Qt::ShortcutFocusReason);
	} else if (_statusLayer && !_statusLayer->testAttribute(Qt::WA_TransparentForMouseEvents)) {
		_statusLayer->focusList();
	} else {
		_statusLayer = Ui::CreateChild<StatusLayer>(this, _core);
	}
}

void MainWindow::showMainMenu() {
	if (_sideMenu && _sideMenu->isVisible() && !_sideMenu->testAttribute(Qt::WA_TransparentForMouseEvents)) {
		return; // already open (a closing one lets a new one start)
	}
	// tdesktop's side panel (not a dropdown).
	// Our profile is the cover on top. Each entry but Settings can be
	// turned off (Settings > Chat list and menu).
	// The entries and their order come from MainMenuItems(), which
	// Settings and the first-run wizard list too.
	const auto callback = [=](const QString &id) -> Fn<void()> {
		if (id == u"add_account"_q) return [=] { addAccount(); };
		if (id == u"archived"_q) return [=] { setArchiveMode(true); };
		if (id == u"locked"_q) return [=] { openLockedChats(); };
		if (id == u"new_chat"_q) return [=] { showNewChat(); };
		if (id == u"new_group"_q) return [=] { showNewGroup(); };
		if (id == u"new_channel"_q) return [=] { showNewChannel(); };
		if (id == u"join"_q) return [=] { showJoinGroup(QString()); };
		if (id == u"status"_q) return [=] { showStatus(); };
		if (id == u"communities"_q) return [=] { showCommunities(); };
		if (id == u"settings"_q) return [=] { showSettings(); };
		if (id == u"shortcuts"_q) return [=] { showShortcuts(); };
		if (id == u"calls"_q) return [=] { showCalls(); };
		if (id == u"starred"_q) return [=] {
			const auto box = Ui::CreateChild<StarredBox>(this, _core);
			box->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
				openChatAt(target.first, target.second);
			}, box->lifetime());
			box->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
				forwardMessage(target.first, target.second);
			}, box->lifetime());
		};
		return nullptr;
	};
	auto actions = std::vector<MainMenu::Action>();
	for (const auto &item : MainMenuItems()) {
		if (!item.key.isEmpty() && !MainMenuItemShown(item.key)) {
			continue;
		}
		const auto push = [&](QString text, Fn<void()> handler) {
			auto action = MainMenu::Action{ std::move(text), item.icon, std::move(handler) };
			action.status = (item.id == u"status"_q);
			action.key = item.key;
			action.id = item.id;
			action.group = item.group;
			actions.push_back(std::move(action));
		};
		switch (item.condition) {
		case MainMenuCondition::OtherAccounts:
			// Other accounts, then Add account, under our profile (as tdesktop).
			for (const auto &account : Core::Accounts()) {
				if (account.id == Core::ActiveAccount()) {
					continue;
				}
				const auto number = account.jid.section(u'@', 0, 0).section(u':', 0, 0);
				const auto label = !account.name.isEmpty()
					? account.name
					: !number.isEmpty()
					? (u"+"_q + number)
					: u"Account %1 (not logged in)"_q.arg(account.id);
				const auto unread = _core->backgroundUnread(account.id);
				const auto text = (unread > 0) ? u"%1 (%2)"_q.arg(label).arg(unread) : label;
				push(text, [=, id = account.id] { switchAccount(id); });
			}
			break;
		case MainMenuCondition::FreeAccountSlot:
			if (Core::FreeAccountSlot() > 0) {
				push(item.label, callback(item.id));
			}
			break;
		case MainMenuCondition::ArchiveInMenu:
			if (ArchiveDisplay() == ArchivePlace::MainMenu && _core->archiveSummary().count > 0) {
				push(item.label, callback(item.id));
			}
			break;
		case MainMenuCondition::LockedChats:
			if (const auto locked = _core->lockedSummary(); locked.count > 0) {
				push(locked.unread > 0 ? u"Locked chats (%1)"_q.arg(locked.unread) : item.label, callback(item.id));
			}
			break;
		case MainMenuCondition::None:
			push(item.label, callback(item.id));
			break;
		}
	}
	const auto menu = Ui::CreateChild<MainMenu>(this, _core, std::move(actions), [=] { showProfile(); });
	_sideMenu = menu;
	menu->setCustomize([](QString key) {
		SetMainMenuItemShown(key, false);
	}, [=] {
		showSettings();
		if (_debugSettings) {
			_debugSettings->openMainMenuSettings();
		}
	});
}

void MainWindow::showCategoryEditor() {
	showSettings();
	if (_debugSettings) {
		_debugSettings->openCategorySettings();
	}
}

void MainWindow::setupAccountBack() {
	// Adding an account: a way back to the others before it logs in.
	if (_accountBack || !_core->myJid().isEmpty()) {
		return;
	}
	auto back = std::optional<Core::AccountEntry>();
	for (const auto &account : Core::Accounts()) {
		if (account.id != Core::ActiveAccount() && !account.jid.isEmpty()) {
			back = account;
			break;
		}
	}
	if (!back) {
		return;
	}
	const auto number = back->jid.section(u'@', 0, 0).section(u':', 0, 0);
	const auto name = back->name.isEmpty() ? (u"+"_q + number) : back->name;
	_accountBack = Ui::CreateChild<Ui::LinkButton>(
		_intro.data(),
		u"‹ Back to %1"_q.arg(name),
		st::defaultLinkButton);
	_accountBack->setClickedCallback([=, id = back->id] { switchAccount(id); });
	_intro->sizeValue() | rpl::on_next([=](QSize) {
		_accountBack->moveToLeft(24, 20);
		_accountBack->raise();
	}, _accountBack->lifetime());
	_accountBack->show();
}

void MainWindow::offerRelinkAfterRemoteLogout() {
	if (std::exchange(_remoteLogoutAsked, true)) {
		return;
	}
	Ui::CreateChild<ConfirmBox>(
		this,
		u"Logged out"_q,
		u"This computer was logged out of WhatsApp, from your phone or because the link expired. To link this or another account again, Whatagram removes its copy of this account's chats and media here and restarts. Your chats stay on your phone."_q,
		u"Link again"_q,
		[=] {
			// The same cleanup as Log out: the next start wipes the
			// folder and its keys, then shows the QR code.
			Core::DiscardAccount(Core::ActiveAccount());
			_restartAfterQuit = true;
			quit();
		});
}

void MainWindow::switchAccount(int id, const QString &chat) {
	// One account per run: restart into the other. A new account that
	// never logged in is dropped when we leave it.
	if (_core->myJid().isEmpty()) {
		Core::DiscardAccount(Core::ActiveAccount());
	}
	Core::RememberActiveAccount(id);
	{
		auto settings = Core::SettingsFile();
		if (chat.isEmpty()) {
			settings.remove(u"accounts/open_chat"_q);
		} else {
			settings.setValue(u"accounts/open_chat"_q, chat);
		}
	}
	_restartAfterQuit = true;
	quit();
}

QString MainWindow::accountLabel(int id) const {
	for (const auto &account : Core::Accounts()) {
		if (account.id == id) {
			const auto number = account.jid.section(u'@', 0, 0).section(u':', 0, 0);
			return !account.name.isEmpty()
				? account.name
				: !number.isEmpty()
				? (u"+"_q + number)
				: u"Account %1"_q.arg(id);
		}
	}
	return u"Account %1"_q.arg(id);
}

void MainWindow::startBackgroundAccounts() {
	if (!NotifyAllAccounts()) {
		return;
	}
	const auto device = u"Whatagram (%1)"_q.arg(QSysInfo::machineHostName());
	_core->openBackgroundAccounts(Core::DataDir(), device, (qEnvironmentVariableIsSet("WHATAGRAM_OFFLINE") || qEnvironmentVariableIsSet("TELEZAP_OFFLINE")));
}

void MainWindow::notifyBackground(const Bridge::BackgroundIncoming &incoming) {
	if (!NotifyAllAccounts() || !DesktopNotifications()) {
		return;
	}
	const auto reaction = !incoming.emoji.isEmpty();
	if (reaction && !NotifyReactions()) {
		return;
	}
	const auto accounts = Core::Accounts();
	const auto account = ranges::find(accounts, incoming.account, &Core::AccountEntry::id);
	const auto me = (account != end(accounts)) ? account->name : QString();
	const auto data = reaction
		? _core->backgroundReaction(incoming, me)
		: _core->backgroundNotification(incoming.account, incoming.chat, incoming.id, me);
	if (!data) {
		return;
	}
	const auto group = incoming.chat.endsWith(u"@g.us"_q);
	if ((group && !NotifyGroups()) || (!group && !NotifyPrivateChats())) {
		return;
	}
	Window::TriggerSoundEvent({
		.event = Window::SoundEvent::MsgIncomingBackground,
		.messageKind = Window::MessageAudioKind::Plain,
		.isGroup = group,
		.activeConversation = false,
		.appFocused = isActiveWindow(),
		.chatMuted = false,
		.historySync = false,
		.eventKey = u"msg:%1:"_q.arg(incoming.account) + incoming.chat + u':' + incoming.id
			+ (reaction ? (u':' + incoming.reactor + u':' + incoming.emoji) : QString()),
	});
	// Which account it came to, as Telegram does with several.
	const auto suffix = u" → "_q + accountLabel(incoming.account);
	const auto content = BuildNotificationContent(
		CurrentNotificationPolicy(),
		data->title + suffix,
		[&] {
			return std::make_optional(NotificationMessage{
				.text = reaction
					? Bridge::ReactionText(
						incoming.emoji,
						Bridge::Kind(data->reactionKind),
						Ui::Whatagram::WhatsAppPlain(data->preview))
					: data->preview,
				.sender = data->sender,
			});
		},
		HiddenNotificationTitle() + suffix);
	const auto &title = content.title;
	const auto &text = content.text;
	const auto key = kBackgroundChatPrefix.arg(incoming.account) + incoming.chat;
	if (!_nativeNotifications || !_tray) {
		_notifications->show({
			.chat = key,
			.title = title,
			.text = text,
			.namelessTitle = content.namelessTitle,
			.namelessText = content.namelessText,
		});
	} else {
		const auto account = incoming.account;
		const auto chat = incoming.chat;
		_tray->notify(title, text, [=] { switchAccount(account, chat); });
	}
}

void MainWindow::showNewChannel() {
	Ui::CreateChild<ChannelBox>(
		this,
		u"New channel"_q,
		QString(),
		QString(),
		u"Create"_q,
		[=](QString name, QString description) {
			_core->channelOp(QString(), Bridge::Core::ChannelOp::Create, name, description);
		});
}

void MainWindow::addAccount() {
	const auto slot = Core::FreeAccountSlot();
	if (!slot) {
		_feedback.reportError(u"You can add up to %1 accounts."_q.arg(Core::kMaxAccounts));
		return;
	}
	Ui::CreateChild<ConfirmBox>(
		this,
		u"Add account"_q,
		u"Whatagram will restart and show a QR code. Scan it with the phone of the account you want to add. You can switch between accounts from the main menu."_q,
		u"Continue"_q,
		[=] { switchAccount(slot); },
		false);
}

void MainWindow::setupCommunities() {
	_communityJoins = std::make_shared<CommunityJoins>(_core);
	_communitiesList = _communitiesScroll->setOwnedWidget(
		object_ptr<CommunitiesList>(_communitiesScroll.data(), _core, _communityJoins));
	_communitiesList->show();
	_communitiesScroll->hide();
	_communitiesList->opens() | rpl::on_next([=](QString group) {
		// The folder stays open beside the chat (Telegram's forum).
		openChat(group);
	}, lifetime());
	_communitiesList->createRequests() | rpl::on_next([=] {
		requestNewCommunity();
	}, lifetime());
	_communitiesList->closeRequests() | rpl::on_next([=] {
		setFolder(Dialogs::Folder::None);
	}, lifetime());
	_communitiesList->overviewRequests() | rpl::on_next([=](QString community) {
		if (community.isEmpty()) {
			hideCommunityOverview();
		} else {
			showCommunityOverview(community);
		}
	}, lifetime());
	_communitiesList->previewRequests() | rpl::on_next([=](std::pair<QString, QString> group) {
		showCommunityGroupPreview(group.first, group.second);
	}, lifetime());
	_communitiesList->scrollRequests() | rpl::on_next([=](std::pair<int, int> range) {
		_communitiesScroll->scrollToY(range.first, range.second);
	}, lifetime());
	_communitiesList->headerChanges() | rpl::on_next([=] {
		update(0, 0, dialogsWidth(), st::dialogsHeaderHeight);
	}, lifetime());
}

void MainWindow::showCommunityGroupPreview(const QString &community, const QString &group) {
	// The same preview for the folder and the overview: only its button
	// joins, through the shared join state.
	const auto all = Communities::Load(_core);
	const auto found = Communities::Find(all, community);
	if (!found) {
		return;
	}
	for (const auto &g : found->groups) {
		if (g.id == group) {
			const auto joins = _communityJoins;
			Ui::CreateChild<CommunityGroupPreview>(
				this,
				_core,
				community,
				found->name,
				group,
				g.title,
				int(std::max(g.members, int64_t(0))),
				[=] { joins->join(community, group); });
			return;
		}
	}
}

void MainWindow::debugCommunitySwitcher() {
	_history->debugCommunitySwitcher();
}

void MainWindow::debugCommunityPreview(const QString &group) {
	if (_overview) {
		_overview->debugPreview(group);
	}
}

void MainWindow::showCommunityOverview(const QString &community) {
	if (_communitiesList
		&& _dialogs->folder() == Dialogs::Folder::Communities
		&& _communitiesList->shownCommunity() != community) {
		// ZF15: the folder drills into it as well (it shows us back here).
		_communitiesList->showCommunity(community);
		if (_communitiesList->shownCommunity() == community) {
			return;
		}
	}
	if (!_overview) {
		// Owned by the window: it goes with the account's window.
		_overview = Ui::CreateChild<CommunityOverview>(this, _core, _communityJoins);
		_overview->previewRequests() | rpl::on_next([=](QString group) {
			showCommunityGroupPreview(_overview->community(), group);
		}, _overview->lifetime());
		_overview->opens() | rpl::on_next([=](QString group) {
			openChat(group);
		}, _overview->lifetime());
		_overview->groupRequests() | rpl::on_next([=](std::pair<QString, QString> c) {
			requestNewCommunityGroup(c.first, c.second);
		}, _overview->lifetime());
		_overview->closeRequests() | rpl::on_next([=] {
			hideCommunityOverview();
		}, _overview->lifetime());
	}
	if (_communitiesList) {
		_communitiesList->setActive(community);
	}
	_overview->showCommunity(community);
	_overview->show();
	_overview->raise();
	if (_resizeHandle) {
		_resizeHandle->raise();
	}
	updateGeometries();
}

void MainWindow::hideCommunityOverview() {
	if (_overview && !_overview->isHidden()) {
		_overview->hide();
		positionSeasonalOverlays();
		if (_communitiesList) {
			_communitiesList->setActive(_history->chat());
		}
	}
}

void MainWindow::requestNewCommunityGroup(const QString &community, const QString &name) {
	Ui::CreateChild<InputBox>(
		this,
		u"New group in %1"_q.arg(name),
		u"Group name"_q,
		QString(),
		u"Create"_q,
		[=](QString group) {
			if (!group.trimmed().isEmpty()) {
				_core->createCommunityGroup(community, group.trimmed());
			}
		});
}

void MainWindow::requestNewCommunity() {
	Ui::CreateChild<InputBox>(
		this,
		u"New community"_q,
		u"Community name"_q,
		QString(),
		u"Create"_q,
		[=](QString name) {
			if (!name.trimmed().isEmpty()) {
				_core->createCommunity(name.trimmed());
			}
		});
}

void MainWindow::showCommunities() {
	if (!narrowDialogs()) {
		// A folder of the chat list, like the archive: the list slides
		// over to the communities and back.
		_communitiesList->setActive(_history->chat());
		setFolder(Dialogs::Folder::Communities);
		_communitiesList->setFocus();
		return;
	}
	// The sidebar shows photos only: the communities open as a box.
	const auto box = Ui::CreateChild<CommunitiesBox>(this, _core);
	box->opens() | rpl::on_next([=](QString group) {
		openChat(group);
	}, box->lifetime());
	box->overviewRequests() | rpl::on_next([=](QString community) {
		showCommunityOverview(community);
	}, box->lifetime());
	box->groupRequests() | rpl::on_next([=](std::pair<QString, QString> community) {
		requestNewCommunityGroup(community.first, community.second);
	}, box->lifetime());
	box->createRequests() | rpl::on_next([=] {
		requestNewCommunity();
	}, box->lifetime());
}

ForwardBox *MainWindow::showNewChat() {
	const auto box = Ui::CreateChild<ForwardBox>(this, _core, ForwardBox::Mode::NewChat);
	box->chosen() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, box->lifetime());
	return box;
}

void MainWindow::refreshSelectionBar() {
	const auto chats = _dialogs->selected();
	if (chats.empty()) {
		if (_selectionBar && !_selectionBar->isHidden()) {
			// It also ends by itself, when the last chat leaves the list:
			// not in the middle of a message.
			const auto focused = Ui::InFocusChain(_selectionBar.data());
			_selectionBar->hide();
			if (focused && _search->isVisibleTo(this)) {
				_search->setFocus();
			}
		}
		return;
	}
	if (!_selectionBar) {
		_selectionBar.create(this);
		_selectionBar->hide();
		_selectionBar->actions() | rpl::on_next([=](Dialogs::SelectionBar::Action action) {
			selectionAction(action);
		}, _selectionBar->lifetime());
		_selectionBar->setFocusPolicy(Qt::StrongFocus);
		_selectionBar->events() | rpl::on_next([=](not_null<QEvent*> e) {
			if (e->type() == QEvent::KeyPress
				&& static_cast<QKeyEvent*>(e.get())->key() == Qt::Key_Escape) {
				_dialogs->clearSelection();
			}
		}, _selectionBar->lifetime());
	}
	const auto folder = _dialogs->folder();
	_selectionBar->setChats(chats, (folder == Dialogs::Folder::Locked)
		? std::nullopt
		: std::make_optional(folder == Dialogs::Folder::Archive));
	_selectionBar->setGeometry(0, 0, dialogsWidth(), st::dialogsHeaderHeight);
	if (_selectionBar->isHidden()) {
		_selectionBar->show();
		_selectionBar->raise();
		Ui::Whatagram::RaiseBoundOverlays(this);
		_selectionBar->setFocus();
	}
}

void MainWindow::selectionAction(Dialogs::SelectionBar::Action action) {
	using Action = Dialogs::SelectionBar::Action;
	const auto chats = _dialogs->selected();
	switch (action) {
	case Action::Cancel: break;
	case Action::Read: {
		const auto read = Dialogs::SelectionBar::AnyUnread(chats);
		for (const auto &chat : chats) {
			if (!read) {
				_core->markUnread(chat.id, true);
			} else if (chat.unread > 0) {
				_core->markRead(chat.id);
			} else if (chat.markedUnread) {
				_core->markUnread(chat.id, false);
			}
		}
	} break;
	case Action::Mute: {
		const auto mute = Dialogs::SelectionBar::AnyUnmuted(chats);
		for (const auto &chat : chats) {
			if (mute) {
				if (!chat.muted) {
					_core->setMuted(chat.id, -1);
				}
				continue;
			}
			// Either of them keeps it silent.
			if (chat.syncedMutedUntil != 0) {
				_core->setMuted(chat.id, 0);
			}
			if (chat.localMutedUntil != 0) {
				_core->setLocalMuted(chat.id, 0);
			}
		}
	} break;
	case Action::Archive: {
		const auto archive = (_dialogs->folder() != Dialogs::Folder::Archive);
		for (const auto &chat : chats) {
			_core->setArchived(chat.id, archive);
		}
	} break;
	case Action::Delete: {
		auto ids = QStringList();
		for (const auto &chat : chats) {
			ids.push_back(chat.id);
		}
		if (ids.size() == 1) {
			const auto &title = chats.front().title;
			confirmDeleteChat(ids.front(), title.isEmpty()
				? Ui::Whatagram::FallbackTitle(ids.front())
				: title);
			break;
		}
		Ui::CreateChild<ConfirmBox>(
			this,
			u"Delete chats"_q,
			u"Delete these %1 chats and all their messages? This also deletes them on your phone."_q.arg(ids.size()),
			u"Delete chats"_q,
			[=] {
				for (const auto &id : ids) {
					_core->deleteChat(id);
					if (_history->chat() == id) {
						closeConversation(true);
					}
				}
				_dialogs->clearSelection();
			});
		return; // still selected while it asks
	}
	}
	_dialogs->clearSelection();
}

void MainWindow::showCalls() {
	const auto box = Ui::CreateChild<CallsBox>(this, _core);
	box->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, box->lifetime());
	box->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		startCall(request.first, request.second);
	}, box->lifetime());
}

void MainWindow::showNewGroup() {
	// tdesktop: members first, then the name.
	const auto box = Ui::CreateChild<ForwardBox>(this, _core, u"New group"_q, u"Next"_q, QStringList());
	box->chosenMany() | rpl::on_next([=](QStringList members) {
		Ui::CreateChild<InputBox>(
			this,
			u"New group"_q,
			u"Group name"_q,
			QString(),
			u"Create"_q,
			[=](QString name) {
				_core->createGroup(name, members);
				_feedback.notify(u"Creating the group\u2026"_q, FeedbackCategory::Action, FeedbackSeverity::RoutineInfo);
			});
	}, box->lifetime());
}

void MainWindow::setupShortcuts() {
	const auto add = [=](QKeySequence keys, Fn<void()> callback) {
		const auto shortcut = new QShortcut(keys, this);
		shortcut->setContext(Qt::WindowShortcut);
		connect(shortcut, &QShortcut::activated, this, [=] { callback(); });
	};
	const auto step = [=](int delta) {
		const auto next = _dialogs->neighbour(_history->chat(), delta);
		if (!next.isEmpty()) {
			openChat(next);
		}
	};
	// tdesktop's chat switching.
	for (const auto &keys : { u"Alt+Down"_q, u"Ctrl+Tab"_q, u"Ctrl+PgDown"_q }) {
		add(QKeySequence(keys), [=] { step(1); });
	}
	for (const auto &keys : { u"Alt+Up"_q, u"Ctrl+Shift+Tab"_q, u"Ctrl+PgUp"_q }) {
		add(QKeySequence(keys), [=] { step(-1); });
	}
	for (auto i = 0; i != 4; ++i) {
		add(QKeySequence(u"Ctrl+%1"_q.arg(i + 1)), [=] {
			// By place, as on the bar: it may be reordered, or hidden.
			if (const auto filter = _filterTabs->tabInPlace(i); filter && CategoryBarShown()) {
				showListColumn();
				_filterTabs->setActive(*filter);
			}
		});
	}
	add(QKeySequence(u"Ctrl+5"_q), [=] { showStatus(); });
	// WhatsApp Desktop's.
	add(QKeySequence(u"Ctrl+N"_q), [=] { showNewChat(); });
	add(QKeySequence(u"Ctrl+Shift+N"_q), [=] { showNewGroup(); });
	add(QKeySequence(u"Ctrl+,"_q), [=] { showSettings(); });
	add(QKeySequence(u"Ctrl+P"_q), [=] { showProfile(); });
	add(QKeySequence(u"Ctrl+Shift+U"_q), [=] {
		if (const auto info = _core->chat(_history->chat())) {
			_core->markUnread(info->id, !(info->unread > 0 || info->markedUnread));
		}
	});
	// Ctrl+Shift+M is the composer's monospace shortcut.
	add(QKeySequence(u"Ctrl+Alt+M"_q), [=] {
		if (!_history->chat().isEmpty()) {
			ShowChatNotifications(this, _core, _history->chat());
		}
	});
	add(QKeySequence(u"Ctrl+E"_q), [=] {
		const auto chat = _history->chat();
		if (!chat.isEmpty()) {
			const auto info = _core->chat(chat);
			_core->setArchived(chat, !(info && info->archived));
		}
	});
	add(QKeySequence(u"Ctrl+J"_q), [=] {
		showListColumn();
		_dialogs->clearSelection(); // its bar covers the search
		_search->setFocus();
		_search->selectAll();
	});
	add(QKeySequence(u"Ctrl+Q"_q), [=] { quit(); });
	add(QKeySequence(u"Ctrl+Shift+H"_q), [=] {
		const auto on = !ScreenPrivacy();
		SetScreenPrivacy(on);
		_feedback.notify(
			on ? u"Screen privacy on"_q : u"Screen privacy off"_q,
			FeedbackCategory::Action,
			FeedbackSeverity::RoutineInfo,
			u"screen_privacy"_q);
	});
	add(QKeySequence(u"Ctrl+W"_q), [=] {
		// Without the tray there would be no way back to a hidden window.
		if (_tray) {
			_shell->hide();
		} else {
			_shell->showMinimized();
		}
	});
	add(QKeySequence(u"Ctrl+M"_q), [=] { _shell->showMinimized(); });
	add(QKeySequence(u"Ctrl+/"_q), [=] { showShortcuts(); });
	add(QKeySequence(u"F1"_q), [=] { showShortcuts(); });
}

void MainWindow::debugOnline(const QString &chat) {
	_dialogs->setOnline(chat, true);
}

void MainWindow::debugSchedule(int which) {
	_history->debugSchedule(which);
}

// What the open chat does when a page of older messages arrives, and then
// when one of its messages changes.
void MainWindow::debugHistoryPage() {
	const auto chat = _history->chat();
	const auto last = _core->messagesBefore(chat, std::nullopt, 1);
	auto timer = QElapsedTimer();
	timer.start();
	_history->messagesChanged({ chat, {} });
	const auto page = timer.restart();
	if (!last.empty()) {
		_history->messagesChanged({ chat, { last.front().id } });
	}
	std::fprintf(stderr, "[history-page] loaded=%d page=%lld ms, one message=%lld ms\n",
		_history->loadedCount(), static_cast<long long>(page), static_cast<long long>(timer.elapsed()));
}

void MainWindow::debugHeldTargets() {
	_history->debugHeldTargets();
}

void MainWindow::debugHistoryScroll(int delta) {
	auto timer = QElapsedTimer();
	timer.start();
	_history->debugScroll(delta);
	const auto scroll = timer.restart();
	_history->repaint();
	std::fprintf(stderr, "[history-scroll] loaded=%d scroll=%lld ms, paint=%lld ms\n",
		_history->loadedCount(), static_cast<long long>(scroll), static_cast<long long>(timer.elapsed()));
}

void MainWindow::debugSettingsClick(int y) {
	if (_debugSettings) {
		_debugSettings->debugClick(y);
	}
}

void MainWindow::debugSettingsPage(int page) {
	if (_debugSettings) {
		_debugSettings->debugPage(page);
	}
}

void MainWindow::debugSettingsEntry(const QString &id) {
	if (!_debugSettings) {
		return;
	}
	for (const auto &entry : Window::Settings::AllSearchEntries()) {
		if (entry.id == id) {
			_debugSettings->debugEntry(entry.page, entry.targetId);
			return;
		}
	}
}

void MainWindow::debugOnboardingStep(int step, bool withQr) {
	showIntro();
	_intro->setStage(Intro::Stage(std::clamp(step, 0, int(Intro::Stage::Complete))));
	if (withQr) {
		_intro->setQr(u"2@whatagram-demo-qr-pairing-token-0123456789ABCDEF"_q);
	}
}

void MainWindow::showCall(const Bridge::CallState &state) {
	if (state.state == u"missed"_q) {
		// tdesktop: a missed call is a notification of its own.
		const auto info = _core->chat(state.peer);
		const auto title = (info && !info->title.isEmpty())
			? info->title
			: Ui::Whatagram::FallbackTitle(state.peer);
		_notifications->show({
			.chat = state.peer,
			.title = title,
			.text = state.video ? u"Missed video call"_q : u"Missed voice call"_q,
		});
		Window::TriggerSoundEvent({
			.event = Window::SoundEvent::MsgIncomingBackground,
			.messageKind = Window::MessageAudioKind::Plain,
			.isGroup = false,
			.activeConversation = false,
			.appFocused = isActiveWindow(),
			.chatMuted = false,
			.historySync = false,
			.eventKey = u"missed:"_q + state.id,
		});
		if (_callPanel && _callPanel->state().id == state.id) {
			_callPanel->update(state);
		}
		return;
	}
	if (state.state == u"incoming"_q && !AcceptCallsHere() && !_callPanel) {
		// Settings: calls ring on the phone only.
		return;
	}
	if (_callPanel) {
		_callPanel->update(state);
		if (state.state == u"incoming"_q && _callPanel->isMinimized()) {
			_callPanel->showNormal();
		}
		return;
	}
	const auto ended = (state.state == u"ended"_q || state.state == u"failed"_q);
	if (ended && state.reason.isEmpty()) {
		return;
	}
	// A window of its own, owned by this one (it goes with it).
	_callPanel = new CallPanel(this, _core, state);
	connect(qApp, &QCoreApplication::aboutToQuit, _callPanel, [] { StopCallTone(); });
}

void MainWindow::debugCall(const QString &state) {
	if (state.startsWith(u"group-"_q)) {
		const auto video = (state == u"group-video"_q);
		showCall({
			.id = u"DEMO"_q,
			.peer = u"120363000000000001@g.us"_q,
			.state = video ? u"active"_q : state.mid(6),
			.video = video,
			.since = QDateTime::currentSecsSinceEpoch() - 83,
			.caller = u"15550000001@s.whatsapp.net"_q,
			.participants = (state == u"group-active"_q || video)
				? QStringList{
					u"15550000001@s.whatsapp.net"_q,
					u"15550000002@s.whatsapp.net"_q,
					u"15550000003@s.whatsapp.net"_q,
				}
				: QStringList(),
		});
		if (video && _callPanel) {
			_callPanel->debugGroupVideo();
		}
		return;
	}
	const auto video = (state == u"video"_q);
	showCall({
		.id = u"DEMO"_q,
		.peer = u"15550000001@s.whatsapp.net"_q,
		.state = video ? u"active"_q : state,
		.video = video,
		.muted = (state == u"active"_q),
		.since = QDateTime::currentSecsSinceEpoch() - 83,
	});
	if (video && _callPanel) {
		_callPanel->debugVideo();
	}
}

void MainWindow::debugCallShot(const QString &path) {
	if (_callPanel) {
		// WHATAGRAM_CALL_SIZE=WxH: the window resized to that.
		const auto parts = qEnvironmentVariable("WHATAGRAM_CALL_SIZE").split(u'x');
		if (parts.size() == 2) {
			_callPanel->resize(parts[0].toInt(), parts[1].toInt());
		}
		_callPanel->grab().save(path);
	}
}

void MainWindow::showShortcuts() {
	Ui::CreateChild<ShortcutsBox>(this);
}

void MainWindow::showProfile() {
	if (_profileBox || (_debugSettings && _debugSettings->navigationBusy())) {
		return;
	}
	const auto open = _debugSettings && _debugSettings->isVisible()
		&& !_debugSettings->testAttribute(Qt::WA_TransparentForMouseEvents);
	if (!open || _debugSettings->wide()) {
		// On its own, or over the wide Settings window.
		_profileBox = Ui::CreateChild<ProfileBox>(this, _core, [=] {
			const auto profile = _profileBox;
			_profileBox = nullptr;
			Ui::Whatagram::FadeOutLayer(profile.data());
			if (_debugSettings) {
				_debugSettings->setFocus();
			}
		}, false);
		Ui::Whatagram::FadeInLayer(_profileBox.data());
		return;
	}
	const auto animate = !anim::Disabled();
	const auto settings = _debugSettings;
	const auto focus = QPointer<QWidget>(settings->focusWidget());
	const auto from = animate
		? SettingsBox::CapturePage(settings.data(), settings->panelRect())
		: QPixmap();
	settings->hide();
	_profileBox = Ui::CreateChild<ProfileBox>(this, _core, [=] {
		const auto profile = _profileBox;
		const auto animateBack = settings && !anim::Disabled();
		const auto from = animateBack
			? SettingsBox::CapturePage(profile.data(), profile->panelRect())
			: QPixmap();
		profile->hide();
		auto to = QPixmap();
		if (animateBack) {
			settings->show();
			to = SettingsBox::CapturePage(settings.data(), settings->panelRect());
			settings->hide();
		}
		SettingsBox::SlidePages(this, from, to, false, [=] {
			profile->deleteLater();
			_profileBox = nullptr;
			if (settings) {
				settings->show();
				(focus ? focus.data() : settings.data())->setFocus();
			}
		});
	}, true);
	if (!from.isNull()) {
		const auto profile = _profileBox;
		const auto to = SettingsBox::CapturePage(profile.data(), profile->panelRect());
		profile->hide();
		SettingsBox::SlidePages(this, from, to, true, [=] {
			profile->show();
			profile->setFocus();
		});
	}
}

void MainWindow::showPrivacy() {
	if (_profileBox || (_debugSettings && _debugSettings->navigationBusy())) {
		return;
	}
	showSettings();
	if (_debugSettings) {
		_debugSettings->openPrivacy();
	}
}

void MainWindow::showBlocked() {
	Ui::CreateChild<BlockedBox>(this, _core);
}

void MainWindow::showJoinGroup(const QString &link) {
	Ui::CreateChild<InputBox>(
		this,
		u"Join group or channel"_q,
		u"Group or channel link (chat.whatsapp.com/\u2026 or whatsapp.com/channel/\u2026)"_q,
		link,
		u"Join"_q,
		[=](QString text) { _core->joinGroup(text); });
}

void MainWindow::debugNewChat(const QString &query) {
	showNewChat()->setQuery(query);
}

void MainWindow::forwardMessage(const QString &chat, const QString &id) {
	forwardMessages(chat, { id });
}

void MainWindow::forwardMessages(const QString &chat, const QStringList &ids) {
	if (ids.isEmpty()) {
		return;
	}
	const auto box = Ui::CreateChild<ForwardBox>(this, _core);
	box->chosen() | rpl::on_next([=](QString target) {
		if (ids.size() == 1) {
			_core->forward(chat, ids.front(), { target });
		} else {
			_core->forwardAlbum(chat, ids, { target });
		}
		openChat(target);
	}, box->lifetime());
}

MediaView *MainWindow::openMediaView(
		const QString &chat,
		const Bridge::Message &message,
		uint32_t categoryMask,
		SharedMediaBox *fromShared) {
	const auto view = Ui::CreateChild<MediaView>(this, _core, chat, message, categoryMask);
	const auto shared = QPointer<SharedMediaBox>(fromShared);
	view->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> what) {
		forwardMessage(what.first, what.second);
	}, view->lifetime());
	view->showInChatRequests() | rpl::on_next([=](std::pair<QString, QString> what) {
		if (shared) {
			shared->close();
		}
		openChatAt(what.first, what.second);
	}, view->lifetime());
	view->setReopenHandler(crl::guard(this, [=](const QString &chat, const QString &id) {
		const auto row = _core->viewable(chat, id);
		if (!row || !row->media) {
			return;
		} else if (_shell->isMinimized()) {
			_shell->setWindowState(_shell->windowState() & ~Qt::WindowMinimized);
		}
		activateWindow();
		raise();
		openMediaView(chat, *row);
	}));
	view->closedAt() | rpl::on_next([=](QString id) {
		if (shared) {
			shared->restoreViewedItem(id);
		}
	}, view->lifetime());
	return view;
}

void MainWindow::debugViewMedia(const QString &id) {
	const auto chat = _history->chat();
	if (const auto row = _core->viewable(chat, id); row && row->media) {
		openMediaView(chat, *row);
	}
}

void MainWindow::debugRecord(bool preview) {
	_history->debugRecord(preview);
}

void MainWindow::debugJumpToMessage(const QString &id) {
	_history->debugJumpToMessage(id);
}

void MainWindow::debugPlayVoice(const QString &id) {
	_history->debugPlayVoice(id);
}

void MainWindow::debugInfoColumn() {
	toggleInfoColumn(_history->chat());
}

bool MainWindow::wideForInfo() const {
	return width() >= dialogsWidth() + st::infoColumnMinChat + st::infoColumnMinWidth;
}

int MainWindow::infoColumnWidth() const {
	const auto saved = _infoWidth ? _infoWidth : SavedInfoColumnWidth();
	const auto wanted = saved > 0 ? saved : st::infoColumnWidth;
	// The chat keeps its own minimum beside it.
	const auto room = width() - dialogsWidth() - st::lineWidth - st::infoColumnMinChat;
	const auto most = std::max(std::min(st::infoColumnMaxWidth, room), st::infoColumnMinWidth);
	return std::clamp(wanted, st::infoColumnMinWidth, most);
}

void MainWindow::toggleInfoColumn(const QString &chat) {
	if (chat.isEmpty()) {
		return;
	}
	const auto closing = _infoColumnWanted && _infoColumn && _infoColumn->chat() == chat;
	_infoColumnWanted = !closing;
	if (closing) {
		_infoColumn->animateSlide(true);
	}
	updateGeometries();
	if (_infoColumn) {
		_infoColumn->raise();
		if (!closing) {
			_infoColumn->animateSlide(false);
		}
	}
}

void MainWindow::showInfoColumn(const QString &chat) {
	if (_infoColumn && _infoColumn->chat() == chat && !_infoColumn->isHidden()) {
		return;
	}
	delete _infoColumn.data();
	if (chat.isEmpty()) {
		return;
	}
	const auto column = Ui::CreateChild<InfoColumn>(this, _core, chat);
	_infoColumn = column;
	column->openChatRequests() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, column->lifetime());
	column->sharedMediaRequests() | rpl::on_next([=](std::pair<QString, SharedKind> req) {
		openSharedMedia(req.first, req.second);
	}, column->lifetime());
	column->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		startCall(request.first, request.second);
	}, column->lifetime());
	column->searchRequests() | rpl::on_next([=](QString jid) {
		if (_history->chat() != jid) {
			openChat(jid);
		}
		_history->showSearch();
	}, column->lifetime());
	column->closeRequests() | rpl::on_next([=] {
		crl::on_main(this, [=, column = QPointer(column)] {
			if (column && column == _infoColumn && _infoColumnWanted) {
				toggleInfoColumn(chat);
			}
		});
	}, column->lifetime());
	// Out of the column, into a window at the center: whatever it shows
	// now (a member's profile opened in it, too).
	column->popoutRequests() | rpl::on_next([=] {
		crl::on_main(this, [=, column = QPointer(column)] {
			if (!column || column != _infoColumn) {
				return;
			}
			const auto shown = column->chat();
			if (_infoColumnWanted) {
				toggleInfoColumn(column->chat());
			}
			showInfo(shown);
		});
	}, column->lifetime());
	column->widthRequests() | rpl::on_next([=](int width) {
		_infoWidth = std::max(width, 1);
		_infoWidth = infoColumnWidth(); // within the bounds while dragging
		updateGeometries();
	}, column->lifetime());
	column->widthChosen() | rpl::on_next([=] {
		if (_infoWidth) {
			SaveInfoColumnWidth(_infoWidth);
		}
	}, column->lifetime());
}

InfoBox *MainWindow::showInfo(const QString &chat) {
	const auto box = Ui::CreateChild<InfoBox>(this, _core, chat);
	box->openChatRequests() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, box->lifetime());
	box->sharedMediaRequests() | rpl::on_next([=](std::pair<QString, SharedKind> req) {
		openSharedMedia(req.first, req.second, box);
	}, box->lifetime());
	box->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		box->close();
		startCall(request.first, request.second);
	}, box->lifetime());
	box->searchRequests() | rpl::on_next([=](QString jid) {
		box->close();
		if (_history->chat() != jid) {
			openChat(jid);
		}
		_history->showSearch();
	}, box->lifetime());
	return box;
}

void MainWindow::openSharedMedia(const QString &chat, SharedKind kind, InfoBox *profile) {
	const auto box = Ui::CreateChild<SharedMediaBox>(this, _core, chat, kind);
	const auto closeProfile = [profile = QPointer(profile)] {
		if (profile) {
			profile->close();
		}
	};
	box->viewRequests() | rpl::on_next([=](std::pair<Bridge::Message, uint32_t> req) {
		openMediaView(chat, req.first, req.second, box);
	}, box->lifetime());
	box->playAudioRequests() | rpl::on_next([=](QString id) {
		_history->playAudio(chat, id);
	}, box->lifetime());
	_history->playingAudioValue(chat) | rpl::on_next([=](const QString &id) {
		box->setPlayingAudio(id);
	}, box->lifetime());
	box->forwardRequests() | rpl::on_next([=](const QStringList &ids) {
		forwardMessages(chat, ids);
	}, box->lifetime());
	box->showRequests() | rpl::on_next([=](QString id) {
		closeProfile();
		openChatAt(chat, id);
	}, box->lifetime());
	box->openChatRequests() | rpl::on_next([=](QString jid) {
		closeProfile();
		openChat(jid);
	}, box->lifetime());
}

void MainWindow::debugInfo() {
	_debugInfo = showInfo(_history->chat());
}

void MainWindow::debugInfoAction(const QString &name) {
	if (_debugInfo) {
		_debugInfo->debugAction(name);
	}
}

void MainWindow::debugSearch(const QString &query) {
	_search->setText(query);
	applySearch();
}

void MainWindow::debugNotify(const QString &path) {
	_notifications->show({
		.chat = u"15550000001@s.whatsapp.net"_q,
		.title = u"Ada Lovelace"_q,
		.text = u"The Analytical Engine weaves algebraic patterns just as the Jacquard loom weaves flowers and leaves."_q,
	});
	QTimer::singleShot(800, this, [=] {
		_notifications->grabNewest().save(path);
		quit(); // through MainWindow::quit(): the tray refuses a bare quit
	});
}

void MainWindow::debugReactionNotify(const Bridge::Incoming &reaction, const QString &path) {
	_nativeNotifications = false;
	_pendingNotify.push_back(reaction);
	flushNotifications();
	QTimer::singleShot(800, this, [=] {
		_notifications->grabNewest().save(path);
		quit();
	});
}

void MainWindow::debugShowReactors(const QString &emoji) {
	_history->debugShowReactors(emoji);
}

void MainWindow::debugBackgroundNotify(int account, const QString &chat, const QString &id, const QString &path) {
	_nativeNotifications = false;
	notifyBackground({ account, chat, id });
	QTimer::singleShot(800, this, [=] {
		_notifications->grabNewest().save(path);
		quit();
	});
}

void MainWindow::debugShowStickers() {
	_history->debugShowStickers();
}

void MainWindow::debugSendFiles(const QStringList &paths) {
	_history->debugSendFiles(paths);
}

void MainWindow::debugShowArchive() {
	setArchiveMode(true);
}

void MainWindow::debugForwardLast() {
	const auto chat = _history->chat();
	const auto last = _core->messagesBefore(chat, std::nullopt, 1);
	if (!last.empty()) {
		forwardMessage(chat, last.front().id);
	}
}

void MainWindow::debugType(const QString &text) {
	_history->debugType(text);
}

void MainWindow::debugScrollBottom() {
	_history->debugScrollBottom();
}

void MainWindow::debugMessageInfo(const QString &id) {
	Ui::CreateChild<MessageInfoBox>(this, _core, _history->chat(), id);
}

void MainWindow::debugChatMenu(const QString &chat, const QString &action) {
	if (const auto info = _core->chat(chat)) {
		showChatMenu(*info, mapToGlobal(QPoint(200, 300)), _history->chat() == chat);
		for (const auto &item : _chatMenu->actions()) {
			if (!action.isEmpty() && item->text() == action) {
				item->trigger(); // runs queued: the menu must outlive this
				_chatMenu->hideMenu(true);
				break;
			}
		}
	}
}

void MainWindow::debugFilter(int filter) {
	_filterTabs->setActive(Dialogs::Filter(filter));
}

void MainWindow::debugChatSearch(const QString &query) {
	_history->debugSearch(query);
}

void MainWindow::debugPollBox() {
	Ui::CreateChild<PollBox>(this);
}

void MainWindow::debugEventBox() {
	if (_history) {
		_history->showEventBox();
	}
}

void MainWindow::debugStatus(const QString &sender) {
	if (sender == u"-"_q) {
		showStatus();
	} else {
		Ui::CreateChild<StatusViewer>(this, _core, sender);
	}
}

void MainWindow::debugSelectChats(int count, const QString &action) {
	auto id = QString();
	for (auto i = 0; i != count; ++i) {
		id = _dialogs->neighbour(id, id.isEmpty() ? 0 : 1);
		_dialogs->toggleSelected(id);
	}
	using Action = Dialogs::SelectionBar::Action;
	if (action == u"mute-here"_q) {
		for (const auto &chat : _dialogs->selected()) {
			_core->setLocalMuted(chat.id, -1);
		}
	} else if (action == u"mute"_q) {
		selectionAction(Action::Mute);
	} else if (action == u"delete"_q) {
		selectionAction(Action::Delete);
	}
}

void MainWindow::debugCalls() {
	showCalls();
}

void MainWindow::debugJumpToDate() {
	_history->showJumpToDate();
}

void MainWindow::debugStarred() {
	const auto box = Ui::CreateChild<StarredBox>(this, _core);
	box->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, box->lifetime());
	box->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		forwardMessage(target.first, target.second);
	}, box->lifetime());
}

void MainWindow::debugSelectText(const QString &id) {
	_history->debugSelectText(id);
}

void MainWindow::debugSelectLast(int count) {
	_history->debugSelectLast(count);
}

void MainWindow::debugRingTest() {
	_history->debugRingTest();
}

void MainWindow::debugExportChat(const QString &chat, const QString &path) {
	exportChatTo(chat, path);
}

void MainWindow::debugReact(const QString &id, const QString &emoji) {
	_history->debugReact(id, emoji);
}

void MainWindow::debugShowMessageMenu(const QString &id) {
	_history->debugShowMessageMenu(id);
}

void MainWindow::debugShowEmojiPanel() {
	_history->showEmojiPanel();
}

void MainWindow::resizeEvent(QResizeEvent *e) {
	updateGeometries();
}

void MainWindow::changeEvent(QEvent *e) {
	if (e->type() == QEvent::ActivationChange) {
		// Available only while focused, so the phone still notifies the
		// user when this window is in the background.
		// Ghost mode never reports this window as looked at (zapfastX).
		_core->setActive(isActiveWindow() && !GhostMode());
		if (isActiveWindow()) {
			if (const auto chat = _history->chat(); !chat.isEmpty()) {
				_core->markRead(chat);
			}
		}
	}
	RpWidget::changeEvent(e);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
	if (_mainShown
			&& _history
			&& !_history->chat().isEmpty()
			&& !History::PendingFromMime(e->mimeData()).empty()) {
		e->acceptProposedAction();
		_history->setDropActive(true);
	}
}

void MainWindow::dragLeaveEvent(QDragLeaveEvent *e) {
	if (_history) {
		_history->setDropActive(false);
	}
}

void MainWindow::dropEvent(QDropEvent *e) {
	if (_history) {
		_history->setDropActive(false);
	}
	if (!_mainShown || !_history || _history->chat().isEmpty()) {
		return;
	}
	auto files = History::PendingFromMime(e->mimeData());
	if (!files.empty()) {
		e->acceptProposedAction();
		_history->showSendFiles(std::move(files));
	}
}

void MainWindow::updateArchiveButton() {
	if (!_archiveButton) {
		return;
	}
	const auto summary = _core->archiveSummary();
	const auto shown = _mainShown
		&& !_dialogs->archiveMode()
		&& (ArchiveDisplay() == ArchivePlace::TopButton)
		&& (summary.count > 0)
		&& !narrowDialogs();
	_archiveButton->setUnread(summary.unread);
	if (_archiveButton->isHidden() == shown) {
		_archiveButton->setVisible(shown);
		updateGeometries();
	}
}

int MainWindow::feedbackStatusHeight() const {
	if (!_mainShown) {
		return 0;
	}
	const auto target = StatusLineHeight() * StatusLines(_statusView);
	return _statusHeightAnimation.animating()
		? int(std::lround(_statusHeightAnimation.value(target)))
		: target;
}

void MainWindow::applyStatusView(const PersistentStatusView &view) {
	const auto from = feedbackStatusHeight();
	_statusView = view;
	const auto to = _mainShown ? StatusLineHeight() * StatusLines(view) : 0;
	if (from == to || !_mainShown) {
		_statusHeightAnimation.stop();
		updateGeometries();
		update(0, height() - to, narrowDialogs() ? width() : dialogsWidth(), to);
		return;
	}
	_statusHeightAnimation.start(
		[=] { updateGeometries(); update(); },
		double(from),
		double(to),
		kStatusSlideMs,
		anim::easeOutCirc);
	updateGeometries();
	update();
}

void MainWindow::beginSettling() {
	_settling = true;
	_settleSoundPlayed = false;
	_settleCap.start(kSettleCapMs);
}

void MainWindow::endSettling() {
	if (!_settling) {
		return;
	}
	_settling = false;
	_settleCap.stop();
	_settleFlush.stop();
	flushSettledMessages();
	if (!_refreshChats.isActive()) {
		_refreshChats.start(0);
	}
}

void MainWindow::queueSettledMessages(const Bridge::MessagesChanged &update) {
	if (update.ids.isEmpty()) {
		_settleReloads.insert(update.chat);
		_settleMessages.erase(update.chat);
	} else if (!_settleReloads.contains(update.chat)) {
		auto &ids = _settleMessages[update.chat];
		for (const auto &id : update.ids) {
			if (!ids.contains(id)) {
				ids.push_back(id);
			}
		}
	}
	if (!_settleFlush.isActive()) {
		_settleFlush.start(kSettleMessagesMs);
	}
}

void MainWindow::flushSettledMessages() {
	for (const auto &chat : std::exchange(_settleReloads, {})) {
		_history->messagesChanged({ chat, {} });
	}
	for (auto &[chat, ids] : std::exchange(_settleMessages, {})) {
		_history->messagesChanged({ chat, std::move(ids) });
	}
}

void MainWindow::showFeedback(const ToastRequest &request) {
	// While catching up, only what the user did or must know is said.
	if (_settling
		&& request.severity == FeedbackSeverity::RoutineInfo
		&& (request.category == FeedbackCategory::Connection
			|| request.category == FeedbackCategory::Sync
			|| request.category == FeedbackCategory::MediaDownload
			|| request.category == FeedbackCategory::General)) {
		return;
	}
	const auto &widgets = children();
	for (auto i = widgets.crbegin(); i != widgets.crend(); ++i) {
		const auto widget = qobject_cast<QWidget*>(*i);
		if (!widget || !widget->isVisible()) {
			continue;
		} else if (const auto media = dynamic_cast<MediaView*>(widget)) {
			_feedbackToast.show(media, request, rpl::single(media->feedbackBottomInset()));
			return;
		} else if (const auto status = dynamic_cast<StatusViewer*>(widget)) {
			_feedbackToast.show(status, request, rpl::single(status->feedbackBottomInset()));
			return;
		} else if (dynamic_cast<PhotoView*>(widget)) {
			_feedbackToast.show(widget, request);
			return;
		}
	}
	// In the outer window: some boxes are there too, over this one.
	_feedbackToast.show(_shell.get(), request, feedbackBottomInset());
}

rpl::producer<int> MainWindow::feedbackBottomInset() const {
	return rpl::combine(
		_history->feedbackBottomInset(),
		_feedbackWindowInset.value(),
		_feedbackStatusInset.value(),
		[](int composer, int window, int status) {
			// Without a chat there is only the connection strip, under the
			// list: centered in the window, a message reaches over it.
			return std::max(composer + window, status);
		});
}

void MainWindow::debugUpdateProgress(int percent) {
	const auto card = Ui::CreateChild<UpdateProgress>(this, u"1.99.0"_q, feedbackBottomInset());
	if (percent > 100) {
		card->setInstalling();
	} else {
		card->setProgress(qint64(percent) * 468331, 46833097);
	}
}

void MainWindow::updateGeometries() {
	_intro->setGeometry(rect());
	const auto dialogsWidth = this->dialogsWidth();
	const auto statusHeight = feedbackStatusHeight();
	const auto listHeight = height() - statusHeight;
	if (_archiveSlide && (!_mainShown || _archiveSlide->size() != QSize(dialogsWidth, listHeight))) {
		delete _archiveSlide.data();
	}
	_back->moveToLeft(0, 0);
	_back->setVisible(_mainShown && _dialogs->archiveMode());
	if (!_archiveSlide) {
		_back->raise();
	}
	const auto narrow = narrowDialogs();
	_dialogs->setNarrow(narrow);
	const auto tabs = _mainShown && !_dialogs->archiveMode() && !narrow && CategoryBarShown();
	if (tabs && _filterTabs->isHidden()) {
		_filterTabs->refreshUnread(); // not counted while hidden
	}
	_filterTabs->setVisible(tabs);
	_filterTabs->setGeometry(0, st::dialogsHeaderHeight, dialogsWidth, st::dialogsFiltersHeight);
	const auto listTop = st::dialogsHeaderHeight + (tabs ? st::dialogsFiltersHeight : 0);
	const auto contentHeight = narrow ? listHeight : height();
	const auto listWidth = dialogsWidth;
	_dialogsScroll->setGeometry(0, listTop, listWidth, std::max(0, listHeight - listTop));
	_statusScroll->setGeometry(_dialogsScroll->geometry());
	_communitiesScroll->setGeometry(_dialogsScroll->geometry());
	if (_communitiesList) {
		_communitiesList->setMinHeight(_communitiesScroll->height());
		_communitiesList->resizeToWidth(listWidth);
	}
	_dialogs->setMinHeight(_dialogsScroll->height());
	_dialogs->resizeToWidth(listWidth);
	_searchScroll->setGeometry(_dialogsScroll->geometry());
	_results->setMinHeight(_searchScroll->height());
	_results->resizeToWidth(listWidth);
	const auto &padding = st::dialogsPadding;
	const auto searchLeft = _menuButton->width();
	if (_resizeHandle) {
		// Place the split handle on the divider's chat side so it never clashes with the scrollbar.
		_resizeHandle->setGeometry(dialogsWidth, 0, 5, contentHeight);
		_resizeHandle->setVisible(_mainShown && !oneColumn());
		_resizeHandle->raise();
	}
	if (narrow && _archiveButton) {
		_archiveButton->hide();
	}
	const auto archiveButton = _archiveButton && !_archiveButton->isHidden();
	const auto searchRight = archiveButton ? _archiveButton->width() : padding.left();
	_search->resize(dialogsWidth - searchLeft - searchRight, st::dialogsSearchHeight);
	if (_archiveButton) {
		_archiveButton->moveToLeft(dialogsWidth - _archiveButton->width(), 0);
	}
	_search->moveToLeft(searchLeft, (st::dialogsHeaderHeight - st::dialogsSearchHeight) / 2);
	const auto searchShown = _mainShown && !_dialogs->archiveMode() && !narrow;
	_search->setVisible(searchShown);
	_searchClear->moveToLeft(
		_search->x() + _search->width() - _searchClear->width() - 2,
		_search->y());
	_searchClear->setVisible(searchShown && !_search->getLastText().isEmpty());
	if (_searchClear->isVisible()) {
		_searchClear->raise();
	}
	updateSearchVisibility();
	_menuButton->moveToLeft(narrow ? (dialogsWidth - _menuButton->width()) / 2 : 0, 0);
	_menuButton->setVisible(_mainShown && !_dialogs->archiveMode());
	if (_selectionBar && !_selectionBar->isHidden()) {
		_selectionBar->setGeometry(0, 0, dialogsWidth, st::dialogsHeaderHeight);
		_selectionBar->raise();
	}
	const auto chat = _history->chat();
	const auto columnAvailable = _mainShown && wideForInfo() && !chat.isEmpty();
	const auto columnShown = columnAvailable && _infoColumnWanted;
	if (columnShown) {
		showInfoColumn(chat);
	} else if (_infoColumn && (!columnAvailable || !_infoColumn->isClosing()
			|| _infoColumn->isHidden() || _infoColumn->chat() != chat)) {
		delete _infoColumn.data();
	}
	const auto columnWidth = columnShown ? (infoColumnWidth() + st::lineWidth) : 0;
	_history->setInfoShown(columnShown);
	const auto single = oneColumn();
	_history->setBackShown(single);
	if (_overview) {
		_overview->setBackShown(single);
	}
	// In one column the chat covers the list, not the connection strip.
	auto chatRect = single ? QRect(0, 0, width(), listHeight) : QRect(
		dialogsWidth + st::lineWidth,
		0,
		width() - dialogsWidth - st::lineWidth - columnWidth,
		contentHeight);
	// The chat touches the list, as in Telegram Desktop: the Modern look
	// keeps its bubbles but no longer floats the chat in a card, whose
	// margin read as a gap next to the chat list.
	constexpr auto kFloatingCard = false;
	const auto modern = kFloatingCard && ModernLook() && _mainShown;
	if (modern) {
		// zapfastX's Modern look: the chat floats in a rounded card.
		const auto m = st::modernCardMargin;
		chatRect = chatRect.marginsRemoved(QMargins(m, m, m, m));
	}
	_history->setGeometry(chatRect);
	if (_overview) {
		_overview->setGeometry(chatRect);
	}
	if (_cardCorners) {
		_cardCorners->setGeometry(chatRect);
		_cardCorners->setVisible(modern);
		_cardCorners->raise();
		if (_resizeHandle) {
			_resizeHandle->raise();
		}
	}
	if (_infoColumn) {
		const auto columnWidth = infoColumnWidth();
		_infoColumn->setDockGeometry(QRect(width() - columnWidth, 0, columnWidth, contentHeight));
	}
	_feedbackWindowInset = height() - (chatRect.y() + chatRect.height());
	_feedbackStatusInset = statusHeight;
	if (single && !_archiveSlide) {
		// Over the list, buttons included.
		if (!_history->isHidden()) {
			_history->raise();
		}
		if (_overview && !_overview->isHidden()) {
			_overview->raise();
		}
		if (_chatEffect) {
			_chatEffect->raise();
		}
	}
	positionSeasonalOverlays();
	// The raises above are for the chat area: an open overlay (Settings,
	// the main menu, a box) stays above them, or the card's outline and
	// the split handle showed through it after a theme or layout change.
	Ui::Whatagram::RaiseBoundOverlays(this);
	update();
}

// Seasonal effects over the chat list and the open conversation (their own
// options next to "Effects on the whole menu"), a little fainter there. The
// content beneath is not painted again for them (Ui::LiveLayer), and they
// stop while the window is in the background.
void MainWindow::refreshSeasonalOverlays() {
	const auto prefs = CurrentSeasonalPrefs();
	const auto season = Theme::CurrentEffectSeason();
	const auto active = (season != Season::None)
		&& prefs.animations
		&& !anim::Disabled();
	const auto make = [&](QPointer<Ui::SeasonalEffect> &effect, bool on) {
		if (!on || !active) {
			delete effect.data();
			return;
		}
		if (effect && effect->season() == season) {
			return;
		}
		delete effect.data();
		effect = Ui::CreateChild<Ui::SeasonalEffect>(this, Ui::SeasonalEffect::Args{
			.season = season,
			.snowLayers = 2,
			.opacity = 0.7,
			.pauseWhenInactive = true,
		});
	};
	make(_listEffect, prefs.chatListEffects);
	const auto hadChat = _chatEffect.data();
	make(_chatEffect, prefs.chatEffects);
	if (_chatEffect && _chatEffect.data() != hadChat) {
		// A reply bar, a chat opening: the messages' area moves alone.
		_history->messagesGeometryValue() | rpl::on_next([=] {
			positionSeasonalOverlays();
		}, _chatEffect->lifetime());
	}
	positionSeasonalOverlays();
}

void MainWindow::positionSeasonalOverlays() {
	const auto place = [](QPointer<Ui::SeasonalEffect> &effect, QWidget *area, QRect inner = QRect()) {
		if (!effect) {
			return;
		}
		const auto shown = area && area->isVisible() && !area->size().isEmpty();
		if (shown) {
			effect->setGeometry(inner.isEmpty()
				? area->geometry()
				: inner.translated(area->pos()));
			if (effect->isHidden()) {
				// Raised only as it appears: never over an open box.
				effect->show();
				effect->raise();
				Ui::Whatagram::RaiseBoundOverlays(effect->parentWidget());
			}
		} else {
			effect->hide();
		}
	};
	const auto chat = (_mainShown && _history && !_history->isHidden())
		? _history.data()
		: nullptr;
	const auto covered = chat && oneColumn();
	place(_listEffect, (_mainShown && !covered) ? _dialogsScroll.data() : nullptr);
	// The chat stays shown behind a community's page.
	const auto behind = _overview && !_overview->isHidden();
	place(_chatEffect, behind ? nullptr : chat, chat ? _history->messagesGeometry() : QRect());
}

void MainWindow::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (!_mainShown) {
		return;
	}
	const auto dialogsWidth = this->dialogsWidth();
	// Under the chats and the separator: that one is translucent, and a list
	// pulled past its end uncovers what is below it. The open chat paints all
	// of its own.
	p.fillRect(0, 0, dialogsWidth + st::lineWidth, height(), st::dialogsBg);
	// Dialogs header: app name or connection state (tdesktop shows
	// "Connecting..." / "Updating..." in the same place).
	p.fillRect(0, 0, dialogsWidth, st::dialogsHeaderHeight, st::dialogsBg);
	p.fillRect(0, st::dialogsHeaderHeight - st::lineWidth, dialogsWidth, st::lineWidth, st::shadowFg);
	// The main list's header is the search field; the archive has a title.
	if (_dialogs->archiveMode() && !narrowDialogs()) {
		p.setFont(st::dialogsHeaderFont);
		p.setPen(st::windowBoldFg);
		const auto textLeft = _back->width();
		p.drawText(
			QRect(textLeft, 0, dialogsWidth - textLeft - st::dialogsPadding.left(), st::dialogsHeaderHeight),
			Qt::AlignVCenter | Qt::AlignLeft,
			(_dialogs->folder() == Dialogs::Folder::Locked)
				? u"Locked chats"_q
				: (_dialogs->folder() == Dialogs::Folder::Communities)
				? ((_communitiesList && !_communitiesList->headerStatus().isEmpty())
					? QString() // drawn below with its status line
					: _communitiesList ? _communitiesList->headerTitle() : u"Communities"_q)
				: u"Archived chats"_q); // tdesktop: the folder's name
		if (_dialogs->folder() == Dialogs::Folder::Communities
			&& _communitiesList
			&& !_communitiesList->headerStatus().isEmpty()) {
			// ZF15: tdesktop's top bar "updating…" under the title.
			const auto textWidth = dialogsWidth - textLeft - st::dialogsPadding.left();
			const auto nameTop = (st::dialogsHeaderHeight - st::dialogsHeaderFont->height - st::historyTopBarStatusFont->height) / 2;
			p.setFont(st::dialogsHeaderFont);
			p.setPen(st::windowBoldFg);
			p.drawText(textLeft, nameTop + st::dialogsHeaderFont->ascent,
				st::dialogsHeaderFont->elided(_communitiesList->headerTitle(), textWidth));
			p.setFont(st::historyTopBarStatusFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(textLeft, nameTop + st::dialogsHeaderFont->height + st::historyTopBarStatusFont->ascent,
				st::historyTopBarStatusFont->elided(_communitiesList->headerStatus(), textWidth));
		}
	}
	// Separator and empty history placeholder. The line's color is partly
	// transparent: it needs the chat list's color under it.
	p.fillRect(dialogsWidth, 0, st::lineWidth, height(), st::dialogsBg);
	p.fillRect(dialogsWidth, 0, st::lineWidth, height(), st::shadowFg);
	if (_history->isHidden() && !oneColumn()) {
		const auto r = QRect(dialogsWidth + st::lineWidth, 0, width() - dialogsWidth - st::lineWidth, height());
		Background::Paint(p, r, r);
		const auto text = u"Select a chat to start messaging"_q;
		const auto font = st::msgServiceFont;
		const auto w = font->width(text) + st::msgServicePadding.left() + st::msgServicePadding.right();
		const auto h = font->height + st::msgServicePadding.top() + st::msgServicePadding.bottom();
		const auto pill = QRect(r.x() + (r.width() - w) / 2, (r.height() - h) / 2, w, h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgServiceBg);
		p.drawRoundedRect(pill, h / 2., h / 2.);
		p.setFont(font);
		p.setPen(st::msgServiceFg);
		p.drawText(pill, Qt::AlignCenter, text);
	}
	if (const auto statusHeight = feedbackStatusHeight()) {
		const auto strip = QRect(0, height() - statusHeight, narrowDialogs() ? width() : dialogsWidth, statusHeight);
		p.fillRect(strip, st::dialogsBg);
		p.fillRect(strip.x(), strip.y(), strip.width(), st::lineWidth, st::shadowFg);
		p.setFont(st::msgDateFont);
		const auto skip = style::ConvertScale(10);
		auto row = QRect(skip, strip.y(), strip.width() - 2 * skip, StatusLineHeight());
		const auto draw = [&](const QString &text, bool error) {
			if (!text.isEmpty()) {
				p.setPen(error ? st::attentionButtonFg : st::windowSubTextFg);
				p.drawText(row, Qt::AlignVCenter | Qt::AlignLeft, st::msgDateFont->elided(text, row.width()));
				row.translate(0, row.height());
			}
		};
		draw(_statusView.text, _statusView.errorTone);
		draw(_statusView.syncText, false);
	}
}

} // namespace Window
