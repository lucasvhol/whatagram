// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/call_panel.h"

#include "core/application.h"
#include "window/sound.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_whatagram.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QMediaCaptureSession>
#include <QtMultimedia/QMediaDevices>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainterPath>
#include <QtGui/QScreen>
#include <QtGui/QtEvents>

namespace Window {
namespace {

// As it first opens, and the least it can be resized to.
constexpr auto kWidth = 340;
constexpr auto kHeight = 540;
constexpr auto kMinWidth = 300;
constexpr auto kMinHeight = 460;
constexpr auto kResizeEdge = 6;
constexpr auto kRadius = 14;
constexpr auto kPhoto = 148;
constexpr auto kPhotoTop = 120;
constexpr auto kButton = 62;
constexpr auto kButtonsBottom = 132; // their top, from the bottom
constexpr auto kButtonsWidth = 420; // they don't spread further than this
constexpr auto kPulsePeriod = crl::time(1800);
constexpr auto kEndedShownFor = 1800;
// What we send: at most this wide, at most this often.
constexpr auto kCameraWidth = 640;
constexpr auto kCameraInterval = crl::time(66);
constexpr auto kPreviewWidth = 96;

QImage Blurred(const QImage &image, QSize size) {
	// Down to a few pixels and back up: a cheap, smooth blur.
	const auto tiny = image.scaled(18, 18, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
	return tiny.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
}

QImage DemoPicture(QSize size, QColor top, QColor bottom, QPointF face) {
	auto image = QImage(size, QImage::Format_ARGB32_Premultiplied);
	auto p = QPainter(&image);
	auto hq = PainterHighQualityEnabler(p);
	auto gradient = QLinearGradient(0, 0, 0, size.height());
	gradient.setColorAt(0., top);
	gradient.setColorAt(1., bottom);
	p.fillRect(image.rect(), gradient);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255, 60));
	const auto r = size.width() * 0.22;
	const auto c = QPointF(size.width() * face.x(), size.height() * face.y());
	p.drawEllipse(c, r, r);
	p.drawEllipse(QRectF(c.x() - r * 1.6, c.y() + r * 1.2, r * 3.2, r * 3.));
	return image;
}

// A participant's name, in the corner of their tile.
void PaintTileName(QPainter &p, QRect tile, const QString &name) {
	const auto &font = st::callStatusFont;
	const auto text = font->elided(name, tile.width() - 28);
	const auto pill = QRect(
		tile.x() + 8,
		tile.bottom() - 8 - font->height - 6,
		font->width(text) + 14,
		font->height + 6);
	p.setFont(font);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0, 0, 0, 120));
	p.drawRoundedRect(pill, pill.height() / 2., pill.height() / 2.);
	p.setPen(QColor(255, 255, 255));
	p.drawText(pill, Qt::AlignCenter, text);
}

} // namespace

// The default camera, sending a picture at most every kCameraInterval.
class CallPanel::Camera final : public QObject {
public:
	Camera(Fn<void(QImage)> frame) {
		const auto savedId = Window::SelectedCameraId();
		auto device = QMediaDevices::defaultVideoInput();
		if (!savedId.isEmpty()) {
			for (const auto &cam : QMediaDevices::videoInputs()) {
				if (cam.id() == savedId) {
					device = cam;
					break;
				}
			}
		}
		if (device.isNull()) {
			_failed = true;
			return;
		}
		_camera = std::make_unique<QCamera>(device);
		_session.setCamera(_camera.get());
		_session.setVideoSink(&_sink);
		connect(&_sink, &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &f) {
			const auto now = crl::now();
			if (now - _last < kCameraInterval) {
				return;
			}
			_last = now;
			auto image = f.toImage();
			if (!image.isNull()) {
				frame(std::move(image));
			}
		});
		connect(_camera.get(), &QCamera::errorOccurred, this, [=](QCamera::Error, const QString &text) {
			qWarning("camera: %s", qPrintable(text));
		});
		_camera->start();
	}
	~Camera() {
		if (_camera) {
			_camera->stop();
		}
	}

	[[nodiscard]] bool failed() const {
		return _failed;
	}

