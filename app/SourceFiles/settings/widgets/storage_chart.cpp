// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/storage_chart.h"

#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/painter.h"

#include <algorithm>
#include <numeric>

namespace Window {
namespace {

QString FormatBytes(int64_t bytes) {
	return (bytes >= (int64_t(1) << 30))
		? u"%1 GB"_q.arg(bytes / double(int64_t(1) << 30), 0, 'f', 1)
		: u"%1 MB"_q.arg(bytes / double(1 << 20), 0, 'f', 1);
}

} // namespace

StorageChartWidget::StorageChartWidget(QWidget *parent)
: RpWidget(parent) {
	resize(280, style::ConvertScale(176));
}

void StorageChartWidget::setSlices(std::vector<Slice> slices, bool loading) {
	_slices = std::move(slices);
	_loading = loading;
	update();
}

QColor StorageChartWidget::CategoryColor(int category) {
	switch (category) {
	case 0: return QColor(0x40, 0xA7, 0xE3); // Photos
	case 1: return QColor(0x8C, 0x7A, 0xE6); // Videos
	case 2: return QColor(0x4C, 0xAF, 0x50); // Voice
	case 3: return QColor(0xFF, 0x98, 0x00); // Audio
	case 4: return QColor(0xE5, 0x5A, 0x4E); // Documents
	case 5: return QColor(0x26, 0xA6, 0x9A); // Stickers
	default: return st::windowSubTextFg->c;   // Other
	}
}

QString StorageChartWidget::CategoryLabel(int category) {
	switch (category) {
	case 0: return u"Photos"_q;
	case 1: return u"Videos"_q;
	case 2: return u"Voice messages"_q;
	case 3: return u"Audio"_q;
	case 4: return u"Documents"_q;
	case 5: return u"Stickers"_q;
	default: return u"Other cached media"_q;
	}
}

int StorageChartWidget::resizeGetHeight(int newWidth) {
	return style::ConvertScale(176);
}

void StorageChartWidget::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);

	const auto size = style::ConvertScale(136);
	const auto thickness = style::ConvertScale(14);
	const auto ringRect = QRectF(
		(width() - size) / 2.,
		(height() - size) / 2.,
		size,
		size);

	const auto totalBytes = std::accumulate(
		_slices.begin(),
		_slices.end(),
		int64_t(0),
		[](int64_t acc, const Slice &s) { return acc + s.bytes; });

	if (_loading || totalBytes <= 0) {
		p.setPen(QPen(st::windowBgOver->c, thickness, Qt::SolidLine, Qt::RoundCap));
		p.setBrush(Qt::NoBrush);
		p.drawArc(ringRect, 0, 360 * 16);
	} else {
		auto startAngle = 90 * 16;
		for (const auto &slice : _slices) {
			if (slice.bytes <= 0) {
				continue;
			}
			const auto span = std::max(
				int(std::llround((slice.bytes / double(totalBytes)) * 360. * 16.)),
				2 * 16);
			auto c = slice.color;
			if (!slice.selected) {
				c.setAlpha(90);
			}
			p.setPen(QPen(c, thickness, Qt::SolidLine, Qt::FlatCap));
			p.setBrush(Qt::NoBrush);
			p.drawArc(ringRect, startAngle, -span);
			startAngle -= span;
		}
	}

	const auto centerText = _loading ? u"Scanning\u2026"_q : FormatBytes(totalBytes);
	const auto totalFiles = std::accumulate(
		_slices.begin(),
		_slices.end(),
		int64_t(0),
		[](int64_t acc, const Slice &s) { return acc + s.files; });
	const auto subText = _loading
		? u"Calculating cache"_q
		: u"%1 files"_q.arg(totalFiles);

	p.setFont(st::forwardTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		ringRect.adjusted(0, -style::ConvertScale(10), 0, -style::ConvertScale(10)),
		Qt::AlignCenter,
		centerText);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		ringRect.adjusted(0, style::ConvertScale(14), 0, style::ConvertScale(14)),
		Qt::AlignCenter,
		subText);
}

} // namespace Window
