// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/confirm_box.h"

#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

// tdesktop's box: room above the buttons, and under them.
constexpr auto kButtonsSkip = 22;
constexpr auto kButtonsBottom = 10;

} // namespace

ConfirmBox::ConfirmBox(
	QWidget *parent,
	const QString &title,
	const QString &text,
	const QString &confirm,
	Fn<void()> confirmed,
	bool attention)
: RpWidget(parent)
, _title(title)
, _text(st::boxTextStyle, text, kDefaultTextOptions, 1)
, _confirmed(std::move(confirmed))
, _confirm(this, rpl::single(confirm), attention ? st::attentionBoxButton : st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	_confirm->setClickedCallback([=] {
		const auto callback = _confirmed;
		close();
		if (callback) {
			callback();
		}
	});
	_cancel->setClickedCallback([=] { close(); });
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

int ConfirmBox::textWidth() const {
	return std::min(st::forwardWidth, width() - 2 * st::forwardMargin) - st::forwardPadding.left() - st::forwardPadding.right();
}

QRect ConfirmBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto titleHeight = _title.isEmpty() ? st::forwardPadding.left() : st::forwardTitleHeight;
	const auto h = titleHeight
		+ _text.countHeight(textWidth())
		+ kButtonsSkip
		+ _confirm->height()
		+ kButtonsBottom;
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void ConfirmBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto top = panel.bottom() + 1 - kButtonsBottom - _confirm->height();
	_confirm->moveToLeft(panel.right() + 1 - 10 - _confirm->width(), top);
	_cancel->moveToLeft(_confirm->x() - _cancel->width(), top);
}

void ConfirmBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	const auto left = panel.x() + st::forwardPadding.left();
	auto top = panel.y();
	if (!_title.isEmpty()) {
		p.setFont(st::forwardTitleFont);
		p.setPen(st::boxTitleFg);
		p.drawText(
			left,
			top + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
			_title);
		top += st::forwardTitleHeight;
	} else {
		top += st::forwardPadding.left();
	}
	p.setPen(st::boxTextFg);
	_text.draw(p, { .position = { left, top }, .outerWidth = width(), .availableWidth = textWidth() });
}

void ConfirmBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void ConfirmBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
		_confirm->clicked(Qt::KeyboardModifiers(), Qt::LeftButton);
	}
}

void ConfirmBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
