// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"

#include <QtGui/QImage>
#include <QtMultimedia/QCameraDevice>
#include <QtMultimedia/QMediaCaptureSession>

#include <memory>

class QCamera;
class QVideoSink;

namespace Window {

class CameraPreviewWidget final : public Ui::RpWidget {
public:
	CameraPreviewWidget(QWidget *parent, const QCameraDevice &device);
	~CameraPreviewWidget() override;

	void setActive(bool active);
	[[nodiscard]] bool isActive() const { return _active; }

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void hideEvent(QHideEvent *e) override;

private:
	void startCamera();
	void stopCamera();

	QCameraDevice _device;
	std::unique_ptr<QCamera> _camera;
	std::unique_ptr<QVideoSink> _sink;
	QMediaCaptureSession _session;
	QImage _frame;
	bool _active = true;
};

} // namespace Window
