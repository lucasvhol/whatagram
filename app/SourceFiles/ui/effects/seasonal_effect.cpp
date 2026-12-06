// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/seasonal_effect.h"

#include "ui/effects/drifting_particles.h"
#include "ui/effects/fireworks_animation.h"
#include "ui/effects/snowflakes.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QTimer>

#include <QtGui/QPainterPath>

namespace Ui {
namespace {

// Subtle on purpose: a handful of sprites drifting over the cover.
constexpr auto kDriftCount = 12;
constexpr auto kDriftSpeed = 1.6;

[[nodiscard]] bool DarkBackground() {
	return st::windowBg->c.lightnessF() < 0.5;
}

// tdesktop draws its snow in a light gray on the night cover; on a light
// cover the same gray would vanish, so it takes the subdued text color.
[[nodiscard]] QColor SnowColor() {
	if (DarkBackground()) {
		return QColor(230, 230, 230);
	}
	auto color = st::windowSubTextFg->c;
	color.setAlpha(170);
	return color;
}

[[nodiscard]] QImage Canvas(int size) {
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(QSize(size, size) * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	return result;
}

[[nodiscard]] QImage HeartSprite(int size, QColor color) {
	auto result = Canvas(size);
	auto p = QPainter(&result);
	PainterHighQualityEnabler hq(p);
	const auto s = float64(size);
	auto path = QPainterPath();
	path.moveTo(s * 0.5, s * 0.88);
	path.cubicTo(s * 0.12, s * 0.62, s * 0.02, s * 0.38, s * 0.16, s * 0.2);
	path.cubicTo(s * 0.3, s * 0.04, s * 0.48, s * 0.12, s * 0.5, s * 0.28);
	path.cubicTo(s * 0.52, s * 0.12, s * 0.7, s * 0.04, s * 0.84, s * 0.2);
	path.cubicTo(s * 0.98, s * 0.38, s * 0.88, s * 0.62, s * 0.5, s * 0.88);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawPath(path);
	return result;
}

[[nodiscard]] QImage PumpkinSprite(int size) {
	auto result = Canvas(size);
	auto p = QPainter(&result);
	PainterHighQualityEnabler hq(p);
	const auto s = float64(size);
	const auto orange = QColor(0xF2, 0x8C, 0x28);
	const auto rib = QColor(0xD9, 0x6A, 0x12);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x4C, 0x8C, 0x3A)); // stem
	p.drawRoundedRect(QRectF(s * 0.45, s * 0.08, s * 0.12, s * 0.2), s * 0.04, s * 0.04);
	p.setBrush(orange);
	p.drawEllipse(QRectF(s * 0.08, s * 0.24, s * 0.5, s * 0.64));
	p.drawEllipse(QRectF(s * 0.42, s * 0.24, s * 0.5, s * 0.64));
	p.setBrush(rib);
	p.drawEllipse(QRectF(s * 0.3, s * 0.22, s * 0.4, s * 0.68));
	p.setBrush(orange);
	p.drawEllipse(QRectF(s * 0.36, s * 0.24, s * 0.28, s * 0.64));
	return result;
}

[[nodiscard]] QImage GhostSprite(int size, bool dark) {
	auto result = Canvas(size);
	auto p = QPainter(&result);
	PainterHighQualityEnabler hq(p);
	const auto s = float64(size);
	auto path = QPainterPath();
	path.moveTo(s * 0.18, s * 0.9);
	path.lineTo(s * 0.18, s * 0.45);
	path.arcTo(QRectF(s * 0.18, s * 0.1, s * 0.64, s * 0.7), 180., -180.);
	path.lineTo(s * 0.82, s * 0.9);
	path.quadTo(s * 0.72, s * 0.78, s * 0.61, s * 0.9);
	path.quadTo(s * 0.5, s * 0.78, s * 0.39, s * 0.9);
	path.quadTo(s * 0.28, s * 0.78, s * 0.18, s * 0.9);
	path.closeSubpath();
	// White on a dark cover; on a light one a pale ghost with an outline.
	p.setBrush(dark ? QColor(0xF4, 0xF4, 0xF4) : QColor(0xFF, 0xFF, 0xFF));
	p.setPen(dark ? QPen(Qt::NoPen) : QPen(st::windowSubTextFg->c, s * 0.05));
	p.drawPath(path);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0x33, 0x33, 0x3D));
	p.drawEllipse(QRectF(s * 0.36, s * 0.38, s * 0.09, s * 0.12));
	p.drawEllipse(QRectF(s * 0.55, s * 0.38, s * 0.09, s * 0.12));
	return result;
}

