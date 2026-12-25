/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
// Imported from Telegram Desktop (Telegram/SourceFiles/ui/effects, snapshot
// of 2026-12-02) for Whatagram's seasonal effects (Phase 10G). Changed: the
// flakes look and move the same, but their host tells them the time and
// repaints them (upstream each instance ticks and updates by itself).
#pragma once

#include <QtGui/QBrush>
#include <QtGui/QImage>
#include <QtGui/QRegion>

class QPainter;

namespace Ui {

class Snowflakes final {
public:
	explicit Snowflakes(crl::time now);

	void advance(crl::time now);
	void paint(QPainter &p, const QRectF &rect) const;
	// What paint() touches.
	[[nodiscard]] QRegion region(const QRectF &rect) const;
	void setBrush(QBrush brush);

private:
	enum class Type {
		Dot,
		Snowflake,
	};

	struct Interval {
		int from = 0;
		int length = 0;
	};

	struct Particle {
		crl::time birthTime = 0;
		crl::time deathTime = 0;
		float64 scale = 0.;
		float64 alpha = 0.;
		float64 relativeX = 0.; // Relative to a width.
		float64 relativeY = 0.; // Relative to a height.
		float64 velocityX = 0.;
		float64 velocityY = 0.;
		Type type;
	};

	template <typename Callback>
	void enumerate(const QRectF &rect, Callback &&callback) const;
	void createParticle(crl::time now);
	[[nodiscard]] int randomInterval(
		const Interval &interval,
		const gsl::byte &random) const;

	const Interval _lifeLength;
	const Interval _deathTime;
	const Interval _scale;
	const Interval _velocity;
	const Interval _angle;
	const Interval _relativeX;
	const Interval _relativeY;

	const float64 _appearProgressTill;
	const float64 _disappearProgressAfter;
	const QMarginsF _dotMargins;
	const QMargins _renderMargins;

	QImage _sprite;

	std::vector<Particle> _particles;

	crl::time _now = 0;
	crl::time _nextBirthTime = 0;
	QBrush _brush;

};

} // namespace Ui
