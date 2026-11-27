// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_window.h"

#include "dialogs/dialogs_list.h"
#include "history/history_widget.h"
#include "intro/intro_widget.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

namespace Window {
namespace {

// History sync can change the chat list many times a second; repaint at most
// this often.
constexpr auto kChatsRefreshDelay = 80;

} // namespace

MainWindow::MainWindow(not_null<Bridge::Core*> core)
: RpWidget(nullptr)
, _core(core)
, _intro(this)
, _dialogsScroll(this)
, _history(this, core) {
	setWindowTitle(u"Telezap"_q);
	setMinimumSize(st::windowMinWidth, st::windowMinHeight);
	resize(st::windowDefaultWidth, st::windowDefaultHeight);

	_dialogs = _dialogsScroll->setOwnedWidget(
		object_ptr<Dialogs::List>(_dialogsScroll.data(), core));
	_dialogs->chosen() | rpl::on_next([=](QString chat) {
		openChat(chat);
	}, lifetime());

	_refreshChats.setSingleShot(true);
	connect(&_refreshChats, &QTimer::timeout, [=] {
		_dialogs->refresh();
		if (!_mainShown && _dialogs->count() > 0) {
			showMain();
		}
	});

	_core->linkUpdates() | rpl::on_next([=](Bridge::LinkUpdate update) {
		using Bridge::Link;
		switch (update.state) {
		case Link::Starting: setConnectionStatus(u"Starting..."_q); break;
		case Link::Qr:
			showIntro();
			_intro->setQr(update.payload);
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
	}, lifetime());
	_core->presence() | rpl::on_next([=](Bridge::Presence update) {
		_history->presence(update);
	}, lifetime());
	_core->syncProgress() | rpl::on_next([=](int progress) {
		setConnectionStatus((progress < 100)
			? u"Syncing chats... %1%"_q.arg(progress)
			: QString());
	}, lifetime());

	// Cached chats render immediately, before the network is up.
	_dialogs->refresh();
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
	if (!_history->chat().isEmpty()) {
		_history->show();
	}
	_dialogs->refresh();
	updateGeometries();
}

void MainWindow::setConnectionStatus(const QString &status) {
	_connection = status;
	update(0, 0, st::dialogsWidth, st::dialogsHeaderHeight);
}

void MainWindow::openChat(const QString &chat) {
	const auto chats = _core->chats(0, 5000);
	const auto i = ranges::find(chats, chat, &Bridge::Chat::id);
	const auto title = (i != end(chats) && !i->title.isEmpty())
		? i->title
		: Ui::Telezap::FallbackTitle(chat);
	const auto group = (i != end(chats)) && (i->kind == 1);
	_history->showChat(chat, title, group);
	updateGeometries();
}

void MainWindow::debugReplyToLast() {
	_history->debugReplyToLast();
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
		_core->setActive(isActiveWindow());
		if (isActiveWindow()) {
			if (const auto chat = _history->chat(); !chat.isEmpty()) {
				_core->markRead(chat);
			}
		}
	}
	RpWidget::changeEvent(e);
}

void MainWindow::updateGeometries() {
	_intro->setGeometry(rect());
	const auto dialogsWidth = std::clamp(
		width() / 3,
		st::dialogsMinWidth,
		st::dialogsWidth);
	_dialogsScroll->setGeometry(
		0,
		st::dialogsHeaderHeight,
		dialogsWidth,
		height() - st::dialogsHeaderHeight);
	_dialogs->setMinHeight(_dialogsScroll->height());
	_dialogs->resizeToWidth(dialogsWidth);
	_history->setGeometry(
		dialogsWidth + st::lineWidth,
		0,
		width() - dialogsWidth - st::lineWidth,
		height());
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
	p.setFont(st::dialogsHeaderFont);
	p.setPen(_connection.isEmpty() ? st::windowBoldFg : st::windowSubTextFg);
	p.drawText(
		QRect(st::dialogsPadding.left(), 0, dialogsWidth - 2 * st::dialogsPadding.left(), st::dialogsHeaderHeight),
		Qt::AlignVCenter | Qt::AlignLeft,
		_connection.isEmpty() ? u"Chats"_q : _connection);
	// Separator and empty history placeholder.
	p.fillRect(dialogsWidth, 0, st::lineWidth, height(), st::shadowFg);
	if (_history->isHidden()) {
		const auto r = QRect(dialogsWidth + st::lineWidth, 0, width() - dialogsWidth - st::lineWidth, height());
		p.fillRect(r, st::historyBg);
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
