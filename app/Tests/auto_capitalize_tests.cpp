// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/auto_capitalize.h"

#include <QtCore/QMimeData>
#include <QtGui/QKeyEvent>
#include <QtGui/QSyntaxHighlighter>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>
#include <QtTest/QtTest>

using namespace History;

namespace {

// Reformats every block on each change, like DraftHighlighter.
class BoldEverything final : public QSyntaxHighlighter {
public:
	using QSyntaxHighlighter::QSyntaxHighlighter;
	int passes = 0;

protected:
	void highlightBlock(const QString &text) override {
		++passes;
		auto format = QTextCharFormat();
		format.setFontWeight(QFont::Bold);
		setFormat(0, int(text.size()), format);
	}
};

// Ctrl+V pastes fixed text, without the system clipboard.
class PasteEdit final : public QTextEdit {
protected:
	void keyPressEvent(QKeyEvent *e) override {
		if (e->matches(QKeySequence::Paste)) {
			auto mime = QMimeData();
			mime.setText(u"pasted"_q);
			insertFromMimeData(&mime);
			return;
		}
		QTextEdit::keyPressEvent(e);
	}
};

struct Field {
	explicit Field(bool enabled = true, QLocale locale = QLocale(QLocale::English))
	: on(enabled) {
		capitalizer = new AutoCapitalizer(
			&edit,
			[=] { return on; },
			[=] { return locale; });
	}
	void type(const QString &text) {
		QTest::keyClicks(&edit, text);
		capitalizer->flush();
	}
	void key(int key, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
		QTest::keyClick(&edit, Qt::Key(key), modifiers);
		capitalizer->flush();
	}
	// Types one character at a time, each processed (a slow typist).
	void typeSlowly(const QString &text) {
		for (const auto ch : text) {
			type(QString(ch));
		}
	}
	[[nodiscard]] QString text() const {
		return edit.toPlainText();
	}

	PasteEdit edit;
	bool on = true;
	AutoCapitalizer *capitalizer = nullptr;
};

} // namespace

class AutoCapitalizeTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void capitalizedFirst_data();
	void capitalizedFirst();
	void addresses_data();
	void addresses();
	void typingCapitalizes();
	void slowTypingCapitalizes();
	void disabledLeavesText();
	void setTextAndDraftsStay();
	void pasteStays();
	void typingInFrontOfTextStays();
	void undoRestoresLowercaseAndSticks();
	void emptiedFieldCapitalizesAgain();
	void addressReverts();
	void addressTypedAtOnceStays();
	void turkishLocale();
	void highlighterDoesNotLoop();
	void onlyTheFirstLine();
	void wordAfterSpaceIsKept();
};

void AutoCapitalizeTests::capitalizedFirst_data() {
	QTest::addColumn<QString>("input");
	QTest::addColumn<QString>("expected");
	QTest::newRow("ascii") << u"hi there"_q << u"Hi there"_q;
	QTest::newRow("empty") << QString() << QString();
	QTest::newRow("already") << u"Hi"_q << u"Hi"_q;
	QTest::newRow("digit") << u"1st"_q << u"1st"_q;
	QTest::newRow("space") << u" hi"_q << u" hi"_q;
	QTest::newRow("punct") << u"(hi)"_q << u"(hi)"_q;
	QTest::newRow("accented") << u"été"_q << u"Été"_q;
	QTest::newRow("combining") << u"été"_q << u"Été"_q;
	QTest::newRow("titlecase dz") << u"ǆungla"_q << u"ǅungla"_q;
	QTest::newRow("sharp s") << u"ßa"_q << u"ßa"_q;
	QTest::newRow("greek") << u"αβ"_q << u"Αβ"_q;
	QTest::newRow("cyrillic") << u"при"_q << u"При"_q;
	QTest::newRow("cjk") << u"你好"_q << u"你好"_q;
	QTest::newRow("emoji") << u"\U0001F600 hi"_q << u"\U0001F600 hi"_q;
	QTest::newRow("deseret") << u"\U00010428x"_q << u"\U00010400x"_q;
	QTest::newRow("english i") << u"i am"_q << u"I am"_q;
}

void AutoCapitalizeTests::capitalizedFirst() {
	QFETCH(QString, input);
	QFETCH(QString, expected);
	QCOMPARE(CapitalizedFirst(input, QLocale(QLocale::English)), expected);
}

void AutoCapitalizeTests::addresses_data() {
	QTest::addColumn<QString>("word");
	QTest::addColumn<bool>("address");
	QTest::newRow("www") << u"www.example.com"_q << true;
	QTest::newRow("www partial") << u"www."_q << true;
	QTest::newRow("https") << u"https://x.org"_q << true;
	QTest::newRow("scheme only") << u"http:"_q << true;
	QTest::newRow("mail") << u"me@example.com"_q << true;
	QTest::newRow("domain") << u"example.com"_q << true;
	QTest::newRow("domain path") << u"github.com/x"_q << true;
	QTest::newRow("plain") << u"hello"_q << false;
	QTest::newRow("sentence end") << u"hi."_q << false;
	QTest::newRow("abbreviation") << u"e.g."_q << false;
	QTest::newRow("empty") << QString() << false;
}

void AutoCapitalizeTests::addresses() {
	QFETCH(QString, word);
	QFETCH(bool, address);
	QCOMPARE(LooksLikeAddress(word), address);
}

