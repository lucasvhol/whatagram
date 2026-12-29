// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_layout.h"

#include <QtTest/QtTest>

using namespace Window;
using namespace Qt::StringLiterals;

class StatusLayoutTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void shapeTrustsTheUprightThumbnail();
	void wideMediaGetsAWideFrame();
	void tallMediaKeepsRoomForTheControls();
	void textKeepsAPortraitFrame();
	void frameStaysInEveryWindow();
	void frameIsClearOfTheCloseButton();
	void mediaFillsItsFrameWithoutHairlines();
	void neighboursKeepTheOpeningOrder();
	void cardsFillTheirColumns();
	void arrowsMoveBetweenCards();
};

void StatusLayoutTests::shapeTrustsTheUprightThumbnail() {
	QCOMPARE(StatusMediaShape({ 1280, 720 }, { 100, 56 }), QSize(1280, 720));
	// Recorded sideways: the stated size is before the turn.
	QCOMPARE(StatusMediaShape({ 1280, 720 }, { 56, 100 }), QSize(720, 1280));
	// Nonsense stated: the picture knows better.
	QCOMPARE(StatusMediaShape({ 100, 1000 }, { 100, 100 }), QSize(100, 100));
	QCOMPARE(StatusMediaShape({ 720, 1280 }, {}), QSize(720, 1280));
	QCOMPARE(StatusMediaShape({}, { 56, 100 }), QSize(56, 100));
	QVERIFY(StatusMediaShape({}, {}).isEmpty());
}

void StatusLayoutTests::wideMediaGetsAWideFrame() {
	const auto metrics = StatusMetrics();
	const auto frame = StatusFrame({ 1100, 720 }, { 1280, 720 }, metrics);
	QCOMPARE(frame.width(), 1100 - 2 * metrics.arrows);
	QVERIFY(std::abs(frame.width() * 9 - frame.height() * 16) <= 16);
	// On a large screen it stops growing.
	QCOMPARE(StatusFrame({ 3840, 2160 }, { 1280, 720 }, metrics).width(), metrics.maxWidth);
	// Rather flat media: the frame keeps room for its controls.
	QCOMPARE(StatusFrame({ 1100, 720 }, { 2000, 300 }, metrics).height(), metrics.minHeight);
}

void StatusLayoutTests::tallMediaKeepsRoomForTheControls() {
	const auto metrics = StatusMetrics();
	const auto phone = StatusFrame({ 1100, 720 }, { 720, 1280 }, metrics);
	QCOMPARE(phone.height(), 720 - metrics.top - metrics.bottom);
	QVERIFY(std::abs(phone.width() * 16 - phone.height() * 9) <= 16);
	QCOMPARE(StatusFrame({ 1100, 720 }, { 300, 2000 }, metrics).width(), metrics.minWidth);
}

void StatusLayoutTests::textKeepsAPortraitFrame() {
	const auto metrics = StatusMetrics();
	const auto frame = StatusFrame({ 1100, 720 }, {}, metrics);
	QCOMPARE(frame, QRect((1100 - 355) / 2, 16, 355, 632));
}

void StatusLayoutTests::frameStaysInEveryWindow() {
	const auto metrics = StatusMetrics();
	for (const auto shape : { QSize(), QSize(9, 16), QSize(16, 9), QSize(1, 1), QSize(1, 9), QSize(9, 1) }) {
		for (auto w = 300; w <= 2600; w += 47) {
			for (auto h = 300; h <= 1500; h += 61) {
				const auto frame = StatusFrame({ w, h }, shape, metrics);
				QVERIFY(QRect(0, 0, w, h - metrics.bottom + 1).contains(frame));
				QVERIFY(!frame.isEmpty());
				// The arrows never lie over it.
				if (StatusArrowsFit(w, metrics)) {
					QVERIFY(frame.left() >= metrics.arrows);
					QVERIFY(w - 1 - frame.right() >= metrics.arrows);
				}
			}
		}
	}
}

void StatusLayoutTests::frameIsClearOfTheCloseButton() {
	const auto metrics = StatusMetrics();
	for (const auto shape : { QSize(), QSize(9, 16), QSize(16, 9), QSize(1, 1) }) {
		for (auto w = 300; w <= 1200; w += 13) {
			const auto close = QRect(w - metrics.closeSize, 0, metrics.closeSize, metrics.closeSize);
			QVERIFY(!StatusFrame({ w, 720 }, shape, metrics).intersects(close));
		}
	}
}

void StatusLayoutTests::mediaFillsItsFrameWithoutHairlines() {
	QCOMPARE(StatusMediaRect({ 355, 632 }, { 720, 1280 }), QRect(0, 0, 355, 632));
	QCOMPARE(StatusMediaRect({ 340, 632 }, { 316, 632 }), QRect(12, 0, 316, 632));
	QCOMPARE(StatusMediaRect({ 355, 632 }, {}), QRect(0, 0, 355, 632));
	const auto metrics = StatusMetrics();
	for (auto w = 700; w != 900; ++w) {
		const auto frame = StatusFrame({ w, 900 }, { 848, 480 }, metrics).size();
		QCOMPARE(StatusMediaRect(frame, { 848, 480 }).width(), frame.width());
	}
}

