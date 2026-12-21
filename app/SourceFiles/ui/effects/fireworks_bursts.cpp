// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/fireworks_bursts.h"

#include "ui/painter.h"

#include <QtCore/QtMath>

namespace Ui {
namespace {

// The rocket's climb and the sparks' life, ms.
constexpr auto kFlightMin = 520;
constexpr auto kFlightMax = 760;
constexpr auto kLifeMin = 1250;
constexpr auto kLifeMax = 1600;
// How far apart ambient bursts launch, ms (at density 1), and a salvo's.
constexpr auto kAmbientGapMin = 450;
constexpr auto kAmbientGapMax = 1100;
constexpr auto kSalvoGapMin = 260;
constexpr auto kSalvoGapMax = 480;
// A burst's radius: of the area's smaller side, within these logical px.
constexpr auto kSizeMin = 0.26;
constexpr auto kSizeMax = 0.36;
constexpr auto kRadiusMin = 24;
constexpr auto kRadiusMax = 84;
// How far the sparks sag by the end, of the radius.
constexpr auto kGravity = 0.32;
// The streak behind a spark, of its life; behind the rocket, ms.
constexpr auto kSparkTrail = 0.07;
constexpr auto kRocketTrail = 90;

[[nodiscard]] float64 EaseOut(float64 t) {
	const auto r = 1. - t;
	return 1. - r * r * r;
}

[[nodiscard]] QColor WithAlpha(QColor color, float64 alpha) {
	color.setAlphaF(std::clamp(color.alphaF() * alpha, 0., 1.));
	return color;
}

} // namespace

FireworksBursts::FireworksBursts(Args args, Fn<void(const QRect &r)> update)
: _colors(std::move(args.colors))
, _salvo(std::max(args.salvo, 0))
, _density(std::max(args.density, 0.25))
, _update(std::move(update))
, _animation([=](crl::time now) { tick(now); }) {
	if (_colors.empty()) {
		_colors.push_back(Qt::white);
	}
	const auto now = crl::now();
	if (_salvo) {
		auto at = now;
		for (auto i = 0; i != _salvo; ++i) {
			launch(at);
			at += crl::time(_random.value(kSalvoGapMin, kSalvoGapMax));
		}
	} else {
		_nextLaunch = now + 150; // the first one soon after it appears
	}
	if (!anim::Disabled()) {
		_animation.start();
	}
}

const QColor &FireworksBursts::color(int index) const {
	return _colors[index % int(_colors.size())];
}

crl::time FireworksBursts::timeNow() const {
	return _paused.at ? _paused.at : (crl::now() - _paused.diff);
}

void FireworksBursts::launch(crl::time at) {
	auto burst = Burst{
		.launch = at,
		.flight = crl::time(_random.value(kFlightMin, kFlightMax)),
		.life = crl::time(_random.value(kLifeMin, kLifeMax)),
		.x = _random.value(),
		.y = _random.value(),
		.size = _random.value(kSizeMin, kSizeMax),
		.color = _random.index(int(_colors.size())),
	};
	// One ring of sparks, evenly around, a little uneven; every other
	// burst has a smaller inner ring in the next color.
	const auto count = 20 + _random.index(9);
	const auto twoTone = (_colors.size() > 1) && _random.chance(2);
	const auto inner = (burst.color + 1) % int(_colors.size());
	for (auto i = 0; i != count; ++i) {
		const auto innerRing = twoTone && (i % 2);
		burst.sparks.push_back({
			.angle = (2. * M_PI * i) / count + _random.value(-0.12, 0.12),
			.speed = innerRing ? _random.value(0.45, 0.6) : _random.value(0.82, 1.),
			.color = innerRing ? inner : burst.color,
			.crackle = _random.chance(3),
			.phase = _random.value(0., 2. * M_PI),
		});
	}
	_bursts.push_back(std::move(burst));
	++_launched;
}

float64 FireworksBursts::radius(const Burst &burst, const QRectF &area) const {
	const auto side = std::min(area.width(), area.height());
	return std::clamp(
		side * burst.size,
		float64(style::ConvertScale(kRadiusMin)),
		float64(style::ConvertScale(kRadiusMax)));
}

// Where it bursts: fully inside the area where it fits, in its upper part.
static QPointF Center(float64 x, float64 y, float64 r, const QRectF &area) {
	const auto margin = style::ConvertScale(4);
	const auto left = area.x() + r + margin;
	const auto right = area.x() + area.width() - r - margin;
	const auto top = area.y() + r * 0.85 + margin;
	const auto bottom = std::max(top, area.y() + area.height() * 0.55);
	return QPointF(
		(right > left) ? (left + (right - left) * x) : area.center().x(),
		top + (bottom - top) * y);
}

QRect FireworksBursts::bounds(const Burst &burst, const QRectF &area) const {
	const auto r = radius(burst, area);
	const auto c = Center(burst.x, burst.y, r, area);
	const auto margin = style::ConvertScale(4);
	// The rocket's column below, the ring and its sag around the center.
	auto result = QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r + r * kGravity);
	result |= QRectF(c.x() - margin, c.y(), 2 * margin, area.y() + area.height() - c.y() + margin);
	return result.toAlignedRect().marginsAdded({ margin, margin, margin, margin });
}

