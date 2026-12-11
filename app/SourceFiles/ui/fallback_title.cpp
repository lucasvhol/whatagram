// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fallback_title.h"

#include <QtCore/QCoreApplication>

namespace Ui::Whatagram {

QString UnknownContactTitle() {
	return QCoreApplication::translate("Whatagram", "Unknown contact");
}

QString FallbackTitle(const QString &jid, const QString &pushName) {
	if (jid == QStringLiteral("0@s.whatsapp.net")) {
		return QStringLiteral("WhatsApp"); // The official account, not a phone number.
	}
	const auto user = jid.section('@', 0, 0);
	if (jid.endsWith(QStringLiteral("@s.whatsapp.net")) && !user.isEmpty()) {
		return '+' + user;
	}
	if (jid.endsWith(QStringLiteral("@lid")) || jid.endsWith(QStringLiteral("@hosted.lid"))) {
		const auto push = pushName.trimmed();
		if (push.isEmpty()) {
			return UnknownContactTitle();
		}
		return push.startsWith('~') ? push : ('~' + push);
	}
	return user;
}

} // namespace Ui::Whatagram
