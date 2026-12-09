// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/system_emoji.h"

#include "ui/emoji_config.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDataStream>
#include <QtCore/QDir>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QProcess>
#include <QtGui/QFont>
#include <QtGui/QFontMetricsF>
#include <QtGui/QImage>
#include <QtGui/QImageWriter>
#include <QtGui/QPainter>

#include <atomic>
#include <cstdio>
#include <map>
#include <thread>
#include <vector>

namespace Ui::Whatagram {
namespace {

// lib_ui's set format (ui/emoji_config.cpp): 72 px cells, 32 per row,
// 16 rows per sheet, config.json {"id", "version": 8}, sheets
// emoji_1.webp…, and a "current" file naming the selected set.
// lib_ui keys its scaled sprite cache by set ID.
constexpr auto kSetId = 2;
constexpr auto kSetVersion = 8;
constexpr auto kCell = 72;
constexpr auto kPerRow = 32;
constexpr auto kRowsPerSheet = 16;
// Bump to regenerate existing sets (e.g. after changing the rendering).
constexpr auto kGeneratorVersion = 2;
constexpr auto kCellPadding = 4;
constexpr auto kGenerateTimeoutMs = 120 * 1000;
// 100 = lossless in Qt's WebP plugin, several times slower to encode; the
// sheets are downscaled to 18-24 px before display, so lossy is invisible.
constexpr auto kWebpQuality = 90;
constexpr auto kArg = "--generate-emoji";

QString SetFolder(const QString &cache) {
	return cache + u"/set%1"_q.arg(kSetId);
}

QJsonObject ReadConfig(const QString &folder) {
	auto file = QFile(folder + u"/config.json"_q);
	if (!file.open(QIODevice::ReadOnly) || file.size() > 65536) {
		return {};
	}
	return QJsonDocument::fromJson(file.readAll()).object();
}

// Ready when our generator wrote it and every sheet it lists exists.
bool SetReady(const QString &folder) {
	const auto config = ReadConfig(folder);
	if (config[u"id"_q].toInt() != kSetId
		|| config[u"version"_q].toInt() != kSetVersion
		|| config[u"telezap_generator"_q].toInt() != kGeneratorVersion) {
		return false;
	}
	const auto sheets = config[u"sheets"_q].toInt();
	if (sheets <= 0) {
		return false;
	}
	for (auto i = 1; i <= sheets; ++i) {
		if (!QFile::exists(folder + u"/emoji_%1.webp"_q.arg(i))) {
			return false;
		}
	}
	return true;
}

void WriteCurrentSetId(const QString &cache, int id) {
	QDir().mkpath(cache);
	auto file = QFile(cache + u"/current"_q);
	if (!file.open(QIODevice::WriteOnly)) {
		return;
	}
	auto stream = QDataStream(&file);
	stream.setVersion(QDataStream::Qt_5_1);
	stream << qint32(id);
}

int Generate(const QString &folder) {
	QElapsedTimer timer;
	timer.start();
	Ui::Emoji::internal::Init();
	const auto count = Ui::Emoji::internal::FullCount();
	if (count <= 0) {
		return 2;
	}
	const auto perSheet = kPerRow * kRowsPerSheet;
	const auto sheets = (count + perSheet - 1) / perSheet;

	// Group by the sheet lib_ui will look in, at the cell it will read.
	auto bySheet = std::map<int, std::vector<EmojiPtr>>();
	for (auto i = 0; i != count; ++i) {
		const auto emoji = Ui::Emoji::internal::ByIndex(i);
		bySheet[emoji->sprite()].push_back(emoji);
	}

	QDir(folder).removeRecursively();
	if (!QDir().mkpath(folder)) {
		return 3;
	}
	auto font = QFont(u"Segoe UI Emoji"_q);
	font.setPixelSize(kCell * 3 / 4);
	font.setStyleStrategy(QFont::PreferAntialias);
	// The app's first start waits for this, and rasterizing color glyphs is
	// the cost (about 4 ms each), so spread it over all cores: workers take
	// sprite rows (32 emoji) from a shared counter, each into its own strip.
	const auto rowsIn = [&](int sheet) {
		const auto left = count - sheet * perSheet;
		return (sheet + 1 < sheets)
			? kRowsPerSheet
			: (left + kPerRow - 1) / kPerRow;
	};
	struct Strip {
		int sheet = 0;
		int row = 0;
		QImage image;
	};
	auto strips = std::vector<Strip>();
	auto byCell = std::map<std::pair<int, int>, std::vector<EmojiPtr>>();
	for (auto sheet = 0; sheet != sheets; ++sheet) {
		for (auto row = 0; row != rowsIn(sheet); ++row) {
			strips.push_back({ sheet, row });
			byCell[{ sheet, row }];
		}
	}
	for (const auto &[sheet, list] : bySheet) {
		for (const auto emoji : list) {
			byCell[{ sheet, emoji->row() }].push_back(emoji);
		}
	}
	const auto runParallel = [](int tasks, auto &&task) {
		const auto workers = std::clamp(
			int(std::thread::hardware_concurrency()),
			1,
			std::max(tasks, 1));
		auto next = std::atomic<int>(0);
		auto threads = std::vector<std::thread>();
		for (auto w = 0; w != workers; ++w) {
			threads.emplace_back([&] {
				for (auto i = next++; i < tasks; i = next++) {
					task(i);
				}
			});
		}
		for (auto &thread : threads) {
			thread.join();
		}
	};
	runParallel(int(strips.size()), [&](int i) {
		auto &strip = strips[i];
		strip.image = QImage(
			kPerRow * kCell,
			kCell,
			QImage::Format_ARGB32_Premultiplied);
		strip.image.fill(Qt::transparent);
		auto p = QPainter(&strip.image);
		p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
		p.setFont(font);
		p.setPen(Qt::black); // Only for glyphs the font has no color for.
		const auto metrics = QFontMetricsF(font);
		const auto available = kCell - 2 * kCellPadding;
		for (const auto emoji : byCell.at({ strip.sheet, strip.row })) {
			const auto text = emoji->text();
			const auto bounds = metrics.boundingRect(text);
			const auto width = std::max(bounds.width(), metrics.horizontalAdvance(text));
			const auto scale = std::min({ 1., available / std::max(width, 1.), available / std::max(bounds.height(), 1.) });
			const auto cell = QRectF(emoji->column() * kCell, 0, kCell, kCell);
			p.save();
			p.setClipRect(cell.adjusted(1, 1, -1, -1));
			p.translate(cell.center());
			p.scale(scale, scale);
			p.drawText(-bounds.center(), text);
			p.restore();
		}
	});
	const auto rendered = timer.elapsed();

	auto failed = std::atomic<bool>(false);
	runParallel(sheets, [&](int sheet) {
		auto image = QImage(
			kPerRow * kCell,
			rowsIn(sheet) * kCell,
			QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		{
			auto p = QPainter(&image);
			p.setCompositionMode(QPainter::CompositionMode_Source);
			for (const auto &strip : strips) {
				if (strip.sheet == sheet) {
					p.drawImage(0, strip.row * kCell, strip.image);
				}
			}
		}
		auto writer = QImageWriter(
			folder + u"/emoji_%1.webp"_q.arg(sheet + 1),
			"webp");
		writer.setQuality(kWebpQuality);
		if (!writer.write(image)) {
			std::fprintf(
				stderr,
				"[emoji] could not write sheet %d: %s\n",
				sheet + 1,
				writer.errorString().toUtf8().constData());
			failed = true;
		}
	});
	if (failed) {
		return 4;
	}
	std::fprintf(stderr, "[emoji] rendered in %lld ms\n", qint64(rendered));
	auto config = QFile(folder + u"/config.json"_q);
	if (!config.open(QIODevice::WriteOnly)) {
		return 5;
	}
	config.write(QJsonDocument(QJsonObject{
		{ u"id"_q, kSetId },
		{ u"version"_q, kSetVersion },
		{ u"telezap_generator"_q, kGeneratorVersion },
		{ u"sheets"_q, sheets },
		{ u"emoji"_q, count },
	}).toJson());
	std::fprintf(
		stderr,
		"[emoji] %d emoji in %d sheets in %.0f ms\n",
		count,
		sheets,
		timer.nsecsElapsed() / 1e6);
	return 0;
}

} // namespace

int MaybeRunEmojiGenerator(const QStringList &args) {
	const auto i = args.indexOf(QString::fromLatin1(kArg));
	if (i < 0) {
		return -1;
	}
	return (i + 1 < args.size()) ? Generate(args[i + 1]) : 1;
}

void InitEmoji(const QString &cache) {
	const auto folder = SetFolder(cache);
	if (!SetReady(folder)) {
		auto process = QProcess();
		process.setProcessChannelMode(QProcess::ForwardedChannels);
		process.start(
			QCoreApplication::applicationFilePath(),
			{ QString::fromLatin1(kArg), folder });
		const auto ok = process.waitForFinished(kGenerateTimeoutMs)
			&& process.exitStatus() == QProcess::NormalExit
			&& process.exitCode() == 0;
		if (!ok) {
			process.kill();
			std::fprintf(stderr, "[emoji] generating the system set failed\n");
		}
	}
	if (SetReady(folder)) {
		WriteCurrentSetId(cache, kSetId);
	} else {
		// No set: lib_ui parses emoji but draws nothing for them.
		QFile::remove(cache + u"/current"_q);
	}
	Ui::Emoji::Init();

	// A lib_ui update can change the emoji list; the sheets would no longer
	// match. Regenerate on the next start.
	if (ReadConfig(folder)[u"emoji"_q].toInt() != Ui::Emoji::internal::FullCount()) {
		QDir(folder).removeRecursively();
	}
}

} // namespace Ui::Whatagram
