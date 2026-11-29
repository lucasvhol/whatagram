// SPDX-License-Identifier: GPL-3.0-or-later
//
// A profile photo in full size (WhatsApp's "View photo"): the small one at
// once, then the full image from WhatsApp. Click or Esc closes it.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"

namespace Window {

class PhotoView final : public Ui::RpWidget {
public:
	PhotoView(QWidget *parent, not_null<Bridge::Core*> core, const QString &jid, const QString &title);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	void close();

	QString _title;
	QImage _image;
	bool _full = false;
	bool _failed = false;
};

} // namespace Window
