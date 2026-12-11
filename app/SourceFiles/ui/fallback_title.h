// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>

namespace Ui::Whatagram {

// The text shown for a chat or person whose name is unknown. A phone-number
// JID shows its number. A LID never shows its digits (SY S2): it shows the
// push name, marked "~Name", when the caller has one, else "Unknown contact".
[[nodiscard]] QString FallbackTitle(const QString &jid, const QString &pushName = QString());

// Localizable "Unknown contact".
[[nodiscard]] QString UnknownContactTitle();

} // namespace Ui::Whatagram
