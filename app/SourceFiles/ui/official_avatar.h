// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>
#include <QtGui/QImage>

namespace Ui::Whatagram {

// The official WhatsApp account (SY S6) has no fetchable picture. It shows a
// neutral in-house glyph instead: a green circle with a generic speech bubble.
// Deliberately not the WhatsApp logo.
[[nodiscard]] bool IsOfficialAccount(const QString &jid);

// The glyph at `pixels` device pixels, circle-cropped, transparent outside.
[[nodiscard]] QImage OfficialAvatarImage(int pixels);

} // namespace Ui::Whatagram
