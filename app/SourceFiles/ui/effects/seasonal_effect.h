// SPDX-License-Identifier: GPL-3.0-or-later
//
// The seasonal layer of a cover (the main menu's, or the settings preview):
// Telegram Desktop's own particle effects, chosen by the season. A child
// widget over that area only, transparent for input. Like tdesktop's main
// menu snow it paints the cover beneath the particles itself (an opaque
// widget's content), drawn from a cache so a particle frame stays cheap.
//
// Every effect moves by one clock, on one timer for them all, and a frame draws
// only the spots the particles leave and reach, without asking what is
// beneath to paint again (Ui::LiveLayer). Nothing ticks while it is hidden,
// paused, or covered.
//
// Inherited from Telegram Desktop: Ui::Snowflakes (Christmas),
// Ui::FireworksAnimation (the Birthday celebration's confetti, finite), and
// Ui::DriftingParticles (Birthday's confetti stars, Ui::FourPointStarImage).
// The other festive themes fall as the snow does (Ui::FestiveFall, the same
// motion with their own sprites): hearts for Valentine's Day, sparkles for
// New Year, crescent moons for Halloween. Ui::FireworksBursts are the New
// Year celebration's salvo.
//
// Each season's effect comes in a few styles (Window::EffectStyle, chosen
// per season in the settings): falling, rising, drifting or fireworks.
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/live_layer.h"
#include "window/seasonal.h"

#include <optional>

namespace Ui {

class Snowflakes;
class FestiveFall;
class FireworksAnimation;
class FireworksBursts;
class DriftingParticles;
class SeasonalTicker;

class SeasonalEffect final : public RpWidget {
public:
	struct Args {
		Window::Season season = Window::Season::None;
		// The style to play in; by default the one chosen for the season,
		// following the settings as they change.
		std::optional<Window::EffectStyle> style;
		// Play the season's finite celebration (fireworks) once shown.
		bool celebrate = false;
		// Paints what lies beneath, in this widget's coordinates.
		Fn<void(QPainter&, QRect)> background;
		// Upstream's snow is tuned for the cover's height: a taller area
		// (the whole side menu) runs this many of them, for the same density
		// (the snow and the other seasons' falls alike).
		int snowLayers = 1;
		// Over live content (the chat list, a conversation): fainter
		// particles, holding still while the window is inactive.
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
	[[nodiscard]] bool hasFall() const;
	[[nodiscard]] bool hasDrift() const;
	[[nodiscard]] bool hasBursts() const;
	[[nodiscard]] Window::EffectStyle style() const {
		return _style;
	}
	[[nodiscard]] bool celebrating() const;
	[[nodiscard]] bool driftAnimating() const;
	[[nodiscard]] bool animating() const;
	[[nodiscard]] int directFrames() const {
		return _layer.direct();
	}

protected:
	bool eventHook(QEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void create();
	void destroy();
	void destroyAmbient(); // the style's particles, not a celebration
	void startFireworks();
	void refreshAnimation();
	void hold(bool still);
	[[nodiscard]] crl::time clock() const;
	void applyPalette();
	void applyDriftGeometry();
	friend class SeasonalTicker;
	void frame();
	void paintParticles(QPainter &p);
	[[nodiscard]] QRegion particlesRegion() const;
	[[nodiscard]] QRectF band(int index, int count) const;

	const Window::Season _season;
	const std::optional<Window::EffectStyle> _chosenStyle;
	Window::EffectStyle _style = Window::EffectStyle::Fall;
	const Fn<void(QPainter&, QRect)> _background;
	const int _snowLayers = 1;
	const float64 _opacity = 1.;
	const bool _pauseWhenInactive = false;
	crl::time _heldAt = 0; // the particles' clock stands still since
	crl::time _heldFor = 0; // and stood still before, in all
	bool _celebratePending = false;
	bool _paused = false;
	QRect _excluded;
	std::vector<std::unique_ptr<Snowflakes>> _snow;
	std::vector<std::unique_ptr<FestiveFall>> _fall;
	std::unique_ptr<DriftingParticles> _drift;
	std::unique_ptr<FireworksBursts> _bursts; // the Fireworks style
	std::unique_ptr<FireworksAnimation> _fireworks; // a celebration's confetti
	std::unique_ptr<FireworksBursts> _salvo; // a celebration's fireworks
	LiveLayer _layer;
	bool _ticking = false;
};

// The settings' preview: a small cover card that plays an experience on
// request, then stops by itself.
class SeasonalPreview final : public RpWidget {
public:
	explicit SeasonalPreview(QWidget *parent);

	void play(Window::Season season);
	[[nodiscard]] Window::Season season() const {
		return _season;
	}
	void stop();
	[[nodiscard]] SeasonalEffect *effect() const {
		return _effect;
	}

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void paintCard(QPainter &p, QRect clip);
	// The festive menu icons the previewed experience brings.
	void refreshIcons();
	void paintIcons(QPainter &p);

	Window::Season _season = Window::Season::None;
	SeasonalEffect *_effect = nullptr; // a child
	std::vector<QString> _icons; // resources, resolved by refreshIcons
	bool _iconsOn = false;
};

} // namespace Ui
