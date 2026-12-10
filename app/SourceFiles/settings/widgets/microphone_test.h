// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"

#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QAudioFormat>

#include <memory>

class QAudioSource;
class QIODevice;

namespace Window {

class MicTestWidget final : public Ui::RpWidget {
public:
	MicTestWidget(QWidget *parent, const QAudioDevice &device);
	~MicTestWidget() override;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	QAudioFormat _format;
	std::unique_ptr<QAudioSource> _source;
	QIODevice *_io = nullptr;
	double _level = 0.;
	double _peakHold = 0.;
	bool _unavailable = false;
};

} // namespace Window
