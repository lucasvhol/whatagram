// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/spell_check.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QMutex>
#include <QtCore/QProcess>
#include <QtCore/QSemaphore>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtGui/QGuiApplication>
#include <QtTest/QtTest>

#include <atomic>
#include <cstdio>
#include <cstdlib>

using namespace Ui::Whatagram;
using namespace Qt::StringLiterals;

using State = SpellChecker::State;

namespace {

[[nodiscard]] QStringList Words(const QString &text) {
	auto result = QStringList();
	auto till = 0;
	for (const auto &range : SpellWords(text)) {
		if (range.offset < till || range.length <= 0 || range.offset + range.length > text.size()) {
			return { u"BAD RANGE"_s };
		}
		till = range.offset + range.length;
		result.push_back(text.mid(range.offset, range.length));
	}
	return result;
}

// What the languages below were asked, from any thread.
struct Log {
	QMutex mutex;
	QStringList asked;
	QStringList suggested;
	QStringList added;
	QSet<QThread*> threads;
	std::atomic<int> alive = 0;
	QSemaphore gate; // taken by each lookup if `gated`
	std::atomic<bool> gated = false;

	void note(QStringList &where, const QString &what) {
		const auto lock = QMutexLocker(&mutex);
		where.push_back(what);
		threads.insert(QThread::currentThread());
	}
	[[nodiscard]] QStringList copy(const QStringList &which) {
		const auto lock = QMutexLocker(&mutex);
		return which;
	}
};

// A language with a few words. Nothing here touches Windows' dictionary.
class FakeLanguage final : public SpellLanguage {
public:
	FakeLanguage(
		std::shared_ptr<Log> log,
		const QString &tag,
		const QStringList &words,
		const QHash<QString, QStringList> &suggestions = {})
	: _log(std::move(log))
	, _tag(tag)
	, _words(words)
	, _suggestions(suggestions) {
		++_log->alive;
	}
	~FakeLanguage() override {
		--_log->alive;
	}

	QString tag() const override {
		return _tag;
	}
	std::optional<std::vector<WordRange>> mistakes(const QString &word) override {
		_log->note(_log->asked, word);
		if (_log->gated) {
			_log->gate.acquire();
		}
		if (word == u"broken"_s) {
			return std::nullopt;
		}
		auto result = std::vector<WordRange>();
		if (_words.contains(word)) {
			return result;
		}
		// Like Windows: the parts of a compound are judged one by one.
		auto offset = 0;
		for (const auto &part : word.split(u'-')) {
			if (!_words.contains(part)) {
				result.push_back({ offset, int(part.size()) });
			}
			offset += int(part.size()) + 1;
		}
		return result;
	}
	QStringList suggestions(const QString &part) override {
		_log->note(_log->suggested, part);
		return _suggestions.value(part);
	}
	void add(const QString &word) override {
		_log->note(_log->added, word);
		_words.push_back(word);
	}

private:
	const std::shared_ptr<Log> _log;
	const QString _tag;
	QStringList _words;
	const QHash<QString, QStringList> _suggestions;
};

using Open = std::function<SpellChecker::Languages()>;

[[nodiscard]] Open TwoLanguages(std::shared_ptr<Log> log) {
	return [=] {
		auto result = SpellChecker::Languages();
		result.push_back(std::make_unique<FakeLanguage>(
			log,
			u"en-US"_s,
			QStringList{ u"hello"_s, u"well"_s, u"known"_s, u"don't"_s, u"voice"_s },
			QHash<QString, QStringList>{
				{ u"helo"_s, { u"hello"_s, u"halo"_s, u"help"_s, u"held"_s, u"hero"_s, u"hell"_s } },
				{ u"voce"_s, { u"voice"_s, u"vice"_s, u"voce"_s } },
				{ u"knwon"_s, { u"known"_s, u"know"_s } },
				{ u"wel"_s, { u"well"_s, u"we"_s } },
				{ u"dont'"_s, { u"don't"_s } },
				{ u"do'nt"_s, { u"don't"_s } },
			}));
		result.push_back(std::make_unique<FakeLanguage>(
			log,
			u"pt-BR"_s,
			QStringList{ u"ol\u00e1"_s, u"voc\u00ea"_s, u"guarda-chuva"_s, u"d'\u00e1gua"_s },
			QHash<QString, QStringList>{
				{ u"voce"_s, { u"voc\u00ea"_s, u"vice"_s, u"doce"_s } },
			}));
		return result;
	};
}

// The answer for a word, waiting for it as an app would: by the callback.
[[nodiscard]] State Answer(SpellChecker &checker, const QString &word, int timeout = 5000) {
	auto timer = QElapsedTimer();
	timer.start();
	auto state = checker.check(word);
	while (state == State::Unknown && timer.elapsed() < timeout) {
		QTest::qWait(1);
		state = checker.check(word);
	}
	return state;
}

[[nodiscard]] std::optional<QStringList> Suggestions(SpellChecker &checker, const QString &word, int timeout = 5000) {
	const auto result = std::make_shared<std::optional<QStringList>>();
	checker.suggestions(word, [=](QStringList list) { *result = list; });
	if (*result) {
		return std::nullopt; // it must not answer from the call itself
	}
	static_cast<void>(QTest::qWaitFor([&] { return result->has_value(); }, timeout));
	return *result;
}

[[nodiscard]] bool WaitAvailable(SpellChecker &checker, int timeout = 5000) {
	return QTest::qWaitFor([&] { return checker.available(); }, timeout);
}

// Different words nobody knows: "wqaaaa", "wqbaaa"...
[[nodiscard]] QString Nonsense(int i) {
	auto result = u"wq"_s;
	for (auto k = 0; k != 4; ++k, i /= 26) {
		result += QChar(u'a' + (i % 26));
	}
	return result;
}

[[nodiscard]] QString Has(const QStringList &tags, const QString &language) {
	for (const auto &tag : tags) {
		if (tag.startsWith(language, Qt::CaseInsensitive)) {
			return tag;
		}
	}
	return QString();
}

} // namespace

class WordsTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void split_data() {
		QTest::addColumn<QString>("text");
		QTest::addColumn<QStringList>("words");
		const auto row = [](const char *name, const QString &text, const QStringList &words) {
			QTest::newRow(name) << text << words;
		};
		row("empty", QString(), {});
		row("spaces", u" \n\t "_s, {});
		row("plain", u"Hello, big world!"_s, { u"Hello"_s, u"big"_s, u"world"_s });
		row("lines", u"one\ntwo\r\nthree\u2028four"_s, { u"one"_s, u"two"_s, u"three"_s, u"four"_s });
		row("slash and dots", u"and/or yes...no"_s, { u"and"_s, u"or"_s, u"yes"_s, u"no"_s });
		row("no space after a period", u"Acabou.Vamos l\u00e1"_s, { u"Acabou"_s, u"Vamos"_s, u"l\u00e1"_s });

		row("https", u"see https://example.com/some/path?q=wrng#frag now"_s, { u"see"_s, u"now"_s });
		row("in parentheses", u"(see http://exmple.org/a_(b)) now"_s, { u"see"_s, u"now"_s });
		row("other scheme", u"open tg://resolve?domain=abc ok"_s, { u"open"_s, u"ok"_s });
		row("after a colon", u"site:https://exmple.net/wrng ok"_s, { u"site"_s, u"ok"_s });
		row("www", u"go www.exmple.whatever/wrng ok"_s, { u"go"_s, u"ok"_s });
		row("bare domain", u"go exmple.com, or exmple.com.br/wrng ok"_s, { u"go"_s, u"or"_s, u"ok"_s });
		row("bare domain with a port", u"go exmple.dev:8080/wrng ok"_s, { u"go"_s, u"ok"_s });
		row("domain after an elision", u"de l'exmple.com oui"_s, { u"de"_s, u"oui"_s });
		row("file name", u"open relatorio.pdf ok"_s, { u"open"_s, u"ok"_s });
		row("link then emoji object", u"https://exmple.com/a\uFFFChello"_s, { u"hello"_s });
		row("word against a link", u"`aa`bb exmple.com's cc"_s, { u"aa"_s, u"bb"_s, u"cc"_s });
		row("international domain", u"go b\u00fccher.de ok"_s, { u"go"_s, u"ok"_s });

		row("e-mail", u"write to jo.silva+tag@exmple.com.br please"_s, { u"write"_s, u"to"_s, u"please"_s });
		row("e-mail in brackets", u"<jose@exmple.org> ok"_s, { u"ok"_s });
		row("mailto", u"mailto:jose@exmple.org ok"_s, { u"ok"_s });
		row("name at host", u"root@localhst ok"_s, { u"ok"_s });

		row("mention", u"hi @joaozinho, and @maria.silva_x ok"_s, { u"hi"_s, u"and"_s, u"ok"_s });
		row("mention with accents", u"@Jo\u00e3o ol\u00e1"_s, { u"ol\u00e1"_s });
		row("lone at", u"look @ this"_s, { u"look"_s, u"this"_s });
		row("tag", u"so #blessd and #foo_bar-baz ok"_s, { u"so"_s, u"and"_s, u"ok"_s });
		row("tag then text", u"#tag,next"_s, { u"next"_s });

		row("digits", u"abc123 1st 3D covid-19 10h30 H2O 5kg m\u00b2 ok"_s, { u"ok"_s });
		row("other digits", u"abc\u0663 ok"_s, { u"ok"_s });
		row("number", u"1234 12.50 +55 11 99999-0000"_s, {});

		row("code", u"run `git comit` now"_s, { u"run"_s, u"now"_s });
		row("code block", u"see ```int mian() {\n\tretrun 0;\n}``` ok"_s, { u"see"_s, u"ok"_s });
		row("code block with backticks", u"```a `wrng` b``` ok"_s, { u"ok"_s });
		row("two codes", u"`aa` mid `bb` end"_s, { u"mid"_s, u"end"_s });
		row("not closed", u"one `two three"_s, { u"one"_s, u"two"_s, u"three"_s });
		row("not closed on its line", u"one `two\nthree` four"_s, { u"one"_s, u"two"_s, u"three"_s, u"four"_s });
		row("block not closed", u"```one two"_s, { u"one"_s, u"two"_s });
		row("not code inside a word", u"it`s and that`s"_s, { u"it"_s, u"and"_s, u"that"_s });

		row("capitals", u"OK BRB the NASA GUARDA-CHUVA D'\u00c1GUA \u00c9PICO ok"_s, { u"the"_s, u"ok"_s });
		row("not all capitals", u"McDonald PDFs iPhone Hello"_s, { u"McDonald"_s, u"PDFs"_s, u"iPhone"_s, u"Hello"_s });
		row("single letters", u"a I \u00e9 e\u0301 o ok"_s, { u"ok"_s });
		row("two letters", u"um d\u00e1 l'a"_s, { u"um"_s, u"d\u00e1"_s, u"l'a"_s });

