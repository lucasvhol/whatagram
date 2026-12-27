// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/live_layer.h"

#include <QtGui/QBackingStore>
#include <QtGui/QPaintEngine>
#include <QtGui/QPainter>
#include <QtGui/QTransform>
#include <QtGui/QWindow>
#include <QtWidgets/QGraphicsEffect>
#include <QtWidgets/QWidget>

#include <qpa/qplatformbackingstore.h>

#include <cstring>

namespace Ui {
namespace {

constexpr auto kPixel = 4; // bytes

struct Drawn {
	QPointer<QWidget> window;
	QRegion region;
};
std::vector<Drawn> NotShown;

// As Qt clips a widget's painting at a fractional scale: both edges are
// rounded, so neighbors neither overlap nor leave a gap.
[[nodiscard]] QRegion ToPixels(const QRegion &region, qreal ratio) {
	return (ratio == 1.)
		? region
		: QTransform::fromScale(ratio, ratio).map(region);
}

void Copy(
		const QImage &from,
		QPoint fromOrigin,
		QImage &to,
		QPoint toOrigin,
		const QRegion &pixels) {
	for (const auto &part : pixels) {
		const auto length = size_t(part.width()) * kPixel;
		for (auto y = part.y(); y != part.y() + part.height(); ++y) {
			// Not scanLine(): it would detach the window's own image.
			std::memcpy(
				const_cast<uchar*>(to.constScanLine(y - toOrigin.y()))
					+ (part.x() - toOrigin.x()) * kPixel,
				from.constScanLine(y - fromOrigin.y())
					+ (part.x() - fromOrigin.x()) * kPixel,
				length);
		}
	}
}

} // namespace

LiveLayer::LiveLayer(not_null<QWidget*> widget)
: _widget(widget) {
}

// The image the window is painted in, if it is a plain one.
QImage *LiveLayer::target() const {
	const auto window = _widget->window();
	for (auto w = static_cast<const QWidget*>(_widget.get()); w; w = w->parentWidget()) {
		const auto effect = w->graphicsEffect();
		if (effect && effect->isEnabled()) {
			return nullptr; // shown through a picture (a fade)
		} else if (w == window) {
			break;
		}
	}
	const auto store = window->backingStore();
	const auto handle = window->windowHandle();
	// Without a size the window was never painted: a plain one has no image
	// yet, and Qt gives an address in it all the same.
	if (!store
		|| !handle
		|| store->size().isEmpty()
		|| (handle->surfaceType() != QSurface::RasterSurface
			&& !store->handle()->rhi(handle))
		|| _widget->nativeParentWidget() != window) {
		return nullptr;
	}
	const auto device = store->paintDevice();
	if (!device || device->devType() != QInternal::Image) {
		return nullptr;
	}
	const auto image = static_cast<QImage*>(device);
	return (image->depth() == kPixel * 8) ? image : nullptr;
}

bool LiveLayer::actual(const QImage *image) const {
	return !_below.isNull()
		&& (_below.format() == image->format())
		&& (_ratio == image->devicePixelRatio())
		&& (_origin == _widget->mapTo(_widget->window(), QPoint()))
		&& (_area == ToPixels(QRect(_origin, _widget->size()), _ratio).boundingRect());
}

void LiveLayer::keep(QPainter &p, const QRegion &region) {
	const auto image = target();
	const auto engine = p.paintEngine();
	if (!image || !engine || engine->paintDevice() != image) {
		// Painted somewhere else, a picture of the widget or a fade: what
		// the window shows here may change without another paintEvent.
		_known = QRegion();
		return;
	}
	if (!actual(image)) {
		_ratio = image->devicePixelRatio();
		_origin = _widget->mapTo(_widget->window(), QPoint());
		_area = ToPixels(QRect(_origin, _widget->size()), _ratio).boundingRect();
		_below = QImage(_area.size(), image->format());
		_known = QRegion();
	}
	const auto painted = ToPixels(region.translated(_origin), _ratio)
		& _area
		& image->rect();
	Copy(*image, QPoint(), _below, _area.topLeft(), painted);
	_known += painted;
}

template <typename Callback>
void LiveLayer::enumerateAbove(Callback &&callback) const {
	const auto window = _widget->window();
	const auto origin = _widget->mapTo(window, QPoint());
	auto under = static_cast<QWidget*>(_widget.get());
	while (!under->isWindow() && under->parentWidget()) {
		// Children are listed bottom to top.
		const auto &list = under->parentWidget()->children();
		for (auto i = list.indexOf(under) + 1; i < list.size(); ++i) {
			if (!list[i]->isWidgetType()) {
				continue;
			}
			const auto widget = static_cast<QWidget*>(list[i]);
			if (widget->isWindow() || !widget->isVisible()) {
				continue;
			}
			const auto position = widget->mapTo(window, QPoint()) - origin;
			const auto mask = widget->mask();
			const auto shape = mask.isEmpty()
				? QRegion(QRect(position, widget->size()))
				: mask.translated(position);
			callback(widget, position, shape);
		}
		under = under->parentWidget();
	}
}

bool LiveLayer::covered() const {
	auto result = false;
	const auto full = QRegion(_widget->rect());
	enumerateAbove([&](QWidget *widget, QPoint, const QRegion &shape) {
		if (!widget->testAttribute(Qt::WA_TransparentForMouseEvents)
			&& (full - shape).isEmpty()) {
			result = true;
		}
	});
	return result;
}

void LiveLayer::repaint(const QRegion &region, const Fn<void(QPainter&)> &paint) {
	// Without what opaque widgets hide.
	const auto visible = region & _widget->visibleRegion();
	if (visible.isEmpty()) {
		return;
	}
	const auto window = _widget->window();
	const auto image = target();
	const auto pixels = image
		? ToPixels(visible.translated(_widget->mapTo(window, QPoint())), image->devicePixelRatio())
		: QRegion();
	if (!image) {
		_known = QRegion();
		_widget->update(region);
		return;
	} else if (!actual(image)
		|| !image->rect().contains(pixels.boundingRect())
		|| !(pixels - _known).isEmpty()
		|| !window->updatesEnabled()
		|| !window->windowHandle()->isExposed()) {
		// All of it: what moves reaches new spots with every frame.
		_widget->update();
		return;
	}
	const auto store = window->backingStore();
	const auto shown = visible.translated(_origin);
	store->beginPaint(shown);
	Copy(_below, _area.topLeft(), *image, QPoint(), pixels);
	{
		auto p = QPainter(image);
		p.translate(_origin);
		p.setClipRegion(visible);
		p.save();
		paint(p);
		p.restore();
		enumerateAbove([&](QWidget *widget, QPoint position, const QRegion &shape) {
			const auto touched = visible & shape;
			if (!touched.isEmpty()) {
				widget->render(
					&p,
					touched.boundingRect().topLeft(),
					touched.translated(-position),
					QWidget::DrawChildren);
			}
		});
	}
	store->endPaint();
	const auto i = ranges::find(NotShown, window, [](const Drawn &drawn) {
		return drawn.window.data();
	});
	if (i != end(NotShown)) {
		i->region += shown;
	} else {
		NotShown.push_back({ window, shown });
	}
	++_direct;
}

// As Qt hands a painted region of a window over to the system.
void LiveLayer::Flush() {
	for (const auto &[window, region] : base::take(NotShown)) {
		const auto store = window ? window->backingStore() : nullptr;
		const auto handle = window ? window->windowHandle() : nullptr;
		if (!store || !handle) {
			continue;
		} else if (!store->handle()->rhi(handle)) {
			store->flush(region, handle);
			continue;
		}
		// lib_ui keeps its windows on Direct3D (GL::EnsureWindowRhi). None
		// of our windows with an effect shows a widget that is a texture.
		auto none = QPlatformTextureList();
		const auto result = store->handle()->rhiFlush(
			handle,
			window->devicePixelRatio(),
			region,
			QPoint(),
			&none,
			window->testAttribute(Qt::WA_TranslucentBackground));
		if (result != QPlatformBackingStore::FlushSuccess) {
			window->update(); // Qt recovers a lost device in its own flush
		}
	}
}

void LiveLayer::forget() {
	_below = QImage();
	_known = QRegion();
}

} // namespace Ui
