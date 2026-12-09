// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/blocked_box.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxVisible = 7;

} // namespace

BlockedBox::BlockedBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Blocked Users"_q)
, _core(core)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] { close(); });
	_core->blockedChanged() | rpl::on_next([=] {
		refresh();
		relayout();
	}, lifetime());
	refresh();
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void BlockedBox::refresh() {
	_rows.clear();
	for (const auto &jid : _core->blocklist()) {
		auto name = _core->chatTitle(jid);
		_rows.push_back({ jid, name.isEmpty() ? Ui::Whatagram::FallbackTitle(jid) : name });
	}
	std::sort(_rows.begin(), _rows.end(), [](const Row &a, const Row &b) {
		return a.name.localeAwareCompare(b.name) < 0;
	});
	_scroll = std::clamp(_scroll, 0, std::max(int(_rows.size()) - kMaxVisible, 0));
	_over = -1;
}

int BlockedBox::visibleRows() const {
	return std::min(int(_rows.size()), kMaxVisible);
}

int BlockedBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top;
	y += std::max(visibleRows(), 2) * st::forwardRowHeight;
	y += 22;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

QRect BlockedBox::unblockRect(int index) const {
	const auto panel = panelRect();
	const auto w = st::semiboldFont->width(u"Unblock"_q);
	const auto top = _listTop + (index - _scroll) * st::forwardRowHeight;
	return QRect(
		panel.right() + 1 - st::forwardPadding.right() - w,
		top,
		w,
		st::forwardRowHeight);
}

int BlockedBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / st::forwardRowHeight;
	return (index < visibleRows()) ? (index + _scroll) : -1;
}

void BlockedBox::paintContent(QPainter &p, QRect panel) {
	const auto h = st::forwardRowHeight;
	const auto left = panel.x() + st::forwardPadding.left();
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * h),
			Qt::AlignCenter,
			u"You haven't blocked anyone."_q);
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), visibleRows() * h);
	for (auto i = _scroll; i < std::min(int(_rows.size()), _scroll + kMaxVisible); ++i) {
		const auto &row = _rows[i];
		const auto top = _listTop + (i - _scroll) * h;
		if (i == _over) {
			p.fillRect(panel.x(), top, panel.width(), h, st::windowBgOver);
		}
		const auto size = st::forwardPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(p, left, top + (h - size) / 2, size, row.jid, row.name);
		const auto unblock = unblockRect(i);
		const auto textLeft = left + size + st::forwardPhotoSkip;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			textLeft,
			top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			st::semiboldFont->elided(row.name, unblock.x() - 12 - textLeft));
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			unblock.x(),
			top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			u"Unblock"_q);
	}
	p.restore();
}

void BlockedBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		update();
	}
	const auto onButton = (over >= 0) && unblockRect(over).contains(e->pos());
	setCursor(onButton ? style::cur_pointer : style::cur_default);
}

void BlockedBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void BlockedBox::mousePressEvent(QMouseEvent *e) {
	const auto index = rowAt(e->pos());
	if (index >= 0 && unblockRect(index).contains(e->pos())) {
		_core->setBlocked(_rows[index].jid, false);
		return;
	}
	LayerPanel::mousePressEvent(e);
}

void BlockedBox::wheelEvent(QWheelEvent *e) {
	const auto max = std::max(int(_rows.size()) - kMaxVisible, 0);
	const auto delta = (e->angleDelta().y() > 0) ? -1 : 1;
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		update();
	}
}

} // namespace Window