private:
	std::unique_ptr<QCamera> _camera;
	QVideoSink _sink;
	QMediaCaptureSession _session;
	crl::time _last = 0;
	bool _failed = false;
};

CallPanel::CallPanel(QWidget *owner, not_null<Bridge::Core*> core, const Bridge::CallState &state)
: RpWidget(owner)
, _core(core)
, _state(state) {
	setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
	setAttribute(Qt::WA_TranslucentBackground);
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(u"Whatagram call"_q);
	setMouseTracking(true);
	setMinimumSize(kMinWidth, kMinHeight);
	const auto screen = QGuiApplication::primaryScreen();
	const auto area = screen ? screen->availableGeometry() : QRect(0, 0, kWidth, kHeight);
	const auto saved = Core::SettingsFile().value(u"call/window_size"_q).toSize();
	resize((saved.isValid() ? saved : QSize(kWidth, kHeight))
		.boundedTo(area.size())
		.expandedTo(QSize(kMinWidth, kMinHeight)));
	move(area.x() + (area.width() - width()) / 2, area.y() + (area.height() - height()) / 2);
	_pulse.init([=](crl::time) {
		RpWidget::update();
		return ringing();
	});
	_ticker.setInterval(1000);
	connect(&_ticker, &QTimer::timeout, [=] { RpWidget::update(); });
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		if (jid == _state.peer) {
			Ui::Whatagram::ForgetUserpic(jid);
			refreshBackdrop();
			RpWidget::update();
		}
	}, lifetime());
	_core->fetchPicture(_state.peer);
	_core->callVideoFrames() | rpl::on_next([=] {
		auto frames = _core->takeCallVideoFrames();
		if (frames.empty() || _demo) {
			return;
		}
		if (_state.group()) {
			const auto now = crl::now();
			for (auto &[sender, image] : frames) {
				_groupPictures[sender] = { std::move(image), now };
			}
			composeGroupVideo();
		} else {
			_remote = std::move(frames.back().second);
		}
		syncVideoTransition();
		RpWidget::update();
	}, lifetime());
	refreshBackdrop();
	setWindowOpacity(0.);
	show();
	activateWindow();
	_showAnimation.start([=] {
		setWindowOpacity(_showAnimation.value(1.));
	}, 0., 1., 200, anim::easeOutCirc);
	// Force initial tone sync (member initializer already copied `state`).
	_state.state.clear();
	update(state);
}

CallPanel::~CallPanel() {
	StopCallTone();
}

bool CallPanel::ended() const {
	return _state.state == u"ended"_q
		|| _state.state == u"missed"_q
		|| _state.state == u"failed"_q;
}

void CallPanel::debugVideo() {
	_demo = true;
	_state.camera = true;
	_state.peerVideo = true;
	_remote = DemoPicture(QSize(480, 640), QColor(64, 92, 120), QColor(30, 38, 52), QPointF(0.5, 0.36));
	_local = DemoPicture(QSize(320, 240), QColor(150, 120, 96), QColor(70, 52, 40), QPointF(0.5, 0.4));
	syncVideoTransition();
	RpWidget::update();
}

void CallPanel::debugGroupVideo() {
	_demo = true;
	_state.video = true;
	_state.camera = true;
	_state.peerVideo = true;
	const auto now = crl::now();
	_groupPictures[_state.participants.value(0)] = { DemoPicture(QSize(480, 640), QColor(64, 92, 120), QColor(30, 38, 52), QPointF(0.5, 0.36)), now };
	_groupPictures[_state.participants.value(1)] = { DemoPicture(QSize(640, 480), QColor(120, 84, 110), QColor(48, 30, 44), QPointF(0.5, 0.4)), now };
	_groupPictures[_state.participants.value(2)] = { DemoPicture(QSize(480, 640), QColor(90, 120, 80), QColor(34, 48, 30), QPointF(0.5, 0.38)), now };
	_local = DemoPicture(QSize(320, 240), QColor(150, 120, 96), QColor(70, 52, 40), QPointF(0.5, 0.4));
	composeGroupVideo();
	syncVideoTransition();
	RpWidget::update();
}

