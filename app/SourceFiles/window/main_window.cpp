// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_window.h"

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
#include "ui/toast/toast.h"
#include "window/forward_box.h"
#include "window/media_view.h"
#include "window/tray.h"
#include "dialogs/search_results.h"
#include "dialogs/filter_tabs.h"
#include "ui/widgets/fields/input_field.h"
#include "window/notifications.h"
#include "window/settings_box.h"
#include "window/info_box.h"
#include "window/background.h"
#include "window/theme.h"
#include "window/starred_box.h"
#include "window/status_box.h"
#include "window/poll_box.h"
#include "window/confirm_box.h"
#include "window/group_boxes.h"
#include "window/blocked_box.h"
#include "window/account_boxes.h"
#include "window/sound.h"
#include "window/main_menu.h"
#include "window/call_panel.h"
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
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

namespace Window {
namespace {

// History sync can change the chat list many times a second; repaint at most
// this often.
constexpr auto kChatsRefreshDelay = 80;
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
, _intro(this)
, _filterTabs(this)
, _dialogsScroll(this)
, _history(this, core)
, _back(this, st::dialogsBack)
, _menuButton(this, st::dialogsMenu)
, _searchPlaceholder(u"Search"_q)
, _search(
	this,
	st::dialogsSearchField,
	Ui::InputField::Mode::SingleLine,
	_searchPlaceholder.value())
, _searchScroll(this) {
	_results = _searchScroll->setOwnedWidget(
		object_ptr<Dialogs::SearchResults>(_searchScroll.data(), core));
	_results->show(); // ElasticScroll shows only widgets it reparents.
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
	SettingsChanges() | rpl::on_next([=] { updateGeometries(); }, lifetime());
	_core->setKeepDeleted(KeepDeleted());
	_core->setPrivateGroupReads(PrivateGroupReads());
	if (CleanOldMedia()) {
		// Off the startup path.
		QTimer::singleShot(30000, this, [=] { _core->cleanMedia(90); });
	}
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
	_searchTimer.setSingleShot(true);
	connect(&_searchTimer, &QTimer::timeout, [=] { applySearch(); });
	_search->rawTextEdit()->installEventFilter(this);
	connect(qApp, &QApplication::focusChanged, this, [=](QWidget *previous, QWidget *current) {
		if (current && _search->isAncestorOf(current)
			&& previous && isAncestorOf(previous) && !_search->isAncestorOf(previous)) {
			_searchReturnFocus = previous;
		}
	});
	_search->changes() | rpl::on_next([=] { _searchTimer.start(250); }, lifetime());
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
	_back->setClickedCallback([=] { setArchiveMode(false); });
	setWindowIcon(AppIcon());
	_nativeNotifications = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat)
		.value(u"notifications/native"_q, false).toBool();
	_notifications = std::make_unique<Notifications>(Notifications::Callbacks{
		.open = [=](const QString &chat) {
			showAndActivate();
			openChat(chat);
		},
		.reply = [=](const QString &chat, const QString &text) {
			_core->sendText(chat, text);
			_core->markRead(chat);
		},
	});
	if (Tray::Available()) {
		_tray = std::make_unique<Tray>(
			[=] { showAndActivate(); },
			[=](QPoint position) { showTrayMenu(position); });
		// Closing the window keeps Telezap in the tray (tdesktop's default).
		qApp->setQuitOnLastWindowClosed(false);
	}
	_notifyBatch.setSingleShot(true);
	connect(&_notifyBatch, &QTimer::timeout, [=] { flushNotifications(); });
	Ui::Telezap::SetUserpicSource({
		.bytes = [=](const QString &jid) { return _core->pictureBytes(jid); },
		.request = [=](const QString &jid) { _core->fetchPicture(jid); },
	});
	_core->pictureChanged() | rpl::on_next([=](QString jid) {
		Ui::Telezap::ForgetUserpic(jid);
		_dialogs->update();
		_results->update();
		_history->update();
	}, lifetime());
	_core->incoming() | rpl::on_next([=](Bridge::Incoming incoming) {
		_pendingNotify.push_back(incoming);
		if (!_notifyBatch.isActive()) {
			_notifyBatch.start(200);
		}
	}, lifetime());
	setWindowTitle(u"Whatagram"_q);
	setMinimumSize(st::windowMinWidth, st::windowMinHeight);
	resize(st::windowDefaultWidth, st::windowDefaultHeight);

