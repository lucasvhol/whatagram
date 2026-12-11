// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/toggle_row.h"

#include "settings/settings_page.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/painter.h"

#include <QtGui/QFontMetrics>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

#include <algorithm>

namespace Ui {
namespace {

constexpr auto kRowKey = 0;

[[nodiscard]] int HorizontalPadding() {
	return st::toggleRowPadding.left();
}

[[nodiscard]] int VerticalPadding() {
	return st::toggleRowPadding.top();
}

[[nodiscard]] int DescriptionGap() {
	return st::toggleRowDescriptionSkip;
}

[[nodiscard]] int ToggleGap() {
	return st::toggleRowToggleSkip;
}

} // namespace

ToggleRow::ToggleRow(
	QWidget *parent,
	const QString &title,
	bool checked,
	const QString &description)
: RpWidget(parent)
, _title(title)
, _description(description)
, _checked(checked) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setCursor(style::cur_pointer);
}

void ToggleRow::setChecked(bool checked, anim::type animated, Notify notify) {
	if (_checked == checked) {
		return;
	}
	const auto from = _toggleAnim.value(_checked ? 1. : 0.);
	_checked = checked;
	if (animated == anim::type::instant || anim::Disabled()) {
		_toggleAnim.stop();
	} else {
		_toggleAnim.start(
			[=] { update(); },
			from,
			_checked ? 1. : 0.,
			Window::SettingsInternal::ToggleDuration(),
			anim::easeOutCirc);
	}
	update();
	if (notify == Notify::Yes) {
		_checkedChanges.fire_copy(_checked);
	}
}

void ToggleRow::setTitle(const QString &title) {
	if (_title == title) {
		return;
	}
	_title = title;
	update();
}

void ToggleRow::setDescription(const QString &description) {
	if (_description == description) {
		return;
	}
	_description = description;
	resizeToWidth(width());
	update();
}

void ToggleRow::setIcon(Fn<void(QPainter&, QRect)> paint) {
	_icon = std::move(paint);
	resizeToWidth(width());
	update();
}

void ToggleRow::setDimmedWhenOff(bool dimmed) {
	_dimmedWhenOff = dimmed;
	update();
}

rpl::producer<bool> ToggleRow::checkedChanges() const {
	return _checkedChanges.events();
}

int ToggleRow::textLeft() const {
	return HorizontalPadding()
		+ (_icon ? (st::toggleRowIconSize + st::toggleRowIconSkip) : 0);
}

int ToggleRow::textWidthFor(int totalWidth) const {
	const auto switchLeft = totalWidth
		- HorizontalPadding()
		- st::settingsToggleWidth
		- Window::ToggleOverhang().right();
	return std::max(switchLeft - ToggleGap() - textLeft(), 0);
}

int ToggleRow::resizeGetHeight(int newWidth) {
	const auto textW = textWidthFor(newWidth);
	const auto titleH = st::settingsRowFont->height;
	auto contentH = titleH;
	if (!_description.isEmpty() && textW > 0) {
		const auto fm = QFontMetrics(st::normalFont);
		const auto descRect = fm.boundingRect(
			QRect(0, 0, textW, 10000),
			Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
			_description);
		contentH += DescriptionGap() + descRect.height();
	}
	const auto minH = std::max(
		st::settingsRowHeight,
		Window::ToggleOuterSize().height() + 2 * st::toggleRowMinSkip);
	return std::max(2 * VerticalPadding() + contentH, minH);
}

