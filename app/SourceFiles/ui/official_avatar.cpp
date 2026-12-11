// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/official_avatar.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

namespace Ui::Whatagram {

bool IsOfficialAccount(const QString &jid) {
	return jid == QStringLiteral("0@s.whatsapp.net");
}

QImage OfficialAvatarImage(int pixels) {
	pixels = std::max(pixels, 1);
	auto image = QImage(pixels, pixels, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x1F, 0xA8, 0x55));
	p.drawEllipse(QRectF(0, 0, pixels, pixels));

	// A rounded speech bubble with a tail at the bottom left, and three dots.
	const auto s = qreal(pixels);
	const auto body = QRectF(s * 0.24, s * 0.27, s * 0.52, s * 0.38);
	auto bubble = QPainterPath();
	bubble.addRoundedRect(body, s * 0.10, s * 0.10);
	auto tail = QPainterPath();
	tail.moveTo(s * 0.33, body.bottom() - s * 0.02);
	tail.lineTo(s * 0.29, s * 0.76);
	tail.lineTo(s * 0.46, body.bottom() - s * 0.02);
	tail.closeSubpath();
	p.setBrush(Qt::white);
	p.drawPath((bubble + tail).simplified());

	const auto r = s * 0.035;
	p.setBrush(QColor(0x1F, 0xA8, 0x55));
	for (const auto x : { 0.38, 0.50, 0.62 }) {
		p.drawEllipse(QPointF(s * x, body.center().y()), r, r);
	}
	return image;
}

} // namespace Ui::Whatagram
