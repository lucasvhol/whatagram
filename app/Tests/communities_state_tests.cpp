// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/communities_state.h"
#include "window/communities_model.h"
#include "window/communities_layout.h"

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

	// ---- ZF15: the Telegram-style layout helpers.

	void topicsLineOrderUnreadAndElision() {
		const auto all = Sample();
		const auto visible = std::map<QString, int>{
			{ u"ann@g.us"_s, 0 }, { u"a@g.us"_s, 0 }, { u"b@g.us"_s, 3 },
		};
		const auto topics = Topics(all[0], visible);
		QCOMPARE(topics.size(), size_t(3));
		QCOMPARE(topics[0].title, u"Announcements"_s); // first
		QCOMPARE(topics[1].title, u"Ants"_s);
		QCOMPARE(topics[2].title, u"Bees"_s);
		QVERIFY(!topics[1].unread && topics[2].unread);
		const auto bold = [](const QString &text) { return int(text.size()) * 7; };
		const auto elideBold = [](const QString &text, int width) {
			return text.left(std::max(width / 7 - 1, 0)) + QChar(0x2026);
		};
		const auto wide = TopicsLine(topics, 1000, Measure, bold, Elide, elideBold);
		QCOMPARE(wide.size(), size_t(3));
		QCOMPARE(wide[0].text, u"Announcements, "_s);
		QCOMPARE(wide[2].text, u"Bees"_s);
		QVERIFY(wide[2].unread && !wide[0].unread);
		// "Announcements, " is 90 px: "Ants, " is cut, Bees dropped.
		const auto narrow = TopicsLine(topics, 110, Measure, bold, Elide, elideBold);
		QCOMPARE(narrow.size(), size_t(2));
		QVERIFY(narrow[1].text.endsWith(QChar(0x2026)));
		auto width = 0;
		for (const auto &part : narrow) {
			width += part.unread ? bold(part.text) : Measure(part.text);
		}
		QVERIFY(width <= 110);
		// No joined groups: an empty line.
		QVERIFY(TopicsLine(Topics(all[1], visible), 1000, Measure, bold, Elide, elideBold).empty());
	}

	void drillRowsOrderAndHiddenRules() {
		const auto all = Sample();
		// "a@g.us" locked (not visible): left out like the switcher does.
		const auto visible = std::map<QString, int>{ { u"ann@g.us"_s, 0 }, { u"b@g.us"_s, 1 } };
		const auto rows = DrillRows(all[0], visible);
		QCOMPARE(rows.size(), size_t(4));
		QCOMPARE(rows[0].kind, RowKind::Announcements);
		QCOMPARE(rows[1].kind, RowKind::Group);
		QCOMPARE(rows[1].id, u"b@g.us"_s);
		QCOMPARE(rows[2].kind, RowKind::Section);
		QCOMPARE(rows[3].kind, RowKind::Joinable);
		QCOMPARE(rows[3].id, u"o@g.us"_s);
		for (const auto &row : rows) {
			QVERIFY(row.id != all[0].id); // the parent never shows
		}
		const auto switcher = SwitcherEntries(all[0], visible);
		QCOMPARE(int(switcher.size()), 2); // same joined rows as the switcher
		// An Announcements group we're not in is a joinable row.
		auto notIn = all[0];
		notIn.groups[0].joined = false;
		const auto other = DrillRows(notIn, visible);
		QCOMPARE(other[0].kind, RowKind::Group);
		QCOMPARE(other[1].kind, RowKind::Section);
		QCOMPARE(other[2].id, u"ann@g.us"_s);
		// Nothing to join: no section bar.
		auto none = all[0];
		none.groups.pop_back();
		for (const auto &row : DrillRows(none, visible)) {
			QVERIFY(row.kind != RowKind::Section && row.kind != RowKind::Joinable);
		}
	}

	void clickContractNeverJoinsFromTheRow() {
		QCOMPARE(ActionFor(RowKind::Joinable, Part::Row, false), Action::Preview);
		QCOMPARE(ActionFor(RowKind::Joinable, Part::JoinButton, false), Action::Join);
		QCOMPARE(ActionFor(RowKind::Group, Part::Row, true), Action::Open);
		QCOMPARE(ActionFor(RowKind::Announcements, Part::Row, true), Action::Open);
		QCOMPARE(ActionFor(RowKind::Community, Part::Row, false), Action::Overview);
		QCOMPARE(ActionFor(RowKind::Create, Part::Row, false), Action::Create);
		QCOMPARE(ActionFor(RowKind::Section, Part::Row, false), Action::None);
		for (const auto kind : { RowKind::Community, RowKind::Announcements, RowKind::Group,
				RowKind::Section, RowKind::Joinable, RowKind::Create }) {
			for (const auto joined : { false, true }) {
				QVERIFY(ActionFor(kind, Part::Row, joined) != Action::Join);
			}
		}
	}

	void tagSitsBeforeTheBadgesOnTheMessageLine() {
		// Line from 68 to 300; unread, mute and pin take 300..340.
		const auto tag = PlaceTag(u"Garden club"_s, 68, 300, 4, 6, 24, Measure, Elide);
		QVERIFY(tag.width > 0);
		QVERIFY(tag.x + tag.width <= 300); // never over the badges
		QVERIFY(tag.x >= 68);
		QVERIFY(tag.textRight <= tag.x - 4); // the preview shrinks
		QVERIFY(tag.width <= (300 - 68) * 2 / 5);
		// A long name is cut, still clear of the badges.
		const auto longTag = PlaceTag(u"The neighbourhood garden and allotment society"_s, 68, 300, 4, 6, 24, Measure, Elide);
		QVERIFY(longTag.text.endsWith(QChar(0x2026)));
		QVERIFY(longTag.x + longTag.width <= 300);
		// Too narrow: hidden, the preview keeps the line.
		const auto hidden = PlaceTag(u"Garden club"_s, 68, 120, 4, 6, 24, Measure, Elide);
		QCOMPARE(hidden.width, 0);
		QCOMPARE(hidden.textRight, 120);
	}

	void headerStatusKeepsTheCommunity() {
		const auto sep = u" · "_s;
		const auto arrow = 10;
		// Room for both: nothing cut.
		const auto wide = LayoutHeaderStatus(u"Garden club"_s, u"12 members"_s, 400, arrow, sep, Measure, Elide);
		QCOMPARE(wide.community, u"Garden club"_s);
		QCOMPARE(wide.members, u"12 members"_s);
		// Tighter: the members part elides first.
		const auto tight = LayoutHeaderStatus(u"Garden club"_s, u"12 members"_s, 130, arrow, sep, Measure, Elide);
		QCOMPARE(tight.community, u"Garden club"_s);
		QVERIFY(tight.members.isEmpty() || tight.members.endsWith(QChar(0x2026)));
		QVERIFY(tight.communityWidth + (tight.members.isEmpty() ? 0 : Measure(sep) + Measure(tight.members)) <= 130);
		// A long community name: at most 60% while the members fit.
		const auto longName = u"The neighbourhood garden and allotment society"_s;
		const auto longMembers = u"1,204 members, 37 online"_s;
		const auto capped = LayoutHeaderStatus(longName, longMembers, 300, arrow, sep, Measure, Elide);
		QVERIFY(capped.communityWidth <= 300 * 3 / 5);
		QVERIFY(!capped.members.isEmpty());
		// Short members: the community may use what they leave.
		const auto roomy = LayoutHeaderStatus(longName, u"12 members"_s, 300, arrow, sep, Measure, Elide);
		QCOMPARE(roomy.members, u"12 members"_s);
		QVERIFY(roomy.communityWidth >= 300 * 3 / 5);
		QVERIFY(roomy.communityWidth + Measure(sep) + Measure(roomy.members) <= 300);
		// Just over 60%: the community stays whole, only the members are cut.
		const auto whole = Measure(u"Garden club"_s) + arrow;
		const auto over = LayoutHeaderStatus(u"Garden club"_s, longMembers, 120, arrow, sep, Measure, Elide);
		QVERIFY(whole > 120 * 3 / 5);
		QCOMPARE(over.community, u"Garden club"_s);
		QVERIFY(over.members.endsWith(QChar(0x2026)));
		QVERIFY(over.communityWidth + Measure(sep) + Measure(over.members) <= 120);
		// Very narrow: never an empty community part.
		for (const auto width : { 0, 4, 12, 30, 60 }) {
			const auto narrow = LayoutHeaderStatus(longName, u"12 members"_s, width, arrow, sep, Measure, Elide);
			QVERIFY(!narrow.community.isEmpty());
		}
		// No community: the members line alone.
		const auto plain = LayoutHeaderStatus(QString(), u"12 members"_s, 300, arrow, sep, Measure, Elide);
		QVERIFY(plain.community.isEmpty());
		QCOMPARE(plain.members, u"12 members"_s);
	}

	void stateViewForEveryStateAndRefresh() {
		for (const auto refreshing : { false, true }) {
			const auto loading = StateView(CommunitiesState::Loading, refreshing);
			QVERIFY(loading.spinner && loading.label.isEmpty() && loading.link.isEmpty());
			const auto empty = StateView(CommunitiesState::Empty, refreshing);
			QVERIFY(!empty.spinner && !empty.label.isEmpty());
			QCOMPARE(empty.link, u"New community"_s);
			const auto failed = StateView(CommunitiesState::Failed, refreshing);
			QVERIFY(!failed.spinner && !failed.label.isEmpty());
			QCOMPARE(failed.link, u"Retry"_s);
			const auto cached = StateView(CommunitiesState::Cached, refreshing);
			QVERIFY(!cached.spinner && cached.label.isEmpty() && cached.link.isEmpty());
			QCOMPARE(cached.headerStatus.isEmpty(), !refreshing);
			// No error wall and no "updating…" while loading or failed.
			QVERIFY(loading.headerStatus.isEmpty() && failed.headerStatus.isEmpty());
		}
	}
};

QTEST_GUILESS_MAIN(CommunitiesStateTests)
#include "communities_state_tests.moc"
