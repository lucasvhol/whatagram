// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fade.h"

#include "ui/effects/animations.h"

#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QWidget>

namespace Ui::Telezap {
namespace {

constexpr auto kShowDuration = crl::time(180);
constexpr auto kHideDuration = crl::time(140);
constexpr auto kClosingProperty = "telezapClosing";
constexpr auto kBoundProperty = "telezapGeometryBound";

class ParentGeometryFollower final : public QObject {
public:
	explicit ParentGeometryFollower(not_null<QWidget*> layer, not_null<QWidget*> parent)
	: QObject(layer.get())
	, _layer(layer.get())
	, _parent(parent.get()) {
		_parent->installEventFilter(this);
	}

protected:
	bool eventFilter(QObject *watched, QEvent *event) override {
		if (watched == _parent && _layer && !_layer->property(kClosingProperty).toBool()) {
			switch (event->type()) {
			case QEvent::Resize:
			case QEvent::Show:
			case QEvent::WindowStateChange:
			case QEvent::ScreenChangeInternal: {
				const auto target = _parent->rect();
				if (_layer->geometry() != target) {
					_layer->setGeometry(target);
				}
				_layer->update();
			} break;
			default: break;
			}
		}
		return QObject::eventFilter(watched, event);
	}

private:
	QPointer<QWidget> _layer;
	QPointer<QWidget> _parent;
};

// Lives as a child of the faded widget; drops the effect when done (the
// effect costs a render pass per frame).
class Fader final : public QObject {
public:
	Fader(not_null<QWidget*> widget, bool show, double fromOpacity)
	: QObject(widget.get())
	, _widget(widget.get())
	, _effect(new QGraphicsOpacityEffect(widget.get())) {
		const auto toOpacity = show ? 1. : 0.;
		const auto startOpacity = std::clamp(fromOpacity, 0., 1.);
		_effect->setOpacity(startOpacity);
		widget->setGraphicsEffect(_effect);
		const auto baseDuration = show ? kShowDuration : kHideDuration;
		const auto span = std::abs(toOpacity - startOpacity);
		const auto duration = std::max(1, int(std::lround(baseDuration * span)));
		_animation.start(
			[=] { step(show); },
			startOpacity,
			toOpacity,
			duration,
			show ? anim::easeOutCirc : anim::linear);
	}

private:
	void step(bool show) {
		if (!_widget || !_effect) {
			return;
		}
		_effect->setOpacity(_animation.value(show ? 1. : 0.));
		if (_animation.animating()) {
			return;
		}
		if (show) {
			_widget->setGraphicsEffect(nullptr); // deletes the effect
			deleteLater();
		} else {
			_widget->hide();
			_widget->deleteLater();
		}
	}

	QPointer<QWidget> _widget;
	QPointer<QGraphicsOpacityEffect> _effect;
	Ui::Animations::Simple _animation;
};

} // namespace

void BindOverlayGeometry(not_null<QWidget*> layer) {
	if (layer->property(kBoundProperty).toBool()) {
		return;
	}
	if (const auto parent = layer->parentWidget()) {
		layer->setProperty(kBoundProperty, true);
		if (layer->geometry() != parent->rect()) {
			layer->setGeometry(parent->rect());
		}
		new ParentGeometryFollower(layer, parent);
	}
}

void RaiseBoundOverlays(not_null<QWidget*> parent) {
	// Children are listed bottom to top: raising them in that order keeps
	// their stacking among themselves.
	auto overlays = std::vector<QPointer<QWidget>>();
	for (const auto child : parent->children()) {
		const auto widget = qobject_cast<QWidget*>(child);
		if (widget && !widget->isWindow() && widget->isVisible() && widget->property(kBoundProperty).toBool()) {
			overlays.emplace_back(widget);
		}
	}
	for (const auto &widget : overlays) {
		if (widget) {
			widget->raise();
		}
	}
}

void FadeInLayer(not_null<QWidget*> layer) {
	BindOverlayGeometry(layer);
	if (anim::Disabled()) {
		return;
	}
	new Fader(layer, true, 0.);
}

void FadeOutLayer(not_null<QWidget*> layer) {
	if (layer->property(kClosingProperty).toBool()) {
		return;
	}
	layer->setProperty(kClosingProperty, true);
	layer->setAttribute(Qt::WA_TransparentForMouseEvents);
	layer->clearFocus();
	if (anim::Disabled()) {
		layer->hide();
		layer->deleteLater();
		return;
	}
	auto currentOpacity = 1.;
	if (const auto existing = qobject_cast<QGraphicsOpacityEffect*>(layer->graphicsEffect())) {
		currentOpacity = existing->opacity();
	}
	// A fade-in still running would fight over the effect.
	for (const auto child : layer->children()) {
		if (const auto fader = dynamic_cast<Fader*>(child)) {
			delete fader;
		}
	}
	new Fader(layer, false, currentOpacity);
}

} // namespace Ui::Telezap
