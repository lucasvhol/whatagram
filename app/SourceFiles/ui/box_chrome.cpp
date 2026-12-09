// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/box_chrome.h"

#include "ui/painter.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtGui/QLinearGradient>
#include <QtGui/QPainter>

namespace Ui::Whatagram {

void PaintPanelShadow(QPainter &p, const QRect &panel, int radius) {
	if (panel.isEmpty()) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	struct Layer {
		int spread;
		int offsetY;
		int alpha;
	};
	constexpr Layer kLayers[] = {
		{ 12, 4, 14 },
		{ 8, 3, 20 },
		{ 4, 2, 26 },
		{ 1, 1, 32 },
	};
	for (const auto &layer : kLayers) {
		p.setBrush(QColor(0, 0, 0, layer.alpha));
		const auto r = QRectF(panel).adjusted(
			-layer.spread,
			-layer.spread + layer.offsetY,
			layer.spread,
			layer.spread + layer.offsetY);
		p.drawRoundedRect(r, radius + layer.spread * 0.5, radius + layer.spread * 0.5);
	}
}

namespace {
bool LayerDimSuppressed = false;
int LayerDimsSkippedCount = 0;
} // namespace

void SetLayerDimSuppressed(bool suppressed) {
	LayerDimSuppressed = suppressed;
}

int LayerDimsSkipped() {
	return LayerDimsSkippedCount;
}

void PaintBoxSurface(
		QPainter &p,
		const QRect &fullRect,
		const QRect &panel,
		int radius,
		int headerHeight) {
	if (LayerDimSuppressed) {
		++LayerDimsSkippedCount;
	} else {
		p.fillRect(fullRect, st::layerBg);
	}
	PaintPanelShadow(p, panel, radius);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, radius, radius);
	}
	if (headerHeight > 0) {
		p.fillRect(
			panel.x(),
			panel.y() + headerHeight - st::lineWidth,
			panel.width(),
			st::lineWidth,
			st::shadowFg);
	}
}

void PaintEdgeShadow(QPainter &p, const QRect &rect, bool fromLeft) {
	if (rect.isEmpty()) {
		return;
	}
	auto gradient = QLinearGradient(
		fromLeft ? rect.left() : rect.right() + 1,
		0,
		fromLeft ? rect.right() + 1 : rect.left(),
		0);
	gradient.setColorAt(0., QColor(0, 0, 0, 56));
	gradient.setColorAt(0.45, QColor(0, 0, 0, 18));
	gradient.setColorAt(1., QColor(0, 0, 0, 0));
	p.fillRect(rect, gradient);
}

} // namespace Ui::Whatagram
