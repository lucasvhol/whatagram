// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/text_match.h"

#include <QtCore/QRegularExpression>

#include <vector>

namespace Ui::Whatagram {
namespace {

[[nodiscard]] bool IsAccent(QChar ch) {
	return ch.category() == QChar::Mark_NonSpacing;
}

// Letters of names that have no accent to take away, as they are typed on
// a keyboard without them.
void AppendPlain(QString &to, QChar ch) {
	switch (ch.unicode()) {
	case 0x00DF: to.append(QStringLiteral("ss")); break; // sharp s
	case 0x00E6: to.append(QStringLiteral("ae")); break;
	case 0x0153: to.append(QStringLiteral("oe")); break;
	case 0x00FE: to.append(QStringLiteral("th")); break; // thorn
	case 0x00F8: to.append(u'o'); break; // o with stroke
	case 0x0142: to.append(u'l'); break; // l with stroke
	case 0x0111: // d with stroke
	case 0x00F0: to.append(u'd'); break; // eth
	case 0x0131: to.append(u'i'); break; // dotless i
	default: to.append(ch); break;
	}
}

} // namespace

QString FoldForSearch(const QString &text) {
	auto result = QString();
	result.reserve(text.size());
	for (const auto ch : text.normalized(QString::NormalizationForm_KD).toCaseFolded()) {
		if (!IsAccent(ch)) {
			AppendPlain(result, ch);
		}
	}
	return result;
}

SearchWords::SearchWords(const QString &query) {
	static const auto number = QRegularExpression(QStringLiteral("^\\+?[\\d\\-().]+$"));
	for (const auto &word : query.split(u' ', Qt::SkipEmptyParts)) {
		const auto folded = FoldForSearch(word);
		if (folded.isEmpty()) {
			continue;
		}
		_words.push_back(folded);
		auto digits = QString();
		if (number.match(word).hasMatch()) {
			for (const auto ch : word) {
				if (ch.isDigit()) {
					digits.append(ch);
				}
			}
		}
		_digits.push_back(digits);
	}
}

bool SearchWords::matches(const QString &name, const QString &jid) const {
	if (_words.isEmpty()) {
		return true;
	}
	const auto folded = FoldForSearch(name);
	// Only a real number is searched: the digits of other ids mean nothing
	// to people, and a LID's must not come up at all.
	const auto phone = jid.endsWith(QStringLiteral("@s.whatsapp.net"))
		? jid.section(u'@', 0, 0)
		: QString();
	for (auto i = 0; i != int(_words.size()); ++i) {
		if (!folded.contains(_words[i])
			&& (_digits[i].isEmpty() || !phone.contains(_digits[i]))) {
			return false;
		}
	}
	return true;
}

FoundText FindForSearch(const QString &text, const QString &needle) {
	const auto wanted = FoldForSearch(needle);
	if (wanted.isEmpty()) {
		return {};
	}
	// Each folded unit remembers the character it came from.
	auto folded = QString();
	auto from = std::vector<int>();
	folded.reserve(text.size());
	from.reserve(text.size());
	for (auto i = 0; i < int(text.size());) {
		const auto length = (text[i].isHighSurrogate() && i + 1 < int(text.size())) ? 2 : 1;
		const auto part = FoldForSearch(text.mid(i, length));
		folded.append(part);
		from.insert(from.end(), part.size(), i);
		i += length;
	}
	const auto at = folded.indexOf(wanted);
	if (at < 0) {
		return {};
	}
	const auto last = at + int(wanted.size()) - 1;
	auto end = from[last] + (text[from[last]].isHighSurrogate() ? 2 : 1);
	while (end < int(text.size()) && IsAccent(text[end])) {
		++end; // an accent written as its own character
	}
	return { from[at], end - from[at] };
}

} // namespace Ui::Whatagram
