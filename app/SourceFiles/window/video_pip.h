// SPDX-License-Identifier: GPL-3.0-or-later
//
// Picture in picture: the video goes on in a small window above all others
// while you use the chats. It takes over the viewer's player, so nothing
// restarts. Drag it to move, drag an edge or use the wheel to resize,
// double-click (or the button) to go back to the viewer.
#pragma once

#include "base/object_ptr.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

#include <QtCore/QTimer>
#include <QtGui/QImage>
#include <QtMultimedia/QVideoFrame>

#include <memory>

class QIODevice;
class QMediaPlayer;

namespace Ui {
class IconButton;
} // namespace Ui

namespace Window {

class VideoPip final : public Ui::RpWidget {
public:
	struct Video {
		std::unique_ptr<QIODevice> stream; // must outlive the player's use
		std::unique_ptr<QMediaPlayer> player;
		QImage frame;
		// Back to the viewer, at this position (ms).
		Fn<void(qint64 position)> expand;
	};

	// One at a time: a new video replaces the last. Closes with `owner`.
	static void Open(not_null<QWidget*> owner, Video video);
	static void Close();

	explicit VideoPip(Video video);
	~VideoPip();

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void togglePlay();
	void expand();
	void showControls(bool shown);
	// `width` as for a landscape video; the point at `anchor` (percent of the
	// window) stays where it is.
	void resizeAround(int width, QPoint anchor);
	[[nodiscard]] double landscapeFactor() const;
	void updatePlayIcon();
	[[nodiscard]] QSize sizeForWidth(int width) const;
	[[nodiscard]] QRect progressRect() const;
	[[nodiscard]] Qt::Edges edgesAt(QPoint point) const;
	void seekTo(int x);

	Video _video;
	QImage _image;
	QVideoFrame _frame;
	bool _frameStale = false;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::IconButton> _enlarge;
	object_ptr<Ui::IconButton> _play;
	Ui::Animations::Simple _controls;
	bool _controlsShown = false;
	bool _dragging = false;
	bool _seeking = false;
	QPoint _dragFrom;
	Qt::Edges _resizing;
	int _resizeWidth = 0;
};

} // namespace Window
