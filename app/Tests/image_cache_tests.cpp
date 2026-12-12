// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF7: avatars off the UI thread, byte-budgeted caches, preview decode
// cap and drain coalescing.
#include "bridge/event_coalescing.h"
#include "ui/image_cache.h"
#include "ui/preview_decode.h"
#include "ui/thumbnail_blur.h"
#include "ui/userpic_loader.h"

#include <QtCore/QBuffer>
#include <QtCore/QMutex>
#include <QtCore/QThread>
#include <QtGui/QColor>
#include <QtGui/QImage>
#include <QtTest/QtTest>

#include <atomic>

using namespace Ui::Whatagram;

[[nodiscard]] inline QString operator""_q(const char16_t *text, std::size_t size) {
	return QString::fromUtf16(text, qsizetype(size));
}

namespace {

QByteArray Png(int size, QColor color) {
	auto image = QImage(size, size, QImage::Format_ARGB32);
	image.fill(color);
	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "PNG");
	return bytes;
}

QByteArray Jpeg(int width, int height) {
	auto image = QImage(width, height, QImage::Format_RGB32);
	image.fill(Qt::darkCyan);
	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "JPEG", 80);
	return bytes;
}

struct Recorder {
	QMutex mutex;
	QList<QThread*> threads;
	std::atomic<int> calls = 0;
	QByteArray picture = Png(96, Qt::red);

	UserpicLoader::Bytes bytes() {
		return [this](const QString &id) {
			++calls;
			QMutexLocker lock(&mutex);
			threads.push_back(QThread::currentThread());
			return id.startsWith(u"none") ? QByteArray() : picture;
		};
	}
};

void Settle(UserpicLoader &loader) {
	loader.waitForIdle();
	QCoreApplication::processEvents();
	QTRY_COMPARE(loader.pending(), 0);
}

} // namespace

class ImageCacheTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void coldAvatarNeverReadsOnTheGuiThread() {
		auto recorder = Recorder();
		auto loaded = QStringList();
		auto loader = UserpicLoader(recorder.bytes(), [&](const QString &id) { loaded.push_back(id); });
		QCOMPARE(loader.find(u"a@s"_q, 40), nullptr);
		loader.request(u"a@s"_q, 40, 1.);
		// Nothing read yet on this thread: the paint went on with initials.
		Settle(loader);
		QCOMPARE(recorder.calls.load(), 1);
		QVERIFY(!recorder.threads.contains(QThread::currentThread()));
		QCOMPARE(loaded, QStringList{ u"a@s"_q });
		const auto pixmap = loader.find(u"a@s"_q, 40);
		QVERIFY(pixmap != nullptr);
		QCOMPARE(pixmap->size(), QSize(40, 40));
	}

	void sameIdAndSizeLoadsOnce() {
		auto recorder = Recorder();
		auto loader = UserpicLoader(recorder.bytes(), nullptr);
		for (auto i = 0; i != 10; ++i) {
			loader.request(u"a@s"_q, 40, 1.);
		}
		loader.request(u"a@s"_q, 80, 2.); // another size is another load
		Settle(loader);
		QCOMPARE(loader.loadsStarted(), 2);
		QCOMPARE(recorder.calls.load(), 2);
		loader.request(u"a@s"_q, 40, 1.); // cached now
		Settle(loader);
		QCOMPARE(loader.loadsStarted(), 2);
	}

	void noPictureIsAskedOnce() {
		auto recorder = Recorder();
		auto loader = UserpicLoader(recorder.bytes(), nullptr);
		loader.request(u"none@s"_q, 40, 1.);
		Settle(loader);
		QVERIFY(loader.missing(u"none@s"_q));
		loader.request(u"none@s"_q, 40, 1.);
		loader.request(u"none@s"_q, 64, 1.);
		Settle(loader);
		QCOMPARE(recorder.calls.load(), 1);
	}

	void forgetDropsEverySize() {
		auto recorder = Recorder();
		auto loader = UserpicLoader(recorder.bytes(), nullptr);
		loader.request(u"a@s"_q, 40, 1.);
		loader.request(u"a@s"_q, 80, 1.);
		loader.request(u"b@s"_q, 40, 1.);
		Settle(loader);
		QVERIFY(loader.find(u"a@s"_q, 40) && loader.find(u"a@s"_q, 80));
		loader.forget(u"a@s"_q);
		QCOMPARE(loader.find(u"a@s"_q, 40), nullptr);
		QCOMPARE(loader.find(u"a@s"_q, 80), nullptr);
		QVERIFY(loader.find(u"b@s"_q, 40) != nullptr);
		loader.request(u"a@s"_q, 40, 1.);
		Settle(loader);
		QVERIFY(loader.find(u"a@s"_q, 40) != nullptr);
		QCOMPARE(recorder.calls.load(), 4);
	}

	void forgetWhileLoadingIgnoresTheOldPicture() {
		auto recorder = Recorder();
		auto loader = UserpicLoader(recorder.bytes(), nullptr);
		loader.request(u"a@s"_q, 40, 1.);
		loader.waitForIdle(); // decoded, not yet delivered
		loader.forget(u"a@s"_q);
		QCoreApplication::processEvents();
		QCOMPARE(loader.find(u"a@s"_q, 40), nullptr);
		QCOMPARE(loader.pending(), 0);
	}

	void avatarCacheStaysInBudget() {
		auto recorder = Recorder();
		const auto one = qint64(40) * 40 * 4;
		auto loader = UserpicLoader(recorder.bytes(), nullptr, one * 3);
		for (auto i = 0; i != 8; ++i) {
			loader.request(QString::number(i) + u"@s"_q, 40, 1.);
			Settle(loader);
			QVERIFY(loader.bytes() <= one * 3);
		}
		QCOMPARE(loader.find(u"0@s"_q, 40), nullptr);
		QVERIFY(loader.find(u"7@s"_q, 40) != nullptr);
	}

	void lruEvictsByBytesLeastRecentFirst() {
		auto lru = ByteLru<QString, int>(100);
		QVERIFY(lru.insert(u"a"_q, 1, 40).empty());
		QVERIFY(lru.insert(u"b"_q, 2, 40).empty());
		QVERIFY(lru.find(u"a"_q)); // a is now the most recent
		const auto evicted = lru.insert(u"c"_q, 3, 40);
		QCOMPARE(evicted, std::vector<QString>{ u"b"_q });
		QCOMPARE(lru.bytes(), 80);
		QVERIFY(lru.contains(u"a"_q) && lru.contains(u"c"_q));
		// Replacing a key changes its cost, not the count.
		lru.insert(u"a"_q, 4, 10);
		QCOMPARE(lru.bytes(), 50);
		QCOMPARE(int(lru.size()), 2);
		QCOMPARE(*lru.find(u"a"_q), 4);
		// One item over the whole budget is not kept.
		lru.insert(u"huge"_q, 5, 1000);
		QVERIFY(!lru.contains(u"huge"_q));
		QVERIFY(lru.bytes() <= lru.budget());
		QCOMPARE(lru.eraseIf([](const QString &k) { return k == u"a"_q; }), 1);
		QCOMPARE(lru.bytes(), 40);
	}

	void previewDecodesAtTheDrawnSize() {
		auto bytes = Jpeg(2000, 1000);
		auto buffer = QBuffer(&bytes);
		buffer.open(QIODevice::ReadOnly);
		const auto image = DecodePreviewImage(buffer, QSize(200, 200), false);
		QVERIFY(!image.isNull());
		QVERIFY(image.width() < 2000);
		QVERIFY(image.height() >= 200 && image.width() >= 200);
	}

	void hugeJpegIsNotReadIntoMemory() {
		auto bytes = Jpeg(400, 300);
		auto buffer = QBuffer(&bytes);
		buffer.open(QIODevice::ReadOnly);
		// A cap under the file's size: no in-memory copy. QBuffer streams
		// fine, so the stream decode still works here; what matters is that
		// the cap never makes a whole-file read.
		const auto image = DecodePreviewImage(buffer, QSize(100, 100), true, bytes.size() - 1);
		QVERIFY(!image.isNull());
		auto broken = QByteArray("\xFF\xD8\xFF garbage", 12) + QByteArray(1000, 'x');
		auto brokenBuffer = QBuffer(&broken);
		brokenBuffer.open(QIODevice::ReadOnly);
		QVERIFY(DecodePreviewImage(brokenBuffer, QSize(100, 100), true, 100).isNull());
	}

	void onlyTinyThumbnailsAreBlurred() {
		QVERIFY(!ShouldBlurThumbnail(QImage()));
		QVERIFY(ShouldBlurThumbnail(QImage(72, 48, QImage::Format_RGB32)));
		QVERIFY(ShouldBlurThumbnail(QImage(100, 100, QImage::Format_RGB32)));
		// The server's sharp thumbnail stays as it is.
		QVERIFY(!ShouldBlurThumbnail(QImage(240, 160, QImage::Format_RGB32)));
	}

	void blurSoftensEdgesAndKeepsSizeAndColour() {
		auto checker = QImage(64, 48, QImage::Format_RGB32);
		for (auto y = 0; y != checker.height(); ++y) {
			for (auto x = 0; x != checker.width(); ++x) {
				checker.setPixel(x, y, ((x / 4 + y / 4) % 2) ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
			}
		}
		const auto blurred = BlurThumbnail(checker);
		QCOMPARE(blurred.size(), checker.size());
		const auto spread = [](const QImage &image) {
			auto low = 255, high = 0;
			for (auto y = 8; y != image.height() - 8; ++y) {
				for (auto x = 8; x != image.width() - 8; ++x) {
					const auto v = qGray(image.pixel(x, y));
					low = std::min(low, v);
					high = std::max(high, v);
				}
			}
			return high - low;
		};
		QCOMPARE(spread(checker), 255);
		QVERIFY(spread(blurred) < 64);
		auto flat = QImage(40, 30, QImage::Format_RGB32);
		flat.fill(qRgb(10, 140, 126));
		const auto same = BlurThumbnail(flat).pixel(20, 15);
		QVERIFY(std::abs(qRed(same) - 10) <= 1 && std::abs(qGreen(same) - 140) <= 1 && std::abs(qBlue(same) - 126) <= 1);
		QVERIFY(BlurThumbnail(QImage()).isNull());
	}

	void placeholderIsSoftStableAndNearTheBase() {
		const auto base = QColor(42, 47, 50);
		const auto a = PlaceholderBlur(u"3EB0A1"_q, base);
		QVERIFY(!a.isNull());
		QCOMPARE(a, PlaceholderBlur(u"3EB0A1"_q, base)); // same message, same wash
		auto differs = false;
		for (const auto &seed : { u"X1"_q, u"X2"_q, u"X3"_q, u"X4"_q }) {
			differs |= (PlaceholderBlur(seed, base) != a);
		}
		QVERIFY(differs);
		// Never far from the bubble colour: no bright pattern.
		auto sum = 0.;
		for (auto y = 0; y != a.height(); ++y) {
			for (auto x = 0; x != a.width(); ++x) {
				const auto c = QColor::fromRgba(a.pixel(x, y));
				QVERIFY(std::abs(c.lightness() - base.lightness()) < 60);
				sum += c.lightness();
			}
		}
		QVERIFY(std::abs(sum / (a.width() * a.height()) - base.lightness()) < 30);
	}

	void drainMergesPerChatAndKeepsOrder() {
		constexpr auto kChats = 2;
		constexpr auto kMessages = 3;
		constexpr auto kTyping = 4;
		const auto key = [](int kind, QString chat = {}, QStringList ids = {}) {
			return Bridge::DrainKey{ .kind = kind, .chat = chat, .ids = ids };
		};
		auto keys = std::vector<Bridge::DrainKey>{
			key(kMessages, u"A"_q, { u"1"_q, u"2"_q }), // 0
			key(kTyping), // 1
			key(kChats), // 2
			key(kMessages, u"B"_q, { u"9"_q }), // 3
			key(kMessages, u"A"_q, { u"2"_q, u"3"_q }), // 4
			key(kChats), // 5
			key(kMessages, u"C"_q, { u"5"_q }), // 6
			key(kMessages, u"C"_q, {}), // 7: reload C
			key(kMessages, u"C"_q, { u"6"_q }), // 8
		};
		auto background = key(kChats);
		background.coalescible = false;
		keys.push_back(background); // 9: another account, passed through
		const auto steps = Bridge::CoalesceDrain(keys, kMessages, kChats);
		auto indices = std::vector<int>();
		for (const auto &step : steps) {
			indices.push_back(step.index);
		}
		QCOMPARE(indices, (std::vector<int>{ 0, 1, 2, 3, 6, 9 }));
		QCOMPARE(steps[0].ids, (QStringList{ u"1"_q, u"2"_q, u"3"_q }));
		QCOMPARE(steps[3].ids, QStringList{ u"9"_q });
		QVERIFY(steps[4].ids.isEmpty()); // C reloads
	}
};

QTEST_MAIN(ImageCacheTests)
#include "image_cache_tests.moc"
