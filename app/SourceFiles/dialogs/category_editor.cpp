// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/category_editor.h"

#include "ui/painter.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

constexpr auto kShiftDuration = crl::time(150);
constexpr auto kToggleDuration = crl::time(150);
constexpr auto kHandleWidth = 28;
constexpr auto kDragThreshold = 4;

void PaintHandle(QPainter &p, QRect area, double opacity) {
	// Three short lines: "drag me".
	auto hq = PainterHighQualityEnabler(p);
	p.setOpacity(opacity);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowSubTextFg);
	const auto w = 14.;
	const auto x = area.x() + (area.width() - w) / 2.;
	const auto cy = area.y() + area.height() / 2.;
	for (const auto dy : { -5., 0., 5. }) {
		p.drawRoundedRect(QRectF(x, cy + dy - 1., w, 2.), 1., 1.);
	}
	p.setOpacity(1.);
}

} // namespace

CategoryEditor::CategoryEditor(
	QWidget *parent,
	Fn<std::vector<Window::CategoryInfo>()> source,
	QMargins padding)
: RpWidget(parent)
, _source(std::move(source))
, _padding(padding) {
	setMouseTracking(true);
	refresh();
	Window::SettingsChanges() | rpl::on_next([=] {
		if (_dragging < 0) {
			refresh();
		}
	}, lifetime());
}

void CategoryEditor::refresh() {
	auto rows = std::vector<Row>();
	for (auto &info : _source()) {
		rows.push_back({ .info = std::move(info) });
	}
	const auto key = [](const Row &row) { return row.info.key; };
	const auto sameKeys = ranges::equal(rows, _rows, std::equal_to<>(), key, key);
	_rows = std::move(rows);
	if (!sameKeys) {
		_hover.reset();
		_ripple.reset();
		resizeToWidth(width());
	}
	update();
}

int CategoryEditor::rowHeight() const {
	return st::settingsRowHeight;
}

int CategoryEditor::resizeGetHeight(int newWidth) {
	return int(_rows.size()) * rowHeight();
}

int CategoryEditor::rowAt(int y) const {
	const auto index = (y >= 0) ? (y / rowHeight()) : -1;
	return (index >= 0 && index < int(_rows.size())) ? index : -1;
}

QRect CategoryEditor::handleRect(int index) const {
	return QRect(_padding.left() - 6, index * rowHeight(), kHandleWidth, rowHeight());
}

int CategoryEditor::dropIndex() const {
	if (_dragging < 0) {
		return -1;
	}
	const auto center = _dragging * rowHeight() + (_dragY - _dragStartY) + rowHeight() / 2;
	return std::clamp(center / rowHeight(), 0, int(_rows.size()) - 1);
}

void CategoryEditor::updateShifts() {
	// Rows between the dragged one's place and where it would drop make
	// room for it, sliding by one row.
	const auto drop = dropIndex();
	auto changed = false;
	for (auto i = 0; i != int(_rows.size()); ++i) {
		auto target = 0.;
		if (_dragging >= 0 && i != _dragging) {
			if (_dragging < drop && i > _dragging && i <= drop) {
				target = -rowHeight();
			} else if (_dragging > drop && i < _dragging && i >= drop) {
				target = rowHeight();
			}
		}
		auto &row = _rows[i];
		if (row.shiftTo != target) {
			row.shiftFrom = row.shift;
			row.shiftTo = target;
			changed = true;
		}
	}
	if (changed) {
		_shiftAnimation.stop();
		_shiftAnimation.start([=] {
			const auto progress = _shiftAnimation.value(1.);
			for (auto &row : _rows) {
				row.shift = row.shiftFrom + (row.shiftTo - row.shiftFrom) * progress;
			}
			update();
		}, 0., 1., kShiftDuration, anim::easeOutCirc);
	}
}

void CategoryEditor::finishDrag() {
	const auto from = std::exchange(_dragging, -1);
	if (from < 0) {
		return;
	}
	const auto to = std::clamp(
		(from * rowHeight() + (_dragY - _dragStartY) + rowHeight() / 2) / rowHeight(),
		0,
		int(_rows.size()) - 1);
	_shiftAnimation.stop();
	for (auto &row : _rows) {
		row.shift = row.shiftFrom = row.shiftTo = 0.;
	}
	if (to != from) {
		auto moved = std::move(_rows[from]);
		_rows.erase(begin(_rows) + from);
		_rows.insert(begin(_rows) + to, std::move(moved));
		// The saved order also keeps what isn't listed (a list the phone
		// has hidden), after the rest.
		auto order = QStringList();
		for (const auto &row : _rows) {
			order.push_back(row.info.key);
		}
		for (const auto &key : Window::CategoryOrder({})) {
			if (!order.contains(key)) {
				order.push_back(key);
			}
		}
		Window::SetCategoryOrder(order);
	}
	refresh();
}

