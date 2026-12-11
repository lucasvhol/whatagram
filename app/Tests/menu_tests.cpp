// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"
#include "history/receipt_menu_state.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtTest/QtTest>

namespace Ui::Whatagram {
QString MessageTime(int64_t ts) {
	return QDateTime::fromSecsSinceEpoch(ts).toString(u"HH:mm"_q);
}
} // namespace Ui::Whatagram

using namespace History;

class MenuTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void noDoubleCountingReaderNotInDelivered();
	void readImpliesDelivered();
	void playedCountsAsReadForVoiceNotes();
	void awaitingOnlyWhenMembershipKnownAndNeverNegative();
	void unknownMembershipShowsNoDenominator();
	void noFabricatedTimestamps();
	void failedAndPendingStatuses();
	void selfChatShowsSentAndTimeOnlyNoSubmenuNoAvatars();
	void privateChatHasSingleRowNoSubmenu();
	void groupExampleStringsFromSpec();
};

void MenuTests::noDoubleCountingReaderNotInDelivered() {
	Bridge::Core::ReceiptSummary summary;
	summary.isGroup = true;
	summary.membershipKnown = true;
	summary.applicableRecipients = 3;
	summary.deliveredCount = 1;
	summary.readCount = 1;

	const std::vector<Bridge::Core::Receipt> receipts = {
		{ u"alice@s.whatsapp.net"_q, 1000, 2000, 0 },
	};
	const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Sent, 900, true, false);
	QCOMPARE(state.readers.size(), size_t(1));
	QVERIFY(state.delivered.empty());
	QVERIFY(state.readers[0].name.isEmpty());
}

void MenuTests::readImpliesDelivered() {
	Bridge::Core::ReceiptSummary summary;
	summary.isGroup = true;
	summary.membershipKnown = true;
	summary.applicableRecipients = 3;
	summary.deliveredCount = 0;
	summary.readCount = 1;

	const std::vector<Bridge::Core::Receipt> receipts = {
		{ u"alice@s.whatsapp.net"_q, 0, 2000, 0 },
	};
	const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Sent, 900, true, false);
	QCOMPARE(state.awaitingCount, 2);
	QCOMPARE(state.title, u"Read by 1 of 3"_q);
	QCOMPARE(state.subtitle, u"Awaiting delivery to 2"_q);
}

void MenuTests::playedCountsAsReadForVoiceNotes() {
	// Private voice note: played > 0, read == 0.
	{
		Bridge::Core::ReceiptSummary summary;
		summary.isGroup = false;
		summary.deliveredCount = 1;
		summary.readCount = 1;
		summary.playedCount = 1;
		summary.aggregateStatus = Bridge::Status::Read;

		const std::vector<Bridge::Core::Receipt> receipts = {
			{ u"alice@s.whatsapp.net"_q, 1000, 0, 3000 },
		};
		const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Sent, 900, false, false);
		QCOMPARE(state.title, u"Played"_q);
		QCOMPARE(state.subtitle, FormatReceiptTime(3000));
		QCOMPARE(state.iconKind, ReceiptStatusIcon::Read);
		QVERIFY(!state.hasSubmenu);
	}

	// Group voice note: one played, one delivered.
	{
		Bridge::Core::ReceiptSummary summary;
		summary.isGroup = true;
		summary.membershipKnown = true;
		summary.applicableRecipients = 2;
		summary.deliveredCount = 2;
		summary.readCount = 1;
		summary.playedCount = 1;
		summary.aggregateStatus = Bridge::Status::Delivered;

		const std::vector<Bridge::Core::Receipt> receipts = {
			{ u"alice@s.whatsapp.net"_q, 1000, 0, 3000 },
			{ u"bob@s.whatsapp.net"_q, 1500, 0, 0 },
		};
		const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Sent, 900, true, false);
		QCOMPARE(state.readers.size(), size_t(1));
		QCOMPARE(state.delivered.size(), size_t(1));
		QCOMPARE(state.awaitingCount, 0);
		QCOMPARE(state.title, u"Read by 1 of 2"_q);
		QCOMPARE(state.subtitle, u"Delivered to everyone"_q);
	}
}

