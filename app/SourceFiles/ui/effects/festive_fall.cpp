// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/festive_fall.h"

#include "base/random.h"
#include "ui/effects/animation_value_f.h"
#include "ui/effects/drifting_particles.h" // FourPointStarImage
#include "ui/painter.h"

#include <QtCore/QtMath>
#include <QtGui/QPainterPath>

namespace Ui {
namespace {

// Logical sizes, as Ui::Snowflakes': its flake is a 13px sprite drawn with
// a 1px line, its dots a few pixels across.
constexpr auto kShapeSize = 13.;
constexpr auto kPenWidth = 1.;
constexpr auto kAccentSize = 7.;
// The sizes a sprite comes in, as fractions of the largest.
constexpr auto kShapeSteps = std::array{ 0.78, 0.89, 1. };
constexpr auto kAccentSteps = std::array{ 0.7, 0.85, 1. };

[[nodiscard]] QImage Canvas(float64 size) {
	const auto ratio = style::DevicePixelRatio();
	const auto side = int(std::ceil(size * ratio));
	auto result = QImage(QSize(side, side), QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	return result;
}

[[nodiscard]] QPen Line(QColor color) {
	return QPen(
		color,
		style::ConvertScaleExact(kPenWidth),
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin);
}

// The heart of the Valentine icons, filling `box`: the point at the
// bottom, the lobes at the top.
[[nodiscard]] QPainterPath HeartPath(QRectF box) {
	const auto x = [&](float64 v) { return box.x() + box.width() * v; };
	const auto y = [&](float64 v) { return box.y() + box.height() * v; };
	auto path = QPainterPath();
	path.moveTo(x(0.5), y(0.9));
	path.cubicTo(x(0.12), y(0.64), x(0.0), y(0.4), x(0.12), y(0.2));
	path.cubicTo(x(0.26), y(0.0), x(0.46), y(0.06), x(0.5), y(0.26));
	path.cubicTo(x(0.54), y(0.06), x(0.74), y(0.0), x(0.88), y(0.2));
	path.cubicTo(x(1.0), y(0.4), x(0.88), y(0.64), x(0.5), y(0.9));
	path.closeSubpath();
	return path;
}

// The crescent of the night icons: open to the upper right.
[[nodiscard]] QPainterPath MoonPath(QRectF box) {
	auto outer = QPainterPath();
	outer.addEllipse(box);
	const auto r = box.width() * 0.4;
	const auto center = box.center() + QPointF(box.width() * 0.24, -box.height() * 0.2);
	auto inner = QPainterPath();
	inner.addEllipse(center, r, r);
	return outer.subtracted(inner).simplified();
}

[[nodiscard]] QImage Shape(FestiveFall::Kind kind, float64 size, QColor color) {
	using Kind = FestiveFall::Kind;
	auto result = Canvas(size);
	auto p = QPainter(&result);
	PainterHighQualityEnabler hq(p);
	const auto pen = Line(color);
	const auto inset = pen.widthF() / 2. + 0.25;
	const auto box = QRectF(0., 0., size, size).marginsRemoved({ inset, inset, inset, inset });
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	switch (kind) {
	case Kind::Hearts:
		p.drawPath(HeartPath(box));
		break;
	case Kind::Moons:
		p.drawPath(MoonPath(box));
		break;
	case Kind::Fireworks: {
		// A burst: rays around an empty center, long and short in turn.
		constexpr auto kRays = 8;
		const auto center = box.center();
		const auto outer = box.width() / 2.;
		const auto inner = outer * 0.36;
		for (auto i = 0; i != kRays; ++i) {
			const auto angle = (M_PI * 2. * i) / kRays - M_PI / 2.;
			const auto length = (i % 2) ? (outer * 0.72) : outer;
			const auto direction = QPointF(std::cos(angle), std::sin(angle));
			p.drawLine(center + direction * inner, center + direction * length);
		}
	} break;
	}
	return result;
}

[[nodiscard]] QImage Accent(FestiveFall::Kind kind, float64 size, QColor color) {
	using Kind = FestiveFall::Kind;
	if (kind == Kind::Moons) {
		// Stars around the moons, as the four-point stars elsewhere.
		const auto side = int(std::round(size * 1.3));
		return FourPointStarImage({ .size = std::max(side, 3), .color = color });
	}
	auto result = Canvas(size);
	auto p = QPainter(&result);
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	const auto box = QRectF(0., 0., size, size);
	if (kind == Kind::Hearts) {
		// The filled heart of the Valentine icons' badges.
		p.drawPath(HeartPath(box.marginsRemoved({ 0.25, 0.25, 0.25, 0.25 })));
	} else {
		// A spark: snow's dot.
		p.drawEllipse(box.marginsRemoved({ 0.5, 0.5, 0.5, 0.5 }));
	}
	return result;
}

} // namespace

// The intervals are Ui::Snowflakes' own, so the two fall alike.
QImage FestiveFall::Sprite(Kind kind, bool shape, float64 size, QColor color) {
	return shape
		? Shape(kind, style::ConvertScaleExact(size), color)
		: Accent(kind, style::ConvertScaleExact(size), color);
}

FestiveFall::FestiveFall(Kind kind, Fn<void(const QRect &r)> updateCallback, bool rising)
: _kind(kind)
, _rising(rising)
, _lifeLength({ 300 * 2, 100 * 2 })
, _deathTime({ 2000 * 5, 100 * 5 })
, _velocity({ 20 * 7, 4 * 7 })
, _angle({ 70, 40 })
, _relativeX({ 0, 100 })
, _relativeY({ -10, 70 })
, _appearProgressTill(200. / _deathTime.from)
, _disappearProgressAfter(_appearProgressTill)
, _renderMargins(1, 1, 1, 1)
, _animation([=](crl::time now) {
	if (now > _nextBirthTime && !_paused.at) {
		createParticle(now);
	}
	if (_rectToUpdate.isValid()) {
		updateCallback(base::take(_rectToUpdate));
	}
}) {
	{
		// Already falling when it appears, as the snow is.
		const auto from = _deathTime.from + _deathTime.length;
		auto r = bytes::vector(from + 1);
		base::RandomFill(r.data(), r.size());

		const auto now = crl::now();
		for (auto i = -from; i < 0; i += randomInterval(_lifeLength, r[-i])) {
			createParticle(now + i);
		}
		updateCallback(_rectToUpdate);
	}
	if (!anim::Disabled()) {
		_animation.start();
	}
}

int FestiveFall::randomInterval(
		const Interval &interval,
		const bytes::type &random) const {
	return interval.from + (uchar(random) % interval.length);
}

crl::time FestiveFall::timeNow() const {
	return _paused.at ? _paused.at : (crl::now() - _paused.diff);
}

const QImage &FestiveFall::sprite(const Particle &particle) const {
	return (particle.type == Type::Shape)
		? _shapes[particle.size]
		: _accents[particle.size];
}

void FestiveFall::paint(QPainter &p, const QRectF &rect) {
	const auto opacity = p.opacity();
	PainterHighQualityEnabler hq(p);
	const auto now = timeNow();
	for (const auto &particle : _particles) {
		const auto progress = (now - particle.birthTime)
			/ float64(particle.deathTime - particle.birthTime);
		if (progress > 1.) {
			continue;
		}
		const auto appearProgress = std::clamp(
			progress / _appearProgressTill,
			0.,
			1.);
		const auto disappearProgress = 1.
			- (std::clamp(progress - _disappearProgressAfter, 0., 1.)
				/ (1. - _disappearProgressAfter));

		p.setOpacity(appearProgress * disappearProgress * opacity);

		const auto startX = rect.x() + rect.width() * particle.relativeX;
		// Rising: the same path, mirrored from the bottom edge.
		const auto startY = _rising
			? (rect.y() + rect.height() * (1. - particle.relativeY))
			: (rect.y() + rect.height() * particle.relativeY);
		const auto endX = startX + particle.velocityX;
		const auto endY = startY + (_rising ? -particle.velocityY : particle.velocityY);

		const auto x = anim::interpolateF(startX, endX, progress);
		const auto y = anim::interpolateF(startY, endY, progress);

		const auto &image = sprite(particle);
		if (image.isNull()) {
			continue;
		}
		const auto size = QSizeF(image.size()) / image.devicePixelRatio();
		const auto pos = QPointF(x - size.width() / 2., y - size.height() / 2.);
		p.drawImage(pos, image);
		_rectToUpdate |= QRectF(pos, size).toAlignedRect() + _renderMargins;
	}
	p.setOpacity(opacity);
}

void FestiveFall::setPaused(bool paused) {
	paused |= anim::Disabled();
	if (paused) {
		_paused.diff = 0;
		_paused.at = crl::now();
	} else {
		_paused.diff = _paused.at ? (crl::now() - _paused.at) : 0;
		_paused.at = 0;
	}
}

void FestiveFall::setColor(QColor color) {
	for (auto i = 0; i != kSizeSteps; ++i) {
		_shapes[i] = Shape(
			_kind,
			style::ConvertScaleExact(kShapeSize * kShapeSteps[i]),
			color);
		_accents[i] = Accent(
			_kind,
			style::ConvertScaleExact(kAccentSize * kAccentSteps[i]),
			color);
	}
}

void FestiveFall::createParticle(crl::time now) {
	constexpr auto kRandomSize = 9;
	auto random = bytes::vector(kRandomSize);
	base::RandomFill(random.data(), random.size());

	auto i = 0;
	auto next = [&] { return random[i++]; };

	_nextBirthTime = now + randomInterval(_lifeLength, next());

	const auto angle = randomInterval(_angle, next());
	const auto velocity = randomInterval(_velocity, next());
	auto particle = Particle{
		.birthTime = now,
		.deathTime = now + randomInterval(_deathTime, next()),
		.relativeX = float64(randomInterval(_relativeX, next())) / 100.,
		.relativeY = float64(randomInterval(_relativeY, next())) / 100.,
		.velocityX = std::cos(M_PI / 180. * angle) * velocity,
		.velocityY = std::sin(M_PI / 180. * angle) * velocity,
		.type = ((uchar(next()) % 2) == 1 ? Type::Shape : Type::Accent),
		.size = int(uchar(next()) % kSizeSteps),
	};
	for (auto i = 0; i < _particles.size(); i++) {
		if (particle.birthTime > _particles[i].deathTime) {
			_particles[i] = particle;
			return;
		}
	}
	_particles.push_back(particle);
}

} // namespace Ui