	_dialogs = _dialogsScroll->setOwnedWidget(
		object_ptr<Dialogs::List>(_dialogsScroll.data(), core));
	_filterTabs->setStatusTab(StatusTabShown());
	_statusList = Ui::CreateChild<StatusList>(this, core);
	_statusList->hide();
	Window::SettingsChanges() | rpl::on_next([=] {
		_filterTabs->setStatusTab(StatusTabShown());
		updateGeometries();
	}, lifetime());
	_filterTabs->changes() | rpl::on_next([=](Dialogs::Filter filter) {
		const auto status = (filter == Dialogs::Filter::Status);
		if (status) {
			_statusList->refresh();
		} else {
			_dialogs->setFilter(filter);
			_dialogsScroll->scrollToY(0);
		}
		updateGeometries();
	}, lifetime());
	_dialogs->chosen() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());
	_dialogs->archiveChosen() | rpl::on_next([=] {
		setArchiveMode(true);
	}, lifetime());
	_dialogs->archiveMenuRequests() | rpl::on_next([=](QPoint position) {
		// tdesktop's archive folder menu.
		_chatMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto collapsed = (ArchiveDisplay() == ArchivePlace::Collapsed);
		_chatMenu->addAction(collapsed ? u"Expand"_q : u"Collapse"_q, [=] {
			SetArchiveDisplay(collapsed ? ArchivePlace::List : ArchivePlace::Collapsed);
		}, collapsed ? &st::menuIconExpand : &st::menuIconCollapse);
		_chatMenu->addAction(u"Move to Main Menu"_q, [=] {
			SetArchiveDisplay(ArchivePlace::MainMenu);
			Ui::Toast::Show(this, u"Archived chats moved to the main menu. Settings \u2192 Chat Settings brings them back."_q);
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
		const auto view = Ui::CreateChild<MediaView>(this, _core, _history->chat(), message);
		view->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> what) {
			forwardMessage(what.first, what.second);
		}, lifetime());
	}, lifetime());
	_history->forwardManyRequests() | rpl::on_next([=](std::pair<QString, QStringList> what) {
		const auto box = Ui::CreateChild<ForwardBox>(this, _core);
		box->chosen() | rpl::on_next([=](QString target) {
			for (const auto &id : what.second) {
				_core->forward(what.first, id, { target });
			}
			openChat(target);
		}, box->lifetime());
	}, lifetime());
	_history->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> what) {
		forwardMessage(what.first, what.second);
	}, lifetime());
	_core->errors() | rpl::on_next([=](QString text) {
		Ui::Toast::Show(this, text);
	}, lifetime());
	_core->openChatRequests() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());
	setupShortcuts();
	// chat.whatsapp.com links in messages: offer to join.
	Core::SetUrlHandler([=](const QString &url) {
		const auto parsed = QUrl(url);
		if (parsed.host().compare(u"chat.whatsapp.com"_q, Qt::CaseInsensitive) != 0
			|| parsed.path().size() < 2) {
			return false;
		}
		const auto code = parsed.path().mid(1);
		Ui::CreateChild<ConfirmBox>(
			this,
			u"Join Group"_q,
			u"Join the group from this invite link?"_q,
			u"Join"_q,
			[=] { _core->joinGroup(code); },
			false);
		return true;
	});

	_refreshChats.setSingleShot(true);
	connect(&_refreshChats, &QTimer::timeout, [=] {
		_dialogs->refresh();
		updateUnread();
		updateArchiveButton();
		if (!_mainShown && _dialogs->count() > 0) {
			showMain();
		}
	});

	_intro->phoneLinkClicks() | rpl::on_next([=] {
		if (_intro->pairCodeShown()) {
			_intro->showQrMode();
			return;
		}
		Ui::CreateChild<InputBox>(
			this,
			u"Link with phone number"_q,
			u"Your number with country code, e.g. +55 11 91234 5678"_q,
			u"+"_q,
			u"Next"_q,
			[=](QString phone) {
				_intro->setStatus(u"Getting a code…"_q);
				_core->pairWithCode(phone);
			});
	}, lifetime());
	_core->linkUpdates() | rpl::on_next([=](Bridge::LinkUpdate update) {
		using Bridge::Link;
		switch (update.state) {
		case Link::Starting: setConnectionStatus(u"Starting..."_q); break;
		case Link::Qr:
			showIntro();
			_intro->setQr(update.payload);
			break;
		case Link::PairCode:
			showIntro();
			_intro->setPairCode(update.payload);
			break;
		case Link::Connecting:
			_intro->setStatus(u"Linked. Loading your chats..."_q);
			setConnectionStatus(u"Connecting..."_q);
			showMain();
			break;
		case Link::Connected: setConnectionStatus(QString()); showMain(); break;
		case Link::Disconnected:
			setConnectionStatus(u"Waiting for network..."_q);
			_history->connectionLost();
			break;
		case Link::LoggedOut:
			setConnectionStatus(u"Logged out"_q);
			_intro->setStatus(u"This device was logged out. Restart to link again."_q);
			showIntro();
			break;
		case Link::Failed:
			setConnectionStatus(u"Error: "_q + update.payload);
			_intro->setStatus(update.payload);
			break;
		}
	}, lifetime());
	_core->chatsChanged() | rpl::on_next([=] {
		if (!_refreshChats.isActive()) {
			_refreshChats.start(kChatsRefreshDelay);
		}
	}, lifetime());
	_core->messagesChanged() | rpl::on_next([=](Bridge::MessagesChanged update) {
		_history->messagesChanged(update);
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
		setConnectionStatus((progress < 100)
			? u"Syncing chats... %1%"_q.arg(progress)
			: QString());
	}, lifetime());

	// Cached chats render immediately, before the network is up.
	_dialogs->refresh();
	updateUnread();
	if (_dialogs->count() > 0) {
		showMain();
	} else {
		_dialogsScroll->hide();
		_history->hide();
	}
}

