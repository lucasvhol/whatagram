// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "qrcodegen.hpp" // nayuki QR-Code-generator (MIT)
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

namespace Intro {

Widget::Widget(QWidget *parent) : RpWidget(parent) {
}

void Widget::setQr(const QString &code) {
	// Plain square modules with a quiet zone. lib_qr's stylized generator
	// (rounded dots, blank center for a logo) did not decode with OpenCV's
	// detector, and the pairing code must scan reliably on any phone.
	using qrcodegen::QrCode;
	const auto qr = QrCode::encodeText(code.toUtf8().constData(), QrCode::Ecc::MEDIUM);
	const auto modules = qr.getSize();
	constexpr auto kQuiet = 4;
	const auto total = modules + 2 * kQuiet;
	const auto ratio = style::DevicePixelRatio();
	auto pixel = st::introQrPixel;
	while (pixel > 2 && total * pixel > st::introQrMaxSize) {
		--pixel;
	}
	const auto side = total * pixel * ratio;
	auto image = QImage(side, side, QImage::Format_RGB32);
	image.fill(st::windowBg->c);
	{
		auto p = QPainter(&image);
		const auto cell = pixel * ratio;
		for (auto y = 0; y != modules; ++y) {
			for (auto x = 0; x != modules; ++x) {
				if (qr.getModule(x, y)) {
					p.fillRect((x + kQuiet) * cell, (y + kQuiet) * cell, cell, cell, Qt::black);
				}
			}
		}
	}
	_qr = std::move(image);
	_qr.setDevicePixelRatio(ratio);
	_status.clear();
	update();
}

void Widget::setStatus(const QString &status) {
	_status = status;
	update();
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);

	const auto columnWidth = std::min(st::introWidth, width());
	const auto left = (width() - columnWidth) / 2;
	auto top = st::introQrTop;

	const auto qrSize = _qr.isNull() ? st::introQrMaxSize : int(_qr.width() / _qr.devicePixelRatio());
	if (_qr.isNull()) {
		p.setPen(st::windowSubTextFg);
		p.setFont(st::introTextFont);
		p.drawText(
			QRect((width() - qrSize) / 2, top, qrSize, qrSize),
			Qt::AlignCenter,
			_status.isEmpty() ? u"Loading..."_q : _status);
	} else {
		p.drawImage((width() - qrSize) / 2, top, _qr);
	}
	top += qrSize + st::introStepSkip * 3;

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, top, columnWidth, st::introTitleFont->height), Qt::AlignHCenter, u"Link Whatagram to WhatsApp"_q);
	top += st::introTitleFont->height + st::introStepSkip * 2;

	const QString steps[] = {
		u"1. Open WhatsApp on your phone"_q,
		u"2. Go to Settings > Linked devices"_q,
		u"3. Tap Link a device and scan this code"_q,
	};
	p.setFont(st::introTextFont);
	p.setPen(st::windowFg);
	for (const auto &step : steps) {
		p.drawText(left, top + st::introTextFont->ascent, step);
		top += st::introTextFont->height + st::introStepSkip;
	}
	if (!_qr.isNull() && !_status.isEmpty()) {
		top += st::introStepSkip;
		p.setPen(st::windowActiveTextFg);
		p.drawText(QRect(left, top, columnWidth, st::introTextFont->height), Qt::AlignHCenter, _status);
	}
}

} // namespace Intro