void StatusLayoutTests::neighboursKeepTheOpeningOrder() {
	const auto order = std::vector<QString>{ u"ada"_s, u"bob"_s, u"cat"_s, u"dan"_s };
	const auto next = [&](const std::vector<QString> &available, const QString &from, int step) {
		const auto found = StatusNeighbour(order, available, from, step);
		return found ? *found : u"-"_s;
	};
	// Ada, all seen by now, went to the end of the list: Bob is still next.
	const auto now = std::vector<QString>{ u"bob"_s, u"cat"_s, u"ada"_s, u"dan"_s };
	QCOMPARE(next(now, u"ada"_s, 1), u"bob"_s);
	QCOMPARE(next(now, u"bob"_s, -1), u"ada"_s);
	QCOMPARE(next(now, u"ada"_s, -1), u"-"_s);
	QCOMPARE(next(now, u"dan"_s, 1), u"-"_s);
	// Cat's ran out while watching.
	QCOMPARE(next({ u"ada"_s, u"bob"_s, u"dan"_s }, u"bob"_s, 1), u"dan"_s);
	QCOMPARE(next(now, u"eve"_s, 1), u"-"_s);
}

void StatusLayoutTests::cardsFillTheirColumns() {
	const auto metrics = StatusGridMetrics();
	// The width asked for shows that many cards, at their full size.
	for (auto cards = 1; cards != 9; ++cards) {
		const auto columns = std::clamp(cards, metrics.minColumns, metrics.maxColumns);
		const auto width = StatusGridWidth(cards, metrics);
		QCOMPARE(StatusGridColumns(width, metrics), columns);
		QCOMPARE(StatusGridCard(0, 0, width, metrics).width(), metrics.card);
	}
	for (auto width = 200; width != 1000; ++width) {
		const auto columns = StatusGridColumns(width, metrics);
		const auto first = StatusGridCard(0, 10, width, metrics);
		const auto last = StatusGridCard(columns - 1, 10, width, metrics);
		QCOMPARE(first.topLeft(), QPoint(metrics.side, 10));
		QVERIFY(last.right() < width - metrics.side);
		QVERIFY(last.right() >= width - metrics.side - columns);
		QVERIFY(columns == 1 || first.width() >= metrics.minCard);
		for (auto i = 1; i != columns; ++i) {
			const auto skip = StatusGridCard(i, 10, width, metrics).left()
				- StatusGridCard(i - 1, 10, width, metrics).right() - 1;
			QVERIFY(skip == metrics.gap || skip == metrics.gap + 1);
		}
		const auto below = StatusGridCard(columns, 10, width, metrics);
		QCOMPARE(below.left(), first.left());
		QCOMPARE(below.top(), first.bottom() + 1 + metrics.gap);
	}
}

void StatusLayoutTests::arrowsMoveBetweenCards() {
	const auto metrics = StatusGridMetrics();
	const auto width = StatusGridWidth(3, metrics);
	// Five cards in two rows, a heading that is only a label, a card, and a
	// heading that opens.
	auto items = std::vector<QRect>();
	for (auto i = 0; i != 5; ++i) {
		items.push_back(StatusGridCard(i, 0, width, metrics));
	}
	items.push_back(QRect());
	const auto second = items[4].bottom() + 41;
	items.push_back(StatusGridCard(0, second, width, metrics));
	items.push_back(QRect(0, items.back().bottom() + 13, width, 34));
	QCOMPARE(StatusGridStep(items, 0, Qt::Key_Right), 1);
	QCOMPARE(StatusGridStep(items, 0, Qt::Key_Left), 0);
	QCOMPARE(StatusGridStep(items, 0, Qt::Key_Up), 0);
	QCOMPARE(StatusGridStep(items, 1, Qt::Key_Down), 4);
	QCOMPARE(StatusGridStep(items, 2, Qt::Key_Down), 4); // no third in that row
	QCOMPARE(StatusGridStep(items, 4, Qt::Key_Up), 1);
	QCOMPARE(StatusGridStep(items, 4, Qt::Key_Right), 6); // past the label
	QCOMPARE(StatusGridStep(items, 6, Qt::Key_Left), 4);
	QCOMPARE(StatusGridStep(items, 4, Qt::Key_Down), 6);
	QCOMPARE(StatusGridStep(items, 6, Qt::Key_Down), 7);
	QCOMPARE(StatusGridStep(items, 7, Qt::Key_Down), 7);
	QCOMPARE(StatusGridStep(items, 7, Qt::Key_Up), 6);
	QCOMPARE(StatusGridStep(items, 6, Qt::Key_Up), 3);
	QCOMPARE(StatusGridStep(items, 0, Qt::Key_Tab), 0);
	QCOMPARE(StatusGridStep({}, -1, Qt::Key_Down), -1);
}

QTEST_GUILESS_MAIN(StatusLayoutTests)
#include "status_layout_tests.moc"