void CallPanel::composeGroupVideo() {
	// Who stopped sending (left, or camera off) goes from the grid.
	const auto now = crl::now();
	for (auto i = _groupPictures.begin(); i != _groupPictures.end();) {
		if (!_demo && now - i->second.when > 4000) {
			i = _groupPictures.erase(i);
		} else {
			++i;
		}
	}
	_ownTile = QRect();
	if (_groupPictures.empty()) {
		_remote = QImage();
		return;
	}
	const auto own = ownTileWanted();
	const auto count = int(_groupPictures.size()) + (own ? 1 : 0);
	constexpr auto kGap = 3;
	// Above the buttons, so no name hides under them.
	const auto area = (count > 1) ? (buttonsTop() - 12) : height();
	// One fills; more share the window in the columns that leave each the
	// most room for a person.
	const auto columns = [&] {
		auto best = 1;
		auto bestSize = 0.;
		for (auto tried = 1; tried <= count; ++tried) {
			const auto lines = (count + tried - 1) / tried;
			const auto w = (width() - kGap * (tried - 1)) / double(tried);
			const auto h = (area - kGap * (lines - 1)) / double(lines);
			const auto size = std::min(w / 3., h / 4.);
			if (size > bestSize) {
				bestSize = size;
				best = tried;
			}
		}
		return best;
	}();
	const auto rows = (count + columns - 1) / columns;
	// The pictures are small (640 px): no need for more than a Full HD canvas,
	// drawn again with every batch of frames.
	constexpr auto kMaxPixels = 1920. * 1080.;
	const auto ratio = std::min(
		devicePixelRatioF(),
		std::sqrt(kMaxPixels / std::max(double(width()) * height(), 1.)));
	auto result = QImage(size() * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(QColor(16, 20, 24));
	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);
	const auto tileW = (width() - kGap * (columns - 1)) / columns;
	const auto tileH = (area - kGap * (rows - 1)) / rows;
	const auto tileAt = [&](int index) {
		const auto row = index / columns;
		const auto inRow = std::min(columns, count - row * columns);
		// A last row that is not full is centered.
		const auto left = (width() - inRow * tileW - (inRow - 1) * kGap) / 2;
		return QRect(
			left + (index % columns) * (tileW + kGap),
			row * (tileH + kGap),
			tileW,
			tileH);
	};
	if (own) {
		_ownTile = tileAt(count - 1); // painted live over this picture
	}
	auto index = 0;
	for (const auto &[sender, picture] : _groupPictures) {
		const auto tile = tileAt(index);
		p.save();
		p.setClipRect(tile);
		const auto size = QSizeF(picture.image.size()).scaled(QSizeF(tile.size()), Qt::KeepAspectRatioByExpanding);
		p.drawImage(QRectF(
			tile.x() + (tile.width() - size.width()) / 2.,
			tile.y() + (tile.height() - size.height()) / 2.,
			size.width(),
			size.height()), picture.image);
		p.restore();
		if (count > 1) {
			// The name in the tile's corner.
			auto name = sender.isEmpty() ? QString() : _core->chatTitle(sender);
			if (name.isEmpty()) {
				name = sender.isEmpty() ? u"Participant"_q : Ui::Whatagram::FallbackTitle(sender);
			}
			PaintTileName(p, tile, name);
		}
		++index;
	}
	p.end();
	_remote = std::move(result);
}

bool CallPanel::ownTileWanted() const {
	// With one other person ours is in the corner, as in a call of two.
	return _state.group()
		&& _state.camera
		&& !_local.isNull()
		&& (_groupPictures.size() > 1);
}

