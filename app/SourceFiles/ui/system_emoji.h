// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>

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

} // namespace Ui::Whatagram