void MenuTests::awaitingOnlyWhenMembershipKnownAndNeverNegative() {
	Bridge::Core::ReceiptSummary unknown;
	unknown.isGroup = true;
	unknown.membershipKnown = false;
	unknown.applicableRecipients = 5;
	unknown.deliveredCount = 1;
	const auto s1 = BuildReceiptMenuState({}, unknown, Bridge::Status::Sent, 900, true, false);
	QCOMPARE(s1.awaitingCount, 0);

	Bridge::Core::ReceiptSummary over;
	over.isGroup = true;
	over.membershipKnown = true;
	over.applicableRecipients = 2;
	over.deliveredCount = 5;
	const auto s2 = BuildReceiptMenuState({}, over, Bridge::Status::Delivered, 900, true, false);
	QCOMPARE(s2.awaitingCount, 0);
}

void MenuTests::unknownMembershipShowsNoDenominator() {
	Bridge::Core::ReceiptSummary summary;
	summary.isGroup = true;
	summary.membershipKnown = false;
	summary.applicableRecipients = 0;
	summary.deliveredCount = 2;
	summary.readCount = 1;

	const std::vector<Bridge::Core::Receipt> receipts = {
		{ u"alice@s.whatsapp.net"_q, 1000, 2000, 0 },
		{ u"bob@s.whatsapp.net"_q, 1500, 0, 0 },
	};
	const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Sent, 900, true, false);
	QCOMPARE(state.title, u"Read by 1"_q);
	QVERIFY(!state.title.contains(u" of "_q));
	QCOMPARE(state.subtitle, u"Delivered to 2"_q);

	Bridge::Core::ReceiptSummary delivOnly;
	delivOnly.isGroup = true;
	delivOnly.membershipKnown = false;
	delivOnly.deliveredCount = 2;
	const auto state2 = BuildReceiptMenuState(
		{ { u"alice@s.whatsapp.net"_q, 1000, 0, 0 }, { u"bob@s.whatsapp.net"_q, 1500, 0, 0 } },
		delivOnly,
		Bridge::Status::Sent,
		900,
		true,
		false);
	QCOMPARE(state2.title, u"Delivered to 2"_q);
	QVERIFY(!state2.title.contains(u" of "_q));
}

void MenuTests::noFabricatedTimestamps() {
	QVERIFY(FormatReceiptTime(0).isEmpty());
	QVERIFY(FormatReceiptTime(-5).isEmpty());

	const auto s1 = BuildReceiptMenuState({}, {}, Bridge::Status::Sent, 0, false, false);
	QCOMPARE(s1.title, u"Sent"_q);
	QVERIFY(s1.subtitle.isEmpty());

	const auto s2 = BuildReceiptMenuState({}, {}, Bridge::Status::Read, 0, false, false);
	QCOMPARE(s2.title, u"Read"_q);
	QVERIFY(s2.subtitle.isEmpty());

	const auto s3 = BuildReceiptMenuState({}, {}, Bridge::Status::Sent, 0, true, false);
	QCOMPARE(s3.title, u"Sent"_q);
	QVERIFY(s3.subtitle.isEmpty());
}

void MenuTests::failedAndPendingStatuses() {
	const auto failed = BuildReceiptMenuState({}, {}, Bridge::Status::Failed, 1000, true, false);
	QCOMPARE(failed.title, u"Failed to send"_q);
	QCOMPARE(failed.subtitle, FormatReceiptTime(1000));
	QCOMPARE(failed.iconKind, ReceiptStatusIcon::Failed);
	QVERIFY(!failed.hasSubmenu);

	const auto pending = BuildReceiptMenuState({}, {}, Bridge::Status::Pending, 1000, false, false);
	QCOMPARE(pending.title, u"Sending…"_q);
	QVERIFY(pending.subtitle.isEmpty());
	QCOMPARE(pending.iconKind, ReceiptStatusIcon::Sending);
	QVERIFY(!pending.hasSubmenu);
}

