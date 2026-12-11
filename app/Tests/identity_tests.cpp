// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fallback_title.h"
#include "ui/official_avatar.h"

#include <QtTest/QtTest>

using namespace Ui::Whatagram;
using namespace Qt::StringLiterals;

class IdentityTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void officialAccountGlyphAtEverySize() {
		QVERIFY(IsOfficialAccount(u"0@s.whatsapp.net"_s));
		QVERIFY(!IsOfficialAccount(u"15550001111@s.whatsapp.net"_s));
		for (const auto pixels : { 16, 24, 42, 46, 84, 92, 160 }) {
			const auto image = OfficialAvatarImage(pixels);
			QCOMPARE(image.size(), QSize(pixels, pixels));
			QCOMPARE(qAlpha(image.pixel(0, 0)), 0); // circle-cropped
			const auto edge = image.pixelColor(pixels / 2, pixels / 10);
			QVERIFY(edge.green() > edge.red() && edge.green() > edge.blue());
			// The bubble's left part is white, between its rounded corner and the dots.
			const auto bubble = image.pixelColor(pixels * 30 / 100, pixels * 46 / 100);
			QVERIFY2(bubble.red() > 200 && bubble.blue() > 200, qPrintable(QString::number(pixels)));
		}
		QCOMPARE(OfficialAvatarImage(0).size(), QSize(1, 1));
	}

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
