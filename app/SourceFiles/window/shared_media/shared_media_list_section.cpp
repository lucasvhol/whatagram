// SPDX-License-Identifier: GPL-3.0-or-later
//
// Grid calculation and category grouping adapted from Telegram Desktop.
// See https://github.com/telegramdesktop/tdesktop/blob/0daf093773c00f0b6d499df536ec555edc17b67c/LEGAL
#include "window/shared_media/shared_media_list_section.h"

#include <QtCore/QLocale>
#include <algorithm>

namespace Window::SharedMedia {
namespace {

bool GroupByMonth(SharedKind kind) {
	return kind == SharedKind::Media
		|| kind == SharedKind::Photos
		|| kind == SharedKind::Videos
		|| kind == SharedKind::Gifs
		|| kind == SharedKind::Files
		|| kind == SharedKind::Voice;
}

} // namespace

int GridMetrics::pitch() const {
	return side + gap;
}

QRect GridMetrics::tile(int index, int top) const {
	return QRect(
		left + (index % columns) * pitch(),
		top + (index / columns) * pitch(),
		side,
		side);
}

GridMetrics CalculateGrid(int width, int minSide, int gap, int margin) {
	width = std::max(width, 1);
	margin = std::clamp(margin, 0, (width - 1) / 2);
	const auto available = width - 2 * margin + gap;
	const auto columns = std::max(available / (minSide + gap), 1);
	const auto side = available / columns - gap;
	const auto left = (width - columns * (side + gap) + gap) / 2;
	return { columns, side, left, gap };
}

bool HasDateHeaders(SharedKind kind) {
	return kind != SharedKind::CommonGroups && kind != SharedKind::Audio;
}

QDate SectionDate(SharedKind kind, QDate date) {
	if (!HasDateHeaders(kind)) {
		return {};
	}
	return GroupByMonth(kind) && date.isValid()
		? QDate(date.year(), date.month(), 1)
		: date;
}

QString SectionLabel(SharedKind kind, QDate date) {
	if (!HasDateHeaders(kind)) {
		return {};
	}
	if (!date.isValid()) {
		return QStringLiteral("Unknown date");
	}
	const auto locale = QLocale::system();
	const auto today = QDate::currentDate();
	if (GroupByMonth(kind)) {
		// As Telegram does: this year's months go without the year.
		return locale.toString(date, date.year() == today.year()
			? QStringLiteral("MMMM")
			: QStringLiteral("MMMM yyyy"));
	}
	if (date == today) {
		return QStringLiteral("Today");
	} else if (date == today.addDays(-1)) {
		return QStringLiteral("Yesterday");
	}
	return locale.toString(date, date.year() == today.year()
		? QStringLiteral("MMMM d")
		: QStringLiteral("MMMM d, yyyy"));
}

} // namespace Window::SharedMedia