void FireworksBursts::tick(crl::time) {
	if (_paused.at) {
		return;
	}
	const auto now = timeNow();
	if (!_salvo && now >= _nextLaunch) {
		launch(now);
		_nextLaunch = now + crl::time(_random.value(kAmbientGapMin, kAmbientGapMax) / _density);
	}
	auto dirty = QRect();
	for (auto i = begin(_bursts); i != end(_bursts);) {
		if (now >= i->launch + i->flight + i->life) {
			i = _bursts.erase(i);
			continue;
		}
		if (now >= i->launch && !_area.isEmpty()) {
			dirty |= bounds(*i, _area);
		}
		++i;
	}
	if (_area.isEmpty()) {
		_update(QRect()); // not painted yet: all of it
	} else if (const auto rect = dirty | _lastDirty; !rect.isEmpty()) {
		_update(rect); // where they are, and where they were
	}
	_lastDirty = dirty;
	if (finished()) {
		_animation.stop();
	}
}

bool FireworksBursts::finished() const {
	return _salvo && (_launched >= _salvo) && _bursts.empty();
}

bool FireworksBursts::paint(QPainter &p, const QRectF &rect) {
	_area = rect;
	if (finished()) {
		return false;
	}
	const auto now = timeNow();
	PainterHighQualityEnabler hq(p);
	p.save();
	p.setClipRect(rect);
	for (const auto &burst : _bursts) {
		if (now >= burst.launch) {
			paintBurst(p, burst, rect, now);
		}
	}
	p.restore();
	return true;
}

void FireworksBursts::paintBurst(QPainter &p, const Burst &burst, const QRectF &area, crl::time now) {
	const auto r = radius(burst, area);
	const auto c = Center(burst.x, burst.y, r, area);
	const auto line = [&](QColor color, float64 width, QPointF from, QPointF to) {
		p.setPen(QPen(color, width, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(from, to);
	};
	const auto passed = now - burst.launch;
	if (passed < burst.flight) {
		// The rocket: a short streak climbing to where it bursts.
		const auto start = QPointF(c.x(), area.y() + area.height() + style::ConvertScale(4));
		const auto at = [&](crl::time t) {
			const auto progress = EaseOut(std::clamp(t / float64(burst.flight), 0., 1.));
			return start + (c - start) * progress;
		};
		const auto &rocket = color(burst.color);
		line(WithAlpha(rocket, 0.9), style::ConvertScaleExact(1.6), at(std::max(passed - kRocketTrail, crl::time(0))), at(passed));
		p.setPen(Qt::NoPen);
		p.setBrush(rocket);
		const auto head = style::ConvertScaleExact(1.4);
		p.drawEllipse(at(passed), head, head);
		return;
	}
	const auto e = std::clamp((passed - burst.flight) / float64(burst.life), 0., 1.);
	// A brief glow where it bursts.
	if (e < 0.14) {
		const auto k = e / 0.14;
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlpha(color(burst.color), 0.5 * (1. - k)));
		const auto glow = r * 0.22 * (0.5 + 0.5 * k);
		p.drawEllipse(c, glow, glow);
	}
	const auto fade = (e < 0.6) ? 1. : (1. - (e - 0.6) / 0.4);
	const auto width = style::ConvertScaleExact(1.7) * (1. - 0.45 * e);
	for (const auto &spark : burst.sparks) {
		const auto direction = QPointF(std::cos(spark.angle), std::sin(spark.angle));
		const auto at = [&](float64 t) {
			return c
				+ direction * (r * spark.speed * EaseOut(t))
				+ QPointF(0., r * kGravity * t * t);
		};
		auto alpha = fade;
		if (spark.crackle && e > 0.45) {
			alpha *= 0.55 + 0.45 * std::sin(now / 38. + spark.phase);
		}
		if (alpha <= 0.01) {
			continue;
		}
		line(WithAlpha(color(spark.color), alpha), width, at(std::max(e - kSparkTrail, 0.)), at(e));
	}
}

void FireworksBursts::setPaused(bool paused) {
	paused |= anim::Disabled();
	if (paused && !_paused.at) {
		_paused.at = crl::now();
	} else if (!paused && _paused.at) {
		_paused.diff += crl::now() - _paused.at;
		_paused.at = 0;
	}
}

void FireworksBursts::setColors(std::vector<QColor> colors) {
	if (!colors.empty()) {
		_colors = std::move(colors);
	}
}

} // namespace Ui
