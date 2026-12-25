// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_layout.h"

#include <algorithm>
#include <cmath>

namespace Window {
namespace {

[[nodiscard]] double Aspect(QSize size) {
	return double(size.width()) / size.height();
}

// Thumbnails are tiny, so their shape is only roughly the media's.
[[nodiscard]] bool SameShape(QSize a, QSize b) {
	return std::abs(std::log(Aspect(a) / Aspect(b))) < 0.12;
}

} // namespace

QSize StatusMediaShape(QSize stated, QSize thumbnail) {
	if (stated.isEmpty()) {
		return thumbnail.isEmpty() ? QSize() : thumbnail;
	} else if (thumbnail.isEmpty() || SameShape(stated, thumbnail)) {
		return stated;
	}
	return SameShape(stated.transposed(), thumbnail) ? stated.transposed() : thumbnail;
}

bool StatusArrowsFit(int windowWidth, const StatusMetrics &metrics) {
	return windowWidth >= metrics.arrowsFrom;
}

QSize StatusLargestFrame(QSize window, const StatusMetrics &metrics) {
	const auto side = StatusArrowsFit(window.width(), metrics) ? metrics.arrows : metrics.margin;
	return QSize(
		std::clamp(window.width() - 2 * side, 1, metrics.maxWidth),
		std::max(window.height() - metrics.top - metrics.bottom, 1));
}

QRect StatusFrame(QSize window, QSize shape, const StatusMetrics &metrics) {
	const auto place = [&](int top) {
		auto local = metrics;
		local.top = top;
		const auto largest = StatusLargestFrame(window, local);
		const auto size = shape.isEmpty()
			? QSize(std::max(largest.height() * 9 / 16, metrics.minWidth), largest.height())
			: shape.scaled(largest, Qt::KeepAspectRatio)
				.expandedTo(QSize(metrics.minWidth, metrics.minHeight));
		const auto fitted = size.boundedTo(largest);
		return QRect(
			(window.width() - fitted.width()) / 2,
			top + (largest.height() - fitted.height()) / 2,
			fitted.width(),
			fitted.height());
	};
	const auto result = place(metrics.top);
	// In a narrow window the X would cover the frame's own buttons.
	const auto close = QRect(window.width() - metrics.closeSize, 0, metrics.closeSize, metrics.closeSize);
	return result.intersects(close) ? place(std::max(metrics.top, metrics.closeSize)) : result;
}

QRect StatusMediaRect(QSize frame, QSize media) {
	if (media.isEmpty()) {
		return QRect(QPoint(), frame);
	}
	auto size = media.scaled(frame, Qt::KeepAspectRatio);
	// A pixel or two of rounding is not worth a visible line of backdrop.
	if (frame.width() - size.width() <= 2) {
		size.setWidth(frame.width());
	}
	if (frame.height() - size.height() <= 2) {
		size.setHeight(frame.height());
	}
	return QRect(
		QPoint((frame.width() - size.width()) / 2, (frame.height() - size.height()) / 2),
		size);
}

const QString *StatusNeighbour(
		const std::vector<QString> &order,
		const std::vector<QString> &available,
		const QString &current,
		int step) {
	const auto at = std::find(begin(order), end(order), current);
	if (at == end(order) || !step) {
		return nullptr;
	}
	const auto count = int(order.size());
	for (auto i = int(at - begin(order)) + step; i >= 0 && i < count; i += step) {
		if (std::find(begin(available), end(available), order[i]) != end(available)) {
			return &order[i];
		}
	}
	return nullptr;
}

} // namespace Window
