// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/communities_state.h"

#include <QtTest/QtTest>

using namespace Ui::Whatagram;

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