void MenuTests::selfChatShowsSentAndTimeOnlyNoSubmenuNoAvatars() {
	Bridge::Core::ReceiptSummary summary;
	summary.isGroup = false;
	summary.deliveredCount = 1;
	summary.readCount = 1;
	summary.aggregateStatus = Bridge::Status::Read;

	const std::vector<Bridge::Core::Receipt> receipts = {
		{ u"me@s.whatsapp.net"_q, 1100, 1200, 0 },
	};
	const auto state = BuildReceiptMenuState(receipts, summary, Bridge::Status::Read, 1000, false, true);
	QCOMPARE(state.title, u"Sent"_q);
	QCOMPARE(state.subtitle, FormatReceiptTime(1000));
	QCOMPARE(state.iconKind, ReceiptStatusIcon::Sent);
	QVERIFY(!state.hasSubmenu);
	QVERIFY(state.readers.empty());
	QVERIFY(state.delivered.empty());
}

void MenuTests::privateChatHasSingleRowNoSubmenu() {
	const auto sent = BuildReceiptMenuState({}, {}, Bridge::Status::Sent, 1000, false, false);
	QCOMPARE(sent.title, u"Sent"_q);
	QCOMPARE(sent.subtitle, FormatReceiptTime(1000));
	QVERIFY(!sent.hasSubmenu);

	const auto deliv = BuildReceiptMenuState(
		{ { u"peer@s.whatsapp.net"_q, 1100, 0, 0 } },
		{},
		Bridge::Status::Delivered,
		1000,
		false,
		false);
	QCOMPARE(deliv.title, u"Delivered"_q);
	QCOMPARE(deliv.subtitle, FormatReceiptTime(1100));
	QVERIFY(!deliv.hasSubmenu);

	const auto read = BuildReceiptMenuState(
		{ { u"peer@s.whatsapp.net"_q, 1100, 1200, 0 } },
		{},
		Bridge::Status::Read,
		1000,
		false,
		false);
	QCOMPARE(read.title, u"Read"_q);
	QCOMPARE(read.subtitle, FormatReceiptTime(1200));
	QVERIFY(!read.hasSubmenu);
}

void MenuTests::groupExampleStringsFromSpec() {
	Bridge::Core::ReceiptSummary partial;
	partial.isGroup = true;
	partial.membershipKnown = true;
	partial.applicableRecipients = 81;
	partial.deliveredCount = 79;
	partial.readCount = 64;
	partial.aggregateStatus = Bridge::Status::Sent;
	const auto s1 = BuildReceiptMenuState({}, partial, Bridge::Status::Sent, 1000, true, false);
	QCOMPARE(s1.title, u"Read by 64 of 81"_q);
	QCOMPARE(s1.subtitle, u"Awaiting delivery to 2"_q);

	Bridge::Core::ReceiptSummary allRead = partial;
	allRead.deliveredCount = 81;
	allRead.readCount = 81;
	allRead.aggregateStatus = Bridge::Status::Read;
	const auto s2 = BuildReceiptMenuState({}, allRead, Bridge::Status::Read, 1000, true, false);
	QCOMPARE(s2.title, u"Read by everyone"_q);
	QCOMPARE(s2.subtitle, u"81 of 81 participants"_q);

	Bridge::Core::ReceiptSummary delivPartial = partial;
	delivPartial.readCount = 0;
	const auto s3 = BuildReceiptMenuState({}, delivPartial, Bridge::Status::Sent, 1000, true, false);
	QCOMPARE(s3.title, u"Delivered to 79 of 81"_q);
	QCOMPARE(s3.subtitle, u"Awaiting delivery to 2"_q);
}

QTEST_MAIN(MenuTests)
#include "menu_tests.moc"
