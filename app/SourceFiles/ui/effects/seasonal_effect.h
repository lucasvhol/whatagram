// SPDX-License-Identifier: GPL-3.0-or-later
//
// The seasonal layer of a cover (the main menu's, or the settings preview):
// Telegram Desktop's own particle effects, chosen by the season. A child
// widget over that area only, transparent for input. Like tdesktop's main
// menu snow it paints the cover beneath the particles itself (an opaque
// widget's content), drawn from a cache so a particle frame stays cheap.
//
// Inherited from Telegram Desktop: Ui::Snowflakes (Christmas, unchanged),
// Ui::FireworksAnimation (New Year and Birthday celebrations, finite), and
// Ui::DriftingParticles (with Whatagram's sprites: hearts, pumpkins, ghosts,
// golden and festive stars from Ui::FourPointStarImage).
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "window/seasonal.h"

namespace Ui {

class Snowflakes;
class FireworksAnimation;
class DriftingParticles;

// Christmas menu icons: snow resting on the top of `icon`'s own shape,
// drawn at (x, y) over the icon (Telegram's festive menu style), made here
// rather than shipped as artwork. White on dark menus, edged on light ones.
void PaintSnowCap(QPainter &p, const style::icon &icon, int x, int y);

class SeasonalEffect final : public RpWidget {
public:
	struct Args {
		Window::Season season = Window::Season::None;
		// Play the season's finite celebration (fireworks) once shown.
		bool celebrate = false;
		// Paints what lies beneath, in this widget's coordinates.
		Fn<void(QPainter&, QRect)> background;
		// Upstream's snow is tuned for the cover's height: a taller area
		// (the whole side menu) runs this many of them, for the same density.
		int snowLayers = 1;
		// Over live content (the chat list, a conversation) every frame
		// repaints what is beneath: at most one frame per this many ms,
		// fainter particles, and none while the window is inactive.
		crl::time frameInterval = 0;
		float64 opacity = 1.;
		bool pauseWhenInactive = false;
	};
	SeasonalEffect(QWidget *parent, Args args);
	~SeasonalEffect();

	// While the host slides in or out: frozen, no new particles.
	void setPaused(bool paused);
	// Plays the celebration again (the settings preview).
	void replay();
	// Drifting sprites stay off this area (the name and number), so the
	// text stays readable; snow and fireworks pass as upstream draws them.
	void setExcluded(QRect area);

	[[nodiscard]] Window::Season season() const {
		return _season;
	}
	// For tests: how much is alive right now.
	[[nodiscard]] bool hasSnow() const;
	[[nodiscard]] bool hasDrift() const;
	[[nodiscard]] bool celebrating() const;
	[[nodiscard]] bool driftAnimating() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void create();
	void destroy();
	void startFireworks();
	void refreshDriftAnimation();
	void applyPalette();
	void applyDriftGeometry();
	void requestFrame();
	void driftFrame();

	const Window::Season _season;
	const Fn<void(QPainter&, QRect)> _background;
	const int _snowLayers = 1;
	const crl::time _frameInterval = 0;
	const float64 _opacity = 1.;
	const bool _pauseWhenInactive = false;
	crl::time _lastFrame = 0;
	bool _celebratePending = false;
	bool _paused = false;
	QRect _excluded;
	std::vector<std::unique_ptr<Snowflakes>> _snow;
	std::unique_ptr<DriftingParticles> _drift;
	std::unique_ptr<FireworksAnimation> _fireworks;
	Animations::Basic _driftAnimation;
};

// The settings' preview: a small cover card that plays an experience on
// request, then stops by itself.
class SeasonalPreview final : public RpWidget {
public:
	explicit SeasonalPreview(QWidget *parent);

	void play(Window::Season season);
	void stop();
	[[nodiscard]] SeasonalEffect *effect() const {
		return _effect;
	}

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void paintCard(QPainter &p, QRect clip);

	Window::Season _season = Window::Season::None;
	SeasonalEffect *_effect = nullptr; // a child
};

} // namespace Ui