void CategoryEditor::toggle(int index) {
	auto &info = _rows[index].info;
	const auto key = info.key;
	const auto shown = !info.shown;
	info.shown = shown;
	_toggles[key].start([=] { update(); }, shown ? 0. : 1., shown ? 1. : 0., kToggleDuration, anim::easeOutCirc);
	Window::SetCategoryShown(key, shown);
}

void CategoryEditor::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto h = rowHeight();
	const auto paintRow = [&](int i, int top, bool lifted) {
		const auto &row = _rows[i];
		const auto rect = QRect(0, top, width(), h);
		if (lifted) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(rect.marginsRemoved({ 4, 2, 4, 2 }), 8, 8);
		} else if (const auto over = _hover.value(i); over > 0.) {
			p.fillRect(rect, anim::color(st::windowBg, st::windowBgOver, over));
		}
		if (!lifted) {
			_ripple.paint(p, i, 0, top, width());
		}
		PaintHandle(p, handleRect(i).translated(0, top - i * h), lifted ? 1. : 0.6);
		const auto left = _padding.left() + kHandleWidth;
		const auto switchLeft = width() - _padding.right() - st::settingsToggleWidth - Window::ToggleOverhang().right();
		p.setOpacity(row.info.available ? 1. : 0.5);
		p.setFont(st::settingsRowFont);
		p.setPen(st::windowBoldFg);
		auto text = row.info.title;
		if (!row.info.available) {
			text += (row.info.key == u"status"_q)
				? u" (Status is off)"_q
				: u" (none yet)"_q;
		}
		p.drawText(
			QRect(left, top, switchLeft - 12 - left, h),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::settingsRowFont->elided(text, switchLeft - 12 - left));
		const auto i_ = _toggles.find(row.info.key);
		const auto on = (i_ != end(_toggles))
			? i_->second.value(row.info.shown ? 1. : 0.)
			: (row.info.shown ? 1. : 0.);
		const auto trackH = double(st::settingsToggleHeight);
		Window::PaintToggle(
			p,
			QRectF(switchLeft, top + (h - trackH) / 2., st::settingsToggleWidth, trackH),
			on);
		p.setOpacity(1.);
	};
	for (auto i = 0; i != int(_rows.size()); ++i) {
		if (i != _dragging) {
			paintRow(i, i * h + qRound(_rows[i].shift), false);
		}
	}
	if (_dragging >= 0) {
		const auto top = std::clamp(
			_dragging * h + (_dragY - _dragStartY),
			0,
			std::max(height() - h, 0));
		paintRow(_dragging, top, true);
	}
}

void CategoryEditor::mouseMoveEvent(QMouseEvent *e) {
	if (_pressed >= 0 && _dragging < 0
		&& _pressedOnHandle
		&& std::abs(e->pos().y() - _dragStartY) >= kDragThreshold) {
		// Pressed on the handle and moved: pick the row up.
		_dragging = _pressed;
		_ripple.stop();
		_hover.clear([=] { update(); });
	}
	if (_dragging >= 0) {
		setCursor(QCursor(Qt::ClosedHandCursor));
		_dragY = e->pos().y();
		_dragMoved = true;
		updateShifts();
		update();
		return;
	}
	const auto over = rowAt(e->pos().y());
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
	}
	const auto onHandle = (over >= 0) && handleRect(over).contains(e->pos());
	setCursor(onHandle
		? QCursor(Qt::OpenHandCursor)
		: QCursor((over >= 0) ? Qt::PointingHandCursor : Qt::ArrowCursor));
}

void CategoryEditor::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto index = rowAt(e->pos().y());
	if (index < 0) {
		return;
	}
	_pressed = index;
	_dragStartY = _dragY = e->pos().y();
	_dragMoved = false;
	_pressedOnHandle = handleRect(index).contains(e->pos());
	if (!_pressedOnHandle) {
		_ripple.start(
			index,
			QSize(width(), rowHeight()),
			e->pos() - QPoint(0, index * rowHeight()),
			[=] { update(); });
	}
}

void CategoryEditor::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (_dragging >= 0) {
		finishDrag();
		return;
	}
	if (e->button() == Qt::LeftButton
		&& pressed >= 0
		&& pressed == rowAt(e->pos().y())
		&& !handleRect(pressed).contains(e->pos())) {
		toggle(pressed);
	}
}

void CategoryEditor::leaveEventHook(QEvent *e) {
	if (_dragging < 0) {
		_hover.clear([=] { update(); });
	}
}

} // namespace Dialogs
