// SPDX-License-Identifier: GPL-3.0-or-later
//
// Link-a-device screen: the pairing QR code and instructions (layout modeled
// on tdesktop's intro/intro_qr.cpp).
#pragma once

#include "ui/rp_widget.h"

#include <rpl/event_stream.h>

namespace Intro {

class Widget final : public Ui::RpWidget {
public:
	explicit Widget(QWidget *parent);

	void setQr(const QString &code);
	void setStatus(const QString &status);
	// "Link with phone number instead": the code to type on the phone.
	void setPairCode(const QString &code);
	// The link under the steps was clicked (QR mode: ask for the number;
	// code mode: back to the QR code).
	[[nodiscard]] rpl::producer<> phoneLinkClicks() const;
	void showQrMode();
	[[nodiscard]] bool pairCodeShown() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	QImage _qr;
	QString _status;
	QString _pairCode;
	mutable QRect _linkRect;
	rpl::event_stream<> _phoneLinkClicks;
};

} // namespace Intro