void AutoCapitalizeTests::typingCapitalizes() {
	auto field = Field();
	field.type(u"hi there"_q);
	QCOMPARE(field.text(), u"Hi there"_q);
	QCOMPARE(field.edit.textCursor().position(), 8);
}

void AutoCapitalizeTests::slowTypingCapitalizes() {
	auto field = Field();
	field.typeSlowly(u"hey you"_q);
	QCOMPARE(field.text(), u"Hey you"_q);
}

void AutoCapitalizeTests::disabledLeavesText() {
	auto field = Field(false);
	field.type(u"hi"_q);
	QCOMPARE(field.text(), u"hi"_q);
	// Switched on later: what is there stays, new text capitalizes.
	field.on = true;
	field.type(u"!"_q);
	QCOMPARE(field.text(), u"hi!"_q);
}

void AutoCapitalizeTests::setTextAndDraftsStay() {
	auto field = Field();
	field.edit.setPlainText(u"restored draft"_q);
	field.capitalizer->flush();
	QCOMPARE(field.text(), u"restored draft"_q);
	auto cursor = field.edit.textCursor();
	cursor.movePosition(QTextCursor::End);
	field.edit.setTextCursor(cursor);
	field.type(u" more"_q);
	QCOMPARE(field.text(), u"restored draft more"_q);
}

void AutoCapitalizeTests::pasteStays() {
	auto field = Field();
	field.key(Qt::Key_V, Qt::ControlModifier);
	QCOMPARE(field.text(), u"pasted"_q);
}

void AutoCapitalizeTests::typingInFrontOfTextStays() {
	auto field = Field();
	field.edit.setPlainText(u"ello"_q);
	auto cursor = field.edit.textCursor();
	cursor.setPosition(0);
	field.edit.setTextCursor(cursor);
	field.type(u"h"_q);
	QCOMPARE(field.text(), u"hello"_q);
}

void AutoCapitalizeTests::undoRestoresLowercaseAndSticks() {
	auto field = Field();
	field.type(u"h"_q);
	QCOMPARE(field.text(), u"H"_q);
	// Our capital is its own undo step.
	field.key(Qt::Key_Z, Qt::ControlModifier);
	QCOMPARE(field.text(), u"h"_q);
	// And the correction holds while typing on.
	field.type(u"ello"_q);
	QCOMPARE(field.text(), u"hello"_q);
	// Typing is still one step further back.
	field.key(Qt::Key_Z, Qt::ControlModifier);
	QVERIFY(field.text().size() < 5);
}

void AutoCapitalizeTests::emptiedFieldCapitalizesAgain() {
	auto field = Field();
	field.type(u"h"_q);
	field.key(Qt::Key_Z, Qt::ControlModifier);
	QCOMPARE(field.text(), u"h"_q);
	field.key(Qt::Key_Backspace);
	QVERIFY(field.text().isEmpty());
	field.type(u"ok"_q);
	QCOMPARE(field.text(), u"Ok"_q);
	// Sent: the composer clears the field.
	field.edit.clear();
	field.type(u"next"_q);
	QCOMPARE(field.text(), u"Next"_q);
}

void AutoCapitalizeTests::addressReverts() {
	auto field = Field();
	field.typeSlowly(u"www.site.com is up"_q);
	QCOMPARE(field.text(), u"www.site.com is up"_q);

	auto other = Field();
	other.typeSlowly(u"example.com"_q);
	QCOMPARE(other.text(), u"example.com"_q);
}

void AutoCapitalizeTests::addressTypedAtOnceStays() {
	auto field = Field();
	field.type(u"https://x.org"_q);
	QCOMPARE(field.text(), u"https://x.org"_q);
}

void AutoCapitalizeTests::turkishLocale() {
	auto turkish = Field(true, QLocale(QLocale::Turkish));
	turkish.type(u"iyi"_q);
	QCOMPARE(turkish.text(), u"İyi"_q);
	auto english = Field(true, QLocale(QLocale::English));
	english.type(u"it"_q);
	QCOMPARE(english.text(), u"It"_q);
}

void AutoCapitalizeTests::highlighterDoesNotLoop() {
	auto field = Field();
	auto highlighter = new BoldEverything(field.edit.document());
	field.typeSlowly(u"hi"_q);
	QCoreApplication::processEvents();
	QCOMPARE(field.text(), u"Hi"_q);
	QVERIFY(highlighter->passes < 50);
	// The capital keeps the highlighter's format.
	auto cursor = QTextCursor(field.edit.document());
	cursor.setPosition(1);
	QCOMPARE(cursor.block().layout()->formats().isEmpty(), false);
}

void AutoCapitalizeTests::onlyTheFirstLine() {
	auto field = Field();
	field.type(u"one"_q);
	field.key(Qt::Key_Return, Qt::ShiftModifier);
	field.type(u"two"_q);
	QCOMPARE(field.text(), u"One\ntwo"_q);
}

void AutoCapitalizeTests::wordAfterSpaceIsKept() {
	// After the first word, typing an address later does not revert.
	auto field = Field();
	field.typeSlowly(u"see example.com"_q);
	QCOMPARE(field.text(), u"See example.com"_q);
}

int main(int argc, char **argv) {
	QApplication app(argc, argv);
	AutoCapitalizeTests tc;
	return QTest::qExec(&tc, argc, argv);
}

#include "auto_capitalize_tests.moc"
