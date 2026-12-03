// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/background.h"

#include "core/application.h"
#include "window/theme.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSettings>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <algorithm>
#include <cmath>

namespace Window::Background {
namespace {

constexpr auto kDefaultIntensity = 35;
constexpr auto kDefaultScale = 100;
constexpr auto kBaseTileSize = 240.;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QString ImagePath() {
	return Core::DataDir() + u"/background.img"_q;
}

[[nodiscard]] bool IsForestTheme(Theme::Kind kind) {
	return kind == Theme::Kind::WhatsAppLight
		|| kind == Theme::Kind::WhatsAppDark
		|| kind == Theme::Kind::Green;
}

[[nodiscard]] PatternMode ResolvePattern(PatternMode mode) {
	if (mode != PatternMode::FollowTheme) {
		return mode;
	}
	return IsForestTheme(Theme::Current())
		? PatternMode::ForestDoodles
		: PatternMode::OceanDoodles;
}

[[nodiscard]] QColor PatternTint(PatternMode effective, int intensity) {
	const auto night = Theme::NightMode();
	const auto clamped = std::clamp(intensity, 10, 100);
	// Subtle opacity: 10..34 alpha so message bubbles and timestamps stay crisp.
	const auto alpha = int(std::lround(6 + (clamped / 100.) * (night ? 26. : 30.)));
	if (effective == PatternMode::ForestDoodles) {
		return night
			? QColor(0xc8, 0xe6, 0xd4, alpha)
			: QColor(0x1f, 0x4b, 0x38, alpha);
	}
	return night
		? QColor(0xc4, 0xdf, 0xf6, alpha)
		: QColor(0x1d, 0x42, 0x61, alpha);
}

void DrawDoodleMotif(QPainter &p, PatternMode pattern, int kind, QPointF center, qreal size) {
	p.save();
	p.translate(center);
	const auto r = size * 0.5;
	if (pattern == PatternMode::ForestDoodles) {
		switch (kind % 8) {
		case 0: { // Chat bubble
			p.drawRoundedRect(QRectF(-r, -r * 0.72, size, r * 1.28), r * 0.35, r * 0.35);
			p.drawLine(QPointF(-r * 0.4, r * 0.56), QPointF(-r * 0.65, r * 0.92));
		} break;
		case 1: { // Star
			QPainterPath star;
			for (int i = 0; i < 10; ++i) {
				const auto rad = (i % 2 == 0) ? r : r * 0.44;
				const auto ang = -M_PI / 2. + i * M_PI / 5.;
				const auto pt = QPointF(std::cos(ang) * rad, std::sin(ang) * rad);
				if (i == 0) star.moveTo(pt); else star.lineTo(pt);
			}
			star.closeSubpath();
			p.drawPath(star);
		} break;
		case 2: { // Heart
			QPainterPath heart;
			heart.moveTo(0, r * 0.75);
			heart.cubicTo(-r * 1.1, r * 0.1, -r * 0.9, -r * 0.85, 0, -r * 0.25);
			heart.cubicTo(r * 0.9, -r * 0.85, r * 1.1, r * 0.1, 0, r * 0.75);
			p.drawPath(heart);
		} break;
		case 3: { // Leaf
			QPainterPath leaf;
			leaf.moveTo(-r * 0.7, r * 0.6);
			leaf.quadTo(-r * 0.6, -r * 0.7, r * 0.75, -r * 0.7);
			leaf.quadTo(r * 0.65, r * 0.65, -r * 0.7, r * 0.6);
			p.drawPath(leaf);
			p.drawLine(QPointF(-r * 0.7, r * 0.6), QPointF(r * 0.45, -r * 0.4));
		} break;
		case 4: { // Coffee cup
			p.drawRoundedRect(QRectF(-r * 0.65, -r * 0.35, r * 1.1, r * 1.0), r * 0.2, r * 0.2);
			p.drawArc(QRectF(r * 0.25, -r * 0.15, r * 0.55, r * 0.55), -90 * 16, 180 * 16);
		} break;
		case 5: { // Musical note
			p.drawEllipse(QPointF(-r * 0.35, r * 0.45), r * 0.26, r * 0.2);
			p.drawLine(QPointF(-r * 0.1, r * 0.45), QPointF(-r * 0.1, -r * 0.65));
			p.drawLine(QPointF(-r * 0.1, -r * 0.65), QPointF(r * 0.45, -r * 0.45));
		} break;
		case 6: { // Camera
			p.drawRoundedRect(QRectF(-r * 0.85, -r * 0.5, r * 1.7, r * 1.15), r * 0.2, r * 0.2);
			p.drawEllipse(QPointF(0, r * 0.08), r * 0.34, r * 0.34);
		} break;
		default: { // Smile circle
			p.drawEllipse(QPointF(0, 0), r * 0.78, r * 0.78);
			p.drawArc(QRectF(-r * 0.42, -r * 0.2, r * 0.84, r * 0.62), 200 * 16, 140 * 16);
		} break;
		}
	} else {
		switch (kind % 8) {
		case 0: { // Paper plane (Telegram)
			QPainterPath plane;
			plane.moveTo(-r * 0.85, 0);
			plane.lineTo(r * 0.85, -r * 0.65);
			plane.lineTo(r * 0.3, r * 0.78);
			plane.lineTo(-r * 0.12, r * 0.22);
			plane.closeSubpath();
			p.drawPath(plane);
			p.drawLine(QPointF(-r * 0.12, r * 0.22), QPointF(r * 0.85, -r * 0.65));
		} break;
		case 1: { // Ocean wave
			QPainterPath wave;
			wave.moveTo(-r * 0.9, 0);
			wave.quadTo(-r * 0.45, -r * 0.55, 0, 0);
			wave.quadTo(r * 0.45, r * 0.55, r * 0.9, 0);
			p.drawPath(wave);
		} break;
		case 2: { // Diamond
			QPainterPath dia;
			dia.moveTo(0, -r * 0.85);
			dia.lineTo(r * 0.75, 0);
			dia.lineTo(0, r * 0.85);
			dia.lineTo(-r * 0.75, 0);
			dia.closeSubpath();
			p.drawPath(dia);
		} break;
		case 3: { // Water droplet
			QPainterPath drop;
			drop.moveTo(0, -r * 0.85);
			drop.quadTo(r * 0.85, r * 0.15, 0, r * 0.85);
			drop.quadTo(-r * 0.85, r * 0.15, 0, -r * 0.85);
			p.drawPath(drop);
		} break;
		case 4: { // Sparkle
			p.drawLine(QPointF(0, -r * 0.85), QPointF(0, r * 0.85));
			p.drawLine(QPointF(-r * 0.85, 0), QPointF(r * 0.85, 0));
			p.drawLine(QPointF(-r * 0.45, -r * 0.45), QPointF(r * 0.45, r * 0.45));
		} break;
		case 5: { // Sailboat
			QPainterPath sail;
			sail.moveTo(0, -r * 0.8);
			sail.lineTo(r * 0.65, r * 0.25);
			sail.lineTo(-r * 0.55, r * 0.25);
			sail.closeSubpath();
			p.drawPath(sail);
			p.drawLine(QPointF(-r * 0.75, r * 0.5), QPointF(r * 0.75, r * 0.5));
		} break;
		case 6: { // Concentric ripple
			p.drawEllipse(QPointF(0, 0), r * 0.8, r * 0.8);
			p.drawEllipse(QPointF(0, 0), r * 0.36, r * 0.36);
		} break;
		default: { // Crescent moon
			QPainterPath moon;
			moon.addEllipse(QPointF(0, 0), r * 0.72, r * 0.72);
			QPainterPath cut;
			cut.addEllipse(QPointF(r * 0.35, -r * 0.2), r * 0.6, r * 0.6);
			p.drawPath(moon.subtracted(cut));
		} break;
		}
	}
	p.restore();
}

void DrawBackdrop(QPainter &p, QRect rect, Mode mode, bool fullGlow) {
	if (mode == Mode::Plain) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(rect, *plain);
		} else {
			p.fillRect(rect, st::historyBg);
		}
		return;
	}
	const auto night = Theme::NightMode();
	auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
	if (const auto plain = Theme::ChatBackground()) {
		gradient.setColorAt(0., *plain);
		gradient.setColorAt(1., *plain);
	} else if (night && Theme::Current() == Theme::Kind::Green) {
		gradient.setColorAt(0., QColor(0x0b, 0x18, 0x16));
		gradient.setColorAt(0.5, QColor(0x11, 0x26, 0x22));
		gradient.setColorAt(1., QColor(0x0a, 0x16, 0x14));
	} else if (night) {
		gradient.setColorAt(0., QColor(0x0e, 0x19, 0x24));
		gradient.setColorAt(0.5, QColor(0x15, 0x27, 0x37));
		gradient.setColorAt(1., QColor(0x0d, 0x18, 0x22));
	} else {
		gradient.setColorAt(0., QColor(0xd6, 0xe7, 0xce));
		gradient.setColorAt(0.5, QColor(0xc2, 0xdc, 0xce));
		gradient.setColorAt(1., QColor(0xd0, 0xe0, 0xe9));
	}
	p.fillRect(rect, gradient);
	if (fullGlow && !Theme::ChatBackground()) {
		auto glow = QRadialGradient(
			QPointF(rect.width() * 0.5, rect.height() * 0.42),
			std::max(rect.width(), rect.height()) * 0.65);
		glow.setColorAt(0., night ? QColor(255, 255, 255, 10) : QColor(255, 255, 255, 24));
		glow.setColorAt(1., QColor(0, 0, 0, night ? 28 : 0));
		p.fillRect(rect, glow);
	}
}

