// SPDX-License-Identifier: GPL-3.0-or-later
//
// WhatsApp's Status: contacts' statuses (stories) from the last 24 hours.
// StatusBox lists who posted (unseen first, a green ring until seen);
// StatusViewer shows one person's statuses full window, each for a few
// seconds with progress bars on top, as WhatsApp does. Seeing a status
// here sends no view receipt; "seen" is remembered on this computer only.
#pragma once

#include "window/group_boxes.h"

#include <QtCore/QTimer>

namespace Window {

class StatusBox final : public LayerPanel {
public:
	StatusBox(QWidget *parent, not_null<Bridge::Core*> core);

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		QString sender;
		QString name;
		int count = 0;
		int64_t newest = 0;
		bool unseen = false;
		bool mine = false;
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void refresh();
	[[nodiscard]] int visibleRows() const;
	[[nodiscard]] int rowAt(QPoint point) const;

	const not_null<Bridge::Core*> _core;
	std::vector<Row> _rows;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
};

// The Status tab: who posted statuses, in place of the chat list.
class StatusList final : public Ui::RpWidget {
public:
	StatusList(QWidget *parent, not_null<Bridge::Core*> core);

	void refresh();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		QString sender;
		QString name;
		int count = 0;
		int64_t newest = 0;
		bool unseen = false;
		bool mine = false;
	};
	[[nodiscard]] int rowAt(QPoint point) const;

	const not_null<Bridge::Core*> _core;
	std::vector<Row> _rows;
	int _scroll = 0;
	int _over = -1;
};

class StatusViewer final : public Ui::RpWidget {
public:
	StatusViewer(QWidget *parent, not_null<Bridge::Core*> core, const QString &sender);

	// Remembered as seen (on this computer).
	[[nodiscard]] static bool Seen(const QString &id);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	void showAt(int index);
	void next();
	void previous();
	void close();
	void loadImage();
	[[nodiscard]] QRect contentRect() const;

	const not_null<Bridge::Core*> _core;
	const QString _sender;
	std::vector<Bridge::Message> _items;
	int _index = 0;
	QImage _image;
	QTimer _timer;
	crl::time _started = 0;
	QTimer _tick;
	bool _closing = false;
};

} // namespace Window
