// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/style/style_core_types.h"

#include <QtCore/QList>
#include <QtCore/QString>
#include <QtGui/QTextLayout>

class QPainter;

namespace Ui::Emoji {
class One;
} // namespace Ui::Emoji

namespace Ui::Whatagram {

// lib_ui draws emoji from sprite sheets. Telegram's are not bundled (licence
// not reviewed), so every emoji is drawn from the system emoji font (Segoe UI
// Emoji) instead, when it is first shown.
//
// Call after style::StartManager(). Fills lib_ui's emoji tables (without
// them any emoji in a message crashes the text parser) and takes over its
// drawing.
void InitEmoji(const QString &emojiCacheFolder);

// Paints `emoji` in a `size` x `size` logical box at (x, y), rendered from
// the system emoji font straight at the device's pixel size and cached.
void DrawEmoji(
	QPainter &p,
	const Ui::Emoji::One *emoji,
	int size,
	int x,
	int y);

// One line of plain text (elided by the caller) at `baseline`, in the
// painter's pen, with the flags of DrawEmoji: Windows' own are two letters
// in the color of the text. `formats`: parts in another color.
void PaintTextLine(
	QPainter &p,
	int left,
	int baseline,
	const style::font &font,
	const QString &text,
	QList<QTextLayout::FormatRange> formats = {});

} // namespace Ui::Whatagram
