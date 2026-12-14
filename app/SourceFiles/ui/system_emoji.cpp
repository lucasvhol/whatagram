// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/system_emoji.h"

#include "ui/emoji_config.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QCache>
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
#include <QtGui/QPaintDevice>
#include <QtGui/QPixmap>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <thread>
#include <vector>

namespace Ui::Emoji {
using CustomDrawHook = bool(*)(QPainter &, const One *, int, int, int);
void SetCustomDraw(CustomDrawHook hook);
} // namespace Ui::Emoji

namespace Ui::Whatagram {
namespace {

bool DrawSharpHook(QPainter &p, const Ui::Emoji::One *emoji, int size, int x, int y);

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
// 4: lossless WebP sheets + crisp SharpRenderer hook.
constexpr auto kGeneratorVersion = 4;
// Telegram's sets fill their 72 px cells nearly edge to edge; lib_ui then
// draws the cell into an emojiSize (18 px) box, so this margin is what is
// left around the artwork in text (2 px at 72 = 0.5 px at 18).
constexpr auto kCellPadding = 2;
// Glyphs are rasterized at this size before being measured and scaled.
constexpr auto kRasterSize = 128;
constexpr auto kGenerateTimeoutMs = 120 * 1000;
constexpr auto kWebpQuality = 100;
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
	// Why not the font metrics: QFontMetricsF::boundingRect is the line box
	// (ascent + descent, about 1.33 em for Segoe UI Emoji), not the drawn
	// glyph, so fitting and centering by it left every emoji at roughly 60%
	// of the cell and off its vertical center. That shows up wherever the
	// sheets are used: in the composer, in messages and in reactions.
	// Instead each glyph is drawn once at kRasterSize. One scale for the
	// whole set comes from a reference face's ink, so emoji keep their
	// relative sizes. Each glyph is centered by its own ink and shrunk only
	// when it would overflow the cell (wide flags, ZWJ families).
	auto font = QFont(u"Segoe UI Emoji"_q);
	font.setPixelSize(kRasterSize);
	font.setStyleStrategy(QFont::PreferAntialias);
	const auto inkOf = [](const QImage &image) {
		auto left = image.width(), top = image.height(), right = -1, bottom = -1;
		for (auto y = 0; y != image.height(); ++y) {
			const auto line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
			for (auto x = 0; x != image.width(); ++x) {
				if (qAlpha(line[x]) > 8) {
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = std::max(bottom, y);
				}
			}
		}
		return (right < left) ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
	};
	// A canvas with room for any glyph: twice the size, baseline centered.
	const auto canvasSize = 2 * kRasterSize;
	const auto rasterize = [&](const QString &text) {
		auto image = QImage(canvasSize, canvasSize, QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		auto q = QPainter(&image);
		q.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
		q.setFont(font);
		q.setPen(Qt::black); // Only for glyphs the font has no color for.
		q.drawText(QPointF(canvasSize / 4., canvasSize * 0.7), text);
		q.end();
		return image;
	};
	const auto available = double(kCell - 2 * kCellPadding);
	const auto reference = inkOf(rasterize(QString::fromUtf8("ð"))); // 😀
	const auto baseScale = reference.isEmpty()
		? (available / kRasterSize)
		: (available / std::max(reference.width(), reference.height()));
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
		p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
		for (const auto emoji : byCell.at({ strip.sheet, strip.row })) {
			const auto glyph = rasterize(emoji->text());
			const auto ink = inkOf(glyph);
			if (ink.isEmpty()) {
				continue;
			}
			const auto scale = std::min({
				baseScale,
				available / ink.width(),
				available / ink.height(),
			});
			const auto size = QSizeF(ink.size()) * scale;
			const auto cell = QRectF(emoji->column() * kCell, 0, kCell, kCell);
			// Area-averaged down to the cell, not bilinear sampling.
			const auto scaled = glyph.copy(ink).scaled(
				std::max(int(std::lround(size.width())), 1),
				std::max(int(std::lround(size.height())), 1),
				Qt::IgnoreAspectRatio,
				Qt::SmoothTransformation);
			p.drawImage(
				QPointF(
					cell.x() + std::round((kCell - scaled.width()) / 2.),
					cell.y() + std::round((kCell - scaled.height()) / 2.)),
				scaled);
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

// The generator's rendering, one glyph at a time, at any pixel size.
struct SharpRenderer {
	SharpRenderer() {
		font.setStyleStrategy(QFont::PreferAntialias);
		const auto reference = InkOf(Rasterize(QString::fromUtf8("\xF0\x9F\x98\x80"), kRasterSize));
		referenceRatio = reference.isEmpty()
			? 1.
			: (std::max(reference.width(), reference.height()) / double(kRasterSize));
	}
	static QRect InkOf(const QImage &image) {
		auto left = image.width(), top = image.height(), right = -1, bottom = -1;
		for (auto y = 0; y != image.height(); ++y) {
			const auto line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
			for (auto x = 0; x != image.width(); ++x) {
				if (qAlpha(line[x]) > 8) {
					left = std::min(left, x);
					right = std::max(right, x);
					top = std::min(top, y);
					bottom = std::max(bottom, y);
				}
			}
		}
		return (right < left) ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
	}
	QImage Rasterize(const QString &text, int raster) const {
		const auto canvas = 2 * raster;
		auto image = QImage(canvas, canvas, QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		auto q = QPainter(&image);
		q.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
		auto sized = font;
		sized.setPixelSize(raster);
		q.setFont(sized);
		q.setPen(Qt::black);
		q.drawText(QPointF(canvas / 4., canvas * 0.7), text);
		q.end();
		return image;
	}
	QImage render(const QString &text, int px) const {
		auto result = QImage(px, px, QImage::Format_ARGB32_Premultiplied);
		result.fill(Qt::transparent);
		// Twice the target is enough to area-average cleanly and keeps the
		// color glyph rasterization (the cost) small on first paint.
		const auto raster = std::clamp(px * 2, 32, kRasterSize);
		const auto glyph = Rasterize(text, raster);
		const auto ink = InkOf(glyph);
		if (ink.isEmpty()) {
			return QImage();
		}
		// Same margin as the sheets' cells, so sizes match lib_ui's text.
		const auto available = px * (kCell - 2. * kCellPadding) / kCell;
		const auto scale = std::min({
			available / (referenceRatio * raster),
			available / ink.width(),
			available / ink.height(),
		});
		const auto scaled = glyph.copy(ink).scaled(
			std::max(int(std::lround(ink.width() * scale)), 1),
			std::max(int(std::lround(ink.height() * scale)), 1),
			Qt::IgnoreAspectRatio,
			Qt::SmoothTransformation);
		auto q = QPainter(&result);
		q.drawImage(
			QPoint((px - scaled.width()) / 2, (px - scaled.height()) / 2),
			scaled);
		return result;
	}
	QFont font = QFont(u"Segoe UI Emoji"_q);
	double referenceRatio = 1.;
};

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
	Ui::Emoji::SetCustomDraw(&DrawSharpHook);

	// A lib_ui update can change the emoji list; the sheets would no longer
	// match. Regenerate on the next start.
	if (ReadConfig(folder)[u"emoji"_q].toInt() != Ui::Emoji::internal::FullCount()) {
		QDir(folder).removeRecursively();
	}
}

namespace {

bool DrawSharpHook(QPainter &p, const Ui::Emoji::One *emoji, int size, int x, int y) {
	if (!emoji || size <= 0 || !p.device()) {
		return false;
	}
	static const auto renderer = SharpRenderer();
	static auto cache = QCache<quint64, QPixmap>(12 * 1024 * 1024);
	static auto failed = QCache<quint64, bool>(4096);
	const auto styleDpr = std::max(double(style::DevicePixelRatio()), 1.);
	const auto deviceDpr = std::max(p.device()->devicePixelRatioF(), 1.);
	const auto logicalSize = size / styleDpr;
	const auto px = std::max(int(std::lround(logicalSize * deviceDpr)), 1);
	const auto key = (quint64(px) << 32) | quint64(emoji->index());
	const auto target = QRectF(x, y, logicalSize, logicalSize);
	if (const auto cached = cache.object(key)) {
		p.drawPixmap(target, *cached, QRectF(cached->rect()));
		return true;
	}
	if (!failed.contains(key)) {
		auto image = renderer.render(emoji->text(), px);
		if (!image.isNull()) {
			const auto pixmap = new QPixmap(QPixmap::fromImage(std::move(image)));
			p.drawPixmap(target, *pixmap, QRectF(pixmap->rect()));
			cache.insert(key, pixmap, 4 * px * px);
			return true;
		}
		failed.insert(key, new bool(true));
	}
	return false;
}

} // namespace

void DrawEmoji(
		QPainter &p,
		const Ui::Emoji::One *emoji,
		int size,
		int x,
		int y) {
	if (!emoji || size <= 0) {
		return;
	}
	static const auto renderer = SharpRenderer();
	// About 2.5k pixmaps of 32 px; plenty for the panel and the chat.
	static auto cache = QCache<quint64, QPixmap>(12 * 1024 * 1024);
	static auto failed = QCache<quint64, bool>(4096);
	const auto dpr = p.device()->devicePixelRatioF();
	const auto px = std::max(int(std::lround(size * dpr)), 1);
	const auto key = (quint64(px) << 32) | quint64(emoji->index());
	const auto target = QRectF(x, y, size, size);
	if (const auto cached = cache.object(key)) {
		p.drawPixmap(target, *cached, QRectF(cached->rect()));
		return;
	}
	if (!failed.contains(key)) {
		auto image = renderer.render(emoji->text(), px);
		if (!image.isNull()) {
			const auto pixmap = new QPixmap(QPixmap::fromImage(std::move(image)));
			p.drawPixmap(target, *pixmap, QRectF(pixmap->rect()));
			cache.insert(key, pixmap, 4 * px * px);
			return;
		}
		failed.insert(key, new bool(true));
	}
	Ui::Emoji::Draw(p, emoji, int(std::lround(size * style::DevicePixelRatio())), x, y);
}

} // namespace Ui::Whatagram