[[nodiscard]] QImage StarSprite(int size, QColor color) {
	return FourPointStarImage({ .size = size, .color = color });
}

[[nodiscard]] std::vector<DriftingSprite> Sprites(Window::Season season) {
	using Window::Season;
	const auto dark = DarkBackground();
	const auto px = [](int size) { return style::ConvertScale(size); };
	switch (season) {
	case Season::Valentine: {
		const auto heart = dark ? QColor(0xFF, 0x6F, 0x91) : QColor(0xE0, 0x24, 0x5E);
		const auto soft = dark ? QColor(0xFF, 0xA8, 0xBC) : QColor(0xF0, 0x6E, 0x92);
		return {
			{ .image = HeartSprite(px(12), heart), .maxAlpha = 220, .randomRotate = true },
			{ .image = HeartSprite(px(9), soft), .maxAlpha = 200, .randomRotate = true },
		};
	}
	case Season::Halloween:
		return {
			{ .image = PumpkinSprite(px(14)), .maxAlpha = 230, .randomRotate = true },
			{ .image = GhostSprite(px(14), dark), .maxAlpha = 210 },
		};
	case Season::NewYear: {
		// Golden accents around the fireworks.
		const auto gold = dark ? QColor(0xF2, 0xC9, 0x4C) : QColor(0xC9, 0x9A, 0x06);
		return {
			{ .image = StarSprite(px(10), gold), .maxAlpha = 230, .randomRotate = true },
			{ .image = StarSprite(px(7), gold), .maxAlpha = 190, .randomRotate = true },
		};
	}
	case Season::Birthday: {
		// The fireworks' own colors, as small confetti stars.
		auto result = std::vector<DriftingSprite>();
		for (const auto rgb : { 0xE8BC2C, 0xD0049E, 0x02CBFE, 0xFE8C27, 0x6CB859 }) {
			result.push_back({ .image = StarSprite(px(8), QColor::fromRgb(rgb)), .maxAlpha = 220, .randomRotate = true });
		}
		return result;
	}
	case Season::Christmas:
	case Season::None:
		break;
	}
	return {};
}

} // namespace

