// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/translation.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QUrlQuery>
#include <QtTest/QtTest>

using namespace Window::Translation;

class TranslationTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void googleUrlEncodesEveryCharacter() {
		const auto url = GoogleUrl(u"a+b & c=d #e ação"_q, u"pt"_q);
		QCOMPARE(url.host(), u"translate.googleapis.com"_q);
		const auto query = url.query(QUrl::FullyEncoded);
		QVERIFY(query.startsWith(u"client=gtx&sl=auto&tl=pt&dt=t&q="_q));
		QVERIFY(!query.contains(u'+'));
		QVERIFY(!query.contains(u" "_q));
		QVERIFY(query.contains(u"%2B"_q)); // '+' stays a plus, not a space
		QCOMPARE(QUrlQuery(url).queryItemValue(u"q"_q, QUrl::FullyDecoded), u"a+b & c=d #e ação"_q);
	}

	void googleUrlTrimsLongText() {
		const auto url = GoogleUrl(QString(kMaxChars + 100, u'x'), u"en"_q);
		QCOMPARE(QUrlQuery(url).queryItemValue(u"q"_q, QUrl::FullyDecoded).size(), kMaxChars);
	}

	void parsesGoogleAnswers() {
		const auto good = ParseGoogle(R"([[["Hello, ","Olá, ",null,null,10],["world","mundo",null,null,10]],null,"pt"])");
		QCOMPARE(good.text, u"Hello, world"_q);
		QCOMPARE(good.detected, u"pt"_q);
		QVERIFY(good.error.isEmpty());
		QVERIFY(!ParseGoogle("<html>blocked</html>").error.isEmpty());
		QVERIFY(!ParseGoogle("[[],null,\"en\"]").error.isEmpty());
	}

	void parsesLibreAnswers() {
		const auto good = ParseLibre(R"({"translatedText":"Hola","detectedLanguage":{"confidence":90,"language":"en"}})");
		QCOMPARE(good.text, u"Hola"_q);
		QCOMPARE(good.detected, u"en"_q);
		QVERIFY(ParseLibre(R"({"error":"Invalid API key"})").error.contains(u"Invalid API key"_q));
		QVERIFY(!ParseLibre("nonsense").error.isEmpty());
	}

	void libreRequest() {
		QCOMPARE(LibreUrl(u"https://tr.example.org/"_q), QUrl(u"https://tr.example.org/translate"_q));
		QCOMPARE(LibreUrl(u"https://tr.example.org/translate"_q), QUrl(u"https://tr.example.org/translate"_q));
		const auto body = QJsonDocument::fromJson(LibreBody(u"hi"_q, u"es"_q)).object();
		QCOMPARE(body.value(u"q"_q).toString(), u"hi"_q);
		QCOMPARE(body.value(u"source"_q).toString(), u"auto"_q);
		QCOMPARE(body.value(u"target"_q).toString(), u"es"_q);
	}

	void serversMustBeWebAddresses() {
		QCOMPARE(NormalizeServer(u"  https://tr.example.org// "_q), u"https://tr.example.org"_q);
		QCOMPARE(NormalizeServer(u"http://192.168.1.5:5000"_q), u"http://192.168.1.5:5000"_q);
		QVERIFY(NormalizeServer(u"file:///etc/passwd"_q).isEmpty());
		QVERIFY(NormalizeServer(u"javascript:alert(1)"_q).isEmpty());
		QVERIFY(NormalizeServer(u"tr.example.org"_q).isEmpty());
		QVERIFY(LibreUrl(u"ftp://x"_q).isEmpty());
	}
};

QTEST_GUILESS_MAIN(TranslationTests)
#include "translation_tests.moc"
