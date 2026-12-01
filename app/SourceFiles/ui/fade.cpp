// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fade.h"

#include "ui/effects/animations.h"

#include <QtCore/QPointer>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QWidget>

namespace Ui::Telezap {
namespace {

constexpr auto kShowDuration = crl::time(180);
constexpr auto kHideDuration = crl::time(140);
constexpr auto kClosingProperty = "telezapClosing";

// Lives as a child of the faded widget; drops the effect when done (the
// effect costs a render pass per frame).
class Fader final : public QObject {
public:
	Fader(not_null<QWidget*> widget, bool show)
	: QObject(widget.get())
	, _widget(widget.get())
	, _effect(new QGraphicsOpacityEffect(widget.get())) {
		_effect->setOpacity(show ? 0. : 1.);
		widget->setGraphicsEffect(_effect);
		_animation.start(
			[=] { step(show); },
			show ? 0. : 1.,
			show ? 1. : 0.,
			show ? kShowDuration : kHideDuration,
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

void FadeInLayer(not_null<QWidget*> layer) {
	if (anim::Disabled()) {
		return;
	}
	new Fader(layer, true);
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
	// A fade-in still running would fight over the effect.
	for (const auto child : layer->children()) {
		if (const auto fader = dynamic_cast<Fader*>(child)) {
			delete fader;
		}
	}
	new Fader(layer, false);
}

} // namespace Ui::Telezap