void MainWindow::showIntro() {
	_mainShown = false;
	_intro->show();
	_intro->raise();
	_dialogsScroll->hide();
	_searchScroll->hide();
	_search->hide();
	_history->hide();
	updateGeometries();
}

void MainWindow::showMain() {
	if (_mainShown) {
		return;
	}
	_mainShown = true;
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
	_debugSettings = Ui::CreateChild<SettingsBox>(this, _core, SettingsCallbacks{
		.nativeNotifications = [=] { return _nativeNotifications; },
		.setNativeNotifications = [=](bool native) {
			_nativeNotifications = native;
			auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
			settings.setValue(u"notifications/native"_q, native);
		},
		.hasTray = [=] { return _tray != nullptr; },
		.showBlocked = [=] { showBlocked(); },
		.showPrivacy = [=] { showPrivacy(); },
		.showProfile = [=] { showProfile(); },
		.showShortcuts = [=] { showShortcuts(); },
		.showLogout = [=] {
			Ui::CreateChild<ConfirmBox>(
				this,
				u"Log out"_q,
				u"Log out of WhatsApp on this computer? Your chats stay on your phone; everything Whatagram stored here is deleted and you will need to link it again."_q,
				u"Log out"_q,
				[=] {
					_core->logout();
					Ui::Toast::Show(this, u"Logging out\u2026"_q);
					QTimer::singleShot(2500, qApp, [] {
						QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
						QCoreApplication::quit();
					});
				});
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
	_searchScroll->setVisible(searching);
	_dialogsScroll->setVisible(!searching && !status && _mainShown);
	_statusList->setVisible(!searching && status);
}

bool MainWindow::eventFilter(QObject *object, QEvent *event) {
	if (_search && object == _search->rawTextEdit() && event->type() == QEvent::KeyPress) {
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

void MainWindow::setConnectionStatus(const QString &status) {
	_connection = status;
	// tdesktop shows the connection state where the search field is.
	_searchPlaceholder = status.isEmpty() ? u"Search"_q : status;
	update(0, 0, dialogsWidth(), st::dialogsHeaderHeight);
}

int MainWindow::dialogsWidth() const {
	const auto automatic = std::clamp(width() / 3, st::dialogsMinWidth, st::dialogsWidth);
	if (_dialogsWidthWanted <= 0) {
		return automatic;
	} else if (_dialogsWidthWanted <= st::dialogsNarrowWidth) {
		return st::dialogsNarrowWidth;
	}
	// The chat keeps room for itself.
	const auto most = std::max(width() - st::dialogsChatMinWidth, st::dialogsMinWidth);
	return std::clamp(_dialogsWidthWanted, st::dialogsMinWidth, most);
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
			// Back to the automatic width.
			_dialogsWidthWanted = 0;
			SaveDialogsWidth(0);
			updateGeometries();
		}
	}, _resizeHandle->lifetime());
}

void MainWindow::openChat(const QString &chat) {
	openConversation(chat, QString());
}

void MainWindow::openConversation(const QString &chat, const QString &messageId) {
	const auto info = _core->chat(chat);
	const auto title = (info && !info->title.isEmpty())
		? info->title
		: Ui::Telezap::FallbackTitle(chat);
	const auto group = info && (info->kind == 1);
	_dialogs->setActive(chat);
	_history->showChat(chat, title, group, messageId);
	updateGeometries();
}

void MainWindow::debugReplyToLast() {
	_history->debugReplyToLast();
}

MainWindow::~MainWindow() = default;

bool MainWindow::hasTray() const {
	return _tray != nullptr;
}

void MainWindow::showAndActivate() {
	if (isMinimized()) {
		showNormal();
	} else {
		show();
	}
	raise();
	activateWindow();
}

void MainWindow::quit() {
	_quitting = true;
	close();
	QCoreApplication::quit();
}

void MainWindow::closeEvent(QCloseEvent *e) {
	if (_tray && !_quitting) {
		if (CloseToTray()) {
			// Quietly to the tray (no balloon), as tdesktop.
			hide();
		} else {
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
	auto count = 0;
	const auto muted = BadgeIncludesMuted();
	const auto messages = BadgeCountsMessages();
	for (const auto archived : { false, true }) {
		for (const auto &chat : _core->chats(archived, 0, 100000)) {
			if (muted || !chat.muted) {
				count += messages ? int(chat.unread) : (chat.unread > 0 ? 1 : 0);
			}
		}
	}
	setWindowTitle((count > 0 && TitleCounter()) ? u"Whatagram (%1)"_q.arg(count) : u"Whatagram"_q);
	if (_tray) {
		_tray->setUnread(count);
	}
}

void MainWindow::flushNotifications() {
	auto pending = std::exchange(_pendingNotify, {});
	// Nothing for the chat being read right now.
	const auto reading = isActiveWindow() && isVisible() && !isMinimized();
	std::erase_if(pending, [&](const Bridge::Incoming &one) {
		return reading && one.chat == _history->chat();
	});
	if (NotificationsPaused()) {
		// The tray's "Disable notifications": no popups and no sound.
		return;
	}
	// Chats of a kind turned off in Settings stay quiet.
	std::erase_if(pending, [&](const Bridge::Incoming &one) {
		const auto group = one.chat.endsWith(u"@g.us"_q);
		return (group ? !NotifyGroups() : !NotifyPrivateChats()) || _core->chatMuted(one.chat);
	});
	if (pending.empty()) {
		return;
	}
	if (FlashTaskbar() && !isActiveWindow()) {
		QApplication::alert(this);
	}
	if (!DesktopNotifications()) {
		// No popups: the sound alone, when allowed.
		if (NotificationSound()) {
			auto mention = false;
			auto plain = false;
			for (const auto &one : pending) {
				if (_core->mentionsMe(one.chat, one.id)) {
					mention = true;
				} else if (!one.chat.endsWith(u"@g.us"_q) || GroupSounds()) {
					plain = true;
				}
			}
			if (mention) {
				PlaySound(MentionSound());
			} else if (plain) {
				PlaySound(MessageSound());
			}
		}
		return;
	}
	if (!_nativeNotifications || !_tray) {
		// Telegram-style popups: one per chat, its newest message.
		auto order = QStringList();
		auto counts = std::map<QString, int>();
		auto lastId = std::map<QString, QString>();
		for (const auto &one : pending) {
			if (!counts.contains(one.chat)) {
				order.push_back(one.chat);
			}
			++counts[one.chat];
			lastId[one.chat] = one.id;
		}
		for (const auto &chat : order) {
			const auto info = _core->chat(chat);
			const auto title = (info && !info->title.isEmpty())
				? info->title
				: Ui::Telezap::FallbackTitle(chat);
			auto text = QString();
			const auto rows = _core->messagesById(chat, { lastId[chat] });
			if (!rows.empty()) {
				const auto &m = rows.front();
				const auto label = Bridge::KindLabel(m.kind);
				text = m.text.isEmpty()
					? label
					: label.isEmpty()
					? m.text
					: (label + u", "_q + m.text);
				if (info && info->kind == 1 && NotifyShowName()) {
					const auto name = m.senderName.isEmpty()
						? Ui::Telezap::FallbackTitle(m.sender)
						: m.senderName;
					text = name + u": "_q + text;
				}
			}
			if (!NotificationPreview()) {
				text = u"New message"_q;
			}
			_notifications->show({
				.chat = chat,
				.title = NotifyShowName() ? title : u"Whatagram"_q,
				.text = text,
			});
		}
		if (NotificationSound()) {
			// A mention or a reply to us has its own sound; groups may be
			// quiet otherwise (ZapFast).
			auto mention = false;
			auto plain = false;
			for (const auto &one : pending) {
				if (_core->mentionsMe(one.chat, one.id)) {
					mention = true;
				} else if (!one.chat.endsWith(u"@g.us"_q) || GroupSounds()) {
					plain = true;
				}
			}
			if (mention) {
				PlaySound(MentionSound());
			} else if (plain) {
				PlaySound(MessageSound());
			}
		}
		return;
	}
	auto chats = QStringList();
	for (const auto &one : pending) {
		if (!chats.contains(one.chat)) {
			chats.push_back(one.chat);
		}
	}
	const auto &last = pending.back();
	const auto info = _core->chat(last.chat);
	const auto title = (info && !info->title.isEmpty())
		? info->title
		: Ui::Telezap::FallbackTitle(last.chat);
	// The newest message, without counts (as Telegram).
	auto text = QString();
	{
		const auto rows = _core->messagesById(last.chat, { last.id });
		if (!rows.empty()) {
			const auto &m = rows.front();
			const auto label = Bridge::KindLabel(m.kind);
			text = m.text.isEmpty()
				? label
				: label.isEmpty()
				? m.text
				: (label + u", "_q + m.text);
			if (info && info->kind == 1 && NotifyShowName()) {
				const auto name = m.senderName.isEmpty()
					? Ui::Telezap::FallbackTitle(m.sender)
					: m.senderName;
				text = name + u": "_q + text;
			}
		}
	}
	if (!NotificationPreview()) {
		text = u"New message"_q;
	}
	const auto chat = last.chat;
	_tray->notify(NotifyShowName() ? title : u"Whatagram"_q, text, [=] {
		showAndActivate();
		openChat(chat);
	});
}

void MainWindow::setArchiveMode(bool archive) {
	if (_dialogs->archiveMode() == archive) {
		return;
	}
	const auto sidebar = QRect(0, 0, dialogsWidth(), height());
	const auto animate = _mainShown && isVisible() && !anim::Disabled();
	auto from = animate ? Ui::GrabWidget(this, sidebar, st::dialogsBg->c) : QPixmap();
	delete _archiveSlide.data();
	clearSearch();
	_search->setVisible(!archive && _mainShown);
	_menuButton->setVisible(!archive && _mainShown);
	_dialogs->setArchiveMode(archive);
	_dialogsScroll->scrollToY(0);
	_back->setVisible(archive && _mainShown);
	updateGeometries();
	update(0, 0, _dialogsScroll->width(), st::dialogsHeaderHeight);
	updateArchiveButton();
	if (!from.isNull() && sidebar.size() == QSize(dialogsWidth(), height())) {
		auto to = Ui::GrabWidget(this, sidebar, st::dialogsBg->c);
		_archiveSlide = Ui::CreateChild<ArchiveSlide>(this, sidebar, std::move(from), std::move(to), archive);
	}
}

void MainWindow::showTrayMenu(QPoint position) {
	// tdesktop's tray menu: show or hide the window, pause notifications,
	// quit.
	_trayMenu = base::make_unique_q<Ui::PopupMenu>(nullptr, st::popupMenuWithIcons);
	const auto shown = isVisible() && !isMinimized();
	_trayMenu->addAction(shown ? u"Minimize to tray"_q : u"Open Whatagram"_q, [=] {
		if (shown) {
			hide();
		} else {
			showAndActivate();
		}
	}, shown ? &st::menuIconMinimize : &st::menuIconShowWindow);
	const auto paused = NotificationsPaused();
	_trayMenu->addAction(paused ? u"Enable notifications"_q : u"Disable notifications"_q, [=] {
		SetNotificationsPaused(!paused);
	}, paused ? &st::menuIconUnmute : &st::menuIconMute);
	_trayMenu->addSeparator();
	_trayMenu->addAction(u"Quit Whatagram"_q, [=] { quit(); }, &st::menuIconQuit);
	_trayMenu->popup(position);
}

void MainWindow::startCall(const QString &chat, bool video) {
	if (_callPanel && !_callPanel->isHidden()) {
		_callPanel->showNormal();
		_callPanel->activateWindow();
		return;
	}
	_core->startCall(chat, video);
}

void MainWindow::showChatMenu(const Bridge::Chat &chat, QPoint globalPosition, bool inChat) {
	_chatMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto id = chat.id;
	const auto archived = _dialogs->archiveMode();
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
						Ui::Toast::Show(this, u"WhatsApp allows 3 pinned chats, so this one is pinned on this computer only."_q);
						return;
					}
				}
				_core->setPinned(id, !pinned);
			}, chat.pinned ? &st::menuIconUnpin : &st::menuIconPin);
			if (!chat.pinned) {
				_chatMenu->addAction(u"Pin on this computer only"_q, [=] {
					_core->setLocalPinned(id, true);
				}, &st::menuIconPin);
			}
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
	const auto title = chat.title.isEmpty() ? Ui::Telezap::FallbackTitle(id) : chat.title;
	if (inChat && (chat.kind == 0 || chat.kind == 1)) {
		_chatMenu->addAction(u"Load older messages from phone"_q, [=] {
			if (_history->chat() == id) {
				_history->requestOlderFromPhone();
			}
		}, &st::menuIconSync);
	}
	_chatMenu->addAction(u"Export chat"_q, [=] { exportChat(id, title); }, &st::menuIconExport);
	_chatMenu->addAction(u"Clear history"_q, [=] { confirmClearChat(id, title); }, &st::menuIconClear);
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

void MainWindow::confirmDeleteChat(const QString &chat, const QString &title) {
	Ui::CreateChild<ConfirmBox>(
		this,
		u"Delete chat"_q,
		u"Delete the chat with %1 and all its messages? This also deletes it on your phone."_q.arg(title),
		u"Delete chat"_q,
		[=] {
			_core->deleteChat(chat);
			if (_history->chat() == chat) {
				_history->showChat(QString(), QString(), false);
				_dialogs->setActive(QString());
			}
		});
}

void MainWindow::exportChat(const QString &chat, const QString &title) {
	// WhatsApp's "Export chat" text: "dd/MM/yyyy, HH:mm - Name: text",
	// media as "<Media omitted>", oldest first.
	const auto folder = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
	auto name = u"WhatsApp Chat with "_q + title;
	name.replace(QRegularExpression(u"[\\\\/:*?\"<>|]"_q), u"_"_q);
	const auto path = QFileDialog::getSaveFileName(this, u"Export chat"_q, folder + u'/' + name + u".txt"_q, u"Text (*.txt)"_q);
	if (path.isEmpty()) {
		return;
	}
	const auto rows = _core->messagesBefore(chat, std::nullopt, 1000000);
	auto out = QString();
	for (const auto &m : rows) {
		if (m.kind == Bridge::Kind::Revoked) {
			continue;
		}
		const auto who = m.fromMe
			? (_core->chatTitle(m.sender).isEmpty() ? u"You"_q : _core->chatTitle(m.sender))
			: !m.senderName.isEmpty()
			? m.senderName
			: !_core->chatTitle(m.sender).isEmpty()
			? _core->chatTitle(m.sender)
			: Ui::Telezap::FallbackTitle(m.sender);
		auto text = m.text;
		if (m.media) {
			text = text.isEmpty() ? u"<Media omitted>"_q : (u"<Media omitted> "_q + text);
		} else if (m.kind != Bridge::Kind::Text && text.isEmpty()) {
			text = Bridge::KindLabel(m.kind);
		}
		out += QDateTime::fromSecsSinceEpoch(m.ts).toString(u"dd/MM/yyyy, HH:mm"_q)
			+ u" - "_q + who + u": "_q + text + u'\n';
	}
	auto file = QFile(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) || file.write(out.toUtf8()) < 0) {
		Ui::Toast::Show(this, u"Could not save the file."_q);
		return;
	}
	Ui::Toast::Show(this, u"Exported %1 messages."_q.arg(rows.size()));
}

