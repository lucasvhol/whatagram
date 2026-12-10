// SPDX-License-Identifier: GPL-3.0-or-later
//
// Density transition and native pinch handling adapted from Telegram Desktop.
// See https://github.com/telegramdesktop/tdesktop/blob/0daf093773c00f0b6d499df536ec555edc17b67c/LEGAL
#include "window/shared_media/shared_media_grid_zoom.h"

#include <QtGui/QPainter>
#include <QtGui/QtEvents>

namespace Window::SharedMedia {
namespace {

constexpr auto kFadeDuration = crl::time(200);
constexpr auto kPinchStep = 0.5;

} // namespace

void GridZoom::start(
		QPixmap before,
		QPixmap after,
		QPoint anchor,
		double scale,
		Fn<void()> repaint) {
	stop();
	if (before.isNull() || after.isNull() || anim::Disabled()) {
		return;
	}
	_before = std::move(before);
	_after = std::move(after);
	_anchor = anchor;
	_scale = scale;
	_fade.start(std::move(repaint), 0., 1., kFadeDuration, anim::easeOutCirc);
}

void GridZoom::stop() {
	_fade.stop();
	_before = {};
	_after = {};
}

bool GridZoom::animating() const {
	return _fade.animating();
}

bool GridZoom::paint(QPainter &p, QRect viewport) {
	if (!_fade.animating()) {
		_before = {};
		_after = {};
		return false;
	}
	const auto progress = _fade.value(1.);
	auto paint = [&](const QPixmap &snapshot, double scale, double opacity) {
		if (opacity <= 0.) {
			return;
		}
		p.save();
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.setOpacity(opacity);
		p.translate(_anchor);
		p.scale(scale, scale);
		p.translate(-_anchor);
		p.drawPixmap(viewport, snapshot);
		p.restore();
	};
	const auto inverse = 1. / _scale;
	paint(_after, inverse + (1. - inverse) * progress, progress);
	paint(_before, 1. + (_scale - 1.) * progress, 1. - progress);
	return true;
}

bool GridZoom::handleGesture(QNativeGestureEvent *e, Fn<void(int)> step) {
	if (e->gestureType() == Qt::BeginNativeGesture) {
		_pinch = 0.;
	}
	if (e->gestureType() != Qt::ZoomNativeGesture) {
		return false;
	}
	_pinch += e->value();
	while (_pinch >= kPinchStep) {
		_pinch -= kPinchStep;
		step(1);
	}
	while (_pinch <= -kPinchStep) {
		_pinch += kPinchStep;
		step(-1);
	}
	return true;
}

} // namespace Window::SharedMedia