void CallPanel::syncVideoTransition() {
	const auto active = !mainVideo().isNull();
	if (active == _videoActive) {
		return;
	}
	_videoActive = active;
	if (anim::Disabled() || !isVisible()) {
		_videoFade.stop();
		if (!_videoActive) {
			_lastVideo = QImage();
		}
		return;
	}
	const auto from = _videoFade.value(_videoActive ? 0. : 1.);
	_videoFade.start([=] {
		if (!_videoFade.animating() && !_videoActive) {
			_lastVideo = QImage();
		}
		RpWidget::update();
	}, from, _videoActive ? 1. : 0., 180, anim::easeOutCirc);
}

void CallPanel::syncCamera() {
	if (_demo) {
		return;
	}
	const auto want = _state.camera && !ended();
	if (want && !_camera) {
		_camera = std::make_unique<Camera>([=](QImage image) { cameraFrame(image); });
		if (_camera->failed()) {
			_camera = nullptr;
			_noCamera = true;
			_core->setCallVideo(false);
		}
	} else if (!want && _camera) {
		if (_remote.isNull() && !_local.isNull()) {
			_lastVideo = _local;
		}
		_camera = nullptr;
		_local = QImage();
	}
	if (ownTileWanted() == _ownTile.isEmpty()) {
		composeGroupVideo();
	}
	syncVideoTransition();
}

void CallPanel::cameraFrame(const QImage &image) {
	const auto scaled = (image.width() > kCameraWidth)
		? image.scaledToWidth(kCameraWidth, Qt::SmoothTransformation)
		: image;
	_core->pushCameraFrame(scaled);
	// We see ourselves as in a mirror, as every call app shows it.
	_local = scaled.flipped(Qt::Horizontal);
	if (ownTileWanted() == _ownTile.isEmpty()) {
		composeGroupVideo();
	}
	syncVideoTransition();
	RpWidget::update();
}

const QImage &CallPanel::mainVideo() const {
	// The peer's picture; before it comes, ours (as on the phone).
	if (_state.peerVideo && !_remote.isNull()) {
		return _remote;
	} else if (_state.camera && !_local.isNull()) {
		return _local;
	}
	static const auto empty = QImage();
	return empty;
}

void CallPanel::paintVideo(QPainter &p, const QImage &image, QRect target) {
	// Fill when the shapes are alike, else fit it over the backdrop.
	const auto ratio = image.width() / double(image.height());
	const auto want = target.width() / double(target.height());
	const auto fill = std::max(ratio, want) / std::min(ratio, want) < 1.4;
	const auto size = QSizeF(image.size()).scaled(
		QSizeF(target.size()),
		fill ? Qt::KeepAspectRatioByExpanding : Qt::KeepAspectRatio);
	const auto r = QRectF(
		target.x() + (target.width() - size.width()) / 2.,
		target.y() + (target.height() - size.height()) / 2.,
		size.width(),
		size.height());
	p.drawImage(r, image);
}

void CallPanel::refreshBackdrop() {
	_name = _core->chatTitle(_state.peer);
	if (_name.isEmpty()) {
		_name = Ui::Whatagram::FallbackTitle(_state.peer);
	}
	const auto bytes = _core->pictureBytes(_state.peer);
	_photo = bytes.isEmpty() ? QImage() : QImage::fromData(bytes);
	renderBackdrop();
}

