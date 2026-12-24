// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/window_placement.h"

#include "core/application.h"

#include <algorithm>

namespace Window {
namespace {

// This much of the top edge is enough to grab the window by.
constexpr auto kGrabWidth = 120;
constexpr auto kGrabHeight = 24;

[[nodiscard]] int64_t Area(QRect rect) {
	return rect.isEmpty() ? 0 : (int64_t(rect.width()) * rect.height());
}

} // namespace

std::optional<WindowPlacement> SavedWindowPlacement() {
	const auto settings = Core::SettingsFile();
	const auto normal = settings.value(u"window/geometry"_q).toRect();
	if (!normal.isValid()) {
		return std::nullopt;
	}
	return WindowPlacement{
		.normal = normal,
		.maximized = settings.value(u"window/maximized"_q, false).toBool(),
	};
}

void SaveWindowPlacement(const WindowPlacement &placement) {
	if (!placement.normal.isValid() || SavedWindowPlacement() == placement) {
		return;
	}
	auto settings = Core::SettingsFile();
	settings.setValue(u"window/geometry"_q, placement.normal);
	settings.setValue(u"window/maximized"_q, placement.maximized);
}

QRect FitWindowPlacement(
		QRect wanted,
		const std::vector<QRect> &screens,
		QSize minimum) {
	if (!wanted.isValid()) {
		return QRect();
	}
	wanted.setSize(wanted.size().expandedTo(minimum));
	const auto grab = QRect(wanted.topLeft(), QSize(wanted.width(), kGrabHeight));
	auto best = QRect();
	auto bestArea = int64_t(0);
	for (const auto &screen : screens) {
		const auto top = grab.intersected(screen);
		if (top.width() >= std::min(kGrabWidth, wanted.width())
			&& top.height() >= kGrabHeight
			&& wanted.width() <= screen.width()
			&& wanted.height() <= screen.height()) {
			return wanted;
		}
		if (const auto area = Area(wanted.intersected(screen)); area > bestArea) {
			bestArea = area;
			best = screen;
		}
	}
	if (best.isEmpty()) {
		return QRect();
	}
	const auto size = wanted.size().boundedTo(best.size()).expandedTo(minimum);
	const auto fit = [](int value, int from, int length, int available) {
		return std::max(std::min(value, from + available - length), from);
	};
	return QRect(
		QPoint(
			fit(wanted.x(), best.x(), size.width(), best.width()),
			fit(wanted.y(), best.y(), size.height(), best.height())),
		size);
}

} // namespace Window
