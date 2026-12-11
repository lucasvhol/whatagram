// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/communities_state.h"
#include "window/communities_model.h"

#include <QtTest/QtTest>

using namespace Qt::StringLiterals;

using namespace Ui::Whatagram;
using namespace Window::Communities;

namespace {

// 6 px a character, "…" when cut: enough to check the layout rules.
int Measure(const QString &text) {
	return int(text.size()) * 6;
}

QString Elide(const QString &text, int width) {
	const auto keep = std::max(width / 6 - 1, 0);
	return text.left(keep) + QChar(0x2026);
}

std::vector<Community> Sample() {
	return Build({
		{ .community = u"c@g.us"_s, .communityName = u"Garden club"_s, .group = u"ann@g.us"_s, .announcements = true, .joined = true, .communityMembers = 120 },
		{ .community = u"c@g.us"_s, .communityName = u"Garden club"_s, .group = u"b@g.us"_s, .subject = u"Bees"_s, .joined = true },
		{ .community = u"c@g.us"_s, .communityName = u"Garden club"_s, .group = u"a@g.us"_s, .subject = u"Ants"_s, .joined = true },
		{ .community = u"c@g.us"_s, .communityName = u"Garden club"_s, .group = u"o@g.us"_s, .subject = u"Open"_s, .members = 4, .joined = false },
		{ .community = u"e@g.us"_s, .communityName = u""_s, .subgroupsKnown = false },
	});
}

} // namespace

class CommunitiesStateTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void fourStates() {
		QCOMPARE(CommunitiesViewState(0, false, false), CommunitiesState::Loading);
		QCOMPARE(CommunitiesViewState(1, false, false), CommunitiesState::Empty);
		QCOMPARE(CommunitiesViewState(2, false, false), CommunitiesState::Failed);
		// Cached rows win over a failed refresh.
		QCOMPARE(CommunitiesViewState(2, true, false), CommunitiesState::Cached);
		QCOMPARE(CommunitiesViewState(0, true, false), CommunitiesState::Cached);
		// Retry pressed: Loading until the next answer.
		QCOMPARE(CommunitiesViewState(2, false, true), CommunitiesState::Loading);
	}

	void badgeTextAndElision() {
		QCOMPARE(BadgeText(u"Garden club"_s, false), u"Garden club"_s);
		QCOMPARE(BadgeText(u"Garden club"_s, true), u"Announcements"_s);
		QCOMPARE(BadgeText(QString(), false), u"Community"_s);
		const auto longName = u"The neighbourhood garden and allotment society"_s;
		const auto badge = LayoutBadge(longName, 120, 7, 24, Measure, Elide);
		QVERIFY(badge.width > 0 && badge.width <= 120);
		QVERIFY(badge.text.endsWith(QChar(0x2026)));
		const auto fits = LayoutBadge(u"Bees"_s, 120, 7, 24, Measure, Elide);
		QCOMPARE(fits.text, u"Bees"_s);
		QCOMPARE(fits.width, 4 * 6 + 14);
		// No room: hidden.
		QCOMPARE(LayoutBadge(longName, 30, 7, 24, Measure, Elide).width, 0);
	}

	void communityMetaAndSplit() {
		const auto all = Sample();
		QCOMPARE(int(all.size()), 2);
		QCOMPARE(CommunityMeta(int(all[0].groups.size()), all[0].members), u"Community \u00b7 4 groups \u00b7 120 members"_s);
		QCOMPARE(CommunityMeta(0, -1), u"Community"_s);
		QVERIFY(all[1].groups.empty() && !all[1].subgroupsKnown);
		const auto split = SplitGroups(all[0]);
		QVERIFY(split.announcements && split.announcements->id == u"ann@g.us"_s);
		QCOMPARE(split.joined.size(), size_t(2));
		QCOMPARE(split.joined[0].title, u"Ants"_s); // by name
		QCOMPARE(split.joinable.size(), size_t(1));
		QCOMPARE(FindByGroup(all, u"b@g.us"_s)->id, u"c@g.us"_s);
		// The parent is never one of its own groups (it is not a chat row).
		QVERIFY(!FindByGroup(all, u"c@g.us"_s));
	}

	void switcherListsOnlyJoinedVisibleGroups() {
		const auto all = Sample();
		// "a@g.us" is locked (not in the visible list); "o@g.us" not joined.
		const auto visible = std::map<QString, int>{
			{ u"ann@g.us"_s, 0 }, { u"b@g.us"_s, 3 }, { u"o@g.us"_s, 0 },
		};
		const auto entries = SwitcherEntries(all[0], visible);
		QCOMPARE(entries.size(), size_t(2));
		QCOMPARE(entries[0].id, u"ann@g.us"_s);
		QVERIFY(entries[0].announcements);
		QCOMPARE(entries[1].id, u"b@g.us"_s);
		QCOMPARE(entries[1].unread, 3);
	}

	void joiningUpdatesTheRowAndSurvivesARefresh() {
		auto tracker = JoinTracker();
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::None);
		tracker.start(u"o@g.us"_s);
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Joining);
		// A ChatsChanged rebuild before the answer keeps it Joining.
		QVERIFY(!tracker.update(Sample()));
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Joining);
		auto joined = Sample();
		joined[0].groups[3].joined = true;
		QVERIFY(tracker.update(joined));
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Joined);
		QCOMPARE(tracker.text(u"o@g.us"_s), u"Joined"_s);
		tracker.start(u"b@g.us"_s);
		tracker.finish(u"b@g.us"_s, false, u"not allowed"_s);
		QCOMPARE(tracker.state(u"b@g.us"_s), JoinState::Failed);
		QVERIFY(tracker.text(u"b@g.us"_s).contains(u"not allowed"_s));
	}

	void approvalRequestShowsRequestedUntilAdmitted() {
		auto tracker = JoinTracker();
		tracker.start(u"o@g.us"_s);
		tracker.finish(u"o@g.us"_s, true, u"requested"_s);
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Requested);
		QCOMPARE(tracker.text(u"o@g.us"_s), u"Requested"_s);
		QVERIFY(!tracker.update(Sample()));
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Requested);
		auto joined = Sample();
		joined[0].groups[3].joined = true;
		QVERIFY(tracker.update(joined));
		QCOMPARE(tracker.state(u"o@g.us"_s), JoinState::Joined);
	}

	void texts() {
		QVERIFY(CommunitiesEmptyText(CommunitiesState::Cached).isEmpty());
		for (const auto state : { CommunitiesState::Loading, CommunitiesState::Empty, CommunitiesState::Failed }) {
			QVERIFY(!CommunitiesEmptyText(state).isEmpty());
		}
		QVERIFY(CommunitiesEmptyText(CommunitiesState::Failed).contains(QStringLiteral("retry")));
		QVERIFY(CommunityNoGroupsText(false) != CommunityNoGroupsText(true));
	}
};

QTEST_GUILESS_MAIN(CommunitiesStateTests)
#include "communities_state_tests.moc"
