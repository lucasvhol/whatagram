// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "qrcodegen.hpp" // nayuki QR-Code-generator (MIT)
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

namespace Intro {

Widget::Widget(QWidget *parent)
: RpWidget(parent)
, _spinner([=] { update(); }, st::introSpinner) {
	setMouseTracking(true);
	syncSpinner();
}

void Widget::syncSpinner() {
	const auto want = _qr.isNull() && _pairCode.isEmpty() && _status.isEmpty();
	if (want && !anim::Disabled()) {
		if (!_spinner.animating()) {
			_spinner.start();
		}
	} else if (_spinner.animating()) {
		_spinner.stop(anim::type::instant);
	}
}

bool Widget::pairCodeShown() const {
	return !_pairCode.isEmpty();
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
	const auto hadQr = !_qr.isNull();
	_qr = std::move(image);
	_qr.setDevicePixelRatio(ratio);
	_status.clear();
	syncSpinner();
	if (!hadQr && _pairCode.isEmpty() && !anim::Disabled() && isVisible()) {
		_fadingOutPair = false;
		_modeFade.start([=] { update(); }, 0., 1., 180, anim::easeOutCirc);
	}
	update();
}

void Widget::setPairCode(const QString &code) {
	// WhatsApp shows it in two halves: ABCD-EFGH.
	const auto formatted = (code.size() == 8) ? (code.left(4) + u'-' + code.mid(4)) : code;
	const auto changed = _pairCode.isEmpty() && !formatted.isEmpty();
	_pairCode = formatted;
	_status.clear();
	syncSpinner();
	if (changed && !anim::Disabled() && isVisible()) {
		_fadingOutPair = false;
		_fadePairCode.clear();
		_modeFade.start([=] { update(); }, 0., 1., 180, anim::easeOutCirc);
	}
	update();
}

void Widget::showQrMode() {
	const auto hadPair = !_pairCode.isEmpty();
	if (hadPair && !anim::Disabled() && isVisible()) {
		_fadePairCode = std::move(_pairCode);
		_pairCode.clear();
		_fadingOutPair = true;
		_modeFade.start([=] {
			if (!_modeFade.animating()) {
				_fadingOutPair = false;
				_fadePairCode.clear();
			}
			update();
		}, 0., 1., 180, anim::easeOutCirc);
	} else {
		_pairCode.clear();
		_fadingOutPair = false;
		_fadePairCode.clear();
	}
	syncSpinner();
	update();
}

rpl::producer<> Widget::phoneLinkClicks() const {
	return _phoneLinkClicks.events();
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	const auto over = _linkRect.contains(e->pos());
	setCursor(over ? style::cur_pointer : style::cur_default);
	if (_linkOver != over) {
		_linkOver = over;
		if (anim::Disabled()) {
			_linkHoverAnim.stop();
			update();
		} else {
			_linkHoverAnim.start([=] { update(); }, _linkHoverAnim.value(over ? 0. : 1.), over ? 1. : 0., 120, anim::easeOutCirc);
		}
	}
}

void Widget::leaveEventHook(QEvent *e) {
	if (_linkOver) {
		_linkOver = false;
		if (anim::Disabled()) {
			_linkHoverAnim.stop();
			update();
		} else {
			_linkHoverAnim.start([=] { update(); }, _linkHoverAnim.value(1.), 0., 120, anim::easeOutCirc);
		}
	}
}

void Widget::mousePressEvent(QMouseEvent *e) {
	if (_linkRect.contains(e->pos())) {
		_phoneLinkClicks.fire({});
	}
}

void Widget::setStatus(const QString &status) {
	_status = status;
	syncSpinner();
	update();
}

void Widget::paintAuthTarget(
		QPainter &p,
		const QRect &box,
		bool showPair,
		const QString &pairCode) {
	if (showPair && !pairCode.isEmpty()) {
		// The code, large, where the QR code was.
		auto font = st::introTitleFont->f;
		font.setPixelSize(st::introTitleFont->height * 2);
		font.setLetterSpacing(QFont::AbsoluteSpacing, 4.);
		p.setFont(font);
		p.setPen(st::windowBoldFg);
		p.drawText(QRect(0, box.y(), width(), box.height()), Qt::AlignCenter, pairCode);
	} else if (_qr.isNull()) {
		if (_status.isEmpty() && !anim::Disabled()) {
			if (!_spinner.animating()) {
				_spinner.start();
			}
			const auto spinnerSize = st::introSpinner.size;
			const auto pos = QPoint(
				box.x() + (box.width() - spinnerSize.width()) / 2,
				box.y() + (box.height() - spinnerSize.height()) / 2);
			_spinner.draw(p, pos, width());
		} else {
			p.setPen(st::windowSubTextFg);
			p.setFont(st::introTextFont);
			p.drawText(
				box,
				Qt::AlignCenter,
				_status.isEmpty() ? u"Loading..."_q : _status);
		}
	} else {
		p.drawImage(box.topLeft(), _qr);
	}
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);