		row("emoji object inside", u"hel\uFFFClo ok"_s, { u"ok"_s });
		row("two emoji objects inside", u"hel\uFFFC\uFFFClo ok"_s, { u"ok"_s });
		row("emoji object beside", u"\uFFFChello\uFFFC big\uFFFC\uFFFC"_s, { u"hello"_s, u"big"_s });
		row("only an emoji object", u"\uFFFC"_s, {});

		row("apostrophe", u"don't stop, rock'n'roll d'\u00e1gua"_s, { u"don't"_s, u"stop"_s, u"rock'n'roll"_s, u"d'\u00e1gua"_s });
		row("curly apostrophe", u"don\u2019t d\u2019\u00e1gua"_s, { u"don\u2019t"_s, u"d\u2019\u00e1gua"_s });
		row("quotes", u"'hello' \u2018big\u2019 \u201cworld\u201d \"yes\""_s, { u"hello"_s, u"big"_s, u"world"_s, u"yes"_s });
		row("hyphen", u"guarda-chuva faz\u00ea-lo-ia"_s, { u"guarda-chuva"_s, u"faz\u00ea-lo-ia"_s });
		row("other hyphens", u"guarda\u2010chuva guarda\u2011chuva"_s, { u"guarda\u2010chuva"_s, u"guarda\u2011chuva"_s });
		row("dashes", u"one - two -- three--four \u2014five\u2014"_s, { u"one"_s, u"two"_s, u"three"_s, u"four"_s, u"five"_s });
		row("hyphen at the end", u"pr\u00e9- e p\u00f3s-"_s, { u"pr\u00e9"_s, u"p\u00f3s"_s });

		row("combining accents", u"cafe\u0301 voce\u0302s a\u0303o"_s, { u"cafe\u0301"_s, u"voce\u0302s"_s, u"a\u0303o"_s });
		row("accent after an emoji", u"\u2764\uFE0Fhello"_s, { u"hello"_s });
		row("surrogate letters", u"\U00010428\U00010429\U0001042A ok"_s, { u"\U00010428\U00010429\U0001042A"_s, u"ok"_s });
		row("one surrogate letter", u"\U00010428 ok"_s, { u"ok"_s });
		row("emoji beside", u"hello\U0001F600 \U0001F468\u200D\U0001F469\u200D\U0001F467big"_s, { u"hello"_s, u"big"_s });
		row("broken surrogates", u"one\xD83D two \xDE00three"_s, { u"one"_s, u"two"_s, u"three"_s });

		row("bold, italic, strike", u"*bold* _italic words_ ~strike~"_s, { u"bold"_s, u"italic"_s, u"words"_s, u"strike"_s });
		row("identifier", u"call do_the_thng ok"_s, { u"call"_s, u"ok"_s });
		row("other alphabets", u"\u043f\u0440\u0438\u0432\u0435\u0442 \u05e9\u05dc\u05d5\u05dd"_s, { u"\u043f\u0440\u0438\u0432\u0435\u0442"_s, u"\u05e9\u05dc\u05d5\u05dd"_s });
		row("without spaces", u"\u4f60\u597d\u4e16\u754c \u3053\u3093\u306b\u3061\u306f \u0e2a\u0e27\u0e31\u0e2a\u0e14\u0e35 ok"_s, { u"ok"_s });
	}

	void split() {
		QFETCH(QString, text);
		QFETCH(QStringList, words);
		QCOMPARE(Words(text), words);
	}

	void offsets() {
		const auto text = u"\U0001F600 cafe\u0301 `x` don't"_s;
		const auto ranges = SpellWords(text);
		QCOMPARE(ranges.size(), size_t(2));
		QCOMPARE(ranges[0].offset, 3); // the emoji takes two
		QCOMPARE(ranges[0].length, 5); // so does the accented letter
		QCOMPARE(ranges[1].offset, 13);
		QCOMPARE(ranges[1].length, 5);
	}

	// A pasted wall of text must not make typing slow, whatever is in it.
	void longTexts_data() {
		QTest::addColumn<QString>("piece");
		QTest::newRow("prose") << u"Hello there, don't be late. "_s;
		QTest::newRow("dots") << u"a.b."_s;
		QTest::newRow("open code") << u" `a"_s;
		QTest::newRow("backticks") << u"`"_s;
		QTest::newRow("fences") << u"``` a"_s;
		QTest::newRow("at signs") << u"a@"_s;
		QTest::newRow("underscores") << u"_"_s;
		QTest::newRow("spoiled") << u"a_"_s;
		QTest::newRow("hyphens") << u"a-"_s;
		QTest::newRow("accents") << u"\u0301"_s;
		QTest::newRow("links") << u"http://a "_s;
		QTest::newRow("one word") << u"x"_s;
	}

	void longTexts() {
		QFETCH(QString, piece);
		const auto text = piece.repeated(65536 / piece.size());
		auto timer = QElapsedTimer();
		timer.start();
		const auto count = SpellWords(text).size();
		const auto took = timer.nsecsElapsed() / 1000000.;
		qInfo("65536 characters: %d words in %.2f ms", int(count), took);
		QVERIFY2(took < 200., "Too slow: it must be linear");
	}
};

class CheckerTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void unknownThenAnswer() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		QVERIFY(!checker.available());
		QCOMPARE(checker.check(u"hello"_s), State::Unknown);
		QCOMPARE(Answer(checker, u"hello"_s), State::Right);
		QCOMPARE(Answer(checker, u"helo"_s), State::Wrong);
		QVERIFY(checker.available());
		QCOMPARE(checker.languages(), (QStringList{ u"en-US"_s, u"pt-BR"_s }));
		QCOMPARE(checker.check(QString()), State::Unknown);
	}

	void anyLanguageAccepts() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		QCOMPARE(Answer(checker, u"voc\u00ea"_s), State::Right);
		QCOMPARE(Answer(checker, u"voice"_s), State::Right);
		QCOMPARE(Answer(checker, u"guarda-chuva"_s), State::Right);
		QCOMPARE(Answer(checker, u"voce"_s), State::Wrong);
	}

	void nobodyCanJudge() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		// No Russian here: not a mistake, and nobody is even asked.
		QCOMPARE(Answer(checker, u"\u043f\u0440\u0438\u0432\u0435\u0442"_s), State::Right);
		QVERIFY(log->copy(log->asked).isEmpty());
		// Both languages failed to check it.
		QCOMPARE(Answer(checker, u"broken"_s), State::Right);
	}

	void askedOnce() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		for (auto i = 0; i != 100; ++i) {
			static_cast<void>(checker.check(u"hello"_s));
		}
		QCOMPARE(Answer(checker, u"hello"_s), State::Right);
		for (auto i = 0; i != 100; ++i) {
			QCOMPARE(checker.check(u"hello"_s), State::Right);
		}
		QCOMPARE(log->copy(log->asked), QStringList{ u"hello"_s });
	}

	void sameWordTypedDifferently() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		QCOMPARE(Answer(checker, u"voc\u00ea"_s), State::Right);
		QCOMPARE(checker.check(u"voce\u0302"_s), State::Right); // from the cache
		QCOMPARE(Answer(checker, u"don't"_s), State::Right);
		QCOMPARE(checker.check(u"don\u2019t"_s), State::Right);
		QCOMPARE(Answer(checker, u"guarda-chuva"_s), State::Right);
		QCOMPARE(checker.check(u"guarda\u2011chuva"_s), State::Right);
		QCOMPARE(checker.check(u"guarda-\u00adchuva"_s), State::Right);
	}

	void viewOfAnotherText() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		auto text = u"hello helo"_s;
		static_cast<void>(checker.check(QString::fromRawData(text.constData(), 5)));
		text.fill(u'x');
		QCOMPARE(Answer(checker, u"hello"_s), State::Right);
		QCOMPARE(log->copy(log->asked), QStringList{ u"hello"_s });
	}

	void batches() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		QVERIFY(WaitAvailable(checker));
		auto calls = 0;
		auto thread = (QThread*)nullptr;
		checker.setUpdated([&] {
			++calls;
			thread = QThread::currentThread();
		});
		for (auto i = 0; i != 500; ++i) {
			QCOMPARE(checker.check(Nonsense(i)), State::Unknown);
		}
		QCOMPARE(calls, 0); // never from check() itself
		QTRY_COMPARE(checker.check(Nonsense(499)), State::Wrong);
		for (auto i = 0; i != 500; ++i) {
			QCOMPARE(checker.check(Nonsense(i)), State::Wrong);
		}
		qInfo("500 words: %d calls", calls);
		QVERIFY(calls >= 1 && calls <= 5);
		QCOMPARE(thread, QThread::currentThread());
		const auto before = calls;
		QTest::qWait(150);
		QCOMPARE(calls, before); // and quiet afterwards
	}

	void slowLookupsComeInParts() {
		const auto log = std::make_shared<Log>();
		log->gated = true;
		auto checker = SpellChecker([=] {
			auto result = SpellChecker::Languages();
			result.push_back(std::make_unique<FakeLanguage>(log, u"en-US"_s, QStringList{ u"hello"_s }));
			return result;
		});
		QVERIFY(WaitAvailable(checker));
		auto calls = 0;
		checker.setUpdated([&] { ++calls; });
		QCOMPARE(checker.check(u"hello"_s), State::Unknown);
		QCOMPARE(checker.check(u"helo"_s), State::Unknown);
		QTest::qWait(130);
		QCOMPARE(calls, 0);
		log->gate.release();
		// The first is shown although the second isn't ready.
		QTRY_COMPARE(calls, 1);
		QCOMPARE(checker.check(u"hello"_s), State::Right);
		QCOMPARE(checker.check(u"helo"_s), State::Unknown);
		log->gate.release();
		QTRY_COMPARE(calls, 2);
		QCOMPARE(checker.check(u"helo"_s), State::Wrong);
	}

	void updatedWhenAvailable() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		auto calls = 0;
		checker.setUpdated([&] { ++calls; });
		QTRY_COMPARE(calls, 1);
		QVERIFY(checker.available());
	}

	void languageOfText() {
		using Fit = SpellChecker::Fit;
		const auto log = std::make_shared<Log>();
		// English and Brazilian Portuguese are ours. Each text here is what
		// the detection answers.
		auto checker = SpellChecker(TwoLanguages(log), 100, [=](const QString &text) {
			log->note(log->asked, text.left(20));
			return text.section(u'!', 0, 0).split(u' ', Qt::SkipEmptyParts);
		});
		auto calls = 0;
		checker.setUpdated([&] { ++calls; });
		const auto fit = [&](const QString &text) {
			auto result = checker.fit(text);
			static_cast<void>(QTest::qWaitFor([&] {
				result = checker.fit(text);
				return result != Fit::Unknown;
			}));
			return result;
		};
		QCOMPARE(checker.fit(u"en"_s), Fit::Unknown); // never waits
		QCOMPARE(fit(u"en"_s), Fit::Ours);
		QVERIFY(calls > 0);
		QCOMPARE(fit(u"pt fr"_s), Fit::Ours);
		QCOMPARE(fit(u"pt-PT"_s), Fit::Ours);
		QCOMPARE(fit(u"fr en"_s), Fit::Foreign); // the likeliest one counts
		QCOMPARE(fit(u"gl pt"_s), Fit::Unsure);
		QCOMPARE(fit(u"nl"_s), Fit::Foreign);
		QCOMPARE(fit(u"!"_s), Fit::Unsure);

		// Asked once, also while a long text goes on.
		const auto text = u"de!"_s + QString(5000, u'x');
		QCOMPARE(fit(text), Fit::Foreign);
		const auto asked = log->copy(log->asked).size();
		QCOMPARE(checker.fit(text), Fit::Foreign);
		QCOMPARE(checker.fit(text + u"y"_s), Fit::Foreign);
		QTest::qWait(20);
		QCOMPARE(log->copy(log->asked).size(), asked);
		QCOMPARE(log->threads.size(), qsizetype(1)); // the background one
	}

	void languageWithoutDetection() {
		using Fit = SpellChecker::Fit;
		auto checker = SpellChecker(TwoLanguages(std::make_shared<Log>()));
		QVERIFY(QTest::qWaitFor([&] { return checker.fit(u"hello"_s) == Fit::Unsure; }));
	}

	void cacheIsBounded() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log), 100);
		for (auto i = 0; i != 100; ++i) {
			QCOMPARE(Answer(checker, Nonsense(i)), State::Wrong);
			// In use all the time, so it stays.
			QCOMPARE(Answer(checker, u"hello"_s), State::Right);
		}
		for (auto i = 100; i != 200; ++i) {
			QCOMPARE(Answer(checker, Nonsense(i)), State::Wrong);
			QCOMPARE(checker.check(u"hello"_s), State::Right);
		}
		QCOMPARE(log->copy(log->asked).count(u"hello"_s), 1);
		QCOMPARE(checker.check(Nonsense(199)), State::Wrong);
		QCOMPARE(checker.check(Nonsense(0)), State::Unknown); // left long ago
	}

	void suggestions() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		// At most five, in the order given.
		QCOMPARE(*Suggestions(checker, u"helo"_s), (QStringList{ u"hello"_s, u"halo"_s, u"help"_s, u"held"_s, u"hero"_s }));
		// The best of each language first, none twice, not the word itself.
		QCOMPARE(*Suggestions(checker, u"voce"_s), (QStringList{ u"voice"_s, u"voc\u00ea"_s, u"vice"_s, u"doce"_s }));
		// Only the wrong part changes.
		QCOMPARE(*Suggestions(checker, u"well-knwon"_s), (QStringList{ u"well-known"_s, u"well-know"_s }));
		QCOMPARE(*Suggestions(checker, u"wel-knwon"_s), (QStringList{ u"well-known"_s, u"we-known"_s }));
		// The apostrophe as it was typed.
		QCOMPARE(*Suggestions(checker, u"do\u2019nt"_s), QStringList{ u"don\u2019t"_s });
		QCOMPARE(*Suggestions(checker, u"do'nt"_s), QStringList{ u"don't"_s });
		QCOMPARE(*Suggestions(checker, u"wqzz"_s), QStringList());
		QCOMPARE(*Suggestions(checker, QString()), QStringList());
	}

	void suggestionsBeforeLookups() {
		const auto log = std::make_shared<Log>();
		log->gated = true;
		auto checker = SpellChecker(TwoLanguages(log));
		for (auto i = 0; i != 100; ++i) {
			static_cast<void>(checker.check(Nonsense(i)));
		}
		auto answered = false;
		checker.suggestions(u"helo"_s, [&](QStringList) { answered = true; });
		// Two languages for the word being looked up, two for this one.
		log->gate.release(4);
		QTRY_VERIFY(answered);
		QVERIFY(log->copy(log->asked).size() <= 5);
		log->gated = false;
		log->gate.release(1000);
	}

	void addToDictionary() {
		const auto log = std::make_shared<Log>();
		auto checker = SpellChecker(TwoLanguages(log));
		QCOMPARE(Answer(checker, u"zapfast"_s), State::Wrong);
		QCOMPARE(Answer(checker, u"well-zapfast"_s), State::Wrong);
		QCOMPARE(Answer(checker, u"helo"_s), State::Wrong);
		auto calls = 0;
		checker.setUpdated([&] { ++calls; });
		checker.addToDictionary(u"zapfast"_s);
		QCOMPARE(checker.check(u"zapfast"_s), State::Wrong); // not yet
		QTRY_COMPARE(calls, 1);
		QCOMPARE(checker.check(u"zapfast"_s), State::Right);
		QCOMPARE(Answer(checker, u"well-zapfast"_s), State::Right); // asked again
		QCOMPARE(checker.check(u"helo"_s), State::Wrong); // still known
		QCOMPARE(log->copy(log->added), QStringList{ u"zapfast"_s }); // in one language
	}

	void noLanguages() {
		auto checker = SpellChecker([] { return SpellChecker::Languages(); });
		auto calls = 0;
		checker.setUpdated([&] { ++calls; });
		QCOMPARE(checker.check(u"hello"_s), State::Unknown);
		const auto list = Suggestions(checker, u"helo"_s);
		QVERIFY(list.has_value()); // answered, with nothing
		QVERIFY(list->isEmpty());
		checker.addToDictionary(u"helo"_s);
		QTest::qWait(150);
		QVERIFY(!checker.available());
		QCOMPARE(checker.check(u"hello"_s), State::Unknown);
		QCOMPARE(checker.check(u"helo"_s), State::Unknown);
		QCOMPARE(calls, 0);
	}

	void oneBackgroundThread() {
		const auto log = std::make_shared<Log>();
		{
			auto checker = SpellChecker(TwoLanguages(log));
			QCOMPARE(Answer(checker, u"helo"_s), State::Wrong);
			QVERIFY(Suggestions(checker, u"helo"_s).has_value());
			checker.addToDictionary(u"helo"_s);
			QTRY_COMPARE(checker.check(u"helo"_s), State::Right);
			QCOMPARE(log->alive.load(), 2);
		}
		QCOMPARE(log->threads.size(), 1);
		QVERIFY(!log->threads.contains(QThread::currentThread()));
		QCOMPARE(log->alive.load(), 0); // gone with the checker
	}

	void destroyedWithWorkQueued() {
		auto calls = 0;
		for (auto round = 0; round != 200; ++round) {
			const auto log = std::make_shared<Log>();
			{
				auto checker = SpellChecker(TwoLanguages(log));
				checker.setUpdated([&] { ++calls; });
				for (auto i = 0; i != 200; ++i) {
					static_cast<void>(checker.check(Nonsense(i)));
				}
				checker.suggestions(u"helo"_s, [&](QStringList) { ++calls; });
				if (round % 3 == 1) {
					QThread::yieldCurrentThread();
				} else if (round % 3 == 2) {
					QThread::usleep(300); // some results are on their way
				}
			}
			QCOMPARE(log->alive.load(), 0);
			QCoreApplication::processEvents();
			QCOMPARE(calls, 0);
		}
		QTest::qWait(50);
		QCOMPARE(calls, 0);
	}

	void destroyedFromItsCallbacks() {
		const auto log = std::make_shared<Log>();
		auto checker = std::make_unique<SpellChecker>(TwoLanguages(log));
		auto calls = 0;
		checker->suggestions(u"helo"_s, [&](QStringList) { ++calls; });
		checker->setUpdated([&] {
			checker = nullptr;
			++calls;
		});
		QTRY_VERIFY(!checker);
		QTest::qWait(20);
		QCOMPARE(calls, 1); // not the suggestions after it

		checker = std::make_unique<SpellChecker>(TwoLanguages(log));
		checker->suggestions(u"helo"_s, [&](QStringList) { checker = nullptr; });
		checker->suggestions(u"voce"_s, [&](QStringList) { ++calls; });
		QTRY_VERIFY(!checker);
		QTest::qWait(20);
		QVERIFY(calls <= 2); // the second only if it came before
		QCOMPARE(log->alive.load(), 0);
	}

	void stuckLookupDoesNotHang() {
		const auto log = std::make_shared<Log>();
		log->gated = true;
		auto calls = 0;
		auto timer = QElapsedTimer();
		{
			auto checker = SpellChecker(TwoLanguages(log));
			QVERIFY(WaitAvailable(checker));
			checker.setUpdated([&] { ++calls; });
			static_cast<void>(checker.check(u"hello"_s));
			QTRY_COMPARE(log->copy(log->asked).size(), 1);
			timer.start();
		}
		const auto took = timer.elapsed();
		qInfo("Gave up on a stuck lookup after %d ms", int(took));
		QVERIFY(took >= 500 && took < 2000);
		QCOMPARE(log->alive.load(), 2);
		log->gate.release(10); // it wakes up with the checker gone
		QTRY_COMPARE(log->alive.load(), 0);
		QTest::qWait(20);
		QCOMPARE(calls, 0);
	}
};

