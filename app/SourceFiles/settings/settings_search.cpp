// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/settings_search.h"

#include <QtCore/QStringList>

#include <algorithm>

namespace Window::Settings {
namespace {

int ScoreEntry(const SearchEntry &entry, const QStringList &tokens) {
	auto total = 0;
	const auto titleLower = entry.title.toLower();
	const auto sectionLower = entry.section.toLower();
	const auto keywordsLower = entry.keywords.toLower();
	const auto titleWords = titleLower.split(u' ', Qt::SkipEmptyParts);
	for (const auto &token : tokens) {
		auto tokenScore = 0;
		if (titleLower == token) {
			tokenScore = 120;
		} else if (titleLower.startsWith(token)) {
			tokenScore = 95;
		} else {
			for (const auto &word : titleWords) {
				if (word.startsWith(token)) {
					tokenScore = std::max(tokenScore, 80);
					break;
				}
			}
			if (tokenScore == 0 && titleLower.contains(token)) {
				tokenScore = 60;
			}
		}
		if (tokenScore == 0 && sectionLower.contains(token)) {
			tokenScore = 40;
		}
		if (tokenScore == 0 && keywordsLower.contains(token)) {
			tokenScore = 25;
		}
		if (tokenScore == 0) {
			return 0;
		}
		total += tokenScore;
	}
	// Prefer shallower navigation targets slightly on ties.
	return total + std::max(0, 4 - entry.depth);
}

} // namespace

std::vector<SearchMatch> SearchSettings(const QString &query) {
	const auto trimmed = query.trimmed().toLower();
	if (trimmed.isEmpty()) {
		return {};
	}
	const auto tokens = trimmed.split(u' ', Qt::SkipEmptyParts);
	if (tokens.empty()) {
		return {};
	}
	auto results = std::vector<SearchMatch>();
	for (const auto &entry : AllSearchEntries()) {
		if (entry.available && !entry.available()) {
			continue;
		}
		if (const auto score = ScoreEntry(entry, tokens); score > 0) {
			results.push_back({ &entry, score });
		}
	}
	std::stable_sort(results.begin(), results.end(), [](const SearchMatch &a, const SearchMatch &b) {
		return a.score > b.score;
	});
	return results;
}

} // namespace Window::Settings