void MainWindow::showMainMenu() {
	// tdesktop's side panel (not a dropdown).
	// Each entry but My Profile and Settings can be turned off
	// (Settings > Chat Settings > Chat list and main menu).
	auto actions = std::vector<MainMenu::Action>();
	const auto add = [&](const QString &key, MainMenu::Action action) {
		if (key.isEmpty() || MainMenuItemShown(key)) {
			actions.push_back(std::move(action));
		}
	};
	add(QString(), { u"My Profile"_q, &st::menuIconProfile, [=] { showProfile(); } });
	add(u"new_group"_q, { u"New Group"_q, &st::menuIconGroups, [=] { showNewGroup(); } });
	add(u"new_chat"_q, { u"New Chat"_q, &st::menuIconNewChat, [=] { showNewChat(); } });
	add(u"status"_q, { u"Status"_q, &st::menuIconStatus, [=] { Ui::CreateChild<StatusBox>(this, _core); } });
	add(u"join"_q, { u"Join Group by Link"_q, &st::menuIconLink, [=] { showJoinGroup(QString()); } });
	add(u"starred"_q, { u"Starred Messages"_q, &st::menuIconStar, [=] {
		const auto box = Ui::CreateChild<StarredBox>(this, _core);
		box->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
			openChatAt(target.first, target.second);
		}, box->lifetime());
	} });
	add(QString(), { u"Settings"_q, &st::menuIconSettings, [=] { showSettings(); } });
	add(u"shortcuts"_q, { u"Keyboard Shortcuts"_q, &st::menuIconShortcuts, [=] { showShortcuts(); } });
	if (ArchiveDisplay() == ArchivePlace::MainMenu && _core->archiveSummary().count > 0) {
		actions.insert(actions.begin() + 1, MainMenu::Action{
			u"Archived Chats"_q,
			&st::menuIconArchive,
			[=] { setArchiveMode(true); },
		});
	}
	Ui::CreateChild<MainMenu>(this, _core, std::move(actions), [=] { showProfile(); });
}

