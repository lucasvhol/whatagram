// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>
#include <QtGui/QColor>

class QPainter;

namespace Ui::Telezap {

// Stable 0..7 color index for an id (like tdesktop's peer color index).
[[nodiscard]] int ColorIndex(const QString &id);
[[nodiscard]] QColor UserpicBg(int index);
[[nodiscard]] QColor NameFg(int index);

// Initials circle (tdesktop draws Ui::EmptyUserpic the same way).
void PaintInitialsUserpic(
	QPainter &p,
	int x,
	int y,
	int size,
	const QString &id,
	const QString &title);

// The text shown for a chat whose name is unknown: its phone number.
[[nodiscard]] QString FallbackTitle(const QString &jid);

// Chat list date: time today, weekday this week, date otherwise.
[[nodiscard]] QString DialogDate(int64_t ts);
// Message time "HH:mm".
[[nodiscard]] QString MessageTime(int64_t ts);
// Day separator text, e.g. "November 26" or "November 26, 2025".
[[nodiscard]] QString DayTitle(int64_t ts);
[[nodiscard]] int64_t DayKey(int64_t ts);

} // namespace Ui::Telezap
