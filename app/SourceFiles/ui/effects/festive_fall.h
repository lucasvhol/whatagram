// SPDX-License-Identifier: GPL-3.0-or-later
//
// The other festive themes' counterpart of Christmas snow: Telegram
// Desktop's Ui::Snowflakes motion, unchanged (the same birth rate, life
// length, fall, fades and dirty-rect updates), carrying each season's own
// sprites instead of snowflakes. They are drawn the way the festive menu
// icons are: round-capped outlines with small filled accents, in one color.
//
//   Hearts     Valentine's Day: outlined hearts and small filled ones.
//   Fireworks  New Year: firework bursts and sparks.
//   Moons      Halloween: outlined crescent moons and stars.
//
// Every sprite is drawn once (per color and pixel ratio) and a frame only
// blits them, so it costs what the snow costs.
#pragma once

#include "ui/effects/animations.h"

#include <array>

namespace Ui {

class FestiveFall final {
public:
	enum class Kind {
		Hearts,
		Fireworks,
		Moons,
	};

	// `rising`: they float up from the bottom instead (the Rise style).
	FestiveFall(Kind kind, crl::time now, bool rising = false);

	// One of its sprites, as it falls: the outlined shape or the small
	// accent, `size` logical px (the Drift styles reuse them).
	[[nodiscard]] static QImage Sprite(Kind kind, bool shape, float64 size, QColor color);

	void advance(crl::time now);
	void paint(QPainter &p, const QRectF &rect) const;
	// What paint() touches.
	[[nodiscard]] QRegion region(const QRectF &rect) const;
	void setColor(QColor color);

	[[nodiscard]] Kind kind() const {
		return _kind;
	}

private:
	enum class Type {
		Accent, // as snow's dots: small filled hearts, sparks, stars
		Shape, // as snow's flakes: the outlined heart, burst, moon
	};

	// Sizes are kept to a few steps, each drawn once.
	static constexpr auto kSizeSteps = 3;

	struct Interval {
		int from = 0;
		int length = 0;
	};

	struct Particle {
		crl::time birthTime = 0;
		crl::time deathTime = 0;
		float64 relativeX = 0.; // Relative to a width.
		float64 relativeY = 0.; // Relative to a height.
		float64 velocityX = 0.;
		float64 velocityY = 0.;
		Type type = Type::Accent;
		int size = 0; // 0 .. kSizeSteps - 1
	};

	template <typename Callback>
	void enumerate(const QRectF &rect, Callback &&callback) const;
	void createParticle(crl::time now);
	[[nodiscard]] int randomInterval(
		const Interval &interval,
		const gsl::byte &random) const;
	[[nodiscard]] const QImage &sprite(const Particle &particle) const;

	const Kind _kind;
	const bool _rising = false;
	const Interval _lifeLength;
	const Interval _deathTime;
	const Interval _velocity;
	const Interval _angle;
	const Interval _relativeX;
	const Interval _relativeY;

	const float64 _appearProgressTill;
	const float64 _disappearProgressAfter;
	const QMargins _renderMargins;

	std::array<QImage, kSizeSteps> _shapes;
	std::array<QImage, kSizeSteps> _accents;

	std::vector<Particle> _particles;

	crl::time _now = 0;
	crl::time _nextBirthTime = 0;

};

} // namespace Ui
