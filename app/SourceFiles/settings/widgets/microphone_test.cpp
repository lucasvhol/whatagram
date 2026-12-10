// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/microphone_test.h"

#include "styles/palette.h"
#include "styles/style_basic.h"
#include "ui/painter.h"

#include <QtCore/QIODevice>
#include <QtMultimedia/QAudioSource>

#include <algorithm>
#include <cmath>

namespace Window {

MicTestWidget::MicTestWidget(QWidget *parent, const QAudioDevice &device)
: RpWidget(parent) {
	resize(280, 24);
	if (device.isNull()) {
		_unavailable = true;
		return;
	}
	auto fmt = device.preferredFormat();
	fmt.setSampleFormat(QAudioFormat::Int16);
	if (!device.isFormatSupported(fmt)) {
		fmt = device.preferredFormat();
	}
	_format = fmt;
	_source = std::make_unique<QAudioSource>(device, fmt);
	_io = _source->start();
	if (!_io) {
		_unavailable = true;
		return;
	}
	connect(_io, &QIODevice::readyRead, this, [=] {
		if (!_io) {
			return;
		}
		const auto data = _io->readAll();
		if (data.size() < 2) {
			return;
		}
		auto sumSq = 0.;
		auto count = 0;
		if (_format.sampleFormat() == QAudioFormat::Int16) {
			count = int(data.size() / sizeof(qint16));
			const auto *samples = reinterpret_cast<const qint16*>(data.constData());
			for (auto i = 0; i < count; ++i) {
				const auto s = samples[i] / 32768.;
				sumSq += s * s;
			}
		} else if (_format.sampleFormat() == QAudioFormat::Float) {
			count = int(data.size() / sizeof(float));
			const auto *samples = reinterpret_cast<const float*>(data.constData());
			for (auto i = 0; i < count; ++i) {
				const auto s = double(samples[i]);
				sumSq += s * s;
			}
		}
		const auto rms = count ? std::sqrt(sumSq / count) : 0.;
		// Perceptual curve + silence floor so background hum stays quiet.
		const auto scaled = (rms < 0.008) ? 0. : std::clamp(std::pow(rms * 2.2, 0.72), 0., 1.);
		_level = std::clamp(std::max(scaled, _level * 0.78), 0., 1.);
		_peakHold = std::clamp(std::max(_level, _peakHold * 0.94), 0., 1.);
		update();
	});
}

int MicTestWidget::resizeGetHeight(int newWidth) {
	return style::ConvertScale(26);
}

MicTestWidget::~MicTestWidget() {
	if (_source) {
		_source->stop();
		_source.reset();
	}
}

void MicTestWidget::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	if (_unavailable) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, u"No microphone available"_q);
		return;
	}
	const auto track = QRectF(0, (height() - style::ConvertScale(8)) / 2., width(), style::ConvertScale(8));
	const auto r = track.height() / 2.;
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgOver);
	p.drawRoundedRect(track, r, r);
	if (_level > 0.01) {
		p.setBrush(st::activeButtonBg);
		p.drawRoundedRect(
			QRectF(track.x(), track.y(), std::max(track.height(), track.width() * _level), track.height()),
			r,
			r);
	}
	if (_peakHold > 0.03) {
		const auto peakX = std::clamp(track.x() + track.width() * _peakHold - 2., track.x(), track.right() - 3.);
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(peakX, track.y() - 1, 3., track.height() + 2), 1.5, 1.5);
	}
}

} // namespace Window
