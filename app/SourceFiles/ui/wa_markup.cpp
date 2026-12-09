// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/wa_markup.h"

#include "ui/widgets/fields/input_field.h"

#include <QtCore/QRegularExpression>

namespace Ui::Whatagram {
namespace {

struct Span {
	int from = 0; // first character inside the markers (raw index)
	int till = 0; // the closing marker (raw index)
	EntityType type = EntityType::Invalid;
};

[[nodiscard]] bool IsWordChar(QChar ch) {
	return ch.isLetterOrNumber();
}

// WhatsApp's rules: the opening marker follows a non-word character (or
// starts the text) and is followed by a non-space; the closing one
// follows a non-space and precedes a non-word character; no line breaks.
void FindInline(
		const QString &raw,
		QChar marker,
		EntityType type,
		const std::vector<bool> &blocked,
		std::vector<bool> &removed,
		std::vector<Span> &spans) {
	const auto n = int(raw.size());
	auto i = 0;
	while (i < n) {
		if (raw[i] != marker || blocked[i] || removed[i]) {
			++i;
			continue;
		}
		const auto opens = (i == 0 || !IsWordChar(raw[i - 1]))
			&& (i + 1 < n)
			&& !raw[i + 1].isSpace()
			&& (raw[i + 1] != marker);
		if (!opens) {
			++i;
			continue;
		}
		auto closing = -1;
		for (auto j = i + 2; j < n; ++j) {
			if (raw[j] == u'\n') {
				break;
			} else if (raw[j] == marker
				&& !blocked[j]
				&& !removed[j]
				&& !raw[j - 1].isSpace()
				&& (j + 1 == n || !IsWordChar(raw[j + 1]))) {
				closing = j;
				break;
			}
		}
		if (closing < 0) {
			++i;
			continue;
		}
		removed[i] = removed[closing] = true;
		spans.push_back({ i + 1, closing, type });
		i = closing + 1;
	}
}

struct Parsed {
	QString text;
	std::vector<int> map; // raw index -> text index (size raw + 1)
	std::vector<Span> spans;
	EntitiesInText links; // raw coordinates
	std::vector<std::pair<int, int>> mentions; // raw [from, till)
};

Parsed Parse(const QString &raw, bool withLinks) {
	auto result = Parsed();
	const auto n = int(raw.size());
	auto blocked = std::vector<bool>(n, false); // inside links / code
	auto removed = std::vector<bool>(n, false);

	if (withLinks) {
		result.links = TextUtilities::ParseEntities(raw, TextParseLinks).entities;
		for (const auto &link : result.links) {
			for (auto k = link.offset(); k != link.offset() + link.length() && k < n; ++k) {
				blocked[k] = true;
			}
		}
	}
	// ```monospace``` (may span lines); nothing else applies inside.
	for (auto i = raw.indexOf(u"```"_q); i >= 0;) {
		if (blocked[i]) {
			i = raw.indexOf(u"```"_q, i + 1);
			continue;
		}
		const auto close = raw.indexOf(u"```"_q, i + 3);
		if (close < 0) {
			break;
		} else if (close > i + 3) {
			for (auto k = i; k != close + 3; ++k) {
				blocked[k] = true;
			}
			for (auto k = 0; k != 3; ++k) {
				removed[i + k] = removed[close + k] = true;
			}
			// Several lines: a code block (tdesktop's pre); else inline.
			const auto block = raw.mid(i + 3, close - i - 3).contains(u'\n');
			result.spans.push_back({ int(i + 3), int(close), block ? EntityType::Pre : EntityType::Code });
		}
		i = raw.indexOf(u"```"_q, close + 3);
	}
	// `inline code`, then the rest (code blocks them).
	FindInline(raw, u'`', EntityType::Code, blocked, removed, result.spans);
	for (const auto &span : result.spans) {
		for (auto k = span.from; k != span.till; ++k) {
			blocked[k] = true;
		}
	}
	FindInline(raw, u'*', EntityType::Bold, blocked, removed, result.spans);
	FindInline(raw, u'_', EntityType::Italic, blocked, removed, result.spans);
	FindInline(raw, u'~', EntityType::StrikeOut, blocked, removed, result.spans);

	result.map.resize(n + 1);
	result.text.reserve(n);
	for (auto k = 0; k != n; ++k) {
		result.map[k] = int(result.text.size());
		if (!removed[k]) {
			result.text.append(raw[k]);
		}
	}
	result.map[n] = int(result.text.size());

	// @mentions: WhatsApp sends "@" and the phone (or LID) digits.
	static const auto re = QRegularExpression(u"(?<![\\w@])@(\\d{6,20})\\b"_q);
	for (auto it = re.globalMatch(raw); it.hasNext();) {
		const auto match = it.next();
		if (!blocked[match.capturedStart()]) {
			result.mentions.push_back({ int(match.capturedStart()), int(match.capturedEnd()) });
		}
	}
	return result;
}

} // namespace

namespace {
void ApplyQuotes(TextWithEntities &text);
void ApplyPhones(TextWithEntities &text);
} // namespace

EntitiesInText WhatsAppDraftSpans(const QString &raw) {
	const auto parsed = Parse(raw, true);
	auto result = EntitiesInText();
	for (const auto &span : parsed.spans) {
		result.emplace_back(span.type, span.from, span.till - span.from);
	}
	for (auto i = 0; i != int(raw.size()); ++i) {
		if (parsed.map[i] == parsed.map[i + 1]) {
			result.emplace_back(EntityType::Invalid, i, 1);
		}
	}
	return result;
}

TextWithEntities WhatsAppMarkup(const QString &raw, const MentionResolver &mentions) {
	const auto parsed = Parse(raw, true);
	auto result = TextWithEntities{ parsed.text };
	const auto add = [&](int from, int till, EntityType type, const QString &data = QString()) {
		const auto offset = parsed.map[from];
		const auto length = parsed.map[till] - offset;
		if (length > 0) {
			result.entities.push_back(EntityInText(type, offset, length, data));
		}
	};
	for (const auto &link : parsed.links) {
		add(link.offset(), link.offset() + link.length(), link.type(), link.data());
	}
	for (const auto &span : parsed.spans) {
		add(span.from, span.till, span.type);
	}
	// Mentions last: replacing "@digits" with "@Name" shifts what follows.
	auto shift = 0;
	auto replaced = std::vector<EntityInText>();
	for (const auto &[from, till] : parsed.mentions) {
		const auto target = mentions
			? mentions(raw.mid(from + 1, till - from - 1))
			: MentionTarget();
		if (target.jid.isEmpty()) {
			continue;
		}
		const auto offset = parsed.map[from] + shift;
		const auto length = parsed.map[till] - parsed.map[from];
		const auto shown = u"@"_q + (target.name.isEmpty() ? raw.mid(from + 1, till - from - 1) : target.name);
		result.text.replace(offset, length, shown);
		const auto delta = int(shown.size()) - length;
		for (auto &entity : result.entities) {
			if (entity.offset() >= offset + length) {
				entity.shiftRight(delta);
			} else if (entity.offset() + entity.length() > offset) {
				entity.shrinkFromRight(-delta);
			}
		}
		replaced.push_back(EntityInText(
			EntityType::CustomUrl,
			offset,
			int(shown.size()),
			kMentionScheme + target.jid));
		shift += delta;
	}
	for (auto &entity : replaced) {
		result.entities.push_back(std::move(entity));
	}
	ApplyQuotes(result);
	ApplyPhones(result);
	std::stable_sort(result.entities.begin(), result.entities.end(), [](const EntityInText &a, const EntityInText &b) {
		return a.offset() < b.offset();
	});
	return result;
}

namespace {

// Removes [offset, offset + length) from the text, moving the entities.
void RemoveRange(TextWithEntities &text, int offset, int length) {
	text.text.remove(offset, length);
	for (auto &entity : text.entities) {
		const auto from = entity.offset();
		const auto till = from + entity.length();
		const auto newFrom = (from >= offset + length) ? (from - length) : std::min(from, offset);
		const auto newTill = (till >= offset + length) ? (till - length) : std::min(till, offset);
		entity = EntityInText(entity.type(), newFrom, std::max(newTill - newFrom, 0), entity.data());
	}
}

// WhatsApp's quotes: lines starting with "> ", shown as a blockquote.
void ApplyQuotes(TextWithEntities &text) {
	auto quotes = std::vector<std::pair<int, int>>(); // [from, till)
	auto lineStart = 0;
	while (lineStart <= int(text.text.size())) {
		if (text.text.mid(lineStart, 2) == u"> "_q) {
			RemoveRange(text, lineStart, 2);
			auto lineEnd = int(text.text.indexOf(u'\n', lineStart));
			if (lineEnd < 0) {
				lineEnd = int(text.text.size());
			}
			if (!quotes.empty() && quotes.back().second + 1 == lineStart) {
				quotes.back().second = lineEnd;
			} else {
				quotes.push_back({ lineStart, lineEnd });
			}
		}
		const auto next = int(text.text.indexOf(u'\n', lineStart));
		if (next < 0) {
			break;
		}
		lineStart = next + 1;
	}
	for (const auto &[from, till] : quotes) {
		if (till > from) {
			text.entities.push_back(EntityInText(EntityType::Blockquote, from, till - from));
		}
	}
}

// Phone numbers (8 to 15 digits, optionally +, spaces, dashes, brackets),
// not inside other entities.
void ApplyPhones(TextWithEntities &text) {
	static const auto re = QRegularExpression(
		u"(?<![\\w+])\\+?\\d[\\d \\-().]{5,}\\d(?!\\w)"_q);
	static const auto nonDigit = QRegularExpression(u"\\D"_q);
	auto it = re.globalMatch(text.text);
	auto found = std::vector<EntityInText>();
	while (it.hasNext()) {
		const auto match = it.next();
		auto digits = match.captured(0);
		digits.remove(nonDigit);
		if (digits.size() < 8 || digits.size() > 15) {
			continue;
		}
		const auto from = int(match.capturedStart(0));
		const auto till = int(match.capturedEnd(0));
		const auto overlaps = ranges::any_of(text.entities, [&](const EntityInText &e) {
			return e.offset() < till && e.offset() + e.length() > from;
		});
		if (!overlaps) {
			found.push_back(EntityInText(EntityType::CustomUrl, from, till - from, kPhoneScheme + digits));
		}
	}
	for (auto &entity : found) {
		text.entities.push_back(std::move(entity));
	}
}

} // namespace

QString WhatsAppFromTags(const TextWithTags &text) {
	const auto &s = text.text;
	const auto n = int(s.size());
	enum Format : uint8_t {
		Pre = 1,
		Code = 2,
		Bold = 4,
		Italic = 8,
		Strike = 16,
		Quote = 32,
	};
	auto formats = std::vector<uint8_t>(n, 0);
	for (const auto &tag : text.tags) {
		auto bits = uint8_t(0);
		for (const auto &part : TextUtilities::SplitTags(tag.id)) {
			if (part == Ui::InputField::kTagBold) bits |= Bold;
			else if (part == Ui::InputField::kTagItalic) bits |= Italic;
			else if (part == Ui::InputField::kTagStrikeOut) bits |= Strike;
			else if (part == Ui::InputField::kTagCode) bits |= Code;
			else if (part.startsWith(Ui::InputField::kTagPre)) bits |= Pre;
			else if (part.startsWith(Ui::InputField::kTagBlockquote)) bits |= Quote;
		}
		for (auto i = std::max(tag.offset, 0); i < std::min(tag.offset + tag.length, n); ++i) {
			formats[i] |= bits;
		}
	}
	// Inline markers stay within a line and never touch spaces; code and
	// pre take nothing else inside (WhatsApp shows them verbatim).
	const auto inlineMask = uint8_t(Code | Bold | Italic | Strike);
	for (auto i = 0; i != n; ++i) {
		if (formats[i] & Pre) {
			formats[i] = uint8_t(Pre | (formats[i] & Quote));
		} else if (formats[i] & Code) {
			formats[i] = uint8_t(Code | (formats[i] & Quote));
		}
		if (s[i] == u'\n' && !(formats[i] & Pre)) {
			formats[i] &= uint8_t(~inlineMask);
		}
	}
	// Spaces at the edges of a run stay outside its markers.
	for (const auto bit : { Code, Bold, Italic, Strike }) {
		auto i = 0;
		while (i < n) {
			if (!(formats[i] & bit)) {
				++i;
				continue;
			}
			auto j = i;
			while (j < n && (formats[j] & bit)) {
				++j;
			}
			auto a = i;
			auto b = j;
			while (a < b && s[a].isSpace()) {
				formats[a++] &= uint8_t(~bit);
			}
			while (b > a && s[b - 1].isSpace()) {
				formats[--b] &= uint8_t(~bit);
			}
			i = j;
		}
	}
	const auto marker = [](uint8_t bit) {
		switch (bit) {
		case Pre: return u"```"_q;
		case Code: return u"`"_q;
		case Bold: return u"*"_q;
		case Italic: return u"_"_q;
		case Strike: return u"~"_q;
		}
		return QString();
	};
	const auto order = std::array<uint8_t, 5>{ Pre, Code, Bold, Italic, Strike };
	auto result = QString();
	auto open = std::vector<uint8_t>(); // the markers open, outermost first
	auto atLineStart = true;
	for (auto i = 0; i <= n; ++i) {
		const auto want = (i < n) ? uint8_t(formats[i] & ~Quote) : uint8_t(0);
		// Close down to the first open format no longer wanted.
		auto keep = 0;
		while (keep < int(open.size()) && (want & open[keep])) {
			++keep;
		}
		for (auto k = int(open.size()) - 1; k >= keep; --k) {
			result += marker(open[k]);
		}
		open.resize(keep);
		if (i == n) {
			break;
		}
		if (atLineStart && (formats[i] & Quote)) {
			result += u"> "_q;
		}
		for (const auto bit : order) {
			if ((want & bit) && !ranges::contains(open, bit)) {
				result += marker(bit);
				open.push_back(bit);
			}
		}
		result += s[i];
		atLineStart = (s[i] == u'\n');
	}
	return result;
}

TextWithTags TagsFromWhatsApp(const QString &raw) {
	auto parsed = WhatsAppMarkup(raw);
	ApplyQuotes(parsed);
	auto formatting = EntitiesInText();
	for (const auto &entity : parsed.entities) {
		switch (entity.type()) {
		case EntityType::Bold:
		case EntityType::Italic:
		case EntityType::StrikeOut:
		case EntityType::Code:
		case EntityType::Pre:
		case EntityType::Blockquote:
			formatting.push_back(entity);
			break;
		default:
			break;
		}
	}
	return { parsed.text, TextUtilities::ConvertEntitiesToTextTags(formatting) };
}

QString WhatsAppPlain(const QString &raw) {
	auto result = Parse(raw, true).text;
	static const auto quote = QRegularExpression(u"(^|\n)> "_q);
	result.replace(quote, u"\\1"_q);
	return result;
}

} // namespace Ui::Whatagram