void CallPanel::renderBackdrop() {
	if (!_photo.isNull()) {
		_backdrop = Blurred(_photo, size());
	} else {
		// The peer's color, deepened from top to bottom.
		_backdrop = QImage(size(), QImage::Format_ARGB32_Premultiplied);
		auto p = QPainter(&_backdrop);
		const auto base = Ui::Whatagram::UserpicBg(Ui::Whatagram::ColorIndex(_state.peer));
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
			PlayCallTone(CallToneKind::Incoming);
		} else if (_state.state == u"ringing"_q) {
			PlayCallTone(CallToneKind::OutgoingRingback, _core->myJid());
		} else if (_state.state == u"busy"_q) {
			PlayCallTone(CallToneKind::Busy);
		} else if (_state.state == u"reconnecting"_q) {
			PlayCallTone(CallToneKind::Reconnecting);
		} else if (!ringing()) {
			StopCallTone();
			if (_state.state == u"active"_q
				&& (was == u"connecting"_q || was == u"calling"_q || was == u"ringing"_q || was == u"incoming"_q)) {
				TriggerSoundEvent({
					.event = SoundEvent::CallConnect,
					.eventKey = u"call_connect:"_q + _state.id,
				});
			} else if ((_state.state == u"ended"_q || _state.state == u"failed"_q)
				&& !was.isEmpty()
				&& was != u"ended"_q
				&& was != u"failed"_q
				&& was != u"missed"_q) {
				TriggerSoundEvent({
					.event = SoundEvent::CallEnd,
					.eventKey = u"call_end:"_q + _state.id,
				});
			}
		}
	}
	if (_state.state == u"active"_q) {
		_ticker.start();
	} else {
		_ticker.stop();
	}
	if (!_state.peerVideo && !_demo) {
		if (!_remote.isNull()) {
			_lastVideo = _remote;
		}
		_remote = QImage();
	}
	if (_state.camera) {
		_noCamera = false;
	}
	syncCamera();
	syncVideoTransition();
	if (ended()) {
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
		return _state.group()
			? u"Incoming group call"_q
			: u"Incoming %1 call"_q.arg(kind);
	} else if (s == u"calling"_q) {
		return u"Calling…"_q;
	} else if (s == u"ringing"_q) {
		return u"Ringing…"_q;
	} else if (s == u"connecting"_q) {
		return u"Connecting…"_q;
	} else if (s == u"active"_q && _noCamera) {
		return u"No camera found"_q;
	} else if (s == u"active"_q && _state.videoRequested) {
		return u"Wants to switch to video"_q;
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

QString CallPanel::groupText() const {
	if (!_state.group()) {
		return QString();
	}
	const auto name = [&](const QString &jid) {
		const auto title = _core->chatTitle(jid);
		return title.isEmpty() ? Ui::Whatagram::FallbackTitle(jid) : title;
	};
	const auto &s = _state.state;
	if (s == u"incoming"_q) {
		return _state.caller.isEmpty() ? QString() : (u"From "_q + name(_state.caller));
	} else if (s != u"active"_q && s != u"reconnecting"_q) {
		return QString();
	}
	const auto &people = _state.participants;
	if (people.isEmpty()) {
		return u"Waiting for others to join…"_q;
	} else if (people.size() == 1) {
		return name(people[0]);
	} else if (people.size() == 2) {
		return u"%1 and %2"_q.arg(name(people[0]), name(people[1]));
	}
	const auto more = int(people.size()) - 2;
	return (more == 1)
		? u"%1, %2 and %3"_q.arg(name(people[0]), name(people[1]), name(people[2]))
		: u"%1, %2 and %3 others"_q.arg(name(people[0]), name(people[1])).arg(more);
}

std::vector<CallPanel::ButtonGeometry> CallPanel::buttons() const {
	auto result = std::vector<ButtonGeometry>();
	result.push_back({ Button::Minimize, QRect(width() - 44, 8, 36, 36) });
	const auto &s = _state.state;
	if (s == u"ended"_q || s == u"missed"_q || s == u"failed"_q) {
		return result;
	}
	const auto at = [&](double fraction) {
		const auto band = std::min(width(), kButtonsWidth);
		const auto center = (width() - band) / 2 + int(band * fraction);
		return QRect(center - kButton / 2, buttonsTop(), kButton, kButton);
	};
	if (s == u"incoming"_q) {
		result.push_back({ Button::Decline, at(0.27) });
		result.push_back({ Button::Accept, at(0.73) });
	} else if (_state.group() && !_state.video) {
		result.push_back({ Button::Mute, at(0.3) });
		result.push_back({ Button::End, at(0.7) });
	} else {
		result.push_back({ Button::Camera, at(0.2) });
		result.push_back({ Button::Mute, at(0.5) });
		result.push_back({ Button::End, at(0.8) });
	}
	return result;
}

int CallPanel::buttonsTop() const {
	return height() - kButtonsBottom;
}

int CallPanel::photoTop() const {
	// The photo and the name stay in the middle as the window grows.
	return kPhotoTop + (height() - kHeight) / 2;
}

Qt::Edges CallPanel::edgesAt(QPoint point) const {
	auto result = Qt::Edges();
	if (isMaximized()) {
		return result;
	}
	if (point.x() < kResizeEdge) {
		result |= Qt::LeftEdge;
	} else if (point.x() >= width() - kResizeEdge) {
		result |= Qt::RightEdge;
	}
	if (point.y() < kResizeEdge) {
		result |= Qt::TopEdge;
	} else if (point.y() >= height() - kResizeEdge) {
		result |= Qt::BottomEdge;
	}
	return result;
}

void CallPanel::resizeTo(QPoint globalPosition) {
	const auto delta = globalPosition - _dragFrom;
	auto result = _resizeFrom;
	if (_resizing & Qt::LeftEdge) {
		result.setLeft(std::min(result.left() + delta.x(), result.right() + 1 - kMinWidth));
	} else if (_resizing & Qt::RightEdge) {
		result.setWidth(std::max(result.width() + delta.x(), kMinWidth));
	}
	if (_resizing & Qt::TopEdge) {
		result.setTop(std::min(result.top() + delta.y(), result.bottom() + 1 - kMinHeight));
	} else if (_resizing & Qt::BottomEdge) {
		result.setHeight(std::max(result.height() + delta.y(), kMinHeight));
	}
	setGeometry(result);
}

void CallPanel::resizeEvent(QResizeEvent *e) {
	renderBackdrop();
	if (_state.group()) {
		composeGroupVideo();
	}
}

void CallPanel::mouseDoubleClickEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || buttonAt(e->pos()) != Button::None) {
		mousePressEvent(e); // a quick second click on a button
	} else if (isMaximized()) {
		showNormal();
	} else {
		showMaximized();
	}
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
	const auto radius = isMaximized() ? 0 : kRadius;
	clip.addRoundedRect(QRectF(rect()), radius, radius);
	p.setClipPath(clip);
	p.drawImage(rect(), _backdrop, QRect(
		(_backdrop.width() - width()) / 2,
		(_backdrop.height() - height()) / 2,
		width(),
		height()));

	const auto videoAlpha = anim::Disabled()
		? (_videoActive ? 1. : 0.)
		: _videoFade.value(_videoActive ? 1. : 0.);
	const auto &liveVideo = mainVideo();
	const auto &video = !liveVideo.isNull() ? liveVideo : _lastVideo;

	if (videoAlpha < 1. || video.isNull()) {
		// Darken so white text reads on any photo; a little more at the bottom.
		auto shade = QLinearGradient(0, 0, 0, height());
		shade.setColorAt(0., QColor(0, 0, 0, 90));
		shade.setColorAt(1., QColor(0, 0, 0, 170));
		p.fillRect(rect(), shade);

		// The pulse: two rings spreading from the photo while it rings.
		const auto center = QPointF(width() / 2., photoTop() + kPhoto / 2.);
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
			const auto photoRect = QRect(width() / 2 - kPhoto / 2, photoTop(), kPhoto, kPhoto);
			if (!_photo.isNull()) {
				auto path = QPainterPath();
				path.addEllipse(QRectF(photoRect));
				p.save();
				p.setClipPath(path, Qt::IntersectClip);
				p.drawImage(photoRect, _photo.scaled(photoRect.size() * devicePixelRatioF(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
				p.restore();
			} else {
				Ui::Whatagram::PaintInitialsUserpic(p, photoRect.x(), photoRect.y(), kPhoto, _state.peer, _name);
			}
		}
		// Name and status.
		p.setPen(QColor(255, 255, 255));
		p.setFont(st::callNameFont);
		const auto nameTop = photoTop() + kPhoto + 28;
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
		auto extra = nameTop + st::callNameFont->height + 30;
		if (const auto group = groupText(); !group.isEmpty()) {
			p.setPen(QColor(255, 255, 255, 170));
			p.drawText(
				QRect(16, extra, width() - 32, st::callStatusFont->height),
				Qt::AlignHCenter | Qt::AlignTop,
				st::callStatusFont->elided(group, width() - 32));
			extra += 24;
		}
		if (_state.muted && _state.state == u"active"_q) {
			p.setFont(st::callStatusFont);
			p.setPen(QColor(255, 255, 255, 150));
			p.drawText(
				QRect(16, extra, width() - 32, st::callStatusFont->height),
				Qt::AlignHCenter | Qt::AlignTop,
				u"Your microphone is off"_q);
		}
	}

	if (videoAlpha > 0. && !video.isNull()) {
		p.save();
		p.setOpacity(videoAlpha);
		p.fillRect(rect(), QColor(0, 0, 0, 120));
		paintVideo(p, video, rect());
		// Shades top and bottom, under the name and the buttons.
		auto top = QLinearGradient(0, 0, 0, 110);
		top.setColorAt(0., QColor(0, 0, 0, 140));
		top.setColorAt(1., QColor(0, 0, 0, 0));
		p.fillRect(QRect(0, 0, width(), 110), top);
		auto bottom = QLinearGradient(0, buttonsTop() - 50, 0, height());
		bottom.setColorAt(0., QColor(0, 0, 0, 0));
		bottom.setColorAt(1., QColor(0, 0, 0, 160));
		p.fillRect(QRect(0, buttonsTop() - 50, width(), height() - buttonsTop() + 50), bottom);
		// Our picture: in the grid's place for it, or in the corner while
		// the peer's fills the window (larger in a larger one).
		const auto ownShown = (&video == &_remote && _state.camera && !_local.isNull());
		const auto inCorner = ownShown && _ownTile.isEmpty();
		const auto previewWidth = std::clamp(width() * kPreviewWidth / kWidth, kPreviewWidth, 2 * kPreviewWidth);
		if (ownShown && !inCorner) {
			p.save();
			p.setClipRect(_ownTile, Qt::IntersectClip);
			const auto size = QSizeF(_local.size()).scaled(QSizeF(_ownTile.size()), Qt::KeepAspectRatioByExpanding);
			p.drawImage(QRectF(
				_ownTile.x() + (_ownTile.width() - size.width()) / 2.,
				_ownTile.y() + (_ownTile.height() - size.height()) / 2.,
				size.width(),
				size.height()), _local);
			p.restore();
			PaintTileName(p, _ownTile, u"You"_q);
		} else if (inCorner) {
			const auto h = previewWidth * _local.height() / std::max(_local.width(), 1);
			const auto r = QRect(width() - previewWidth - 14, 52, previewWidth, h);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(r), 10, 10);
			p.save();
			p.setClipPath(path, Qt::IntersectClip);
			p.drawImage(r, _local);
			p.restore();
			p.setPen(QPen(QColor(255, 255, 255, 70), 1.));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
		}
		// Name and status at the top.
		p.setPen(QColor(255, 255, 255));
		p.setFont(st::callNameFont);
		const auto right = inCorner ? (previewWidth + 28) : 52;
		p.drawText(
			QRect(18, 16, width() - 18 - right, st::callNameFont->height),
			Qt::AlignLeft | Qt::AlignTop,
			st::callNameFont->elided(_name, width() - 18 - right));
		p.setFont(st::callStatusFont);
		p.setPen(QColor(255, 255, 255, 210));
		p.drawText(
			QRect(18, 18 + st::callNameFont->height, width() - 18 - right, st::callStatusFont->height),
			Qt::AlignLeft | Qt::AlignTop,
			statusText() + (_state.muted && _state.state == u"active"_q ? u" · Muted"_q : QString()));
		p.restore();
	}

	for (const auto &button : buttons()) {
		paintButton(p, button);
	}
}

