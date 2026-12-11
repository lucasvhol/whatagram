// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF7: one drain of core events can hold hundreds of MessagesChanged for
// the same few chats (a backlog, a burst of receipts). Listeners re-read
// the store on each, so they are merged: one per chat, ids deduplicated
// in order, at the place of the chat's first one; ChatsChanged at most
// once. Every other event keeps its place.
#pragma once

#include <QtCore/QHash>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <vector>

namespace Bridge {

struct DrainKey {
	int kind = 0;
	bool coalescible = true; // false: passed through as is
	QString chat;
	QStringList ids; // MessagesChanged: empty means reload the chat
};

struct DrainStep {
	int index = 0; // into the drained events
	QStringList ids; // MessagesChanged: the merged ids
};

[[nodiscard]] inline std::vector<DrainStep> CoalesceDrain(
		const std::vector<DrainKey> &keys,
		int messagesChangedKind,
		int chatsChangedKind) {
	auto result = std::vector<DrainStep>();
	result.reserve(keys.size());
	auto chatsChangedSeen = false;
	struct Merge {
		size_t step = 0;
		QSet<QString> seen;
		bool reload = false;
	};
	auto merges = QHash<QString, Merge>();
	for (auto i = 0; i != int(keys.size()); ++i) {
		const auto &key = keys[i];
		if (!key.coalescible) {
			result.push_back({ i, key.ids });
		} else if (key.kind == chatsChangedKind) {
			if (!chatsChangedSeen) {
				chatsChangedSeen = true;
				result.push_back({ i });
			}
		} else if (key.kind == messagesChangedKind) {
			auto found = merges.find(key.chat);
			if (found == merges.end()) {
				auto merge = Merge{ .step = result.size(), .reload = key.ids.isEmpty() };
				auto ids = QStringList();
				if (!merge.reload) {
					for (const auto &id : key.ids) {
						if (!merge.seen.contains(id)) {
							merge.seen.insert(id);
							ids.push_back(id);
						}
					}
				}
				result.push_back({ i, std::move(ids) });
				merges.insert(key.chat, std::move(merge));
				continue;
			}
			auto &merge = *found;
			if (merge.reload) {
				continue;
			}
			auto &ids = result[merge.step].ids;
			if (key.ids.isEmpty()) {
				merge.reload = true;
				ids.clear();
				continue;
			}
			for (const auto &id : key.ids) {
				if (!merge.seen.contains(id)) {
					merge.seen.insert(id);
					ids.push_back(id);
				}
			}
		} else {
			result.push_back({ i });
		}
	}
	return result;
}

} // namespace Bridge