// Windows' own checkers. Only questions here: adding a word would change the
// dictionary of whoever runs the tests.
class WindowsTests final : public QObject {
	Q_OBJECT

private:
	std::unique_ptr<SpellChecker> _checker;
	QString _english;
	QString _portuguese;

private Q_SLOTS:
	void initTestCase() {
		// The very first: nothing of Windows' is loaded in this process yet.
		auto timer = QElapsedTimer();
		timer.start();
		_checker = std::make_unique<SpellChecker>();
		const auto made = timer.nsecsElapsed() / 1000000.;
		static_cast<void>(_checker->check(u"hello"_s));
		const auto asked = timer.nsecsElapsed() / 1000000.;
		static_cast<void>(QTest::qWaitFor([&] {
			return _checker->check(u"hello"_s) != State::Unknown;
		}, 5000));
		const auto answered = timer.nsecsElapsed() / 1000000.;
		if (!WaitAvailable(*_checker, 3000)) {
			qInfo("Languages: none");
			return;
		}
		qInfo("Languages: %s", qPrintable(_checker->languages().join(u", "_s)));
		qInfo("Made in %.3f ms, first check() returned at %.3f ms, its answer came at %.1f ms", made, asked, answered);
		_english = Has(_checker->languages(), u"en"_s);
		_portuguese = Has(_checker->languages(), u"pt"_s);
	}

