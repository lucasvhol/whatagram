// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fallback_title.h"

#include <QtTest/QtTest>

using namespace Ui::Whatagram;
using namespace Qt::StringLiterals;

class IdentityTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void phoneNumberShowsTheNumber() {
		QCOMPARE(FallbackTitle(u"15550001111@s.whatsapp.net"_s), u"+15550001111"_s);
		QCOMPARE(FallbackTitle(u"0@s.whatsapp.net"_s), u"WhatsApp"_s);
	}

	void lidNeverRendersAsDigits() {
		for (const auto &jid : { u"123456789012345@lid"_s, u"123456789012345@hosted.lid"_s }) {
			const auto title = FallbackTitle(jid);
			QCOMPARE(title, UnknownContactTitle());
			QVERIFY(!title.contains(u"123456789012345"_s));
		}
	}

	void lidUsesThePushNameMarked() {
		QCOMPARE(FallbackTitle(u"123456789012345@lid"_s, u"Ana"_s), u"~Ana"_s);
		QCOMPARE(FallbackTitle(u"123456789012345@lid"_s, u"~Ana"_s), u"~Ana"_s);
		QCOMPARE(FallbackTitle(u"123456789012345@lid"_s, u"  "_s), UnknownContactTitle());
		// A phone number ignores the push name: the number is confirmed.
		QCOMPARE(FallbackTitle(u"15550001111@s.whatsapp.net"_s, u"Ana"_s), u"+15550001111"_s);
	}
};

QTEST_GUILESS_MAIN(IdentityTests)
#include "identity_tests.moc"
