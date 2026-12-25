// SPDX-License-Identifier: GPL-3.0-or-later
//
// Who got a message, who saw it and who reacted to it, each person once: for
// the last row of the message menu and the list behind it.
#pragma once

#include <QtCore/QString>
#include <QtCore/QStringList>

#include <cstdint>
#include <vector>

namespace History {

struct PersonReceipt {
	QString jid;
	int64_t delivered = 0; // unix seconds, 0: not yet
	int64_t read = 0;
	int64_t played = 0;
};

struct PersonReaction {
	QString jid;
	QString emoji;
	bool me = false;
	QString message; // the one it is on: an album has several
};

// Receipts of those who are in the group now.
struct ReceiptCounts {
	int total = 0; // 0: the members are not known
	int delivered = 0;
	int seen = 0;
};

struct MessagePerson {
	QString jid;
	bool me = false;
	int64_t delivered = 0;
	int64_t seen = 0; // 0 also for a reaction that came without a receipt
	int64_t played = 0;
	QStringList emoji;
	QStringList reactedTo; // message ids

	[[nodiscard]] int64_t seenAt() const {
		return (played > seen) ? played : seen;
	}
};

struct MessagePeople {
	// Those who reacted (newest first), those who only saw it (newest
	// first), then ourselves.
	std::vector<MessagePerson> seen;
	std::vector<MessagePerson> delivered;
	int total = 0;
	int seenCount = 0; // without ourselves
	int deliveredCount = 0; // those who saw it included
	int awaiting = 0;
	int reactions = 0;

	// Nobody to list and nobody to wait for.
	[[nodiscard]] bool nobody() const {
		return seen.empty() && delivered.empty();
	}
};

// `reactions`: newest first.
[[nodiscard]] MessagePeople CollectMessagePeople(
	const std::vector<PersonReceipt> &receipts,
	const std::vector<PersonReaction> &reactions,
	ReceiptCounts counts);

struct PeopleRowText {
	QString text;
	QString details; // after it, dimmed
	int reactions = 0; // after both, with a small heart
};

// The row in a group. `own`: our message, so receipts are known.
[[nodiscard]] PeopleRowText GroupPeopleRowText(
	const MessagePeople &people,
	bool own,
	const QString &sentAt);

} // namespace History
