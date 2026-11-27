// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>

namespace Ui {
class ElasticScroll;
class IconButton;
class PopupMenu;
} // namespace Ui

namespace Dialogs {
class List;
} // namespace Dialogs

namespace History {
class Widget;
} // namespace History

namespace Intro {
class Widget;
} // namespace Intro

namespace Window {

class MainWindow final : public Ui::RpWidget {
public:
	explicit MainWindow(not_null<Bridge::Core*> core);

	void openChat(const QString &chat);
	void debugShowEmojiPanel();
	void debugShowMessageMenu();
	void debugReplyToLast();
	void debugShowArchive();
	void debugSendFiles(const QStringList &paths);
	void debugShowStickers();
	void debugViewMedia(const QString &id);
	void debugForwardLast();

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void changeEvent(QEvent *e) override;

private:
	void showIntro();
	void showMain();
	void setConnectionStatus(const QString &status);
	void setArchiveMode(bool archive);
	void showChatMenu(const Bridge::Chat &chat, QPoint globalPosition);
	void forwardMessage(const QString &chat, const QString &id);
	void updateGeometries();

	const not_null<Bridge::Core*> _core;
	object_ptr<Intro::Widget> _intro;
	object_ptr<Ui::ElasticScroll> _dialogsScroll;
	QPointer<Dialogs::List> _dialogs;
	base::unique_qptr<Ui::PopupMenu> _chatMenu;
	object_ptr<History::Widget> _history;
	object_ptr<Ui::IconButton> _back;
	QTimer _refreshChats;
	QString _connection;
	bool _mainShown = false;
};

} // namespace Window