namespace {

// The snow for one icon: a band resting on the top of the icon's own shape
// (found from its pixels), with rounded ends and a couple of drips, the way
// Telegram's festive menu icons carry snow. Device pixels, with a margin
// for the snow above the icon; `offset` says where the icon's origin is.
struct SnowCap {
	QImage image;
	int margin = 0;
};

[[nodiscard]] SnowCap MakeSnowCap(const style::icon &icon, bool dark) {
	const auto ratio = style::DevicePixelRatio();
	const auto w = icon.width() * ratio;
	const auto h = icon.height() * ratio;
	if (w <= 0 || h <= 0) {
		return {};
	}
	auto glyph = QImage(QSize(w, h), QImage::Format_ARGB32_Premultiplied);
	glyph.setDevicePixelRatio(ratio);
	glyph.fill(Qt::transparent);
	{
		auto q = QPainter(&glyph);
		icon.paint(q, 0, 0, icon.width());
	}
	// The top of the shape in each column (upper half only: snow sits on top).
	auto top = std::vector<int>(w, -1);
	for (auto x = 0; x != w; ++x) {
		for (auto y = 0; y < h * 0.6; ++y) {
			if (qAlpha(glyph.pixel(x, y)) > 110) {
				top[x] = y;
				break;
			}
		}
	}
	// Bridge thin gaps (a stroke's inner hole, a small notch) so the snow
	// lies as one drift over the shape's top.
	const auto reach = std::max(1, int(std::lround(w * 0.07)));
	auto surface = std::vector<int>(w, -1);
	for (auto x = 0; x != w; ++x) {
		for (auto k = std::max(0, x - reach); k <= std::min(w - 1, x + reach); ++k) {
			if (top[k] >= 0 && (surface[x] < 0 || top[k] < surface[x])) {
				surface[x] = top[k];
			}
		}
		if (top[x] < 0) {
			// Only over the shape itself, not the bridged sides.
			const auto left = std::any_of(top.begin() + std::max(0, x - reach), top.begin() + x, [](int v) { return v >= 0; });
			const auto right = std::any_of(top.begin() + x, top.begin() + std::min(w, x + reach + 1), [](int v) { return v >= 0; });
			if (!left || !right) {
				surface[x] = -1;
			}
		}
	}
	const auto thick = std::max(2. * ratio, h * 0.12);
	const auto margin = int(std::ceil(thick)) + 2;
	auto result = QImage(QSize(w + 2 * margin, h + 2 * margin), QImage::Format_ARGB32_Premultiplied);
	result.fill(Qt::transparent);
	auto path = QPainterPath();
	path.setFillRule(Qt::WindingFill);
	auto x = 0;
	while (x < w) {
		if (surface[x] < 0) {
			++x;
			continue;
		}
		const auto from = x;
		while (x < w && surface[x] >= 0) {
			++x;
		}
		const auto till = x - 1;
		const auto length = till - from + 1;
		if (length < w * 0.12) {
			continue;
		}
		// Thick in the middle, thinning to rounded ends.
		const auto ends = std::max(thick * 1.1, 2.);
		auto run = QPainterPath();
		run.moveTo(margin + from, margin + surface[from] + thick * 0.35);
		for (auto c = from; c <= till; ++c) {
			const auto e = std::clamp(std::min(c - from, till - c) / ends, 0., 1.);
			const auto rise = thick * (0.3 + 0.7 * std::sqrt(e));
			run.lineTo(margin + c + 0.5, margin + surface[c] - rise * 0.7);
		}
		for (auto c = till; c >= from; --c) {
			const auto e = std::clamp(std::min(c - from, till - c) / ends, 0., 1.);
			run.lineTo(margin + c + 0.5, margin + surface[c] + thick * 0.35 * e);
		}
		run.closeSubpath();
		path.addPath(run);
		// Two small drips on a long drift, one on a medium one.
		const auto drip = [&](float64 at, float64 size) {
			const auto c = std::clamp(from + int(length * at), from, till);
			const auto r = thick * size;
			path.addEllipse(QPointF(margin + c + 0.5, margin + surface[c] + thick * 0.35 + r * 0.55), r * 0.62, r);
		};
		if (length > w * 0.45) {
			drip(0.3, 0.42);
			drip(0.7, 0.32);
		} else if (length > w * 0.25) {
			drip(0.55, 0.36);
		}
	}
	{
		auto q = QPainter(&result);
		PainterHighQualityEnabler hq(q);
		// White on a dark menu; on a light one white would vanish, and an
		// outline looks busy at this size: a pale icy blue instead.
		q.setPen(Qt::NoPen);
		q.setBrush(dark ? QColor(0xF2, 0xF6, 0xFA) : QColor(0xC9, 0xDC, 0xEC));
		q.drawPath(path);
	}
	result.setDevicePixelRatio(ratio);
	return { std::move(result), margin };
}

} // namespace

void PaintSnowCap(QPainter &p, const style::icon &icon, int x, int y) {
	// Made once per icon, palette brightness and pixel ratio.
	using Key = std::tuple<const style::icon*, bool, int>;
	static auto cache = std::map<Key, SnowCap>();
	const auto dark = DarkBackground();
	const auto ratio = style::DevicePixelRatio();
	const auto key = Key{ &icon, dark, ratio };
	auto i = cache.find(key);
	if (i == cache.end()) {
		i = cache.emplace(key, MakeSnowCap(icon, dark)).first;
	}
	const auto &cap = i->second;
	if (!cap.image.isNull()) {
		const auto m = cap.margin / float64(ratio);
		p.drawImage(QPointF(x - m, y - m), cap.image);
	}
}

