// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/system_emoji.h"

#include "ui/emoji_config.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QCache>
#include <QtCore/QDir>
#include <QtGui/QFont>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QPaintDevice>
#include <QtGui/QPixmap>

#include <algorithm>
#include <cmath>
#include <vector>

namespace Ui::Emoji {
using CustomDrawHook = bool(*)(QPainter &, const One *, int, int, int);
void SetCustomDraw(CustomDrawHook hook);
} // namespace Ui::Emoji

namespace Ui::Whatagram {
namespace {

// Glyphs are rasterized at most at this size before being measured and
// scaled.
constexpr auto kRasterSize = 128;
// Telegram's artwork fills its box nearly edge to edge: the margin left on
// each side, as a part of the box (half a pixel for an emoji in text).
constexpr auto kPadding = 1. / 36;

// Windows has no flags, its font has the country's two letters in the color
// of the text ("BR"), and for England, Scotland and Wales the same black flag:
// empty for anything else.
[[nodiscard]] QString FlagLetters(const QString &text) {
	auto result = QString();
	const auto codes = text.toUcs4();
	if (codes.size() == 2) {
		for (const auto code : codes) {
			if (code >= 0x1F1E6 && code <= 0x1F1FF) {
				result.append(QChar(u'A' + int(code - 0x1F1E6)));
			}
		}
		return (result.size() == 2) ? result : QString();
	} else if (codes.size() > 4 && codes.front() == 0x1F3F4 && codes.back() == 0xE007F) {
		// A black flag, "gbeng" in invisible letters and their end.
		for (auto i = 3; i != codes.size() - 1; ++i) {
			if (codes[i] < 0xE0061 || codes[i] > 0xE007A) {
				return QString();
			}
			result.append(QChar(u'A' + int(codes[i] - 0xE0061)));
		}
	}
	return result;
}

// White on a small plate: black letters were lost on a dark chat.
[[nodiscard]] QImage FlagPlate(const QString &letters, int px) {
	auto result = QImage(px, px, QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	auto q = QPainter(&result);
	q.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
	const auto height = std::max(std::lround(px * 0.76), 1L);
	const auto plate = QRectF(0, (px - height) / 2, px, height);
	q.setPen(Qt::NoPen);
	q.setBrush(QColor(0x5B, 0x6F, 0x86));
	q.drawRoundedRect(plate, px * 0.14, px * 0.14);
	auto font = QFont(u"Segoe UI"_q);
	font.setWeight(QFont::Bold);
	font.setPixelSize(std::max(int(std::lround(px * 0.58)), 1));
	auto path = QPainterPath();
	path.addText(QPointF(), font, letters);
	// By its own outline: centered, and as wide as the plate allows.
	const auto ink = path.boundingRect();
	if (!ink.isEmpty()) {
		const auto scale = std::min({ 1., px * 0.8 / ink.width(), height * 0.62 / ink.height() });
		q.translate(plate.center());
		q.scale(scale, scale);
		q.translate(-ink.center());
		q.fillPath(path, Qt::white);
	}
	return result;
}

// One glyph at a time, at any pixel size.
//
// Why not the font metrics: QFontMetricsF::boundingRect is the line box
// (ascent + descent, about 1.33 em for Segoe UI Emoji), not the drawn glyph,
// so fitting and centering by it leaves every emoji at roughly 60% of its
// box and off its vertical center. One scale for all of them comes from a
// reference face's ink, so emoji keep their relative sizes. Each glyph is
// centered by its own ink and shrunk only when it would overflow the box
// (wide flags, ZWJ families).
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
		if (const auto letters = FlagLetters(text); !letters.isEmpty()) {
			return FlagPlate(letters, px);
		}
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
		const auto available = px * (1. - 2. * kPadding);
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

// Paints `emoji` in the `size` x `size` box at (x, y), in logical pixels, at
// the device's own resolution.
void Paint(QPainter &p, const Ui::Emoji::One *emoji, double size, int x, int y) {
	static const auto renderer = SharpRenderer();
	// About 2.5k pixmaps of 32 px; plenty for the panel and the chat.
	static auto cache = QCache<quint64, QPixmap>(12 * 1024 * 1024);
	// Emoji newer than this PC's font.
	static auto missing = QCache<quint64, bool>(4096);
	const auto dpr = std::max(p.device()->devicePixelRatioF(), 1.);
	const auto px = std::max(int(std::lround(size * dpr)), 1);
	const auto key = (quint64(px) << 32) | quint64(emoji->index());
	const auto target = QRectF(x, y, size, size);
	if (const auto cached = cache.object(key)) {
		p.drawPixmap(target, *cached, QRectF(cached->rect()));
		return;
	} else if (missing.contains(key)) {
		return;
	}
	auto image = renderer.render(emoji->text(), px);
	if (image.isNull()) {
		missing.insert(key, new bool(true));
		return;
	}
	const auto pixmap = new QPixmap(QPixmap::fromImage(std::move(image)));
	p.drawPixmap(target, *pixmap, QRectF(pixmap->rect()));
	cache.insert(key, pixmap, 4 * px * px);
}

// lib_ui's own drawing (text, input fields). Always handled here: lib_ui has
// no sheets to fall back to.
bool DrawHook(QPainter &p, const Ui::Emoji::One *emoji, int size, int x, int y) {
	if (emoji && size > 0 && p.device()) {
		const auto styleDpr = std::max(double(style::DevicePixelRatio()), 1.);
		Paint(p, emoji, size / styleDpr, x, y);
	}
	return true;
}

} // namespace

void InitEmoji(const QString &cache) {
	// Earlier versions kept sheets of every emoji there.
	if (auto folder = QDir(cache); folder.exists()) {
		folder.removeRecursively();
	}
	Ui::Emoji::Init();
	Ui::Emoji::SetCustomDraw(&DrawHook);
}

void DrawEmoji(
		QPainter &p,
		const Ui::Emoji::One *emoji,
		int size,
		int x,
		int y) {
	if (emoji && size > 0 && p.device()) {
		Paint(p, emoji, size, x, y);
	}
}

void PaintTextLine(
		QPainter &p,
		int left,
		int baseline,
		const style::font &font,
		const QString &text,
		QList<QTextLayout::FormatRange> formats) {
	struct Flag {
		const Ui::Emoji::One *emoji = nullptr;
		int from = 0;
		int length = 0;
	};
	auto flags = std::vector<Flag>();
	for (auto i = 0; i + 1 < text.size(); ++i) {
		const auto low = text[i + 1].unicode();
		if (text[i].unicode() != 0xD83C
			|| ((low < 0xDDE6 || low > 0xDDFF) && low != 0xDFF4)) {
			continue;
		}
		auto length = 0;
		const auto emoji = Ui::Emoji::Find(QStringView(text).mid(i), &length);
		if (emoji && length > 0 && !FlagLetters(emoji->text()).isEmpty()) {
			flags.push_back({ emoji, i, length });
			// Its place stays, its letters don't show.
			auto format = QTextCharFormat();
			format.setForeground(Qt::transparent);
			formats.push_back({ i, length, format });
			i += length - 1;
		}
	}
	p.setFont(font);
	if (formats.isEmpty()) {
		p.drawText(left, baseline, text);
		return;
	}
	auto layout = QTextLayout(text, font->f);
	auto option = QTextOption();
	option.setWrapMode(QTextOption::NoWrap);
	layout.setTextOption(option);
	layout.setFormats(formats);
	layout.beginLayout();
	auto line = layout.createLine();
	if (line.isValid()) {
		line.setLineWidth(1 << 16);
		line.setPosition(QPointF(0, 0));
	}
	layout.endLayout();
	if (!line.isValid()) {
		return;
	}
	// A right-to-left line starts at the end of its width.
	const auto x = left - line.naturalTextRect().x();
	layout.draw(&p, QPointF(x, baseline - line.ascent()));
	for (const auto &flag : flags) {
		const auto end = flag.from + flag.length;
		const auto from = line.cursorToX(flag.from);
		const auto till = line.cursorToX(end);
		// Two letters take less room than an emoji: wider between spaces.
		const auto alone = (!flag.from || text[flag.from - 1].isSpace())
			&& (end >= text.size() || text[end].isSpace());
		const auto size = std::min(
			std::abs(till - from) + (alone ? font->spacew / 2. : 0.),
			double(font->height));
		// Over the capital letters' middle.
		Paint(
			p,
			flag.emoji,
			size,
			int(std::lround(x + (from + till - size) / 2.)),
			int(std::lround(baseline - (font->ascent * 0.72 + size) / 2.)));
	}
}

} // namespace Ui::Whatagram