ForwardBox *MainWindow::showNewChat() {
	const auto box = Ui::CreateChild<ForwardBox>(this, _core, ForwardBox::Mode::NewChat);
	box->chosen() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, box->lifetime());
	return box;
}

void MainWindow::showNewGroup() {
	// tdesktop: members first, then the name.
	const auto box = Ui::CreateChild<ForwardBox>(this, _core, u"New Group"_q, u"Next"_q, QStringList());
	box->chosenMany() | rpl::on_next([=](QStringList members) {
		Ui::CreateChild<InputBox>(
			this,
			u"New Group"_q,
			u"Group name"_q,
			QString(),
			u"Create"_q,
			[=](QString name) {
				_core->createGroup(name, members);
				Ui::Toast::Show(this, u"Creating the group\u2026"_q);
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
			_filterTabs->setActive(Dialogs::Filter(i));
		});
	}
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
			_core->setArchived(chat, !_dialogs->archiveMode());
		}
	});
	add(QKeySequence(u"Ctrl+J"_q), [=] {
		_search->setFocus();
		_search->selectAll();
	});
	add(QKeySequence(u"Ctrl+Q"_q), [=] { quit(); });
	add(QKeySequence(u"Ctrl+Shift+H"_q), [=] {
		const auto on = !ScreenPrivacy();
		SetScreenPrivacy(on);
		Ui::Toast::Show(this, on ? u"Screen privacy on"_q : u"Screen privacy off"_q);
	});
	add(QKeySequence(u"Ctrl+W"_q), [=] { hide(); });
	add(QKeySequence(u"Ctrl+M"_q), [=] { showMinimized(); });
	add(QKeySequence(u"Ctrl+/"_q), [=] { showShortcuts(); });
	add(QKeySequence(u"F1"_q), [=] { showShortcuts(); });
}

