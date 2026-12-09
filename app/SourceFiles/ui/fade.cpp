// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/fade.h"

#include "ui/effects/animations.h"
#include "ui/box_chrome.h"
#include "styles/palette.h"

#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtGui/QPainter>
#include <QtWidgets/QApplication>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QWidget>

namespace Ui::Whatagram {
namespace {

constexpr auto kShowDuration = crl::time(180);
constexpr auto kHideDuration = crl::time(140);
constexpr auto kClosingProperty = "whatagramClosing";
constexpr auto kBoundProperty = "whatagramGeometryBound";
// tdesktop st::boxDuration.
constexpr auto kTelegramLayerDuration = crl::time(200);

bool TelegramProfile = false;
// Layers (boxes, the dim behind them) show and close without a fade.
constexpr auto kInstantLayers = true;

// Telegram profile: tdesktop's LayerStackWidget fades a cached image of the
// box, never the live widget. Shown: the box waits hidden under its image
// and appears (focus back) when the fade ends. Hidden: the box is gone at
// once, only its image fades out. A sibling over the layer, input passes.
class SnapshotFader final : public QWidget {
public:
	SnapshotFader(not_null<QWidget*> layer, bool show)
	: QWidget(layer->parentWidget())
	, _layer(layer.get())
	, _show(show)
	, _image(GrabWithoutDim(layer, &_boxOnly)) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		// An overlay too: a layout pass during the fade (the chat card's
		// corners, the split handle) raises it back on top instead of
		// drawing a line across it.
		setProperty(kBoundProperty, true);
		setGeometry(layer->geometry());
		if (show) {
			const auto focus = QApplication::focusWidget();
			if (focus && layer->isAncestorOf(focus)) {
				_focus = focus;
			}
			layer->hide();
		}
		QWidget::show();
		raise();
		_animation.start([=] {
			update();
			if (!_animation.animating()) {
				finish();
			}
		}, show ? 0. : 1., show ? 1. : 0., kTelegramLayerDuration, anim::linear); // tdesktop _a_layerShown
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto t = _animation.value(_show ? 1. : 0.);
		if (_boxOnly) {
			// Only the dim fades (in with easeOutCirc, out linearly). The
			// box itself is solid at once and gone at once: a half-faded
			// box let the chat show through it, which read as a flash.
			p.setOpacity(_show ? anim::easeOutCirc(1., t) : t);
			p.fillRect(rect(), st::layerBg);
			if (_show) {
				p.setOpacity(1.);
				p.drawPixmap(0, 0, _image);
			}
			return;
		}
		p.setOpacity(t);
		p.drawPixmap(0, 0, _image);
	}

private:
	[[nodiscard]] static QPixmap GrabWithoutDim(not_null<QWidget*> layer, bool *boxOnly) {
		const auto was = LayerDimsSkipped();
		SetLayerDimSuppressed(true);
		auto result = layer->grab();
		SetLayerDimSuppressed(false);
		*boxOnly = (LayerDimsSkipped() != was);
		return result;
	}

	void finish() {
		if (_show && _layer && !_layer->property(kClosingProperty).toBool()) {
			_layer->show();
			_layer->raise();
			if (_focus) {
				_focus->setFocus();
			}
		}
		// Repaint what it covered: no stale strip stays on screen.
		if (const auto parent = parentWidget()) {
			parent->update(geometry());
		}
		hide();
		deleteLater();
	}

	QPointer<QWidget> _layer;
	QPointer<QWidget> _focus;
	const bool _show = true;
	bool _boxOnly = false; // set while the image is grabbed
	const QPixmap _image;
	Ui::Animations::Simple _animation;
};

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

void SetTelegramAnimationProfile(bool telegram) {
	TelegramProfile = telegram;
}

bool TelegramAnimationProfile() {
	return TelegramProfile;
}

void FadeInLayer(not_null<QWidget*> layer) {
	BindOverlayGeometry(layer);
	// Boxes appear at once: any fade read as a flash before the box.
	if (anim::Disabled() || kInstantLayers) {
		return;
	}
	if (TelegramProfile && layer->parentWidget()) {
		new SnapshotFader(layer, true);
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
	if (anim::Disabled() || kInstantLayers) {
		layer->hide();
		layer->deleteLater();
		return;
	}
	if (TelegramProfile && layer->parentWidget()) {
		if (layer->isVisible()) {
			new SnapshotFader(layer, false);
		}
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

} // namespace Ui::Whatagram
