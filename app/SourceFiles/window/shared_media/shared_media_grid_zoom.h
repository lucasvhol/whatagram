// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/effects/animations.h"

#include <QtGui/QPixmap>

class QNativeGestureEvent;
class QPainter;

namespace Window::SharedMedia {

class GridZoom final {
public:
	void start(QPixmap before, QPixmap after, QPoint anchor, double scale, Fn<void()> repaint);
	void stop();
	[[nodiscard]] bool animating() const;
	[[nodiscard]] bool paint(QPainter &p, QRect viewport);
	bool handleGesture(QNativeGestureEvent *e, Fn<void(int)> step);

private:
	Ui::Animations::Simple _fade;
	QPixmap _before;
	QPixmap _after;
	QPoint _anchor;
	double _scale = 1.;
	double _pinch = 0.;
};

} // namespace Window::SharedMedia
