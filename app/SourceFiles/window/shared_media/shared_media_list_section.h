// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "window/shared_media/shared_media_types.h"

#include <QtCore/QDate>
#include <QtCore/QRect>

namespace Window::SharedMedia {

struct GridMetrics {
	int columns = 1;
	int side = 1;
	int left = 0;
	int gap = 0;

	[[nodiscard]] int pitch() const;
	[[nodiscard]] QRect tile(int index, int top) const;
};

[[nodiscard]] GridMetrics CalculateGrid(int width, int minSide, int gap, int margin);
[[nodiscard]] bool HasDateHeaders(SharedKind kind);
[[nodiscard]] QDate SectionDate(SharedKind kind, QDate date);
[[nodiscard]] QString SectionLabel(SharedKind kind, QDate date);

} // namespace Window::SharedMedia
