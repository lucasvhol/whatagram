// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QHash>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QObject;

namespace Ui::Whatagram {

struct WordRange {
	int offset = 0;
	int length = 0;
};

// The words of `text` worth checking. Left out: links, e-mail addresses,
// @mentions, #tags, `code`, anything with a digit or an underscore inside,
// words in ALL CAPS, single letters, words with an emoji object inside and
// scripts written without spaces (there a run of letters isn't a word).
[[nodiscard]] std::vector<WordRange> SpellWords(const QString &text);

// The checker of one language. Made, used and destroyed on the background
// thread only. Windows' own unless SpellChecker is given others (tests).
class SpellLanguage {
public:
	virtual ~SpellLanguage() = default;

	[[nodiscard]] virtual QString tag() const = 0; // "pt-BR"
	// The misspelled parts of the word, none if it is right; nullopt if it
	// couldn't be checked.
	[[nodiscard]] virtual std::optional<std::vector<WordRange>> mistakes(const QString &word) = 0;
	// For one misspelled part, best first.
	[[nodiscard]] virtual QStringList suggestions(const QString &part) = 0;
	virtual void add(const QString &word) = 0;
};

// Spelling in the languages the user has in Windows, checked by Windows on
// this computer. A word is right when any of the languages accepts it: many
// people write in two. Main thread only; nothing here waits for a lookup.
class SpellChecker final {
public:
	enum class State {
		Unknown,
		Right,
		Wrong,
	};
	// Whether a text is in one of languages().
	enum class Fit {
		Unknown,
		Ours,
		Foreign,
		Unsure, // too short, or it looks like a language close to ours
	};
	using Languages = std::vector<std::unique_ptr<SpellLanguage>>;
	// The languages a text may be in, likeliest first; none if unsure.
	using Detect = std::function<QStringList(const QString &text)>;

	// The one of the app. The first call starts loading the dictionaries, so
	// don't make it while spell checking is turned off. It stops by itself
	// with the QApplication; after that it knows nothing and calls nobody.
	[[nodiscard]] static SpellChecker &Instance();

	// `open` and `detect` run on the background thread. Without either it is
	// Windows that does both.
	explicit SpellChecker(
		std::function<Languages()> open = nullptr,
		int cacheLimit = kCacheLimit,
		Detect detect = nullptr);
	SpellChecker(const SpellChecker &) = delete;
	SpellChecker &operator=(const SpellChecker &) = delete;
	// No callback is called after this. Waits only for a lookup being done
	// right now, and not even for that if it takes long.
	~SpellChecker();

	// From the cache; an Unknown word is looked up in the background.
	[[nodiscard]] State check(const QString &word);

	// The same for a whole text: in another language nearly every word would
	// be a mistake, but which ones are in the dictionary by chance varies.
	[[nodiscard]] Fit fit(const QString &text);

	// Called when words that were Unknown have results, for many at once, and
	// when available() turns true. One callback: a new one replaces it.
	void setUpdated(std::function<void()> callback);

	// At most 5, best first. Always answered later, never from this call; not
	// answered at all if the checker is destroyed first.
	void suggestions(const QString &word, std::function<void(QStringList)> done);

	// Adds to the user's Windows dictionary, that other apps use too.
	void addToDictionary(const QString &word);

	// False until known, and for good if Windows has no checker for any of
	// the user's languages.
	[[nodiscard]] bool available() const {
		return !_languages.isEmpty();
	}
	[[nodiscard]] QStringList languages() const {
		return _languages;
	}

private:
	struct Shared;
	struct Waiting {
		std::function<void(QStringList)> done;
		bool curly = false; // typed with a curly apostrophe
	};

	// More words than a message can have: a text with more different words
	// than the cache holds would be looked up again and again.
	static constexpr auto kCacheLimit = 32768;

	void deliver();
	void stop();
	void remember(const QString &word, bool right);
	void forgetWrongWith(const QString &word);

	std::shared_ptr<Shared> _shared; // null once stopped
	std::unique_ptr<QObject> _receiver;
	std::function<void()> _updated;
	bool _known = false;
	QStringList _languages;

	// Two halves: when the recent one is full it replaces the older one, so
	// the words in use stay.
	QHash<QString, bool> _recent;
	QHash<QString, bool> _older;
	int _halfLimit = 0;
	QSet<QString> _asked;
	QHash<QString, Fit> _fits; // Unknown while asked for

	QHash<int, Waiting> _waiting;
	int _lastId = 0;
};

} // namespace Ui::Whatagram
