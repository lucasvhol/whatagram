// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/call_panel.h"

#include "window/sound.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainterPath>
#include <QtGui/QScreen>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kWidth = 340;
constexpr auto kHeight = 540;
constexpr auto kRadius = 14;
constexpr auto kPhoto = 148;
constexpr auto kPhotoTop = 120;
constexpr auto kButton = 62;
constexpr auto kButtonsTop = kHeight - 132;
constexpr auto kPulsePeriod = crl::time(1800);
constexpr auto kEndedShownFor = 1800;

QImage Blurred(const QImage &image, QSize size) {
	// Down to a few pixels and back up: a cheap, smooth blur.
	const auto tiny = image.scaled(18, 18, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
	return tiny.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
}

} // namespace

CallPanel::CallPanel(QWidget *owner, not_null<Bridge::Core*> core, const Bridge::CallState &state)
: RpWidget(owner)
, _core(core)
, _state(state) {
	setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
	setAttribute(Qt::WA_TranslucentBackground);
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(u"Telezap call"_q);
	setMouseTracking(true);
	resize(kWidth, kHeight);
	if (const auto screen = QGuiApplication::primaryScreen()) {
		const auto area = screen->availableGeometry();
		move(area.x() + (area.width() - kWidth) / 2, area.y() + (area.height() - kHeight) / 2);
	}
	_pulse.init([=](crl::time) {
		RpWidget::update();
		return ringing();
	});
	_ticker.setInterval(1000);
	connect(&_ticker, &QTimer::timeout, [=] { RpWidget::update(); });
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		if (jid == _state.peer) {
			Ui::Telezap::ForgetUserpic(jid);
			refreshBackdrop();
			RpWidget::update();
		}
	}, lifetime());
	_core->fetchPicture(_state.peer);
	refreshBackdrop();
	setWindowOpacity(0.);
	show();
	activateWindow();
	_showAnimation.start([=] {
		setWindowOpacity(_showAnimation.value(1.));
	}, 0., 1., 200, anim::easeOutCirc);
	update(state);
}

void CallPanel::refreshBackdrop() {
	_name = _core->chatTitle(_state.peer);
	if (_name.isEmpty()) {
		_name = Ui::Telezap::FallbackTitle(_state.peer);
	}
	const auto bytes = _core->pictureBytes(_state.peer);
	_photo = bytes.isEmpty() ? QImage() : QImage::fromData(bytes);
	if (!_photo.isNull()) {
		_backdrop = Blurred(_photo, size());
	} else {
		// The peer's color, deepened from top to bottom.
		_backdrop = QImage(size(), QImage::Format_ARGB32_Premultiplied);
		auto p = QPainter(&_backdrop);
		const auto base = Ui::Telezap::UserpicBg(Ui::Telezap::ColorIndex(_state.peer));
		auto gradient = QLinearGradient(0, 0, 0, height());
		gradient.setColorAt(0., base.darker(130));
		gradient.setColorAt(1., base.darker(260));
		p.fillRect(_backdrop.rect(), gradient);
	}
}

bool CallPanel::ringing() const {
	return _state.state == u"incoming"_q
		|| _state.state == u"calling"_q
		|| _state.state == u"ringing"_q;
}

void CallPanel::update(const Bridge::CallState &state) {
	const auto was = _state.state;
	_state = state;
	if (ringing() && !_pulse.animating()) {
		_pulse.start();
	}
	// Tones: our ringtone while it rings here, ringback while it rings there.
	if (_state.state != was) {
		if (_state.state == u"incoming"_q) {
			PlayCallTone(true);
		} else if (_state.state == u"ringing"_q) {
			PlayCallTone(false);
		} else if (!ringing()) {
			StopCallTone();
		}
	}
	if (_state.state == u"active"_q) {
		_ticker.start();
	} else {
		_ticker.stop();
	}
	if (_state.state == u"ended"_q || _state.state == u"missed"_q || _state.state == u"failed"_q) {
		StopCallTone();
		QTimer::singleShot(kEndedShownFor, this, [=] { finish(); });
	}
	RpWidget::update();
}

void CallPanel::finish() {
	if (_finishing) {
		return;
	}
	_finishing = true;
	_showAnimation.start([=] {
		setWindowOpacity(_showAnimation.value(0.));
		if (!_showAnimation.animating()) {
			close();
		}
	}, 1., 0., 200);
}

