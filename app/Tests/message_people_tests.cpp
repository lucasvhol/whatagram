// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/message_people.h"

#include <QtTest/QtTest>

using namespace History;
using namespace Qt::StringLiterals;

namespace {

[[nodiscard]] QStringList Jids(const std::vector<MessagePerson> &list) {
	auto result = QStringList();
	for (const auto &person : list) {
		result.push_back(person.jid);
	}
	return result;
}

[[nodiscard]] QString Row(const MessagePeople &people, bool own = true) {
	const auto row = GroupPeopleRowText(people, own, u"10:11 PM"_s);
	return row.text
		+ (row.details.isEmpty() ? QString() : (u" | "_s + row.details))
		+ (row.reactions ? u" | %1"_s.arg(row.reactions) : QString());
}

} // namespace

class MessagePeopleTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void nobodyYet();
	void eachPersonIsListedOnce();
	void whoReactedHasSeenIt();
	void ourselvesAreLastAndNotCounted();
	void severalReactionsOfOnePersonAreTogether();
	void someoneWhoLeftDoesNotMakeItEveryone();
	void membersNotKnown();
	void someoneElsesMessage();
};

void MessagePeopleTests::nobodyYet() {
	const auto people = CollectMessagePeople({}, {}, { .total = 4 });
	QVERIFY(people.nobody());
	QCOMPARE(people.awaiting, 4);
	QCOMPARE(Row(people), u"Sent | 10:11 PM"_s);
}

void MessagePeopleTests::eachPersonIsListedOnce() {
	const auto people = CollectMessagePeople({
		{ .jid = u"ada"_s, .delivered = 10, .read = 20 },
		{ .jid = u"grace"_s, .delivered = 10, .read = 30 },
		{ .jid = u"linus"_s, .delivered = 12, .read = 15, .played = 40 },
		{ .jid = u"alan"_s, .delivered = 11 },
	}, {
		{ .jid = u"ada"_s, .emoji = u"+"_s, .message = u"m"_s },
	}, { .total = 5, .delivered = 4, .seen = 3 });
	// Reacted first, then by the time they saw or played it.
	QCOMPARE(Jids(people.seen), QStringList({ u"ada"_s, u"linus"_s, u"grace"_s }));
	QCOMPARE(people.seen[0].seenAt(), int64_t(20));
	QCOMPARE(people.seen[0].emoji, QStringList({ u"+"_s }));
	QCOMPARE(people.seen[1].seenAt(), int64_t(40));
	QCOMPARE(Jids(people.delivered), QStringList({ u"alan"_s }));
	QCOMPARE(people.awaiting, 1);
	QCOMPARE(Row(people), u"Seen by 3 of 5 | 1"_s);
}

void MessagePeopleTests::whoReactedHasSeenIt() {
	// Only a delivery receipt for Ada, none at all for Grace.
	const auto people = CollectMessagePeople({
		{ .jid = u"ada"_s, .delivered = 10 },
	}, {
		{ .jid = u"grace"_s, .emoji = u"+"_s, .message = u"m"_s },
		{ .jid = u"ada"_s, .emoji = u"-"_s, .message = u"m"_s },
	}, { .total = 2, .delivered = 1 });
	QCOMPARE(Jids(people.seen), QStringList({ u"grace"_s, u"ada"_s }));
	QVERIFY(people.delivered.empty());
	QCOMPARE(people.awaiting, 0);
	QCOMPARE(Row(people), u"Seen by everyone | 2"_s);
}

void MessagePeopleTests::ourselvesAreLastAndNotCounted() {
	const auto people = CollectMessagePeople({
		{ .jid = u"ada"_s, .delivered = 10, .read = 20 },
	}, {
		{ .jid = u"me"_s, .emoji = u"+"_s, .me = true, .message = u"m"_s },
	}, { .total = 3, .delivered = 1, .seen = 1 });
	QCOMPARE(Jids(people.seen), QStringList({ u"ada"_s, u"me"_s }));
	QVERIFY(people.seen[1].me);
	QCOMPARE(people.seenCount, 1);
	QCOMPARE(Row(people), u"Seen by 1 of 3 | 1"_s);

	// Only our own reaction: nobody else has seen it.
	const auto alone = CollectMessagePeople({}, {
		{ .jid = u"me"_s, .emoji = u"+"_s, .me = true, .message = u"m"_s },
	}, { .total = 3 });
	QVERIFY(!alone.nobody());
	QCOMPARE(Row(alone), u"Sent | 10:11 PM | 1"_s);
}

void MessagePeopleTests::severalReactionsOfOnePersonAreTogether() {
	// Different photos of one album.
	const auto people = CollectMessagePeople({}, {
		{ .jid = u"ada"_s, .emoji = u"+"_s, .message = u"m1"_s },
		{ .jid = u"ada"_s, .emoji = u"-"_s, .message = u"m2"_s },
		{ .jid = u"ada"_s, .emoji = u"+"_s, .message = u"m3"_s },
	}, { .total = 4 });
	QCOMPARE(int(people.seen.size()), 1);
	QCOMPARE(people.seen[0].emoji, QStringList({ u"+"_s, u"-"_s }));
	QCOMPARE(people.seen[0].reactedTo, QStringList({ u"m1"_s, u"m2"_s, u"m3"_s }));
	QCOMPARE(Row(people), u"Seen by 1 of 4 | 3"_s);
}

void MessagePeopleTests::someoneWhoLeftDoesNotMakeItEveryone() {
	// Two are members now and one of them saw it; the other reader left.
	const auto people = CollectMessagePeople({
		{ .jid = u"ada"_s, .delivered = 10, .read = 20 },
		{ .jid = u"left"_s, .delivered = 10, .read = 15 },
	}, {}, { .total = 2, .delivered = 1, .seen = 1 });
	QCOMPARE(int(people.seen.size()), 2);
	QCOMPARE(people.awaiting, 1);
	QCOMPARE(Row(people), u"Seen by 1 of 2"_s);
}

void MessagePeopleTests::membersNotKnown() {
	const auto seen = CollectMessagePeople({
		{ .jid = u"ada"_s, .delivered = 10, .read = 20 },
		{ .jid = u"alan"_s, .delivered = 10 },
	}, {}, {});
	QCOMPARE(seen.awaiting, 0);
	QCOMPARE(Row(seen), u"Seen by 1"_s);
	const auto delivered = CollectMessagePeople({
		{ .jid = u"alan"_s, .delivered = 10 },
	}, {}, {});
	QCOMPARE(Row(delivered), u"Delivered to 1"_s);
}

void MessagePeopleTests::someoneElsesMessage() {
	const auto people = CollectMessagePeople({}, {
		{ .jid = u"ada"_s, .emoji = u"+"_s, .message = u"m"_s },
		{ .jid = u"me"_s, .emoji = u"+"_s, .me = true, .message = u"m"_s },
	}, {});
	QCOMPARE(Row(people, false), u"2 reactions"_s);
	QCOMPARE(Row(CollectMessagePeople({}, {}, {}), false), u"No reactions"_s);
}

QTEST_GUILESS_MAIN(MessagePeopleTests)
#include "message_people_tests.moc"