SeasonalEffect::SeasonalEffect(QWidget *parent, Args args)
: RpWidget(parent)
, _season(args.season)
, _background(std::move(args.background))
, _snowLayers(std::clamp(args.snowLayers, 1, 4))
, _frameInterval(args.frameInterval)
, _opacity(args.opacity)
, _pauseWhenInactive(args.pauseWhenInactive)
, _celebratePending(args.celebrate && Window::IsCelebration(args.season))
, _driftAnimation([=] { driftFrame(); }) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	// Not WA_OpaquePaintEvent (as tdesktop's own snow widget): Qt moves an
	// opaque widget by copying its old pixels, and the menu slides it in,
	// which left stale strips on the cover. The background still paints
	// everything beneath, so it looks the same.
	style::PaletteChanged() | rpl::on_next([=] {
		applyPalette();
	}, lifetime());
}

SeasonalEffect::~SeasonalEffect() = default;

// One step of the drifting sprites: they move here, once a frame, and only
// the spots they leave and reach repaint (over a live chat that keeps the
// content beneath from repainting whole every frame).
void SeasonalEffect::driftFrame() {
	if (!_drift) {
		return;
	}
	if (_pauseWhenInactive && !window()->isActiveWindow()) {
		return;
	}
	if (_background) {
		_drift->advance();
		update();
		return;
	}
	auto dirty = _drift->region();
	_drift->advance();
	dirty += _drift->region();
	update(dirty);
}

void SeasonalEffect::requestFrame() {
	if (_pauseWhenInactive && !window()->isActiveWindow()) {
		return;
	}
	if (_frameInterval > 0) {
		const auto now = crl::now();
		if (now - _lastFrame < _frameInterval) {
			return;
		}
		_lastFrame = now;
	}
	update();
}

bool SeasonalEffect::hasSnow() const {
	return !_snow.empty();
}

bool SeasonalEffect::hasDrift() const {
	return _drift != nullptr;
}

bool SeasonalEffect::celebrating() const {
	return _fireworks != nullptr;
}

bool SeasonalEffect::driftAnimating() const {
	return _driftAnimation.animating();
}

void SeasonalEffect::create() {
	using Window::Season;
	// Decoration only: nothing at all when animations are off globally.
	if (_season == Season::None || anim::Disabled()) {
		return;
	}
	if (_season == Season::Christmas && _snow.empty()) {
		for (auto i = 0; i != _snowLayers; ++i) {
			auto snow = std::make_unique<Snowflakes>([=](const QRect &r) {
				if (_frameInterval > 0 || _pauseWhenInactive) {
					requestFrame();
				} else {
					update(r);
				}
			});
			snow->setBrush(SnowColor());
			snow->setPaused(_paused);
			_snow.push_back(std::move(snow));
		}
	}
	if (!_drift) {
		auto sprites = Sprites(_season);
		if (!sprites.empty()) {
			_drift = std::make_unique<DriftingParticles>(DriftingParticles::Config{
				.sprites = std::move(sprites),
				.count = kDriftCount * _snowLayers, // as dense on a taller area
				.speed = kDriftSpeed,
				.checkBounds = true,
				.spawnInCircle = false,
				.spread = true,
			});
			applyDriftGeometry();
			_drift->setPaused(_paused);
		}
	}
	if (!_paused) {
		startFireworks();
	}
	refreshDriftAnimation();
}

void SeasonalEffect::destroy() {
	// Hidden: nothing keeps scheduling frames.
	_driftAnimation.stop();
	_snow.clear();
	_drift = nullptr;
	_fireworks = nullptr;
}

void SeasonalEffect::startFireworks() {
	if (!_celebratePending || anim::Disabled() || !isVisible()) {
		return;
	}
	_celebratePending = false;
	_fireworks = std::make_unique<FireworksAnimation>([=] { update(); });
}

void SeasonalEffect::refreshDriftAnimation() {
	const auto run = _drift && !_paused && isVisible() && !anim::Disabled();
	if (run && !_driftAnimation.animating()) {
		_driftAnimation.start();
	} else if (!run && _driftAnimation.animating()) {
		_driftAnimation.stop();
	}
}

void SeasonalEffect::setPaused(bool paused) {
	if (_paused == paused) {
		return;
	}
	_paused = paused;
	for (const auto &snow : _snow) {
		snow->setPaused(paused);
	}
	if (_drift) {
		_drift->setPaused(paused);
	}
	if (!paused) {
		startFireworks();
	}
	refreshDriftAnimation();
	update();
}

