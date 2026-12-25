// SPDX-License-Identifier: GPL-3.0-or-later
//
// Something small that moves all the time over content that does not (snow
// over a conversation). A transparent widget cannot repaint alone: Qt paints
// everything beneath it again, and a list paints all of its rows for a few
// scattered spots, so each frame cost as much as drawing the whole chat.
//
// This keeps a copy of what was painted beneath the widget, taken as it is
// painted. A frame puts the copy back where the particles were, draws them
// where they are now, and shows those spots: the content is not asked to
// paint. When the content does change, Qt repaints it as always, and that
// part of the copy with it.
#pragma once

#include <QtCore/QPointer>
#include <QtGui/QImage>
#include <QtGui/QRegion>

class QPainter;
class QWidget;

namespace Ui {

class LiveLayer final {
public:
	explicit LiveLayer(not_null<QWidget*> widget);

	// From the widget's paintEvent, before it draws what moves: `region` of
	// it has just been painted beneath.
	void keep(QPainter &p, const QRegion &region);

	// Draws `region` of the widget again: what is beneath, then `paint`,
	// then what other widgets have above it. Asks Qt for a usual repaint
	// where that is not possible.
	void repaint(const QRegion &region, const Fn<void(QPainter&)> &paint);

	// Shows what every layer has drawn: once a frame, however many moved.
	static void Flush();

	// Something that takes the whole mouse (Settings, a box, the menu) is
	// over all of it: no one looks at what moves.
	[[nodiscard]] bool covered() const;

	void forget();

	// For tests: how many repaints did without Qt's.
	[[nodiscard]] int direct() const {
		return _direct;
	}

private:
	template <typename Callback>
	void enumerateAbove(Callback &&callback) const;
	[[nodiscard]] QImage *target() const;
	[[nodiscard]] bool actual(const QImage *image) const;

	const not_null<QWidget*> _widget;
	QImage _below; // a pixel for each of the window's
	QRegion _known; // the part of it that is right, in the window's pixels
	QRect _area; // where it is, in the window's pixels
	QPoint _origin; // the widget in its window
	qreal _ratio = 1.;
	int _direct = 0;

};

} // namespace Ui