	void cleanupTestCase() {
		_checker = nullptr;
	}

	void english() {
		if (_english.isEmpty()) {
			QSKIP("SKIPPED: Windows has no English spell checker for this user's languages");
		}
		for (const auto &word : { u"hello"_s, u"Hello"_s, u"world"_s, u"don't"_s, u"don\u2019t"_s, u"well-known"_s, u"cafe\u0301"_s }) {
			QVERIFY2(Answer(*_checker, word) == State::Right, qPrintable(word));
		}
		for (const auto &word : { u"helllo"_s, u"wrold"_s, u"recieve"_s, u"well-knwon"_s }) {
			QVERIFY2(Answer(*_checker, word) == State::Wrong, qPrintable(word));
		}
	}

	void englishSuggestions() {
		if (_english.isEmpty()) {
			QSKIP("SKIPPED: Windows has no English spell checker for this user's languages");
		}
		const auto check = [&](const QString &word, const QString &expected) {
			auto timer = QElapsedTimer();
			timer.start();
			const auto list = Suggestions(*_checker, word);
			qInfo("%s: %s (%.1f ms)", qPrintable(word), list ? qPrintable(list->join(u", "_s)) : "no answer", timer.nsecsElapsed() / 1000000.);
			return list && list->size() <= 5 && list->contains(expected);
		};
		QVERIFY(check(u"helllo"_s, u"hello"_s));
		QVERIFY(check(u"recieve"_s, u"receive"_s));
		QVERIFY(check(u"well-knwon"_s, u"well-known"_s));
		QVERIFY(check(u"dont"_s, u"don't"_s));
	}

