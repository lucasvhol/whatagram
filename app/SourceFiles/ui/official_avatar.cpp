// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/official_avatar.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <set>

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

namespace {

std::set<QString> &AnnouncementGroups() {
	static auto groups = std::set<QString>();
	return groups;
}

} // namespace

void SetAnnouncementGroups(const QStringList &groups) {
	// Adds only: a list that loads without some community keeps the others.
	for (const auto &group : groups) {
		AnnouncementGroups().insert(group);
	}
}

bool IsAnnouncementGroup(const QString &jid) {
	return AnnouncementGroups().contains(jid);
}

QImage AnnouncementsAvatarImage(int pixels) {
	pixels = std::max(pixels, 1);
	auto image = QImage(pixels, pixels, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	auto p = QPainter(&image);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	// The community-teal of WhatsApp's community UI, darker for contrast.
	p.setBrush(QColor(0x00, 0x8C, 0x7E));
	p.drawEllipse(QRectF(0, 0, pixels, pixels));

	// A megaphone facing right: mouthpiece, flared horn, handle, two waves.
	const auto s = qreal(pixels);
	p.setBrush(Qt::white);
	p.drawRoundedRect(QRectF(s * 0.22, s * 0.42, s * 0.12, s * 0.18), s * 0.03, s * 0.03);
	auto horn = QPainterPath();
	horn.moveTo(s * 0.33, s * 0.43);
	horn.lineTo(s * 0.60, s * 0.28);
	horn.quadTo(s * 0.64, s * 0.26, s * 0.64, s * 0.31);
	horn.lineTo(s * 0.64, s * 0.71);
	horn.quadTo(s * 0.64, s * 0.76, s * 0.60, s * 0.74);
	horn.lineTo(s * 0.33, s * 0.59);
	horn.closeSubpath();
	p.drawPath(horn);
	auto handle = QPainterPath();
	handle.moveTo(s * 0.37, s * 0.60);
	handle.lineTo(s * 0.46, s * 0.64);
	handle.lineTo(s * 0.43, s * 0.76);
	handle.quadTo(s * 0.42, s * 0.79, s * 0.39, s * 0.78);
	handle.lineTo(s * 0.37, s * 0.77);
	handle.closeSubpath();
	p.drawPath(handle);
	auto pen = QPen(Qt::white, s * 0.045, Qt::SolidLine, Qt::RoundCap);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawArc(QRectF(s * 0.58, s * 0.40, s * 0.16, s * 0.22), -50 * 16, 100 * 16);
	p.drawArc(QRectF(s * 0.58, s * 0.33, s * 0.26, s * 0.36), -45 * 16, 90 * 16);
	return image;
}

} // namespace Ui::Whatagram