void ToggleRow::paintEvent(QPaintEvent *e) {
	Q_UNUSED(e);
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = st::toggleRowRadius;

	if (const auto over = _hover.value(kRowKey); over > 0.) {
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::windowBg, st::windowBgOver, over));
		p.drawRoundedRect(rect(), radius, radius);
	}

	{
		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(rect()), radius, radius);
		p.save();
		p.setClipPath(clip);
		_ripple.paint(p, kRowKey, 0, 0, width());
		p.restore();
	}

	if (hasFocus()) {
		const auto stroke = std::max(1.5, style::ConvertScale(150) / 100.);
		const auto inset = stroke / 2.;
		p.setPen(QPen(st::windowBgActive, stroke));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(
			QRectF(rect()).adjusted(inset, inset, -inset, -inset),
			radius,
			radius);
	}

	const auto padX = HorizontalPadding();
	const auto padY = VerticalPadding();
	const auto textW = textWidthFor(width());
	const auto switchLeft = width()
		- padX
		- st::settingsToggleWidth
		- Window::ToggleOverhang().right();

	const auto on = _toggleAnim.value(_checked ? 1. : 0.);
	const auto contentOpacity = (isEnabled() ? 1. : 0.5)
		* (_dimmedWhenOff ? (0.5 + 0.5 * on) : 1.);
	p.setOpacity(contentOpacity);
	p.setFont(st::settingsRowFont);
	p.setPen(st::windowBoldFg);

	const auto titleH = st::settingsRowFont->height;
	const auto left = textLeft();
	if (_icon) {
		const auto size = st::toggleRowIconSize;
		const auto iconTop = _description.isEmpty()
			? (height() - size) / 2
			: (padY + (titleH - size) / 2);
		_icon(p, QRect(padX, iconTop, size, size));
		p.setPen(st::windowBoldFg);
		p.setFont(st::settingsRowFont);
	}
	if (_description.isEmpty()) {
		p.drawText(
			QRect(left, 0, textW, height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::settingsRowFont->elided(_title, textW));
	} else {
		p.drawText(
			QRect(left, padY, textW, titleH),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::settingsRowFont->elided(_title, textW));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto descTop = padY + titleH + DescriptionGap();
		p.drawText(
			QRect(left, descTop, textW, std::max(height() - descTop - padY, 0)),
			Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
			_description);
	}

	const auto trackH = double(st::settingsToggleHeight);
	p.setOpacity(isEnabled() ? 1. : 0.5);
	Window::PaintToggle(
		p,
		QRectF(switchLeft, (height() - trackH) / 2., st::settingsToggleWidth, trackH),
		on);
	p.setOpacity(1.);
}

void ToggleRow::enterEventHook(QEnterEvent *e) {
	Q_UNUSED(e);
	if (isEnabled()) {
		_hover.setOver(kRowKey, [=] { update(); });
	}
}

void ToggleRow::leaveEventHook(QEvent *e) {
	Q_UNUSED(e);
	_hover.clear([=] { update(); });
}

void ToggleRow::mousePressEvent(QMouseEvent *e) {
	if (!isEnabled() || e->button() != Qt::LeftButton) {
		RpWidget::mousePressEvent(e);
		return;
	}
	_pressed = true;
	_ripple.start(kRowKey, size(), e->pos(), [=] { update(); });
	e->accept();
}

void ToggleRow::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto shouldToggle = _pressed
		&& isEnabled()
		&& e->button() == Qt::LeftButton
		&& rect().contains(e->pos());
	_pressed = false;
	if (shouldToggle) {
		toggle();
		e->accept();
	} else {
		RpWidget::mouseReleaseEvent(e);
	}
}

void ToggleRow::keyPressEvent(QKeyEvent *e) {
	if (isEnabled()
		&& !e->isAutoRepeat()
		&& (e->key() == Qt::Key_Space
			|| e->key() == Qt::Key_Return
			|| e->key() == Qt::Key_Enter)) {
		toggle();
		e->accept();
		return;
	}
	RpWidget::keyPressEvent(e);
}

void ToggleRow::focusInEvent(QFocusEvent *e) {
	RpWidget::focusInEvent(e);
	update();
}

void ToggleRow::focusOutEvent(QFocusEvent *e) {
	RpWidget::focusOutEvent(e);
	update();
}

void ToggleRow::toggle() {
	setChecked(!_checked, anim::type::normal);
}

} // namespace Ui
