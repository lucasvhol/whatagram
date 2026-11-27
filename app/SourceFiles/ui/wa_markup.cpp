// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/wa_markup.h"

#include <QtCore/QRegularExpression>

namespace Ui::Telezap {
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
			result.spans.push_back({ int(i + 3), int(close), EntityType::Code });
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
	std::stable_sort(result.entities.begin(), result.entities.end(), [](const EntityInText &a, const EntityInText &b) {
		return a.offset() < b.offset();
	});
	return result;
}

QString WhatsAppPlain(const QString &raw) {
	return Parse(raw, true).text;
}

} // namespace Ui::Telezap
