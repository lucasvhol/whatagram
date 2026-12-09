// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/confirm_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/qt_object_factory.h"
#include "styles/style_whatagram.h"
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
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

ConfirmBox::ConfirmBox(
	QWidget *parent,
	const QString &title,
	const QString &text,
	const QString &checkbox,
	bool checked,
	const QString &confirm,
	Fn<void(bool checked)> confirmed,
	bool attention)
: ConfirmBox(parent, title, text, confirm, nullptr, attention) {
	_checkbox = Ui::CreateChild<Ui::Checkbox>(this, checkbox, checked, st::defaultCheckbox);
	_checkbox->show();
	_confirmed = [=, confirmed = std::move(confirmed)] {
		confirmed(_checkbox && _checkbox->checked());
	};
	resizeEvent(nullptr);
}

int ConfirmBox::checkboxHeight() const {
	// tdesktop: a box's checkbox sits a line under the text.
	return _checkbox ? (st::boxTextStyle.font->height + _checkbox->heightNoMargins()) : 0;
}

int ConfirmBox::textWidth() const {
	return std::min(st::forwardWidth, width() - 2 * st::forwardMargin) - st::forwardPadding.left() - st::forwardPadding.right();
}

QRect ConfirmBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto titleHeight = _title.isEmpty() ? st::forwardPadding.left() : st::forwardTitleHeight;
	const auto h = titleHeight
		+ _text.countHeight(textWidth())
		+ checkboxHeight()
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
	if (_checkbox) {
		const auto titleHeight = _title.isEmpty() ? st::forwardPadding.left() : st::forwardTitleHeight;
		_checkbox->resizeToWidth(textWidth());
		_checkbox->moveToLeft(
			panel.x() + st::forwardPadding.left(),
			panel.y() + titleHeight + _text.countHeight(textWidth()) + st::boxTextStyle.font->height);
	}
}

void ConfirmBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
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
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
