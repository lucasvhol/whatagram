// SPDX-License-Identifier: GPL-3.0-or-later
//
// Link-a-device screen: the pairing QR code and instructions (layout modeled
// on tdesktop's intro/intro_qr.cpp).
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/effects/radial_animation.h"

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
	void leaveEventHook(QEvent *e) override;

private:
	void syncSpinner();
	void paintAuthTarget(
		QPainter &p,
		const QRect &box,
		bool showPair,
		const QString &pairCode);

	QImage _qr;
	QString _status;
	QString _pairCode;
	QString _fadePairCode;
	bool _fadingOutPair = false;
	bool _linkOver = false;
	mutable QRect _linkRect;
	Ui::InfiniteRadialAnimation _spinner;
	Ui::Animations::Simple _modeFade;
	Ui::Animations::Simple _linkHoverAnim;
	rpl::event_stream<> _phoneLinkClicks;
};

} // namespace Intro
