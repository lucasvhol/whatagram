// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fallback_title.h"
#include "ui/official_avatar.h"
#include "ui/text_match.h"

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

	void announcementsGlyphIsAMegaphone() {
		QVERIFY(!IsAnnouncementGroup(u"120363000000000098@g.us"_s));
		SetAnnouncementGroups({ u"120363000000000098@g.us"_s });
		QVERIFY(IsAnnouncementGroup(u"120363000000000098@g.us"_s));
		SetAnnouncementGroups({}); // adds only: still known
		QVERIFY(IsAnnouncementGroup(u"120363000000000098@g.us"_s));
		for (const auto pixels : { 16, 42, 46, 92, 160 }) {
			const auto image = AnnouncementsAvatarImage(pixels);
			QCOMPARE(image.size(), QSize(pixels, pixels));
			QCOMPARE(qAlpha(image.pixel(0, 0)), 0);
			// The horn is white; above it is the teal circle.
			const auto horn = image.pixelColor(pixels * 50 / 100, pixels * 50 / 100);
			QVERIFY2(horn.red() > 200 && horn.blue() > 200, qPrintable(QString::number(pixels)));
			const auto bg = image.pixelColor(pixels / 2, pixels / 10);
			QVERIFY(bg.green() > bg.red());
		}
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

	void businessHoursUseTheLocalClock() {
		const auto american = QLocale(QLocale::English, QLocale::UnitedStates);
		const auto text = QStringLiteral("Mon: 09:00 \u2013 18:30\nTue: Closed\nWed: 00:00 \u2013 12:00, 13:00 \u2013 23:59");
		// Newer locale data puts a narrow space before AM and PM.
		auto shown = Ui::Whatagram::WithLocalTimes(text, american);
		shown.replace(QChar(0x202F), QChar(' '));
		QCOMPARE(shown, QStringLiteral("Mon: 9:00 AM \u2013 6:30 PM\nTue: Closed\nWed: 12:00 AM \u2013 12:00 PM, 1:00 PM \u2013 11:59 PM"));
		const auto german = QLocale(QLocale::German, QLocale::Germany);
		QCOMPARE(Ui::Whatagram::WithLocalTimes(text, german), text);
		QCOMPARE(Ui::Whatagram::WithLocalTimes(QStringLiteral("Open 24 hours"), american), QStringLiteral("Open 24 hours"));
	}

	void nameSearchIgnoresCaseAndAccents() {
		QVERIFY(SearchWords(u"joao"_s).matches(u"Jo\u00e3o Silva"_s));
		QVERIFY(SearchWords(u"JO\u00c3O"_s).matches(u"joao silva"_s));
		QVERIFY(SearchWords(u"silva jo"_s).matches(u"Jo\u00e3o Silva"_s)); // any order
		QVERIFY(SearchWords(u"joao"_s).matches(u"Joa\u0303o"_s)); // the accent as its own character
		QVERIFY(SearchWords(u"strasse"_s).matches(u"Stra\u00dfe"_s));
		QVERIFY(SearchWords(u"oystein"_s).matches(u"\u00d8ystein"_s));
		QVERIFY(SearchWords(u"lukasz"_s).matches(u"\u0141ukasz"_s));
		QVERIFY(!SearchWords(u"joao costa"_s).matches(u"Jo\u00e3o Silva"_s));
		QVERIFY(SearchWords(u"  "_s).empty());
		QVERIFY(SearchWords(u""_s).matches(u"Anyone"_s));
	}

	void nameSearchFindsNumbersButNotIds() {
		const auto phone = u"15550001111@s.whatsapp.net"_s;
		QVERIFY(SearchWords(u"5550001"_s).matches(u"Ana"_s, phone));
		QVERIFY(SearchWords(u"+1 (555) 000-1111"_s).matches(u"Ana"_s, phone));
		QVERIFY(!SearchWords(u"999"_s).matches(u"Ana"_s, phone));
		// The ids' own words are in every chat: they find nothing.
		QVERIFY(!SearchWords(u"whatsapp"_s).matches(u"Ana"_s, phone));
		QVERIFY(!SearchWords(u"net"_s).matches(u"Ana"_s, phone));
		QVERIFY(!SearchWords(u"us"_s).matches(u"Family"_s, u"120363000000000001@g.us"_s));
		QVERIFY(!SearchWords(u"12345"_s).matches(u"Ana"_s, u"123456789012345@lid"_s));
	}

	void foundTextIsInTheOriginal() {
		const auto check = [](const QString &text, const QString &needle, const QString &expected) {
			const auto found = FindForSearch(text, needle);
			QCOMPARE(found ? text.mid(found.position, found.length) : QString(), expected);
		};
		check(u"Bom dia, Jo\u00e3o!"_s, u"joao"_s, u"Jo\u00e3o"_s);
		check(u"Bom dia, Joa\u0303o!"_s, u"joa"_s, u"Joa\u0303"_s);
		check(u"\U0001F600 Caf\u00e9"_s, u"cafe"_s, u"Caf\u00e9"_s);
		check(u"Stra\u00dfe 5"_s, u"strass"_s, u"Stra\u00df"_s);
		check(u"nothing here"_s, u"joao"_s, QString());
		check(u"text"_s, QString(), QString());
	}
};

QTEST_GUILESS_MAIN(IdentityTests)
#include "identity_tests.moc"