void SeasonalEffect::replay() {
	if (!Window::IsCelebration(_season)) {
		// Ambient seasons: start their particles afresh.
		destroy();
		if (isVisible()) {
			create();
		}
		update();
		return;
	}
	_fireworks = nullptr;
	_celebratePending = true;
	if (!_paused) {
		startFireworks();
	}
	update();
}

void SeasonalEffect::applyPalette() {
	for (const auto &snow : _snow) {
		snow->setBrush(SnowColor());
	}
	if (_drift) {
		// The sprites carry their colors: make them again for this palette.
		_drift = nullptr;
		create();
	}
	update();
}

void SeasonalEffect::showEvent(QShowEvent *e) {
	RpWidget::showEvent(e);
	create();
}

void SeasonalEffect::hideEvent(QHideEvent *e) {
	destroy();
	RpWidget::hideEvent(e);
}

void SeasonalEffect::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	applyDriftGeometry();
}

void SeasonalEffect::setExcluded(QRect area) {
	if (_excluded != area) {
		_excluded = area;
		applyDriftGeometry();
	}
}

void SeasonalEffect::applyDriftGeometry() {
	if (_drift) {
		const auto field = QRectF(rect());
		_drift->setGeometry(field, field.marginsAdded({ 8, 8, 8, 8 }), QRectF(_excluded));
	}
}

void SeasonalEffect::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	if (_background) {
		_background(p, clip);
	}
	p.setOpacity(_opacity);
	if (!_snow.empty()) {
		// Each layer covers its own band, so density matches the cover's.
		const auto count = int(_snow.size());
		const auto band = height() / float64(count);
		for (auto i = 0; i != count; ++i) {
			_snow[i]->paint(p, QRectF(0., band * i, width(), band));
		}
	}
	if (_drift) {
		_drift->paint(p);
	}
	if (_fireworks && !_fireworks->paint(p, rect())) {
		_fireworks = nullptr; // finite: done, freed
	}
}

namespace {

// How long a preview plays before it stops by itself.
constexpr auto kPreviewDuration = 12000;
constexpr auto kPreviewHeight = 112;

} // namespace

SeasonalPreview::SeasonalPreview(QWidget *parent)
: RpWidget(parent) {
	resize(width(), style::ConvertScale(kPreviewHeight));
	style::PaletteChanged() | rpl::on_next([=] { update(); }, lifetime());
}

void SeasonalPreview::play(Window::Season season) {
	stop();
	_season = season;
	if (season == Window::Season::None) {
		update();
		return;
	}
	_effect = CreateChild<SeasonalEffect>(this, SeasonalEffect::Args{
		.season = season,
		.celebrate = true, // the explicit replay
		.background = [=](QPainter &p, QRect clip) { paintCard(p, clip); },
	});
	_effect->setGeometry(rect());
	_effect->show();
	// A one-shot stop, dropped with the effect if it goes first.
	const auto effect = _effect;
	QTimer::singleShot(kPreviewDuration, effect, [=] {
		if (_effect == effect) {
			stop();
		}
	});
	update();
}

void SeasonalPreview::stop() {
	if (const auto effect = std::exchange(_effect, nullptr)) {
		effect->hide(); // stops scheduling at once
		effect->deleteLater();
	}
	update();
}

void SeasonalPreview::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	if (_effect) {
		_effect->setGeometry(rect());
	}
}

void SeasonalPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	paintCard(p, e->rect());
}

void SeasonalPreview::paintCard(QPainter &p, QRect clip) {
	// The main menu's cover, in miniature: its background and a caption.
	p.fillRect(clip, st::windowBg);
	{
		PainterHighQualityEnabler hq(p);
		p.setPen(QPen(st::shadowFg, 1.));
		p.setBrush(Qt::NoBrush);
		const auto radius = style::ConvertScale(10);
		p.drawRoundedRect(QRectF(rect()).marginsRemoved({ 0.5, 0.5, 0.5, 0.5 }), radius, radius);
	}
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto text = (_season == Window::Season::None)
		? u"Preview plays here"_q
		: (Window::SeasonName(_season) + u" preview"_q);
	p.drawText(rect().marginsRemoved({ 14, 10, 14, 10 }), Qt::AlignLeft | Qt::AlignBottom, text);
}

} // namespace Ui