void MainWindow::debugOnline(const QString &chat) {
	_dialogs->setOnline(chat, true);
}

void MainWindow::debugSchedule(int which) {
	_history->debugSchedule(which);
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

void MainWindow::showCall(const Bridge::CallState &state) {
	if (state.state == u"missed"_q) {
		// tdesktop: a missed call is a notification of its own.
		const auto info = _core->chat(state.peer);
		const auto title = (info && !info->title.isEmpty())
			? info->title
			: Ui::Telezap::FallbackTitle(state.peer);
		_notifications->show({
			.chat = state.peer,
			.title = title,
			.text = state.video ? u"Missed video call"_q : u"Missed voice call"_q,
		});
		if (NotificationSound()) {
			PlaySound(MessageSound());
		}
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
		if (state.state == u"incoming"_q) {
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
		_callPanel->grab().save(path);
	}
}

void MainWindow::showShortcuts() {
	Ui::CreateChild<ShortcutsBox>(this);
}

void MainWindow::showProfile() {
	Ui::CreateChild<ProfileBox>(this, _core);
}

void MainWindow::showPrivacy() {
	Ui::CreateChild<PrivacyBox>(this, _core, [=] { showBlocked(); });
}

void MainWindow::showBlocked() {
	Ui::CreateChild<BlockedBox>(this, _core);
}

void MainWindow::showJoinGroup(const QString &link) {
	Ui::CreateChild<InputBox>(
		this,
		u"Join Group"_q,
		u"Invite link (chat.whatsapp.com/\u2026)"_q,
		link,
		u"Join"_q,
		[=](QString text) { _core->joinGroup(text); });
}

void MainWindow::debugNewChat(const QString &query) {
	showNewChat()->setQuery(query);
}

void MainWindow::forwardMessage(const QString &chat, const QString &id) {
	const auto box = Ui::CreateChild<ForwardBox>(this, _core);
	box->chosen() | rpl::on_next([=](QString target) {
		_core->forward(chat, id, { target });
		openChat(target);
	}, box->lifetime());
}

void MainWindow::debugViewMedia(const QString &id) {
	const auto chat = _history->chat();
	const auto rows = _core->messagesById(chat, { id });
	if (!rows.empty()) {
		Ui::CreateChild<MediaView>(this, _core, chat, rows.front());
	}
}

void MainWindow::debugRecord(bool preview) {
	_history->debugRecord(preview);
}

void MainWindow::debugPlayVoice(const QString &id) {
	_history->debugPlayVoice(id);
}

void MainWindow::debugInfoColumn() {
	toggleInfoColumn(_history->chat());
}

bool MainWindow::wideForInfo() const {
	return width() >= dialogsWidth() + st::infoColumnMinChat + st::infoColumnWidth;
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
	column->showMessageRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, column->lifetime());
	column->viewRequests() | rpl::on_next([=](std::pair<QString, Bridge::Message> what) {
		const auto view = Ui::CreateChild<MediaView>(this, _core, what.first, what.second);
		view->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
			forwardMessage(target.first, target.second);
		}, view->lifetime());
	}, column->lifetime());
	column->closeRequests() | rpl::on_next([=] {
		crl::on_main(this, [=, column = QPointer(column)] {
			if (column && column == _infoColumn && _infoColumnWanted) {
				toggleInfoColumn(chat);
			}
		});
	}, column->lifetime());
}