void CallPanel::paintButton(QPainter &p, const ButtonGeometry &button) {
	const auto hover = _buttonHover.value(button.button);
	const auto scale = 1. + 0.06 * hover;
	const auto r = QRectF(button.rect);
	if (button.button == Button::Minimize) {
		p.save();
		if (scale != 1.) {
			p.translate(r.center());
			p.scale(scale, scale);
			p.translate(-r.center());
		}
		if (hover > 0.) {
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 255, 255, int(std::lround(28 * hover))));
			p.drawEllipse(r);
		}
		p.setPen(QPen(QColor(255, 255, 255, anim::interpolate(170, 255, hover)), 2));
		const auto c = r.center();
		p.drawLine(QPointF(c.x() - 7, c.y()), QPointF(c.x() + 7, c.y()));
		p.restore();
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
	case Button::Camera:
		bg = _state.camera ? st::callIconBgActive->c : st::callIconBg->c;
		icon = _state.camera ? &st::callIconCameraOn : &st::callIconCamera;
		label = _state.camera ? u"Stop video"_q : u"Start video"_q;
		break;
	default:
		return;
	}
	const auto paintedBg = anim::color(bg, bg.lighter(114), hover);
	p.save();
	if (scale != 1.) {
		p.translate(r.center());
		p.scale(scale, scale);
		p.translate(-r.center());
	}
	if (button.button == Button::Accept
		|| (button.button == Button::Camera && _state.videoRequested)) {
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
	p.setBrush(paintedBg);
	p.drawEllipse(r);
	if (icon) {
		icon->paint(
			p,
			int(r.x() + (r.width() - icon->width()) / 2),
			int(r.y() + (r.height() - icon->height()) / 2),
			width());
	}
	p.restore();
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
	_resizing = (_pressed == Button::None) ? edgesAt(e->pos()) : Qt::Edges();
	if (_resizing) {
		_resizeFrom = geometry();
		_dragFrom = e->globalPosition().toPoint();
	} else if (_pressed == Button::None && !isMaximized()) {
		// Drag the frameless window around.
		_dragging = true;
		_dragFrom = e->globalPosition().toPoint() - frameGeometry().topLeft();
	}
}

