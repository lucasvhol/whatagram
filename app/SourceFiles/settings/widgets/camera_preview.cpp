// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/camera_preview.h"

#include "styles/palette.h"
#include "styles/style_basic.h"
#include "ui/helpers.h"
#include "ui/painter.h"

#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>

#include <algorithm>

namespace Window {

CameraPreviewWidget::CameraPreviewWidget(QWidget *parent, const QCameraDevice &device)
: RpWidget(parent)
, _device(device) {
	resize(280, 158);
	if (_device.isNull()) {
		_active = false;
		return;
	}
	setCursor(style::cur_pointer);
	startCamera();
}

CameraPreviewWidget::~CameraPreviewWidget() {
	stopCamera();
}

int CameraPreviewWidget::resizeGetHeight(int newWidth) {
	return std::clamp(newWidth * 9 / 16, style::ConvertScale(140), style::ConvertScale(220));
}

void CameraPreviewWidget::setActive(bool active) {
	if (_device.isNull() || _active == active) {
		return;
	}
	_active = active;
	if (_active) {
		startCamera();
	} else {
		stopCamera();
	}
	update();
}

void CameraPreviewWidget::startCamera() {
	if (_device.isNull() || _camera) {
		return;
	}
	_camera = std::make_unique<QCamera>(_device);
	_sink = std::make_unique<QVideoSink>();
	_session.setCamera(_camera.get());
	_session.setVideoSink(_sink.get());
	connect(_sink.get(), &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
		auto copy = frame;
		const auto img = copy.toImage();
		if (!img.isNull()) {
			_frame = img.mirrored(true, false);
			update();
		}
	});
	_camera->start();
}

void CameraPreviewWidget::stopCamera() {
	if (_camera) {
		_camera->stop();
		_session.setCamera(nullptr);
		_session.setVideoSink(nullptr);
		_camera.reset();
		_sink.reset();
	}
	_frame = QImage();
}

void CameraPreviewWidget::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && !_device.isNull()) {
		setActive(!_active);
	}
}

void CameraPreviewWidget::hideEvent(QHideEvent *e) {
	if (_active && _camera) {
		setActive(false);
	}
	RpWidget::hideEvent(e);
}

void CameraPreviewWidget::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	auto path = QPainterPath();
	path.addRoundedRect(rect(), 8, 8);
	p.setClipPath(path);
	p.fillRect(rect(), st::windowBgOver);
	if (_device.isNull()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect(), Qt::AlignCenter, u"No camera available"_q);
		return;
	}
	if (!_active) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect(), Qt::AlignCenter, u"Camera preview paused \u2014 click to start"_q);
		return;
	}
	if (_frame.isNull()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect(), Qt::AlignCenter, u"Starting camera\u2026"_q);
		return;
	}
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(rect(), _frame, Ui::Whatagram::CoverSourceRect(_frame.size(), size()));

	// Subtle bottom hint badge to stop preview.
	const auto hint = u"Click to stop"_q;
	const auto badgeW = st::normalFont->width(hint) + style::ConvertScale(16);
	const auto badgeH = style::ConvertScale(22);
	const auto badge = QRect(
		width() - badgeW - style::ConvertScale(8),
		height() - badgeH - style::ConvertScale(8),
		badgeW,
		badgeH);
	auto bg = st::boxBg->c;
	bg.setAlpha(185);
	p.setPen(Qt::NoPen);
	p.setBrush(bg);
	p.drawRoundedRect(badge, badgeH / 2., badgeH / 2.);
	p.setFont(st::normalFont);
	p.setPen(st::windowBoldFg);
	p.drawText(badge, Qt::AlignCenter, hint);
}

} // namespace Window