InfoBox *MainWindow::showInfo(const QString &chat) {
	const auto box = Ui::CreateChild<InfoBox>(this, _core, chat);
	box->openChatRequests() | rpl::on_next([=](QString jid) {
		openChat(jid);
	}, box->lifetime());
	box->showMessageRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, box->lifetime());
	box->viewRequests() | rpl::on_next([=](std::pair<QString, Bridge::Message> what) {
		const auto view = Ui::CreateChild<MediaView>(this, _core, what.first, what.second);
		view->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
			forwardMessage(target.first, target.second);
		}, view->lifetime());
	}, box->lifetime());
	return box;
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
		QCoreApplication::quit();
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

void MainWindow::debugChatMenu(const QString &chat) {
	if (const auto info = _core->chat(chat)) {
		showChatMenu(*info, mapToGlobal(QPoint(200, 300)), _history->chat() == chat);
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

void MainWindow::debugStatus(const QString &sender) {
	if (sender == u"-"_q) {
		Ui::CreateChild<StatusBox>(this, _core);
	} else {
		Ui::CreateChild<StatusViewer>(this, _core, sender);
	}
}

void MainWindow::debugStarred() {
	const auto box = Ui::CreateChild<StarredBox>(this, _core);
	box->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
		openChatAt(target.first, target.second);
	}, box->lifetime());
}