	const auto columnWidth = std::min(st::introWidth, width());
	const auto left = (width() - columnWidth) / 2;
	auto top = st::introQrTop;

	const auto qrSize = _qr.isNull() ? st::introQrMaxSize : int(_qr.width() / _qr.devicePixelRatio());
	const auto targetBox = QRect((width() - qrSize) / 2, top, qrSize, qrSize);
	if (_modeFade.animating()) {
		const auto t = _modeFade.value(1.);
		if (_fadingOutPair) {
			p.setOpacity(1. - t);
			paintAuthTarget(p, targetBox, true, _fadePairCode);
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, false, {});
		} else if (!_pairCode.isEmpty()) {
			p.setOpacity(1. - t);
			paintAuthTarget(p, targetBox, false, {});
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, true, _pairCode);
		} else {
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, false, {});
		}
		p.setOpacity(1.);
	} else {
		paintAuthTarget(p, targetBox, !_pairCode.isEmpty(), _pairCode);
	}
	top += qrSize + st::introStepSkip * 3;

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, top, columnWidth, st::introTitleFont->height), Qt::AlignHCenter, u"Link Whatagram to WhatsApp"_q);
	top += st::introTitleFont->height + st::introStepSkip * 2;

	const auto code = !_pairCode.isEmpty();
	const QString steps[] = {
		u"1. Open WhatsApp on your phone"_q,
		u"2. Go to Settings > Linked devices"_q,
		code
			? u"3. Tap Link a device > Link with phone number instead"_q
			: u"3. Tap Link a device and scan this code"_q,
	};
	p.setFont(st::introTextFont);
	p.setPen(st::windowFg);
	for (const auto &step : steps) {
		p.drawText(left, top + st::introTextFont->ascent, step);
		top += st::introTextFont->height + st::introStepSkip;
	}
	if (code) {
		p.drawText(left, top + st::introTextFont->ascent, u"4. Enter this code"_q);
		top += st::introTextFont->height + st::introStepSkip;
	}
	{
		// tdesktop's "Log in using phone number" link.
		top += st::introStepSkip;
		const auto text = code ? u"Link with a QR code instead"_q : u"Link with phone number instead"_q;
		const auto w = st::introTextFont->width(text);
		_linkRect = QRect((width() - w) / 2, top, w, st::introTextFont->height);
		const auto linkHover = anim::Disabled()
			? (_linkOver ? 1. : 0.)
			: _linkHoverAnim.value(_linkOver ? 1. : 0.);
		auto linkColor = anim::color(st::windowActiveTextFg->c, st::windowBoldFg->c, 0.14 * linkHover);
		p.setPen(linkColor);
		p.drawText(_linkRect.x(), top + st::introTextFont->ascent, text);
		if (linkHover > 0.) {
			auto underlineColor = linkColor;
			underlineColor.setAlphaF(underlineColor.alphaF() * linkHover);
			p.fillRect(
				_linkRect.x(),
				top + st::introTextFont->ascent + 2,
				w,
				1,
				underlineColor);
		}
		top += st::introTextFont->height + st::introStepSkip;
	}
	if (!_qr.isNull() && !_status.isEmpty()) {
		top += st::introStepSkip;
		p.setPen(st::windowActiveTextFg);
		p.drawText(QRect(left, top, columnWidth, st::introTextFont->height), Qt::AlignHCenter, _status);
	}
}

} // namespace Intro
