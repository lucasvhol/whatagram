// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Forward to…" chooser: a dimmed overlay over the main window with a
// searchable list of chats (a simplified tdesktop ShareBox / PeerListBox).
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class InputField;
class ElasticScroll;
} // namespace Ui

namespace Window {

class ForwardList;

class ForwardBox final : public Ui::RpWidget {
public:
	ForwardBox(QWidget *parent, not_null<Bridge::Core*> core);

	// The chosen chat; the box closes itself afterwards.
	[[nodiscard]] rpl::producer<QString> chosen() const;
	[[nodiscard]] rpl::producer<> closed() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void close();

	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<ForwardList> _list;
	rpl::event_stream<QString> _chosen;
	rpl::event_stream<> _closed;
};

} // namespace Window
