// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/theme_preview.h"

#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/painter.h"

#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Window {
namespace {

struct PreviewColors {
	QColor dialogsBg;
	QColor selectedBg;
	QColor chatBg1;
	QColor chatBg2;
	QColor inBubble;
	QColor outBubble;
	QColor text;
	QColor accent;
};

PreviewColors ColorsFor(Theme::Kind kind) {
	switch (kind) {
	case Theme::Kind::WhatsAppLight:
		return { QColor(0xff, 0xff, 0xff), QColor(0xf0, 0xf2, 0xf5), QColor(0xf5, 0xf1, 0xeb), QColor(0xeb, 0xe4, 0xd9), QColor(0xff, 0xff, 0xff), QColor(0xd9, 0xfd, 0xd3), QColor(0x11, 0x1b, 0x21), QColor(0x1d, 0xaa, 0x61) };
	case Theme::Kind::WhatsAppDark:
		return { QColor(0x11, 0x1b, 0x21), QColor(0x20, 0x2c, 0x33), QColor(0x0e, 0x18, 0x15), QColor(0x13, 0x20, 0x1c), QColor(0x1e, 0x2b, 0x32), QColor(0x00, 0x5c, 0x4b), QColor(0xe9, 0xed, 0xef), QColor(0x06, 0xcf, 0x9c) };
	case Theme::Kind::Green:
		return { QColor(0x16, 0x17, 0x17), QColor(0x22, 0x25, 0x25), QColor(0x16, 0x17, 0x17), QColor(0x1d, 0x1f, 0x1f), QColor(0x24, 0x26, 0x26), QColor(0x14, 0x4d, 0x37), QColor(0xe9, 0xed, 0xef), QColor(0x21, 0xc0, 0x63) };
	case Theme::Kind::Day:
		return { QColor(0xff, 0xff, 0xff), QColor(0xef, 0xf4, 0xf9), QColor(0xd8, 0xe7, 0xd0), QColor(0xc4, 0xdc, 0xcf), QColor(0xff, 0xff, 0xff), QColor(0xef, 0xfd, 0xde), QColor(0x18, 0x22, 0x2d), QColor(0x3a, 0x89, 0xd8) };
	case Theme::Kind::OceanDusk:
		return { QColor(0x1d, 0x2b, 0x3a), QColor(0x27, 0x3a, 0x4e), QColor(0x18, 0x24, 0x32), QColor(0x20, 0x30, 0x42), QColor(0x24, 0x34, 0x47), QColor(0x2b, 0x54, 0x7e), QColor(0xe8, 0xf1, 0xf8), QColor(0x5e, 0xb5, 0xf7) };
	case Theme::Kind::Night:
		return { QColor(0x17, 0x21, 0x2b), QColor(0x2b, 0x52, 0x78), QColor(0x0f, 0x1b, 0x27), QColor(0x16, 0x29, 0x3a), QColor(0x18, 0x25, 0x33), QColor(0x2b, 0x52, 0x78), QColor(0xf5, 0xf5, 0xf5), QColor(0x6a, 0xb3, 0xf3) };
	case Theme::Kind::Christmas:
		return { QColor(0x0f, 0x1a, 0x16), QColor(0x1c, 0x32, 0x29), QColor(0x0b, 0x18, 0x13), QColor(0x1d, 0x10, 0x14), QColor(0x1a, 0x2b, 0x24), QColor(0x7a, 0x1f, 0x2b), QColor(0xf4, 0xf0, 0xe6), QColor(0xf0, 0xc7, 0x5e) };
	case Theme::Kind::NewYear:
		return { QColor(0x0c, 0x10, 0x20), QColor(0x1a, 0x22, 0x40), QColor(0x0a, 0x0d, 0x1a), QColor(0x1a, 0x1c, 0x3a), QColor(0x1b, 0x21, 0x38), QColor(0x2b, 0x30, 0x7a), QColor(0xf2, 0xf4, 0xff), QColor(0xf0, 0xc7, 0x5e) };
	case Theme::Kind::Valentine:
		return { QColor(0x1a, 0x10, 0x15), QColor(0x34, 0x1a, 0x26), QColor(0x16, 0x0c, 0x11), QColor(0x2b, 0x0f, 0x1b), QColor(0x2b, 0x1a, 0x23), QColor(0x8c, 0x2d, 0x55), QColor(0xfc, 0xec, 0xf2), QColor(0xff, 0xad, 0xc6) };
	case Theme::Kind::Halloween:
		return { QColor(0x13, 0x0e, 0x19), QColor(0x2b, 0x1d, 0x36), QColor(0x11, 0x0c, 0x16), QColor(0x24, 0x14, 0x0a), QColor(0x23, 0x19, 0x2b), QColor(0x4f, 0x2a, 0x73), QColor(0xf9, 0xf1, 0xe7), QColor(0xff, 0xae, 0x42) };
	}
	return {};
}

void PaintCard(QPainter &p, QRect r, Theme::Kind kind) {
	const auto c = ColorsFor(kind);
	auto hq = PainterHighQualityEnabler(p);

	const auto sidebarW = std::max(int(r.width() * 0.30), 20);
	const auto sidebar = QRect(r.x(), r.y(), sidebarW, r.height());
	const auto chat = QRect(r.x() + sidebarW, r.y(), r.width() - sidebarW, r.height());

	// Sidebar (chat list + selected row + accent unread badge).
	p.fillRect(sidebar, c.dialogsBg);
	const auto rowH = std::max(r.height() / 3, 14);
	p.fillRect(QRect(sidebar.x(), sidebar.y() + rowH, sidebarW, rowH), c.selectedBg);
	auto lineColor = c.text;
	lineColor.setAlphaF(0.45);
	p.setPen(Qt::NoPen);
	for (auto row = 0; row < 3; ++row) {
		const auto ry = sidebar.y() + row * rowH + (rowH - 6) / 2;
		p.setBrush(row == 1 ? c.accent : lineColor);
		p.drawRoundedRect(QRectF(sidebar.x() + 5, ry, sidebarW - 14, 4), 2, 2);
	}

	// Conversation background gradient.
	auto grad = QLinearGradient(chat.topLeft(), chat.bottomRight());
	grad.setColorAt(0., c.chatBg1);
	grad.setColorAt(1., c.chatBg2);
	p.fillRect(chat, grad);

	// Incoming & outgoing bubbles + primary text & accent strokes.
	const auto pad = 6;
	const auto inW = int(chat.width() * 0.64);
	const auto outW = int(chat.width() * 0.60);
	const auto bubH = std::max(int(chat.height() * 0.25), 12);
	const auto inRect = QRectF(chat.x() + pad, chat.y() + pad + 2, inW, bubH);
	const auto outRect = QRectF(chat.right() - pad - outW, chat.y() + pad + bubH + 7, outW, bubH);
	p.setBrush(c.inBubble);
	p.drawRoundedRect(inRect, 5, 5);
	p.setBrush(c.outBubble);
	p.drawRoundedRect(outRect, 5, 5);

	auto textLine = c.text;
	textLine.setAlphaF(0.70);
	p.setBrush(textLine);
	p.drawRoundedRect(QRectF(inRect.x() + 5, inRect.center().y() - 1.5, inRect.width() * 0.55, 3), 1.5, 1.5);
	p.setBrush(c.accent);
	p.drawRoundedRect(QRectF(outRect.x() + 5, outRect.center().y() - 1.5, outRect.width() * 0.50, 3), 1.5, 1.5);
}

} // namespace