void CallPanel::mouseMoveEvent(QMouseEvent *e) {
	if (_resizing) {
		resizeTo(e->globalPosition().toPoint());
		return;
	} else if (_dragging) {
		move(e->globalPosition().toPoint() - _dragFrom);
		return;
	}
	const auto over = buttonAt(e->pos());
	const auto edges = (over == Button::None) ? edgesAt(e->pos()) : Qt::Edges();
	const auto across = bool(edges & (Qt::LeftEdge | Qt::RightEdge));
	const auto along = bool(edges & (Qt::TopEdge | Qt::BottomEdge));
	setCursor((over != Button::None)
		? style::cur_pointer
		: (across && along)
		? (bool(edges & Qt::LeftEdge) == bool(edges & Qt::TopEdge)
			? QCursor(Qt::SizeFDiagCursor)
			: QCursor(Qt::SizeBDiagCursor))
		: across
		? QCursor(Qt::SizeHorCursor)
		: along
		? QCursor(Qt::SizeVerCursor)
		: style::cur_default);
	if (_over != over) {
		_over = over;
		_buttonHover.setOver((over != Button::None) ? std::optional(over) : std::nullopt, [=] { RpWidget::update(); });
	}
}

void CallPanel::mouseReleaseEvent(QMouseEvent *e) {
	_dragging = false;
	if (_resizing) {
		_resizing = Qt::Edges();
		Core::SettingsFile().setValue(u"call/window_size"_q, size());
	}
	const auto pressed = std::exchange(_pressed, Button::None);
	if (pressed == Button::None || pressed != buttonAt(e->pos())) {
		return;
	}
	switch (pressed) {
	case Button::Accept: _core->acceptCall(); break;
	case Button::Decline: _core->rejectCall(); break;
	case Button::End: _core->endCall(); break;
	case Button::Mute: _core->setCallMuted(!_state.muted); break;
	case Button::Camera:
		_noCamera = false;
		_core->setCallVideo(!_state.camera);
		break;
	case Button::Minimize: showMinimized(); break;
	case Button::None: break;
	}
}

void CallPanel::leaveEventHook(QEvent *e) {
	_over = Button::None;
	_buttonHover.clear([=] { RpWidget::update(); });
}

} // namespace Window
