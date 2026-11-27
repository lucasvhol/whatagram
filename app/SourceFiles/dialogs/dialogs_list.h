// SPDX-License-Identifier: GPL-3.0-or-later
//
// The chat list: fixed-height rows, only visible rows are painted
// (layout adapted from tdesktop dialogs/ui/dialogs_layout.cpp).
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"

#include <QtCore/QTimer>

namespace Bridge {
class Core;
} // namespace Bridge

namespace Dialogs {

class List final : public Ui::RpWidget {
public:
	List(QWidget *parent, not_null<Bridge::Core*> core);

	void refresh();
	void setActive(const QString &chat);
	[[nodiscard]] rpl::producer<QString> chosen() const;
	[[nodiscard]] int count() const;
	// Fills at least the visible area (the scroll shows nothing below).
	void setMinHeight(int height);

	int resizeGetHeight(int newWidth) override;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void paintRow(QPainter &p, const Bridge::Chat &chat, int top, bool active, bool over);
	[[nodiscard]] int rowAt(QPoint point) const;

	const not_null<Bridge::Core*> _core;
	std::vector<Bridge::Chat> _chats;
	QString _active;
	int _over = -1;
	int _minHeight = 0;
	rpl::event_stream<QString> _chosen;
};

} // namespace Dialogs
