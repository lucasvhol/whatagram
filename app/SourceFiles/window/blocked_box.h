// SPDX-License-Identifier: GPL-3.0-or-later
//
// Blocked users (tdesktop's Settings > Privacy > Blocked users): the
// contacts we blocked, each with Unblock.
#pragma once

#include "window/group_boxes.h"

namespace Window {

class BlockedBox final : public LayerPanel {
public:
	BlockedBox(QWidget *parent, not_null<Bridge::Core*> core);

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		QString jid;
		QString name;
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void refresh();
	[[nodiscard]] int visibleRows() const;
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect unblockRect(int index) const;

	const not_null<Bridge::Core*> _core;
	std::vector<Row> _rows;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
};

} // namespace Window