QString CallPanel::statusText() const {
	const auto &s = _state.state;
	const auto kind = _state.video ? u"video"_q : u"voice"_q;
	if (s == u"incoming"_q) {
		return u"Incoming %1 call"_q.arg(kind);
	} else if (s == u"calling"_q) {
		return u"Calling…"_q;
	} else if (s == u"ringing"_q) {
		return u"Ringing…"_q;
	} else if (s == u"connecting"_q) {
		return u"Connecting…"_q;
	} else if (s == u"active"_q) {
		const auto secs = std::max<int64_t>(QDateTime::currentSecsSinceEpoch() - _state.since, 0);
		return (secs >= 3600)
			? u"%1:%2:%3"_q.arg(secs / 3600).arg((secs / 60) % 60, 2, 10, QChar('0')).arg(secs % 60, 2, 10, QChar('0'))
			: u"%1:%2"_q.arg(secs / 60, 2, 10, QChar('0')).arg(secs % 60, 2, 10, QChar('0'));
	} else if (s == u"missed"_q) {
		return u"Missed call"_q;
	} else if (s == u"failed"_q) {
		return u"Call failed"_q;
	}
	return _state.reason.isEmpty()
		? u"Call ended"_q
		: (u"Call ended · "_q + _state.reason);
}

std::vector<CallPanel::ButtonGeometry> CallPanel::buttons() const {
	auto result = std::vector<ButtonGeometry>();
	result.push_back({ Button::Minimize, QRect(width() - 44, 8, 36, 36) });
	const auto &s = _state.state;
	if (s == u"ended"_q || s == u"missed"_q || s == u"failed"_q) {
		return result;
	}
	const auto at = [&](double fraction) {
		return QRect(int(width() * fraction) - kButton / 2, kButtonsTop, kButton, kButton);
	};
	if (s == u"incoming"_q) {
		result.push_back({ Button::Decline, at(0.27) });
		result.push_back({ Button::Accept, at(0.73) });
	} else {
		result.push_back({ Button::Mute, at(0.27) });
		result.push_back({ Button::End, at(0.73) });
	}
	return result;
}

CallPanel::Button CallPanel::buttonAt(QPoint point) const {
	for (const auto &button : buttons()) {
		const auto r = button.rect;
		const auto center = QPointF(r.center()) + QPointF(0.5, 0.5);
		const auto d = QPointF(point) - center;
		if (d.x() * d.x() + d.y() * d.y() <= (r.width() / 2.) * (r.width() / 2.)) {
			return button.button;
		}
	}
	return Button::None;
}

void CallPanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	auto clip = QPainterPath();
	clip.addRoundedRect(QRectF(rect()), kRadius, kRadius);
	p.setClipPath(clip);
	p.drawImage(rect(), _backdrop, QRect(
		(_backdrop.width() - width()) / 2,
		(_backdrop.height() - height()) / 2,
		width(),
		height()));
	// Darken so white text reads on any photo; a little more at the bottom.
	auto shade = QLinearGradient(0, 0, 0, height());
	shade.setColorAt(0., QColor(0, 0, 0, 90));
	shade.setColorAt(1., QColor(0, 0, 0, 170));
	p.fillRect(rect(), shade);

	// The pulse: two rings spreading from the photo while it rings.
	const auto center = QPointF(width() / 2., kPhotoTop + kPhoto / 2.);
	if (ringing()) {
		const auto now = crl::now();
		for (auto i = 0; i != 2; ++i) {
			const auto phase = std::fmod((now % kPulsePeriod) / double(kPulsePeriod) + i * 0.5, 1.);
			const auto radius = kPhoto / 2. + phase * 46.;
			auto color = QColor(255, 255, 255);
			color.setAlphaF(0.32 * (1. - phase));
			p.setPen(Qt::NoPen);
			p.setBrush(color);
			p.drawEllipse(center, radius, radius);
		}
	}
	// The photo.
	{
		const auto rect = QRect(width() / 2 - kPhoto / 2, kPhotoTop, kPhoto, kPhoto);
		if (!_photo.isNull()) {
			auto path = QPainterPath();
			path.addEllipse(QRectF(rect));
			p.save();
			p.setClipPath(path, Qt::IntersectClip);
			p.drawImage(rect, _photo.scaled(rect.size() * devicePixelRatioF(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
			p.restore();
		} else {
			Ui::Telezap::PaintInitialsUserpic(p, rect.x(), rect.y(), kPhoto, _state.peer, _name);
		}
	}
	// Name and status.
	p.setPen(QColor(255, 255, 255));
	p.setFont(st::callNameFont);
	const auto nameTop = kPhotoTop + kPhoto + 28;
	p.drawText(
		QRect(16, nameTop, width() - 32, st::callNameFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		st::callNameFont->elided(_name, width() - 32));
	p.setFont(st::callStatusFont);
	p.setPen(QColor(255, 255, 255, 200));
	p.drawText(
		QRect(16, nameTop + st::callNameFont->height + 6, width() - 32, st::callStatusFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		statusText());
	if (_state.muted && _state.state == u"active"_q) {
		p.setFont(st::callStatusFont);
		p.setPen(QColor(255, 255, 255, 150));
		p.drawText(
			QRect(16, nameTop + st::callNameFont->height + 30, width() - 32, st::callStatusFont->height),
			Qt::AlignHCenter | Qt::AlignTop,
			u"Your microphone is off"_q);
	}
	for (const auto &button : buttons()) {
		paintButton(p, button);
	}
}

void CallPanel::paintButton(QPainter &p, const ButtonGeometry &button) {
	const auto over = (_over == button.button);
	const auto r = QRectF(button.rect);
	if (button.button == Button::Minimize) {
		p.setPen(QPen(QColor(255, 255, 255, over ? 255 : 170), 2));
		const auto c = r.center();
		p.drawLine(QPointF(c.x() - 7, c.y()), QPointF(c.x() + 7, c.y()));
		return;
	}
	auto bg = QColor();
	const style::icon *icon = nullptr;
	auto label = QString();
	switch (button.button) {
	case Button::Accept:
		bg = st::callAnswerBg->c;
		icon = &st::callIconAnswer;
		label = u"Accept"_q;
		break;
	case Button::Decline:
		bg = st::callHangupBg->c;
		icon = &st::callIconDiscard;
		label = u"Decline"_q;
		break;
	case Button::End:
		bg = st::callHangupBg->c;
		icon = &st::callIconDiscard;
		label = u"End call"_q;
		break;
	case Button::Mute:
		bg = _state.muted ? st::callIconBgActive->c : st::callIconBg->c;
		icon = _state.muted ? &st::callIconMutedDark : &st::callIconMic;
		label = _state.muted ? u"Unmute"_q : u"Mute"_q;
		break;
	default:
		return;
	}
	if (button.button == Button::Accept) {
		// tdesktop: the answer button breathes while it rings.
		const auto phase = (crl::now() % 1400) / 1400.;
		const auto grow = 6. * std::sin(phase * M_PI);
		auto halo = bg;
		halo.setAlphaF(0.35 * (1. - phase));
		p.setPen(Qt::NoPen);
		p.setBrush(halo);
		p.drawEllipse(r.adjusted(-grow - 4, -grow - 4, grow + 4, grow + 4));
	}
	p.setPen(Qt::NoPen);
	p.setBrush(over ? bg.lighter(112) : bg);
	p.drawEllipse(r);
	if (icon) {
		icon->paint(
			p,
			int(r.x() + (r.width() - icon->width()) / 2),
			int(r.y() + (r.height() - icon->height()) / 2),
			width());
	}
	p.setPen(QColor(255, 255, 255, 220));
	p.setFont(st::callButtonLabelFont);
	p.drawText(
		QRect(int(r.x()) - 30, int(r.bottom()) + 8, int(r.width()) + 60, st::callButtonLabelFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		label);
}

void CallPanel::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = buttonAt(e->pos());
	if (_pressed == Button::None) {
		// Drag the frameless window around.
		_dragging = true;
		_dragFrom = e->globalPosition().toPoint() - frameGeometry().topLeft();
	}
}

void CallPanel::mouseMoveEvent(QMouseEvent *e) {
	if (_dragging) {
		move(e->globalPosition().toPoint() - _dragFrom);
		return;
	}
	const auto over = buttonAt(e->pos());
	if (_over != over) {
		_over = over;
		setCursor(over != Button::None ? style::cur_pointer : style::cur_default);
		RpWidget::update();
	}
}

void CallPanel::mouseReleaseEvent(QMouseEvent *e) {
	_dragging = false;
	const auto pressed = std::exchange(_pressed, Button::None);
	if (pressed == Button::None || pressed != buttonAt(e->pos())) {
		return;
	}
	switch (pressed) {
	case Button::Accept: _core->acceptCall(); break;
	case Button::Decline: _core->rejectCall(); break;
	case Button::End: _core->endCall(); break;
	case Button::Mute: _core->setCallMuted(!_state.muted); break;
	case Button::Minimize: showMinimized(); break;
	case Button::None: break;
	}
}

void CallPanel::leaveEventHook(QEvent *e) {
	_over = Button::None;
	RpWidget::update();
}

} // namespace Window
