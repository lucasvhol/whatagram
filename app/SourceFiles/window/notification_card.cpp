// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/notification_card.h"

#include "window/notifications.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QFontMetrics>

namespace Window {

void PaintNotificationCard(
		QPainter &p,
		QRect card,
		const NotificationData &data,
		int rightInset) {
	const auto radius = double(st::notifyCardRadius);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		struct ShadowLayer {
			int spread;
			int offsetY;
			int alpha;
		};
		constexpr ShadowLayer kShadows[] = {
			{ 8, 2, 10 },
			{ 5, 2, 16 },
			{ 2, 1, 22 },
		};
		for (const auto &s : kShadows) {
			p.setBrush(QColor(0, 0, 0, s.alpha));
			p.drawRoundedRect(
				QRectF(card).adjusted(-s.spread, -s.spread + s.offsetY, s.spread, s.spread + s.offsetY),
				radius + s.spread * 0.5,
				radius + s.spread * 0.5);
		}
		p.setBrush(st::notificationBg);
		p.setPen(QPen(st::shadowFg->c, st::lineWidth));
		p.drawRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
	}
	const auto &padding = st::notifyPadding;
	const auto size = st::notifyPhotoSize;
	Ui::Whatagram::PaintInitialsUserpic(p, card.x() + padding.left(), card.y() + padding.top(), size, data.chat, data.title);
	const auto left = card.x() + padding.left() + size + padding.left();
	const auto right = card.x() + card.width() - rightInset;
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	p.drawText(left, card.y() + padding.top() + st::semiboldFont->ascent, st::semiboldFont->elided(data.title, right - left));
	// Two lines of preview.
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto textTop = card.y() + padding.top() + st::semiboldFont->height + 4;
	const auto lineWidth = card.x() + card.width() - padding.right() - left;
	auto text = data.text;
	text.replace(u'\n', u' ');
	const auto metrics = QFontMetrics(st::normalFont->f);
	auto first = text;
	auto rest = QString();
	if (metrics.horizontalAdvance(text) > lineWidth) {
		auto cut = text.size();
		while (cut > 0 && metrics.horizontalAdvance(text.left(cut)) > lineWidth) {
			--cut;
		}
		const auto space = text.lastIndexOf(u' ', cut);
		if (space > cut / 2) {
			cut = space;
		}
		first = text.left(cut);
		rest = text.mid(cut).trimmed();
	}
	p.drawText(left, textTop + st::normalFont->ascent, first);
	if (!rest.isEmpty()) {
		p.drawText(
			left,
			textTop + st::normalFont->height + st::normalFont->ascent,
			st::normalFont->elided(rest, lineWidth));
	}
}

} // namespace Window
