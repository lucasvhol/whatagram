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
	// One step for every pixel: fewer showed as bands around a light box.
	// The panel covers the middle, so only the edge is drawn.
	constexpr auto kSpread = 12;
	const auto outer = panel.adjusted(-kSpread, -kSpread, kSpread, kSpread + 4);
	const auto inner = panel.adjusted(radius, radius, -radius, -radius);
	p.save();
	p.setClipRegion(QRegion(outer).subtracted(inner), Qt::IntersectClip);
	for (auto spread = kSpread; spread > 0; --spread) {
		p.setBrush(QColor(0, 0, 0, 4 + (kSpread - spread) * 2 / 3));
		const auto offset = spread / 3.;
		p.drawRoundedRect(
			QRectF(panel).adjusted(-spread, -spread + offset, spread, spread + offset),
			radius + spread * 0.5,
			radius + spread * 0.5);
	}
	p.restore();
}

void PaintBoxSurface(
		QPainter &p,
		const QRect &fullRect,
		const QRect &panel,
		int radius,
		int headerHeight) {
	p.fillRect(fullRect, st::layerBg);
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