struct CacheEntry {
	QPixmap scaled;
	QSize scaledFor;
	qreal scaledRatio = 0.;
	int scaledTheme = -1;
	Mode scaledMode = Mode::Plain;
	PatternMode scaledPattern = PatternMode::None;
	int scaledIntensity = 0;
	int scaledScale = 0;
};

struct TileCache {
	QPixmap pixmap;
	qreal ratio = 0.;
	int theme = -1;
	PatternMode pattern = PatternMode::None;
	int intensity = 0;
	int scale = 0;
};

struct State {
	State() {
		style::PaletteChanged() | rpl::on_next([this] {
			rendered.clear();
			tile.pixmap = QPixmap();
		}, lifetime);
	}
	std::optional<Mode> cached;
	std::optional<PatternMode> cachedPattern;
	std::optional<int> cachedIntensity;
	std::optional<int> cachedScale;
	QImage source; // the chosen image, loaded once
	std::vector<CacheEntry> rendered;
	TileCache tile;
	rpl::lifetime lifetime;
};

State &S() {
	static auto state = State();
	return state;
}

void Invalidate() {
	S().rendered.clear();
	S().tile.pixmap = QPixmap();
}

QPixmap PatternTile(PatternMode effective, int intensity, int scale, qreal ratio) {
	const auto theme = int(Theme::Current());
	auto &tc = S().tile;
	if (!tc.pixmap.isNull()
		&& tc.ratio == ratio
		&& tc.theme == theme
		&& tc.pattern == effective
		&& tc.intensity == intensity
		&& tc.scale == scale) {
		return tc.pixmap;
	}
	const auto side = std::max(96, int(std::lround(kBaseTileSize * (scale / 100.))));
	auto img = QImage(QSize(side, side) * ratio, QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(ratio);
	img.fill(Qt::transparent);
	auto p = QPainter(&img);
	p.setRenderHint(QPainter::Antialiasing, true);
	auto pen = QPen(PatternTint(effective, intensity), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	constexpr auto kCols = 4;
	constexpr auto kRows = 4;
	const auto cellW = qreal(side) / kCols;
	const auto cellH = qreal(side) / kRows;
	const auto motifSize = std::min(cellW, cellH) * 0.42;
	for (int row = 0; row < kRows; ++row) {
		for (int col = 0; col < kCols; ++col) {
			const auto stagger = (row % 2) ? (cellW * 0.5) : 0.;
			const auto cx = std::fmod(col * cellW + cellW * 0.5 + stagger, qreal(side));
			const auto cy = row * cellH + cellH * 0.5;
			p.save();
			p.translate(cx, cy);
			p.rotate(((row * 7 + col * 11) % 5 - 2) * 10.);
			DrawDoodleMotif(p, effective, row * kCols + col, QPointF(0, 0), motifSize);
			p.restore();
		}
	}
	p.end();
	tc.pixmap = QPixmap::fromImage(std::move(img));
	tc.ratio = ratio;
	tc.theme = theme;
	tc.pattern = effective;
	tc.intensity = intensity;
	tc.scale = scale;
	return tc.pixmap;
}

QPixmap Render(QSize size, qreal ratio) {
	auto image = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	auto p = QPainter(&image);
	const auto rect = QRect(QPoint(), size);
	const auto mode = CurrentMode();
	if (mode == Mode::Image && !S().source.isNull()) {
		const auto scaled = S().source.scaled(
			size * ratio,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
		p.drawImage(
			QRectF(rect),
			scaled,
			QRectF(
				(scaled.width() - size.width() * ratio) / 2,
				(scaled.height() - size.height() * ratio) / 2,
				size.width() * ratio,
				size.height() * ratio));
	} else {
		DrawBackdrop(p, rect, mode, true);
		const auto effective = EffectivePattern();
		if (effective != PatternMode::None) {
			const auto tile = PatternTile(effective, PatternIntensity(), PatternScale(), ratio);
			p.drawTiledPixmap(rect, tile);
		}
	}
	p.end();
	return QPixmap::fromImage(std::move(image));
}

} // namespace

Mode CurrentMode() {
	if (!S().cached) {
		const auto value = Settings().value(u"ui/background"_q, u"gradient"_q).toString();
		S().cached = (value == u"plain"_q)
			? Mode::Plain
			: (value == u"image"_q && QFile::exists(ImagePath()))
			? Mode::Image
			: Mode::Gradient;
		if (*S().cached == Mode::Image) {
			auto reader = QImageReader(ImagePath());
			reader.setAutoTransform(true);
			S().source = reader.read();
		}
	}
	return *S().cached;
}

void SetMode(Mode mode) {
	auto settings = Settings();
	settings.setValue(u"ui/background"_q, (mode == Mode::Plain)
		? u"plain"_q
		: (mode == Mode::Image)
		? u"image"_q
		: u"gradient"_q);
	S().cached = std::nullopt;
	S().source = QImage();
	Invalidate();
}

PatternMode CurrentPattern() {
	if (!S().cachedPattern) {
		const auto value = Settings().value(u"ui/background_pattern"_q, u"follow"_q).toString();
		S().cachedPattern = (value == u"none"_q)
			? PatternMode::None
			: (value == u"forest"_q)
			? PatternMode::ForestDoodles
			: (value == u"ocean"_q)
			? PatternMode::OceanDoodles
			: PatternMode::FollowTheme;
	}
	return *S().cachedPattern;
}

PatternMode EffectivePattern() {
	return ResolvePattern(CurrentPattern());
}

void SetPattern(PatternMode mode) {
	auto settings = Settings();
	settings.setValue(u"ui/background_pattern"_q, (mode == PatternMode::None)
		? u"none"_q
		: (mode == PatternMode::ForestDoodles)
		? u"forest"_q
		: (mode == PatternMode::OceanDoodles)
		? u"ocean"_q
		: u"follow"_q);
	S().cachedPattern = mode;
	Invalidate();
}

int PatternIntensity() {
	if (!S().cachedIntensity) {
		S().cachedIntensity = std::clamp(
			Settings().value(u"ui/background_pattern_intensity"_q, kDefaultIntensity).toInt(),
			10,
			100);
	}
	return *S().cachedIntensity;
}

void SetPatternIntensity(int intensity) {
	const auto clamped = std::clamp(intensity, 10, 100);
	Settings().setValue(u"ui/background_pattern_intensity"_q, clamped);
	S().cachedIntensity = clamped;
	Invalidate();
}

int PatternScale() {
	if (!S().cachedScale) {
		S().cachedScale = std::clamp(
			Settings().value(u"ui/background_pattern_scale"_q, kDefaultScale).toInt(),
			60,
			160);
	}
	return *S().cachedScale;
}

void SetPatternScale(int scale) {
	const auto clamped = std::clamp(scale, 60, 160);
	Settings().setValue(u"ui/background_pattern_scale"_q, clamped);
	S().cachedScale = clamped;
	Invalidate();
}

void ResetPatternDefaults() {
	auto settings = Settings();
	settings.setValue(u"ui/background_pattern"_q, u"follow"_q);
	settings.setValue(u"ui/background_pattern_intensity"_q, kDefaultIntensity);
	settings.setValue(u"ui/background_pattern_scale"_q, kDefaultScale);
	S().cachedPattern = PatternMode::FollowTheme;
	S().cachedIntensity = kDefaultIntensity;
	S().cachedScale = kDefaultScale;
	Invalidate();
}

bool SetImage(const QString &path) {
	auto reader = QImageReader(path);
	reader.setAutoTransform(true);
	auto image = reader.read();
	if (image.isNull()) {
		return false;
	}
	if (std::max(image.width(), image.height()) > 2560) {
		image = image.scaled(2560, 2560, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	}
	if (!image.save(ImagePath(), "PNG")) {
		return false;
	}
	SetMode(Mode::Image);
	return true;
}

bool HasImage() {
	return QFile::exists(ImagePath());
}

void PaintPreview(QPainter &p, QRect rect, Mode mode) {
	if (mode == Mode::Image) {
		static auto preview = QImage();
		static auto previewFor = QDateTime();
		const auto info = QFileInfo(ImagePath());
		if (!info.exists()) {
			p.fillRect(rect, st::windowBgOver);
			return;
		}
		if (preview.isNull() || previewFor != info.lastModified()) {
			auto reader = QImageReader(ImagePath());
			reader.setAutoTransform(true);
			preview = reader.read().scaled(rect.size() * 2, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
			previewFor = info.lastModified();
		}
		const auto scaled = preview.scaled(rect.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		p.drawImage(rect, scaled, QRect(
			(scaled.width() - rect.width()) / 2,
			(scaled.height() - rect.height()) / 2,
			rect.width(),
			rect.height()));
		return;
	}
	DrawBackdrop(p, rect, mode, false);
	const auto effective = EffectivePattern();
	if (effective != PatternMode::None) {
		const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
		const auto tile = PatternTile(effective, PatternIntensity(), PatternScale(), ratio);
		p.save();
		p.setClipRect(rect);
		p.drawTiledPixmap(rect, tile);
		p.restore();
	}
}

void PaintPatternPreview(
		QPainter &p,
		QRect rect,
		Mode bgMode,
		PatternMode pattern,
		int intensity,
		int scale) {
	const auto effectiveBg = (bgMode == Mode::Image) ? Mode::Gradient : bgMode;
	DrawBackdrop(p, rect, effectiveBg, false);
	const auto effective = ResolvePattern(pattern);
	if (effective == PatternMode::None) {
		return;
	}
	const auto effIntensity = (intensity >= 0) ? intensity : PatternIntensity();
	const auto effScale = (scale >= 0) ? scale : PatternScale();
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	const auto tile = PatternTile(effective, effIntensity, effScale, ratio);
	p.save();
	p.setClipRect(rect);
	p.drawTiledPixmap(rect, tile);
	p.restore();
}

void Paint(QPainter &p, QRect viewport, QRect clip) {
	const auto mode = CurrentMode();
	const auto effective = EffectivePattern();
	if (mode == Mode::Plain && effective == PatternMode::None) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(clip, *plain);
		} else {
			p.fillRect(clip, st::historyBg);
		}
		return;
	}
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	const auto theme = int(Theme::Current());
	const auto intensity = PatternIntensity();
	const auto scale = PatternScale();
	auto &cache = S().rendered;
	auto it = std::find_if(cache.begin(), cache.end(), [&](const CacheEntry &entry) {
		return entry.scaledFor == viewport.size()
			&& entry.scaledRatio == ratio
			&& entry.scaledTheme == theme
			&& entry.scaledMode == mode
			&& entry.scaledPattern == effective
			&& entry.scaledIntensity == intensity
			&& entry.scaledScale == scale;
	});
	if (it == cache.end()) {
		if (cache.size() >= 3) {
			cache.erase(cache.begin());
		}
		cache.push_back({
			.scaled = Render(viewport.size(), ratio),
			.scaledFor = viewport.size(),
			.scaledRatio = ratio,
			.scaledTheme = theme,
			.scaledMode = mode,
			.scaledPattern = effective,
			.scaledIntensity = intensity,
			.scaledScale = scale,
		});
		it = cache.end() - 1;
	}
	const auto source = clip.translated(-viewport.topLeft());
	p.drawPixmap(clip, it->scaled, QRectF(
		source.x() * ratio,
		source.y() * ratio,
		source.width() * ratio,
		source.height() * ratio).toRect());
}

} // namespace Window::Background
