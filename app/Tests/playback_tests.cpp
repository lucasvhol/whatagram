// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/playback.h"

#include <QtTest/QtTest>

class PlaybackTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void speeds() {
		QCOMPARE(Media::NextSpeed(1.), 1.5);
		QCOMPARE(Media::NextSpeed(1.5), 2.);
		QCOMPARE(Media::NextSpeed(2.), 1.);
		// From the full list: on to the next of the three.
		QCOMPARE(Media::NextSpeed(0.5), 1.);
		QCOMPARE(Media::NextSpeed(1.25), 1.5);
		QCOMPARE(Media::NextSpeed(1.75), 2.);
		QCOMPARE(Media::StepSpeed(1., 1), 1.25);
		QCOMPARE(Media::StepSpeed(0.5, -1), 0.5);
		QCOMPARE(Media::StepSpeed(2., 1), 2.);
		// A stored value may be anything.
		QCOMPARE(Media::ValidSpeed(1.6), 1.5);
		QCOMPARE(Media::ValidSpeed(40.), 2.);
		QCOMPARE(Media::ValidSpeed(-3.), 0.5);
		QCOMPARE(Media::FormatSpeed(1.), QString("1x"));
		QCOMPARE(Media::FormatSpeed(1.25), QString("1.25x"));
	}

	void durations() {
		QCOMPARE(Media::FormatDuration(-5), QString("0:00"));
		QCOMPARE(Media::FormatDuration(7999), QString("0:07"));
		QCOMPARE(Media::FormatDuration(754000), QString("12:34"));
		QCOMPARE(Media::FormatDuration(3723000), QString("1:02:03"));
	}

	void volume() {
		QCOMPARE(Media::OutputVolume(0.), 0.f);
		QCOMPARE(Media::OutputVolume(1.), 1.f);
		QCOMPARE(Media::OutputVolume(3.), 1.f);
		auto last = -1.f;
		for (auto i = 0; i <= 20; ++i) {
			const auto value = Media::OutputVolume(i / 20.);
			QVERIFY(value > last);
			last = value;
		}
		QVERIFY(Media::OutputVolume(0.5) < 0.3f);
	}
};

QTEST_APPLESS_MAIN(PlaybackTests)
#include "playback_tests.moc"
