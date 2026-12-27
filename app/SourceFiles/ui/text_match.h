// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

namespace Ui::Whatagram {

// The text as name searches compare it: no case, no accents ("João" and
// "joao" are the same), as the message search in the core already does.
[[nodiscard]] QString FoldForSearch(const QString &text);

// What was typed in a search field, ready to compare with many names.
class SearchWords final {
public:
	explicit SearchWords(const QString &query);

	[[nodiscard]] bool empty() const {
		return _words.isEmpty();
	}
	// Whether every word typed is somewhere in the name, or, for a phone
	// contact, in the number of `jid` (typed with or without separators).
	[[nodiscard]] bool matches(const QString &name, const QString &jid = QString()) const;

private:
	QStringList _words;
	QStringList _digits; // per word: its digits, empty if it isn't a number
};

struct FoundText {
	int position = -1;
	int length = 0;

	explicit operator bool() const {
		return position >= 0;
	}
};

// Where `needle` first is in `text`, compared as above. The range is in
// `text` itself, accents included.
[[nodiscard]] FoundText FindForSearch(const QString &text, const QString &needle);

} // namespace Ui::Whatagram
