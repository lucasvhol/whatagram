// SPDX-License-Identifier: GPL-3.0-or-later
//
// A group's requests to join (WhatsApp's "Pending requests", for admins of
// groups that approve new members): each with Approve and Dismiss.
#pragma once

#include "window/group_boxes.h"

namespace Window {

class JoinRequestsBox final : public LayerPanel {
public:
	JoinRequestsBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		QString jid;
		QString name;
		QString when;
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void apply(const Bridge::JoinRequests &requests);
	void answer(const QStringList &members, bool approve);
	[[nodiscard]] int visibleRows() const;
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect approveRect(int index) const;
	[[nodiscard]] QRect dismissRect(int index) const;

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	std::vector<Row> _rows;
	bool _loading = true;
	object_ptr<Ui::RoundButton> _approveAll;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
};

} // namespace Window