ThemePreviewWidget::ThemePreviewWidget(
	QWidget *parent,
	std::vector<Theme::Kind> kinds,
	Fn<void(Theme::Kind)> onSelected)
: RpWidget(parent)
, _kinds(std::move(kinds))
, _onSelected(std::move(onSelected)) {
	setMouseTracking(true);
	style::PaletteChanged() | rpl::on_next([=] {
		invalidateCache();
		update();
	}, lifetime());
}

void ThemePreviewWidget::invalidateCache() {
	_cache.clear();
	_cachedWidth = 0;
}

ThemePreviewWidget::Layout ThemePreviewWidget::computeLayout(int width) const {
	const auto &padding = st::settingsPadding;
	const auto avail = std::max(width - padding.left() - padding.right(), 1);
	// Four (the festive themes) as two by two: no row with one alone.
	const auto cols = (_kinds.size() == 2 || _kinds.size() == 4) ? 2 : 3;
	const auto gap = style::ConvertScale(10);
	const auto cardW = std::max((avail - (cols - 1) * gap) / cols, 40);
	const auto cardH = style::ConvertScale(66);
	const auto labelH = st::normalFont->height + style::ConvertScale(12);
	const auto stepX = (cols > 1) ? ((avail - cardW) / (cols - 1)) : 0;
	return { cols, cardW, cardH, labelH, gap, stepX };
}

