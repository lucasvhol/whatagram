// SPDX-License-Identifier: GPL-3.0-or-later
//
// The call window (tdesktop's Calls::Panel): the peer's photo over a
// blurred backdrop, pulsing while it rings; the state or the duration; and
// round buttons to answer, decline, mute, turn the camera on and hang up.
// In a video call the peer's picture fills it and ours sits in a corner. A
// window of its own, so it stays up while the main window is used.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"

#include <QtCore/QTimer>
#include <QtGui/QImage>

#include <memory>

namespace Window {

class CallPanel final : public Ui::RpWidget {
public:
	CallPanel(QWidget *owner, not_null<Bridge::Core*> core, const Bridge::CallState &state);

	~CallPanel();

	void update(const Bridge::CallState &state);
	// Screenshots: made-up pictures for both cameras (no real camera).
	void debugVideo();
	// Screenshots: a group video call with three pictures.
	void debugGroupVideo();
	[[nodiscard]] const Bridge::CallState &state() const {
		return _state;
	}

protected:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	enum class Button {
		None,
		Accept,
		Decline,
		Mute,
		End,
		Camera,
		Minimize,
	};
	struct ButtonGeometry {
		Button button = Button::None;
		QRect rect;
	};
	[[nodiscard]] std::vector<ButtonGeometry> buttons() const;
	[[nodiscard]] Button buttonAt(QPoint point) const;
	[[nodiscard]] QString statusText() const;
	// A group call: who started it, or who is in it.
	[[nodiscard]] QString groupText() const;
	[[nodiscard]] bool ringing() const;
	void refreshBackdrop();
	void paintButton(QPainter &p, const ButtonGeometry &button);
	void finish();
	void syncCamera();
	void syncVideoTransition();
	void cameraFrame(const QImage &image);
	[[nodiscard]] bool ended() const;
	[[nodiscard]] const QImage &mainVideo() const;
	void paintVideo(QPainter &p, const QImage &image, QRect target);
	// Group video: the participants' newest pictures as one grid picture.
	void composeGroupVideo();

	const not_null<Bridge::Core*> _core;
	Bridge::CallState _state;
	QString _name;
	QImage _backdrop;
	QImage _photo;
	Button _over = Button::None;
	Button _pressed = Button::None;
	Ui::Whatagram::HoverAnimator<Button> _buttonHover;
	QPoint _dragFrom;
	bool _dragging = false;
	Ui::Animations::Basic _pulse;
	QTimer _ticker;
	Ui::Animations::Simple _showAnimation;
	Ui::Animations::Simple _videoFade;
	bool _finishing = false;
	bool _videoActive = false;

	// Video.
	class Camera;
	std::unique_ptr<Camera> _camera;
	QImage _remote; // the peer's newest picture (a group call: the grid)
	struct GroupPicture {
		QImage image;
		crl::time when = 0;
	};
	std::map<QString, GroupPicture> _groupPictures; // sender -> picture
	QImage _local; // our camera's newest picture
	QImage _lastVideo; // held briefly while fading back to audio-only view
	crl::time _lastPush = 0;
	bool _noCamera = false;
	bool _demo = false;
};

} // namespace Window
