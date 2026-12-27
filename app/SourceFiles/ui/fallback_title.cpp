// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fallback_title.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QRegularExpression>
#include <QtCore/QTime>

namespace Ui::Whatagram {

QString WithLocalTimes(const QString &text, const QLocale &locale) {
	static const auto kTime = QRegularExpression(QStringLiteral("\\b([01]\\d|2[0-3]):([0-5]\\d)\\b"));
	auto result = QString();
	auto from = 0;
	for (auto i = kTime.globalMatch(text); i.hasNext();) {
		const auto match = i.next();
		result += QStringView(text).mid(from, match.capturedStart() - from);
		result += locale.toString(
			QTime(match.capturedView(1).toInt(), match.capturedView(2).toInt()),
			QLocale::ShortFormat);
		from = match.capturedEnd();
	}
	return result + QStringView(text).mid(from);
}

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

QString FormatPhoneNumber(const QString &phone) {
	if (!phone.startsWith('+')) {
		return phone;
	}
	const auto digits = phone.mid(1);
	for (const auto ch : digits) {
		if (!ch.isDigit()) {
			return phone;
		}
	}
	// Brazil (+55): 12 digits (+55 AA XXXX-XXXX) or 13 digits (+55 AA XXXXX-XXXX).
	if (digits.startsWith(QStringLiteral("55"))) {
		if (digits.size() == 12) {
			return QStringLiteral("+55 %1 %2-%3")
				.arg(digits.mid(2, 2), digits.mid(4, 4), digits.mid(8, 4));
		}
		if (digits.size() == 13) {
			return QStringLiteral("+55 %1 %2-%3")
				.arg(digits.mid(2, 2), digits.mid(4, 5), digits.mid(9, 4));
		}
	}
	// North America (+1): 11 digits (+1 (AAA) XXX-XXXX).
	if (digits.startsWith('1') && digits.size() == 11) {
		return QStringLiteral("+1 (%1) %2-%3")
			.arg(digits.mid(1, 3), digits.mid(4, 3), digits.mid(7, 4));
	}
	// Generic international grouping: +CC ...
	if (digits.size() >= 8) {
		const auto ccLen = (digits.size() <= 10) ? 1 : 2;
		const auto cc = digits.left(ccLen);
		const auto rest = digits.mid(ccLen);
		auto grouped = QString();
		for (auto i = 0; i < rest.size(); i += 4) {
			if (!grouped.isEmpty()) {
				grouped += (i + 4 >= rest.size()) ? '-' : ' ';
			}
			grouped += rest.mid(i, 4);
		}
		return '+' + cc + ' ' + grouped;
	}
	return phone;
}

} // namespace Ui::Whatagram
