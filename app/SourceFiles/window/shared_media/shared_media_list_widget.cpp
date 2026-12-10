// SPDX-License-Identifier: GPL-3.0-or-later
//
// Viewport clipping and range lookup follow Telegram Desktop's media list.
// See https://github.com/telegramdesktop/tdesktop/blob/0daf093773c00f0b6d499df536ec555edc17b67c/LEGAL
#include "window/shared_media_box.h"

#include "ui/widgets/scroll_area.h"
#include "styles/palette.h"
#include "styles/style_shared_media.h"
#include "styles/style_widgets.h"

#include <QtGui/QPainter>
#include <QtGui/QtEvents>

namespace Window {

void SharedMediaBox::setupViewport() {
	_viewport.create(this, st::sharedMediaScroll);
	_viewport->hide();
	_list = _viewport->setOwnedWidget(object_ptr<Ui::RpWidget>(_viewport));
	_list->setAttribute(Qt::WA_OpaquePaintEvent);
	_list->setMouseTracking(true);
	_list->installEventFilter(this);
	_viewport->viewport()->installEventFilter(this);
	_list->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(_list.data());
		p.fillRect(clip, st::sharedMediaSurfaceBg);
		const auto origin = _list->mapTo(this, QPoint());
		p.translate(-origin);
		paintList(p, panelRect(), clip.translated(origin));
	}, _list->lifetime());
	_viewport->scrollTopChanges() | rpl::on_next([=](int top) {
		if (_placingViewport || top == _scroll) {
			return;
		}
		const auto old = _scroll;
		const auto oldHeader = stickyHeaderRect(panelRect());
		const auto refreshZoom = _zoom.animating();
		const auto hover = _over;
		_scroll = top;
		_fastScroll = _fastScroll || (_scrollSettle.isActive() && std::abs(top - old) >= rowHeight());
		_zoom.stop();
		_over = -1;
		_scrollSettle.start();
		if (refreshZoom) {
			invalidateList();
		} else {
			const auto header = stickyHeaderRect(panelRect());
			if (!oldHeader.isEmpty()) {
				invalidateList(oldHeader.translated(0, old - top));
			}
			if (!header.isEmpty()) {
				invalidateList(header);
			}
			if (hover >= 0) {
				invalidateList(itemRect(hover));
			}
		}
		scheduleVisiblePreviews();
		queuePagination(top < old);
	}, lifetime());
	_viewport->setCustomWheelProcess([=](not_null<QWheelEvent*> e) {
		if ((e->modifiers() & Qt::ControlModifier) && grid()) {
			if (const auto delta = e->angleDelta().y()) {
				const auto anchor = _viewport->viewport()->mapTo(this, e->position().toPoint());
				changeGridDensity(delta > 0 ? 1 : -1, anchor);
			}
			return true;
		}
		const auto pixels = e->pixelDelta();
		if (!pixels.isNull() && std::abs(pixels.y()) > std::abs(pixels.x())) {
			scrollBy(-pixels.y());
			return true;
		}
		if (const auto delta = e->angleDelta().y()) {
			queuePagination(delta > 0);
		}
		return false;
	});
}

void SharedMediaBox::layoutViewport(QRect area) {
	const auto shown = !_calendarOpen && !_items.empty() && !area.isEmpty();
	if (!shown) {
		_viewport->hide();
		_zoom.stop();
		return;
	}
	if (_viewport->geometry() != area) {
		_zoom.stop();
	}
	_placingViewport = true;
	_viewport->setGeometry(area);
	_list->resize(area.width(), std::max(area.height(), contentHeight()));
	_viewport->scrollToY(_scroll);
	_scroll = _viewport->scrollTop();
	_viewport->show();
	_placingViewport = false;
	invalidateList();
}

void SharedMediaBox::invalidateList(QRect area) {
	if (_viewport->isHidden()) {
		return;
	}
	const auto view = _viewport->geometry();
	const auto repaint = area.isEmpty() ? view : view.intersected(area);
	if (!repaint.isEmpty()) {
		_list->update(repaint.translated(-_list->mapTo(this, QPoint())));
	}
}

bool SharedMediaBox::eventFilter(QObject *watched, QEvent *e) {
	if ((watched == _list.data() || watched == _viewport->viewport())
		&& e->type() == QEvent::NativeGesture && grid() && !_calendarOpen) {
		const auto gesture = static_cast<QNativeGestureEvent*>(e);
		const auto anchor = QWidget::mapFromGlobal(gesture->globalPosition()).toPoint();
		if (_zoom.handleGesture(gesture, [=](int step) { changeGridDensity(step, anchor); })) {
			return true;
		}
	}
	if (watched == _list.data()) {
		switch (e->type()) {
		case QEvent::MouseMove:
		case QEvent::MouseButtonPress: {
			const auto event = static_cast<QMouseEvent*>(e);
			const auto global = event->globalPosition();
			auto mapped = QMouseEvent(
				event->type(),
				QWidget::mapFromGlobal(global),
				global,
				event->button(),
				event->buttons(),
				event->modifiers(),
				event->pointingDevice());
			if (e->type() == QEvent::MouseMove) {
				mouseMoveEvent(&mapped);
			} else {
				mousePressEvent(&mapped);
			}
			return true;
		}
		case QEvent::Leave:
			leaveEventHook(e);
			break;
		default:
			break;
		}
	}
	return LayerPanel::eventFilter(watched, e);
}

int SharedMediaBox::sectionAt(int top) const {
	return int(std::lower_bound(
		_sections.begin(),
		_sections.end(),
		top,
		[](const Section &section, int top) {
			return section.top + section.height <= top;
		}) - _sections.begin());
}

std::pair<int, int> SharedMediaBox::visibleRange(int top, int bottom) const {
	const auto columns = grid() ? _gridMetrics.columns : 1;
	const auto pitch = rowHeight();
	const auto bound = [&](int y, bool end) {
		const auto section = sectionAt(y);
		if (section == int(_sections.size())) {
			return int(_items.size());
		}
		const auto &layout = _sections[section];
		const auto relative = std::max(y - layout.itemsTop, 0);
		const auto round = end ? pitch - 1 : grid() ? _gridMetrics.gap : 0;
		const auto row = (relative + round) / pitch;
		return layout.firstItem + std::min(layout.count, row * columns);
	};
	return { bound(top, false), bound(bottom, true) };
}

QRect SharedMediaBox::localItemRect(int index) const {
	if (index < 0 || index >= int(_items.size())) {
		return {};
	}
	const auto section = std::upper_bound(
		_sections.begin(),
		_sections.end(),
		index,
		[](int index, const Section &section) {
			return index < section.firstItem;
		}) - 1;
	const auto offset = index - section->firstItem;
	return grid()
		? _gridMetrics.tile(offset, section->itemsTop)
		: QRect(0, section->itemsTop + offset * rowHeight(), _layoutWidth, rowHeight());
}

} // namespace Window
