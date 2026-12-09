// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared modal/panel surface chrome (drop shadow, header divider, edge shadow)
// and lightweight per-row hover & ripple animators for custom list widgets.
#pragma once

#include "ui/effects/animations.h"
#include "ui/effects/ripple_animation.h"
#include "styles/style_widgets.h"

#include <QtCore/QPoint>
#include <QtCore/QRect>
#include <QtGui/QColor>

#include <map>
#include <memory>
#include <optional>

class QPainter;

namespace Ui::Whatagram {

// Soft Telegram-style rounded drop shadow behind a modal panel.
void PaintPanelShadow(QPainter &p, const QRect &panel, int radius);

// Paints the dimmed backdrop (st::layerBg), panel shadow, rounded box surface
// (st::boxBg), and an optional hairline separator below `headerHeight`.
// tdesktop's LayerStackWidget paints the dim behind a box itself, apart
// from the box's cached image. While a layer is grabbed for its show/hide
// animation, PaintBoxSurface leaves the dim out; the counter tells the
// animation that the image is the box alone.
void SetLayerDimSuppressed(bool suppressed);
[[nodiscard]] int LayerDimsSkipped();

void PaintBoxSurface(
	QPainter &p,
	const QRect &fullRect,
	const QRect &panel,
	int radius,
	int headerHeight = 0);

// Soft directional shadow along the edge of a docked or sliding panel.
// `fromLeft` true casts shadow rightward (left drawer); false casts leftward.
void PaintEdgeShadow(QPainter &p, const QRect &rect, bool fromLeft);

// Animates per-key hover opacity in [0, 1] with smooth reversal on mouse move.
template <typename Key>
class HoverAnimator {
public:
	static constexpr auto kDuration = crl::time(120);

	void setOver(std::optional<Key> key, Fn<void()> repaint) {
		if (_current == key) {
			return;
		}
		if (anim::Disabled()) {
			_current = std::move(key);
			_items.clear();
			if (repaint) {
				repaint();
			}
			return;
		}
		prune();
		if (_current.has_value()) {
			auto &prev = _items[*_current];
			const auto from = prev.value(1.);
			prev.start(repaint, from, 0., kDuration, anim::easeOutCirc);
		}
		_current = std::move(key);
		if (_current.has_value()) {
			auto &next = _items[*_current];
			const auto from = next.value(0.);
			next.start(repaint, from, 1., kDuration, anim::easeOutCirc);
		}
		if (repaint) {
			repaint();
		}
	}

	void clear(Fn<void()> repaint) {
		setOver(std::nullopt, std::move(repaint));
	}

	void reset() {
		_current.reset();
		_items.clear();
	}

	[[nodiscard]] const std::optional<Key> &current() const {
		return _current;
	}

	[[nodiscard]] double value(const Key &key) const {
		if (anim::Disabled()) {
			return (_current && *_current == key) ? 1. : 0.;
		}
		if (const auto i = _items.find(key); i != _items.end()) {
			return i->second.value((_current && *_current == key) ? 1. : 0.);
		}
		return (_current && *_current == key) ? 1. : 0.;
	}

private:
	void prune() {
		std::erase_if(_items, [&](const auto &pair) {
			return !pair.second.animating()
				&& (!_current || pair.first != *_current)
				&& pair.second.value(0.) <= 0.;
		});
	}

	std::optional<Key> _current;
	std::map<Key, Ui::Animations::Simple> _items;
};

// Manages a single active row ripple animation keyed by row identifier.
template <typename Key>
class RowRipple {
public:
	void start(Key key, QSize size, QPoint localPos, Fn<void()> repaint) {
		if (_key != key || !_ripple) {
			_key = std::move(key);
			_ripple = std::make_unique<Ui::RippleAnimation>(
				st::defaultRippleAnimation,
				Ui::RippleAnimation::RectMask(size),
				std::move(repaint));
		}
		_ripple->add(localPos);
	}

	void stop() {
		if (_ripple) {
			_ripple->lastStop();
		}
	}

	void reset() {
		_ripple.reset();
		_key.reset();
	}

	void paint(QPainter &p, const Key &key, int x, int y, int outerWidth, const QColor *color = nullptr) {
		if (!_ripple) {
			return;
		}
		if (_ripple->empty()) {
			reset();
			return;
		}
		if (_key && *_key == key) {
			_ripple->paint(p, x, y, outerWidth, color);
		}
	}

private:
	std::optional<Key> _key;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
};

} // namespace Ui::Whatagram
