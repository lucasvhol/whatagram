// SPDX-License-Identifier: GPL-3.0-or-later
//
// Link-a-device screen: the pairing QR code and instructions (layout modeled
// on tdesktop's intro/intro_qr.cpp).
#pragma once

#include "ui/rp_widget.h"

namespace Intro {

class Widget final : public Ui::RpWidget {
public:
	explicit Widget(QWidget *parent);

	void setQr(const QString &code);
	void setStatus(const QString &status);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	QImage _qr;
	QString _status;
};

} // namespace Intro