	// Windows' detection, with the texts that were half underlined before.
	void languageOfText() {
		using Fit = SpellChecker::Fit;
		const auto fit = [&](const QString &text) {
			auto result = Fit::Unknown;
			static_cast<void>(QTest::qWaitFor([&] {
				result = _checker->fit(text);
				return result != Fit::Unknown;
			}));
			return result;
		};
		if (!Has(_checker->languages(), u"en"_s).isEmpty()) {
			for (const auto &text : {
				u"Please recieve this mesage and tell me tomorow if the adress is right."_s,
				u"I am runing late"_s,
				u"Can you send teh file?"_s,
				u"I dont konw"_s,
			}) {
				QVERIFY2(fit(text) == Fit::Ours, qPrintable(text));
			}
		}
		QCOMPARE(fit(u"tomorow"_s), Fit::Unsure); // one word doesn't tell
		for (const auto &[language, text] : {
			std::pair(u"pt"_s, u"Oi, me liga a noite por favor, no fim do dia."_s),
			std::pair(u"pt"_s, u"Vou chegar tarde hoje"_s),
			std::pair(u"de"_s, u"Kannst du mir helfen"_s),
			std::pair(u"fr"_s, u"Je suis en retard"_s),
		}) {
			const auto expected = Has(_checker->languages(), language).isEmpty()
				? Fit::Foreign
				: Fit::Ours;
			const auto got = fit(text);
			// Unsure is right too with a similar language installed.
			QVERIFY2(got == expected || (got == Fit::Unsure && _checker->languages().size() > 1), qPrintable(text));
		}
	}

	void portuguese() {
		if (_portuguese.isEmpty()) {
			QSKIP("SKIPPED: Windows has no Portuguese spell checker for this user's languages");
		}
		for (const auto &word : { u"ol\u00e1"_s, u"voc\u00ea"_s, u"guarda-chuva"_s, u"amanh\u00e3"_s, u"faz\u00ea-lo"_s }) {
			QVERIFY2(Answer(*_checker, word) == State::Right, qPrintable(word));
		}
		for (const auto &word : { u"excess\u00e3oo"_s, u"amanhn\u00e3"_s }) {
			QVERIFY2(Answer(*_checker, word) == State::Wrong, qPrintable(word));
		}
		const auto list = Suggestions(*_checker, u"voc\u00eaa"_s);
		QVERIFY(list && list->contains(u"voc\u00ea"_s));
	}

	void otherAlphabet() {
		if (!_checker->available() || !Has(_checker->languages(), u"ru"_s).isEmpty()) {
			QSKIP("SKIPPED: needs a spell checker, and no Russian one");
		}
		QCOMPARE(Answer(*_checker, u"\u043f\u0440\u0438\u0432\u0435\u0442"_s), State::Right);
	}

	void timings() {
		if (!_checker->available()) {
			QSKIP("SKIPPED: Windows has no spell checker for this user's languages");
		}
		auto words = QStringList();
		for (auto i = 0; i != 200; ++i) {
			words.push_back(Nonsense(i * 37));
		}
		auto calls = 0;
		_checker->setUpdated([&] { ++calls; });
		auto timer = QElapsedTimer();
		timer.start();
		for (const auto &word : words) {
			static_cast<void>(_checker->check(word));
		}
		const auto queued = timer.nsecsElapsed() / 1000000.;
		QVERIFY(QTest::qWaitFor([&] {
			return _checker->check(words.back()) != State::Unknown;
		}, 10000));
		const auto answered = timer.nsecsElapsed() / 1000000.;
		auto best = 1000.;
		auto worst = 0.;
		auto wrong = 0;
		for (auto round = 0; round != 50; ++round) {
			timer.start();
			wrong = 0;
			for (const auto &word : words) {
				wrong += (_checker->check(word) == State::Wrong) ? 1 : 0;
			}
			const auto took = timer.nsecsElapsed() / 1000000.;
			best = std::min(best, took);
			worst = std::max(worst, took);
		}
		_checker->setUpdated(nullptr);
		qInfo("200 new words: queued in %.3f ms, all answered in %.1f ms with %d callbacks", queued, answered, calls);
		qInfo("200 cached checks: %.4f ms (best of 50), %.4f ms (worst)", best, worst);
		QCOMPARE(wrong, 200);
		QVERIFY(worst < 20.);
	}

