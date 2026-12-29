// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/app_icon_cards.h"

#include "ui/painter.h"
#include "window/tray.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QKeyEvent>
#include <QtGui/QMouseEvent>

#include <utility>

namespace Intro {
namespace {

void PaintCheck(QPainter &p, QRect card) {
	const auto size = st::introPrefsThemeBadgeSize;
	const auto inset = st::introPrefsThemeBadgeInset;
	const auto badge = QRectF(
		card.x() + card.width() - inset - size,
		card.y() + inset,
		size,
		size);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowActiveTextFg);
	p.drawEllipse(badge);
	const auto u = size / 13.;
	p.setPen(QPen(st::activeButtonFg->c, 1.8 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawLine(
		QPointF(badge.x() + 3 * u, badge.y() + 7 * u),
		QPointF(badge.x() + 5 * u, badge.y() + 9 * u));
	p.drawLine(
		QPointF(badge.x() + 5 * u, badge.y() + 9 * u),
		QPointF(badge.x() + 10 * u, badge.y() + 4 * u));
}

} // namespace

AppIconCards::AppIconCards(QWidget *parent)
: RpWidget(parent)
, _cards{ {
	{ Window::AppIconStyle::Standard, u"Standard"_q, QIcon(Window::AppIconResource(Window::AppIconStyle::Standard)) },
	{ Window::AppIconStyle::Kawaii, u"Kawaii"_q, QIcon(Window::AppIconResource(Window::AppIconStyle::Kawaii)) },
} } {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setAccessibleName(u"App icon"_q);
	style::PaletteChanged() | rpl::on_next([=] {
		update();
	}, lifetime());
}

int AppIconCards::resizeGetHeight(int newWidth) {
	Q_UNUSED(newWidth);
	return st::introPrefsIconCardHeight;
}

void AppIconCards::paintEvent(QPaintEvent *e) {
	Q_UNUSED(e);
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = double(st::introPrefsPatternRadius);
	const auto current = currentIndex();
	for (auto i = 0; i != int(_cards.size()); ++i) {
		const auto selected = (current == i);
		const auto card = cardRect(i);
		const auto border = selected
			? st::introPrefsFocusRingWidth
			: st::lineWidth;
		p.setOpacity((_pressed == i) ? 0.85 : 1.);
		p.setPen(QPen(
			selected
				? st::windowActiveTextFg->c
				: anim::color(st::menuSeparatorFg, st::windowSubTextFg, _hover.value(i)),
			border));
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(QRectF(card).adjusted(-0.5, -0.5, 0.5, 0.5), radius, radius);
		if (hasFocus() && _focused == i) {
			const auto gap = st::introPrefsFocusRingGap + border / 2.;
			p.setPen(QPen(st::windowActiveTextFg->c, st::introPrefsFocusRingWidth / 2.));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(
				QRectF(card).adjusted(gap, gap, -gap, -gap),
				std::max(radius - gap, 0.),
				std::max(radius - gap, 0.));
		}

		const auto size = st::introPrefsIconCardIcon;
		const auto skip = (card.height() - size) / 2;
		_cards[i].icon.paint(&p, QRect(card.x() + skip, card.y() + skip, size, size));
		const auto &font = selected ? st::semiboldFont : st::normalFont;
		const auto left = card.x() + 2 * skip + size;
		const auto width = card.x() + card.width() - skip - left;
		p.setFont(font);
		p.setPen(selected ? st::windowActiveTextFg : st::windowFg);
		p.drawText(
			QRect(left, card.y(), width, card.height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			font->elided(_cards[i].label, width));
		if (selected) {
			PaintCheck(p, card);
		}
	}
}

void AppIconCards::mouseMoveEvent(QMouseEvent *e) {
	const auto hit = indexAt(e->pos());
	if (_hover.current().value_or(-1) != hit) {
		_hover.setOver(
			(hit >= 0) ? std::make_optional(hit) : std::nullopt,
			[=] { update(); });
		setCursor((hit >= 0) ? style::cur_pointer : style::cur_default);
	}
}

void AppIconCards::leaveEventHook(QEvent *e) {
	Q_UNUSED(e);
	_hover.clear([=] { update(); });
	setCursor(style::cur_default);
}

void AppIconCards::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = indexAt(e->pos());
		update();
	}
}

void AppIconCards::mouseReleaseEvent(QMouseEvent *e) {
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton
		&& pressed >= 0
		&& pressed == indexAt(e->pos())) {
		_focused = pressed;
		choose(pressed);
	}
	update();
}

// Left and Right move the focus, Space and Enter pick the focused one.
void AppIconCards::keyPressEvent(QKeyEvent *e) {
	const auto count = int(_cards.size());
	const auto focused = (_focused >= 0) ? _focused : currentIndex();
	if (e->key() == Qt::Key_Right || e->key() == Qt::Key_Left) {
		const auto step = (e->key() == Qt::Key_Right) ? 1 : (count - 1);
		_focused = (focused + step) % count;
		update();
	} else if (e->key() == Qt::Key_Space
		|| e->key() == Qt::Key_Return
		|| e->key() == Qt::Key_Enter) {
		_focused = focused;
		choose(focused);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void AppIconCards::focusInEvent(QFocusEvent *e) {
	RpWidget::focusInEvent(e);
	if (_focused < 0) {
		_focused = currentIndex();
	}
	update();
}

void AppIconCards::focusOutEvent(QFocusEvent *e) {
	RpWidget::focusOutEvent(e);
	update();
}

QRect AppIconCards::cardRect(Window::AppIconStyle style) const {
	for (auto i = 0; i != int(_cards.size()); ++i) {
		if (_cards[i].style == style) {
			return cardRect(i);
		}
	}
	return QRect();
}

// Inset for the selection ring.
QRect AppIconCards::cardRect(int index) const {
	const auto pad = st::introPrefsPatternPad;
	const auto gap = st::introPrefsPatternGap;
	const auto count = int(_cards.size());
	const auto w = (width() - (count - 1) * gap) / count;
	return QRect(index * (w + gap), 0, w, height()).marginsRemoved({ pad, pad, pad, pad });
}

int AppIconCards::indexAt(QPoint pos) const {
	for (auto i = 0; i != int(_cards.size()); ++i) {
		if (cardRect(i).contains(pos)) {
			return i;
		}
	}
	return -1;
}

int AppIconCards::currentIndex() const {
	const auto current = Window::SelectedAppIcon();
	for (auto i = 0; i != int(_cards.size()); ++i) {
		if (_cards[i].style == current) {
			return i;
		}
	}
	return 0;
}

void AppIconCards::choose(int index) {
	if (index != currentIndex()) {
		Window::SetSelectedAppIcon(_cards[index].style);
	}
	update();
}

} // namespace Intro
