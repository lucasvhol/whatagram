// SPDX-License-Identifier: GPL-3.0-or-later
//
// The calls of every chat, newest first (WhatsApp's Calls tab): who, which
// way, how long, and a button to call back.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace Window {

class CallsList;

class CallsBox final : public Ui::RpWidget {
public:
	CallsBox(QWidget *parent, not_null<Bridge::Core*> core);

	// (chat, message id); the box closes itself.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> chosen() const;
	// (chat, video); the box closes itself.
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] QRect filterRect(int index) const; // 0 all, 1 missed
	[[nodiscard]] int filterAt(QPoint point) const;
	void reload();
	void updateControls();
	void close();

	const not_null<Bridge::Core*> _core;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<CallsList> _list;
	object_ptr<Ui::IconButton> _close;
	std::vector<Bridge::SearchHit> _calls;
	bool _reloadQueued = false;
	bool _missedOnly = false;
	bool _loaded = false;
	int _overFilter = -1;
	rpl::event_stream<std::pair<QString, QString>> _chosen;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
};

} // namespace Window