	void destroyedWithWorkQueued() {
		auto calls = 0;
		auto longest = 0.;
		for (auto round = 0; round != 40; ++round) {
			auto checker = std::make_unique<SpellChecker>();
			checker->setUpdated([&] { ++calls; });
			for (auto i = 0; i != 2000; ++i) {
				static_cast<void>(checker->check(Nonsense(i)));
			}
			checker->suggestions(u"helllo"_s, [&](QStringList) { ++calls; });
			QThread::usleep((round % 8) * 1500); // at different moments of its start
			auto timer = QElapsedTimer();
			timer.start();
			checker = nullptr;
			longest = std::max(longest, timer.nsecsElapsed() / 1000000.);
			QCoreApplication::processEvents();
		}
		qInfo("Destroyed 40 times with 2000 words queued: at most %.1f ms", longest);
		QCOMPARE(calls, 0);
		QVERIFY(longest < 900.); // it never had to give up
	}

	// The instance of the app, in an app that quits: see QuitWithWork().
	void quitting_data() {
		QTest::addColumn<QString>("way");
		for (const auto way : { "return", "exec", "late", "settled", "exit", "gui" }) {
			QTest::newRow(way) << QString::fromLatin1(way);
		}
	}

	void quitting() {
		QFETCH(QString, way);
		auto processes = std::vector<std::unique_ptr<QProcess>>();
		for (auto i = 0; i != 5; ++i) {
			processes.push_back(std::make_unique<QProcess>());
			processes.back()->setProcessChannelMode(QProcess::MergedChannels);
			processes.back()->start(QCoreApplication::applicationFilePath(), { u"--quit"_s, way });
		}
		for (const auto &process : processes) {
			QVERIFY2(process->waitForFinished(10000), "It didn't quit");
			const auto output = process->readAll().trimmed();
			qInfo("%s: exit code %d, %s", qPrintable(way), process->exitCode(), output.constData());
			QCOMPARE(process->exitStatus(), QProcess::NormalExit);
			QCOMPARE(process->exitCode(), 0);
			QVERIFY(output.contains("quit"));
		}
	}
};

namespace {

// Asks after everything else is gone, as a widget in a static would.
struct AsksLate {
	bool enabled = false;
	~AsksLate() {
		if (enabled
			&& (SpellChecker::Instance().check(u"helllo"_s) != State::Unknown
				|| SpellChecker::Instance().available())) {
			std::fputs("answered after the app\n", stdout);
			std::_Exit(3);
		}
	}
};
AsksLate GlobalAsksLate;

[[nodiscard]] int QuitWithWork(int argc, char **argv) {
	const auto way = QByteArray(argv[2]);
	auto after = false; // set when no callback may come any more
	auto timer = QElapsedTimer();
	auto app = std::unique_ptr<QCoreApplication>((way == "gui")
		? new QGuiApplication(argc, argv)
		: new QCoreApplication(argc, argv));
	auto &checker = SpellChecker::Instance();
	const auto fill = [&] {
		checker.setUpdated([&] {
			if (after) {
				std::_Exit(4);
			}
		});
		for (auto i = 0; i != 5000; ++i) {
			static_cast<void>(checker.check(Nonsense(i)));
		}
		checker.suggestions(u"helllo"_s, [&](QStringList) {
			if (after) {
				std::_Exit(4);
			}
		});
	};
	fill();
	if (way == "exit") {
		std::fputs("quit with exit()\n", stdout);
		std::exit(0); // the QCoreApplication is never destroyed
	}
	if (way != "return") {
		// Windows keeps a checker busy for its first 0.2 seconds or so.
		const auto delay = (way == "late") ? 60 : (way == "settled") ? 600 : 0;
		QTimer::singleShot(delay, app.get(), &QCoreApplication::quit);
		QCoreApplication::exec();
	}
	timer.start();
	after = true;
	GlobalAsksLate.enabled = true;
	app = nullptr;
	std::printf("quit in %.1f ms\n", timer.nsecsElapsed() / 1000000.);
	return 0;
}

} // namespace

int main(int argc, char *argv[]) {
	if (argc > 2 && !qstrcmp(argv[1], "--quit")) {
		return QuitWithWork(argc, argv);
	}
	auto part = QByteArray();
	auto args = QStringList();
	for (auto i = 0; i != argc; ++i) {
		if (!qstrcmp(argv[i], "--part") && i + 1 < argc) {
			part = argv[++i];
		} else {
			args.push_back(QString::fromLocal8Bit(argv[i]));
		}
	}
	const auto app = QCoreApplication(argc, argv);
	auto result = 0;
	const auto run = [&](const char *name, auto &&tests) {
		if (part.isEmpty() || part == name) {
			result += QTest::qExec(&tests, args);
		}
	};
	run("words", WordsTests());
	run("checker", CheckerTests());
	run("windows", WindowsTests());
	return result;
}

#include "spell_check_tests.moc"
