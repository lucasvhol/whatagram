// SPDX-License-Identifier: GPL-3.0-or-later
//
// A profile photo in full size (WhatsApp's "View photo"): the small one at
// once, then the full image from WhatsApp. Click or Esc closes it.
#pragma once

#include "base/object_ptr.h"
#include "bridge/bridge.h"
#include "ui/rp_widget.h"

namespace Ui {
class IconButton;
} // namespace Ui

namespace Window {

class PhotoView final : public Ui::RpWidget {
public:
	PhotoView(QWidget *parent, not_null<Bridge::Core*> core, const QString &jid, const QString &title);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect fitRect() const;
	[[nodiscard]] QRect imageRect() const;
	[[nodiscard]] double fitScale() const;
	void setZoom(double zoom, QPointF around);
	void copy();
	void save();
	void close();

	QString _jid;
	QString _title;
	QImage _image;
	bool _full = false;
	bool _failed = false;
	double _zoom = 0.;
	QPointF _pan;
	bool _panning = false;
	QPoint _panStart;
	QPointF _panFrom;
	object_ptr<Ui::IconButton> _copyButton;
	object_ptr<Ui::IconButton> _saveButton;
	object_ptr<Ui::IconButton> _closeButton;
};

} // namespace Window
