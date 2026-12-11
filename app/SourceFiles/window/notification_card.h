// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QRect>

class QPainter;

namespace Window {

struct NotificationData;

// A notification popup's card: shadow, background, the chat's photo, its
// title and two lines of text. `rightInset` keeps the title clear of the
// close button. The popups and the first-run wizard's preview share it.
void PaintNotificationCard(
	QPainter &p,
	QRect card,
	const NotificationData &data,
	int rightInset);

} // namespace Window
