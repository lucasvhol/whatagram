// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/message_people.h"

#include <algorithm>

namespace History {
MessagePeople CollectMessagePeople(
		const std::vector<PersonReceipt> &receipts,
		const std::vector<PersonReaction> &reactions,
		ReceiptCounts counts) {
	auto result = MessagePeople();
	result.total = counts.total;
	result.reactions = int(reactions.size());

	auto me = std::vector<MessagePerson>();
	const auto find = [](std::vector<MessagePerson> &list, const QString &jid) {
		return std::find_if(list.begin(), list.end(), [&](const MessagePerson &person) {
			return person.jid == jid;
		});
	};
	for (const auto &reaction : reactions) {
		auto &list = reaction.me ? me : result.seen;
		auto i = reaction.me ? list.begin() : find(list, reaction.jid);
		if (i == list.end()) {
			list.push_back({ .jid = reaction.jid, .me = reaction.me });
			i = list.end() - 1;
		}
		if (!i->emoji.contains(reaction.emoji)) {
			i->emoji.push_back(reaction.emoji);
		}
		if (!i->reactedTo.contains(reaction.message)) {
			i->reactedTo.push_back(reaction.message);
		}
	}
	const auto reacted = result.seen.size();
	auto listedSeen = 0;
	auto listedDelivered = 0;
	for (const auto &receipt : receipts) {
		const auto saw = (receipt.read > 0) || (receipt.played > 0);
		if (!saw && receipt.delivered <= 0) {
			continue;
		}
		listedSeen += saw ? 1 : 0;
		++listedDelivered;
		if (const auto i = find(result.seen, receipt.jid); i != result.seen.end()) {
			i->delivered = receipt.delivered;
			i->seen = receipt.read;
			i->played = receipt.played;
			continue;
		}
		(saw ? result.seen : result.delivered).push_back({
			.jid = receipt.jid,
			.delivered = receipt.delivered,
			.seen = receipt.read,
			.played = receipt.played,
		});
	}
	std::stable_sort(
		result.seen.begin() + reacted,
		result.seen.end(),
		[](const MessagePerson &a, const MessagePerson &b) { return a.seenAt() > b.seenAt(); });
	std::stable_sort(
		result.delivered.begin(),
		result.delivered.end(),
		[](const MessagePerson &a, const MessagePerson &b) { return a.delivered > b.delivered; });

	// Who reacted has seen the message, also when no receipt says so.
	auto withoutRead = 0;
	auto withoutAny = 0;
	for (auto i = result.seen.begin(); i != result.seen.begin() + reacted; ++i) {
		withoutRead += i->seenAt() ? 0 : 1;
		withoutAny += (i->seenAt() || i->delivered) ? 0 : 1;
	}
	if (counts.total > 0) {
		// Counted by the core: a receipt of someone who has left the group
		// does not make it "everyone".
		result.seenCount = std::min(counts.seen + withoutRead, counts.total);
		result.deliveredCount = std::clamp(
			counts.delivered + withoutAny,
			result.seenCount,
			counts.total);
		result.awaiting = counts.total - result.deliveredCount;
	} else {
		result.seenCount = listedSeen + withoutRead;
		result.deliveredCount = std::max(listedDelivered + withoutAny, result.seenCount);
	}
	result.seen.insert(result.seen.end(), me.begin(), me.end());
	return result;
}

PeopleRowText GroupPeopleRowText(
		const MessagePeople &people,
		bool own,
		const QString &sentAt) {
	if (!own) {
		// The row is only about them, so in words.
		return { !people.reactions
			? QStringLiteral("No reactions")
			: (people.reactions == 1)
			? QStringLiteral("1 reaction")
			: QStringLiteral("%1 reactions").arg(people.reactions) };
	}
	const auto count = [&](const QString &some, const QString &everyone, int value) {
		return (people.total > 0 && value >= people.total)
			? everyone
			: (people.total > 0)
			? some.arg(value) + QStringLiteral(" of %1").arg(people.total)
			: some.arg(value);
	};
	if (people.seenCount > 0) {
		return {
			count(QStringLiteral("Seen by %1"), QStringLiteral("Seen by everyone"), people.seenCount),
			QString(),
			people.reactions,
		};
	} else if (people.deliveredCount > 0) {
		return {
			count(QStringLiteral("Delivered to %1"), QStringLiteral("Delivered to everyone"), people.deliveredCount),
			QString(),
			people.reactions,
		};
	}
	return { QStringLiteral("Sent"), sentAt, people.reactions };
}

} // namespace History
