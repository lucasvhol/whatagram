// SPDX-License-Identifier: GPL-3.0-or-later
//
// Starred messages across all chats (WhatsApp's starred list) in a layer,
// laid out like the chat list's message search results; clicking one
// shows it in its chat.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace Dialogs {
class SearchResults;
} // namespace Dialogs

namespace Window {

class StarredBox final : public Ui::RpWidget {
public:
	StarredBox(QWidget *parent, not_null<Bridge::Core*> core);

	// (chat, message id); the box closes itself.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> chosen() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void close();

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<Dialogs::SearchResults> _list;
	object_ptr<Ui::IconButton> _close;
	rpl::event_stream<std::pair<QString, QString>> _chosen;
};

} // namespace Window