void MainWindow::debugSelectText(const QString &id) {
	_history->debugSelectText(id);
}

void MainWindow::debugSelectLast(int count) {
	_history->debugSelectLast(count);
}

void MainWindow::debugShowMessageMenu() {
	_history->debugShowMenuForLast();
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

void MainWindow::updateGeometries() {
	_intro->setGeometry(rect());
	const auto dialogsWidth = this->dialogsWidth();
	if (_archiveSlide && (!_mainShown || _archiveSlide->size() != QSize(dialogsWidth, height()))) {
		delete _archiveSlide.data();
	}
	_back->moveToLeft(0, 0);
	_back->setVisible(_mainShown && _dialogs->archiveMode());
	if (!_archiveSlide) {
		_back->raise();
	}
	const auto narrow = narrowDialogs();
	_dialogs->setNarrow(narrow);
	const auto tabs = _mainShown && !_dialogs->archiveMode() && !narrow;
	_filterTabs->setVisible(tabs);
	_filterTabs->setGeometry(0, st::dialogsHeaderHeight, dialogsWidth, st::dialogsFiltersHeight);
	const auto listTop = st::dialogsHeaderHeight + (tabs ? st::dialogsFiltersHeight : 0);
	_dialogsScroll->setGeometry(0, listTop, dialogsWidth, height() - listTop);
	_statusList->setGeometry(_dialogsScroll->geometry());
	_dialogs->setMinHeight(_dialogsScroll->height());
	_dialogs->resizeToWidth(dialogsWidth);
	_searchScroll->setGeometry(_dialogsScroll->geometry());
	_results->setMinHeight(_searchScroll->height());
	_results->resizeToWidth(dialogsWidth);
	const auto &padding = st::dialogsPadding;
	const auto searchLeft = _menuButton->width();
	if (_resizeHandle) {
		_resizeHandle->setGeometry(dialogsWidth - 3, 0, 6, height());
		_resizeHandle->setVisible(_mainShown);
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
	_search->setVisible(_mainShown && !_dialogs->archiveMode() && !narrow);
	updateSearchVisibility();
	_menuButton->moveToLeft(narrow ? (dialogsWidth - _menuButton->width()) / 2 : 0, 0);
	_menuButton->setVisible(_mainShown && !_dialogs->archiveMode());
	const auto chat = _history->chat();
	const auto columnAvailable = _mainShown && wideForInfo() && !chat.isEmpty();
	const auto columnShown = columnAvailable && _infoColumnWanted;
	if (columnShown) {
		showInfoColumn(chat);
	} else if (_infoColumn && (!columnAvailable || !_infoColumn->isClosing()
			|| _infoColumn->isHidden() || _infoColumn->chat() != chat)) {
		delete _infoColumn.data();
	}
	const auto columnWidth = columnShown ? (st::infoColumnWidth + st::lineWidth) : 0;
	_history->setInfoShown(columnShown);
	auto chatRect = QRect(
		dialogsWidth + st::lineWidth,
		0,
		width() - dialogsWidth - st::lineWidth - columnWidth,
		height());
	const auto modern = ModernLook() && _mainShown;
	if (modern) {
		// zapfastX's Modern look: the chat floats in a rounded card.
		const auto m = st::modernCardMargin;
		chatRect = chatRect.marginsRemoved(QMargins(m, m, m, m));
	}
	_history->setGeometry(chatRect);
	if (_cardCorners) {
		_cardCorners->setGeometry(chatRect);
		_cardCorners->setVisible(modern);
		_cardCorners->raise();
		if (_resizeHandle) {
			_resizeHandle->raise();
		}
	}
	if (_infoColumn) {
		_infoColumn->setDockGeometry(QRect(width() - st::infoColumnWidth, 0, st::infoColumnWidth, height()));
	}
	update();
}

void MainWindow::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (!_mainShown) {
		return;
	}
	const auto dialogsWidth = _dialogsScroll->width();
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
			u"Archived Chats"_q); // tdesktop: the folder's name
	}
	// Separator and empty history placeholder.
	p.fillRect(dialogsWidth, 0, st::lineWidth, height(), st::shadowFg);
	if (ModernLook() && !_history->isHidden()) {
		// Around the chat's card.
		p.fillRect(QRect(dialogsWidth + st::lineWidth, 0, width() - dialogsWidth - st::lineWidth, height()), st::dialogsBg);
	}
	if (_history->isHidden()) {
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
}

} // namespace Window
