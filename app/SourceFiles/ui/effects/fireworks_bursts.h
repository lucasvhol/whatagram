// SPDX-License-Identifier: GPL-3.0-or-later
//
// Fireworks for the seasonal effects: a rocket climbs from the bottom edge,
// bursts into a ring of sparks that streak out, slow, sag a little and
// fade, some of them crackling as they go. In the season's own colors.
//
//   Ambient  one burst after another for as long as it plays (the
//            Fireworks effect style, any season that offers it).
//   Salvo    a few bursts in quick succession, then done (the main menu's
//            New Year celebration).
//
// Time-based like Ui::Snowflakes: a frame only computes where each spark is
// now, and repaints only the bursts' own boxes.
#pragma once

#include "ui/effects/animations.h"
#include "ui/effects/drifting_particles.h" // ParticlesRandom

namespace Ui {

class FireworksBursts final {
public:
	struct Args {
		std::vector<QColor> colors;
		// Bursts in all, then done; 0 keeps launching (ambient).
		int salvo = 0;
		// Ambient: how many times as often (a taller area, the same feel).
		float64 density = 1.;
	};

	FireworksBursts(Args args, Fn<void(const QRect &r)> update);

	// Draws the bursts alive now within `rect`; false once a salvo is over.
	bool paint(QPainter &p, const QRectF &rect);
	void setPaused(bool paused);
	void setColors(std::vector<QColor> colors);

	[[nodiscard]] bool finished() const;

private:
	struct Spark {
		float64 angle = 0.;
		float64 speed = 1.; // of the burst's radius
		int color = 0;
		bool crackle = false;
		float64 phase = 0.;
	};
	struct Burst {
		crl::time launch = 0;
		crl::time flight = 0; // the rocket's climb, ms
		crl::time life = 0; // the sparks', ms
		float64 x = 0.; // where it bursts, relative to the area
		float64 y = 0.;
		float64 size = 1.; // the radius, relative to the area's smaller side
		int color = 0;
		std::vector<Spark> sparks;
	};

	void tick(crl::time now);
	void launch(crl::time at);
	[[nodiscard]] crl::time timeNow() const;
	[[nodiscard]] const QColor &color(int index) const;
	[[nodiscard]] float64 radius(const Burst &burst, const QRectF &area) const;
	[[nodiscard]] QRect bounds(const Burst &burst, const QRectF &area) const;
	void paintBurst(QPainter &p, const Burst &burst, const QRectF &area, crl::time now);

	std::vector<QColor> _colors;
	const int _salvo = 0;
	const float64 _density = 1.;
	Fn<void(const QRect &r)> _update;

	ParticlesRandom _random;
	std::vector<Burst> _bursts;
	Ui::Animations::Basic _animation;
	crl::time _nextLaunch = 0;
	int _launched = 0;
	QRectF _area;
	QRect _lastDirty;
	struct {
		crl::time diff = 0;
		crl::time at = 0;
	} _paused;

};

} // namespace Ui