int ThemePreviewWidget::naturalHeight(int width) const {
	const auto l = computeLayout(width);
	const auto rows = (int(_kinds.size()) + l.cols - 1) / l.cols;
	return rows * (l.cardH + l.labelH) + style::ConvertScale(6);
}

int ThemePreviewWidget::resizeGetHeight(int newWidth) {
	if (newWidth != _cachedWidth) {
		invalidateCache();
	}
	return naturalHeight(newWidth);
}

QRect ThemePreviewWidget::cardRect(const Layout &l, int index) const {
	const auto row = index / l.cols;
	const auto col = index % l.cols;
	const auto x = st::settingsPadding.left() + col * l.stepX;
	const auto y = style::ConvertScale(4) + row * (l.cardH + l.labelH);
	return QRect(x, y, l.cardW, l.cardH);
}

int ThemePreviewWidget::cardAt(QPoint pos) const {
	const auto l = computeLayout(width());
	for (auto i = 0; i != int(_kinds.size()); ++i) {
		if (cardRect(l, i).adjusted(0, 0, 0, l.labelH - 4).contains(pos)) {
			return i;
		}
	}
	return -1;
}

void ThemePreviewWidget::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto l = computeLayout(width());
	const auto ratio = devicePixelRatioF();
	if (_cache.size() != _kinds.size() || _cachedWidth != width() || _cachedRatio != ratio) {
		_cache.resize(_kinds.size());
		_cachedWidth = width();
		_cachedRatio = ratio;
		for (auto i = 0; i != int(_kinds.size()); ++i) {
			auto pix = QPixmap(QSize(int(std::ceil(l.cardW * ratio)), int(std::ceil(l.cardH * ratio))));
			pix.setDevicePixelRatio(ratio);
			pix.fill(Qt::transparent);
			{
				auto cp = QPainter(&pix);
				PaintCard(cp, QRect(0, 0, l.cardW, l.cardH), _kinds[i]);
			}
			_cache[i] = std::move(pix);
		}
	}

	const auto active = Theme::Current();
	for (auto i = 0; i != int(_kinds.size()); ++i) {
		const auto r = cardRect(l, i);
		const auto selected = (_kinds[i] == active);
		const auto hovered = (_over == i);

		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(r), 8, 8);
		p.save();
		p.setClipPath(clip);
		p.drawPixmap(r.topLeft(), _cache[i]);
		p.restore();

		if (selected) {
			p.setPen(QPen(st::windowActiveTextFg, 2.2));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(r).adjusted(1.1, 1.1, -1.1, -1.1), 7.5, 7.5);
			const auto badge = QRectF(r.right() - 19, r.top() + 5, 14, 14);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(badge);
			p.setPen(QPen(st::windowFgActive->c, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			const auto c = badge.center();
			p.drawLine(c + QPointF(-3.0, 0.2), c + QPointF(-0.7, 2.4));
			p.drawLine(c + QPointF(-0.7, 2.4), c + QPointF(3.2, -2.0));
		} else {
			p.setPen(QPen(hovered ? st::windowActiveTextFg : st::shadowFg, hovered ? 1.5 : 1.));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
		}

		p.setFont(st::normalFont);
		p.setPen(selected ? st::windowActiveTextFg : (hovered ? st::windowFg : st::windowSubTextFg));
		p.drawText(
			QRect(r.x() - 2, r.bottom() + 5, r.width() + 4, st::normalFont->height),
			Qt::AlignHCenter | Qt::AlignVCenter,
			st::normalFont->elided(Theme::ThemeName(_kinds[i]), r.width() + 2));
	}
}

void ThemePreviewWidget::mouseMoveEvent(QMouseEvent *e) {
	const auto idx = cardAt(e->pos());
	if (_over != idx) {
		_over = idx;
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void ThemePreviewWidget::leaveEventHook(QEvent *) {
	if (_over != -1) {
		_over = -1;
		setCursor(style::cur_default);
		update();
	}
}

void ThemePreviewWidget::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = cardAt(e->pos());
	}
}

void ThemePreviewWidget::mouseReleaseEvent(QMouseEvent *e) {
	const auto idx = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && idx >= 0 && idx == cardAt(e->pos()) && _onSelected) {
		_onSelected(_kinds[idx]);
		update();
	}
}

} // namespace Window
