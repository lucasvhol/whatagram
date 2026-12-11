// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF1: the WHATAGRAM_PERF probe. Its windows count only ticks late by more
// than 50 ms, report max and p95, and aggregate drains by event kind; with
// the variable unset the probe creates nothing.
#include "perf/perf_probe.h"

#include <QtCore/QObject>
#include <QtCore/QTimer>
#include <QtTest/QtTest>

class PerfTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void onlyLateTicksAreStalls() {
		auto window = Perf::StallWindow();
		for (const auto late : { 0, 3, 50, 51, 120, 70 }) {
			window.addTick(late);
		}
		QCOMPARE(window.ticks(), int64_t(6));
		QCOMPARE(window.stalls(), 3);
		QCOMPARE(window.maxMs(), int64_t(120));
		QCOMPARE(window.p95Ms(), int64_t(70));
		window.reset();
		QCOMPARE(window.stalls(), 0);
		QCOMPARE(window.maxMs(), int64_t(0));
		QCOMPARE(window.p95Ms(), int64_t(0));
	}

	void p95OfManyStalls() {
		auto window = Perf::StallWindow();
		for (auto i = 1; i <= 100; ++i) {
			window.addTick(50 + i);
		}
		QCOMPARE(window.p95Ms(), int64_t(145)); // index (100 - 1) * 95 / 100 = 94 of 51..150
		QVERIFY(window.summary().contains(QStringLiteral("stalls=100")));
	}

	void drainsAggregateByKind() {
		auto window = Perf::DrainWindow();
		window.addDrain(3, { { 1, 2 }, { 4, 1 } });
		window.addDrain(5, { { 1, 5 } });
		QCOMPARE(window.drains(), 2);
		QCOMPARE(window.events(), int64_t(8));
		QCOMPARE(window.maxPerDrain(), 5);
		QVERIFY(window.summary().contains(QStringLiteral("kinds={1:7 4:1}")));
		window.reset();
		QCOMPARE(window.drains(), 0);
	}

	void offByDefaultCreatesNothing() {
		if (Perf::Enabled()) {
			QSKIP("WHATAGRAM_PERF=1 is set for this run");
		}
		auto parent = QObject();
		Perf::Start(&parent);
		QVERIFY(parent.findChildren<QTimer*>().isEmpty());
	}
};

QTEST_GUILESS_MAIN(PerfTests)
#include "perf_tests.moc"
