// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/video_pip.h"

#include "bridge/bridge.h"
#include "ui/painter.h"
#include "window/viewer_helpers.h"
#include "ui/widgets/buttons.h"
#include "styles/palette.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QtEvents>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoSink>

namespace Window {
namespace {

QPointer<VideoPip> Current;
QRect LastGeometry; // this run: a second video opens where the first was

} // namespace

void VideoPip::Open(not_null<QWidget*> owner, Video video) {
	Close();
	const auto pip = new VideoPip(std::move(video));
	Current = pip;
	connect(owner, &QObject::destroyed, pip, [=] { delete pip; });
	pip->show();
}

void VideoPip::Close() {
	if (const auto pip = Current.data()) {
		Current = nullptr;
		pip->hide();
		pip->deleteLater();
	}
}

// No parent: a tool window of the main one would hide when that minimizes.
VideoPip::VideoPip(Video video)
: _video(std::move(video))
, _image(_video.frame)
, _close(this, st::videoPipClose)
, _enlarge(this, st::videoPipEnlarge)
, _play(this, st::videoPipPlay) {
	setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
	setAttribute(Qt::WA_ShowWithoutActivating);
	setAttribute(Qt::WA_QuitOnClose, false);
	setAttribute(Qt::WA_OpaquePaintEvent);
	setWindowTitle(u"Whatagram video"_q);
	setMouseTracking(true);

	const auto player = _video.player.get();
	connect(player->videoSink(), &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
		if (frame.isValid()) {
			_frame = frame;
			_frameStale = true;
			update();
		}
	});
	connect(player, &QMediaPlayer::playbackStateChanged, this, [=] { updatePlayIcon(); });
	connect(player, &QMediaPlayer::positionChanged, this, [=] {
		if (_controlsShown) {
			update(progressRect());
		}
	});
	connect(player, &QMediaPlayer::errorOccurred, this, [=] { Close(); });

	_close->setClickedCallback([=] { Close(); });
	_close->setToolTip(u"Close"_q);
	_enlarge->setClickedCallback([=] { expand(); });
	_enlarge->setToolTip(u"Back to the viewer"_q);
	_play->setClickedCallback([=] { togglePlay(); });
	updatePlayIcon();
	for (const auto button : { _close.data(), _enlarge.data(), _play.data() }) {
		button->hide();
	}

	const auto screen = QGuiApplication::screenAt(QCursor::pos());
	const auto area = (screen ? screen : QGuiApplication::primaryScreen())->availableGeometry();
	const auto size = sizeForWidth(LastGeometry.isEmpty() ? st::videoPipWidth : LastGeometry.width());
	const auto corner = LastGeometry.isEmpty()
		? QPoint(
			area.right() + 1 - size.width() - st::videoPipMargin,
			area.bottom() + 1 - size.height() - st::videoPipMargin)
		: LastGeometry.topLeft();
	setGeometry(QRect(corner, size));
}

VideoPip::~VideoPip() {
	LastGeometry = geometry();
	if (const auto player = _video.player.get()) {
		player->disconnect(this);
		Bridge::StopStream(_video.stream.get());
		player->stop();
		player->setSourceDevice(nullptr);
	}
	Ui::Whatagram::ReleaseVideoFrame(_frame);
}

double VideoPip::landscapeFactor() const {
	const auto content = _image.isNull() ? QSize(16, 9) : _image.size();
	return std::max(double(content.height()) / std::max(content.width(), 1), 1.);
}

QSize VideoPip::sizeForWidth(int width) const {
	const auto content = _image.isNull() ? QSize(16, 9) : _image.size();
	const auto smallest = int(st::videoPipMinWidth);
	const auto largest = std::max(QGuiApplication::primaryScreen()->availableSize().width() / 2, smallest);
	// A portrait video gets the area of a landscape one, not its width.
	const auto shown = std::clamp(width, smallest, largest) / landscapeFactor();
	const auto ratio = double(content.height()) / std::max(content.width(), 1);
	return QSize(std::max(int(std::lround(shown)), 1), std::max(int(std::lround(shown * ratio)), 1));
}

void VideoPip::updatePlayIcon() {
	const auto playing = (_video.player->playbackState() == QMediaPlayer::PlayingState);
	_play->setIconOverride(
		playing ? &st::videoPipPauseIcon : nullptr,
		playing ? &st::videoPipPauseIcon : nullptr);
	_play->setToolTip(playing ? u"Pause"_q : u"Play"_q);
}

void VideoPip::togglePlay() {
	if (_video.player->playbackState() == QMediaPlayer::PlayingState) {
		_video.player->pause();
	} else {
		_video.player->play();
	}
}

void VideoPip::expand() {
	const auto position = _video.player->position();
	const auto handler = _video.expand;
	Close();
	if (handler) {
		handler(position);
	}
}

void VideoPip::showControls(bool shown) {
	if (_controlsShown == shown) {
		return;
	}
	_controlsShown = shown;
	for (const auto button : { _close.data(), _enlarge.data(), _play.data() }) {
		button->setVisible(shown);
	}
	_controls.start([=] { update(); }, shown ? 0. : 1., shown ? 1. : 0., st::slideWrapDuration);
}

QRect VideoPip::progressRect() const {
	const auto margin = st::videoPipProgressMargin;
	const auto height = st::videoPipProgressArea;
	return QRect(margin, this->height() - height, width() - 2 * margin, height);
}

Qt::Edges VideoPip::edgesAt(QPoint point) const {
	const auto grip = st::videoPipGrip;
	auto result = Qt::Edges();
	if (point.x() < grip) {
		result |= Qt::LeftEdge;
	} else if (point.x() >= width() - grip) {
		result |= Qt::RightEdge;
	}
	if (point.y() < grip) {
		result |= Qt::TopEdge;
	} else if (point.y() >= height() - grip) {
		result |= Qt::BottomEdge;
	}
	return result;
}

void VideoPip::resizeAround(int width, QPoint anchor) {
	const auto size = sizeForWidth(width);
	const auto was = geometry();
	setGeometry(QRect(
		was.x() + (was.width() - size.width()) * anchor.x() / 100,
		was.y() + (was.height() - size.height()) * anchor.y() / 100,
		size.width(),
		size.height()));
}

void VideoPip::paintEvent(QPaintEvent *e) {
	if (std::exchange(_frameStale, false)) {
		const auto was = _image.size();
		_image = _frame.toImage();
		const auto now = _image.size();
		if (was.width() * now.height() != was.height() * now.width()) {
			// The first frame, or another shape than its thumbnail had.
			crl::on_main(this, [=] {
				resizeAround(int(std::lround(std::max(width(), height()))), { 100, 100 });
			});
		}
	}
	auto p = QPainter(this);
	p.fillRect(rect(), Qt::black);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	if (!_image.isNull()) {
		p.drawImage(Viewer::FillRect(rect(), _image.size()), _image);
	}
	const auto opacity = _controls.value(_controlsShown ? 1. : 0.);
	if (opacity <= 0.) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	p.setOpacity(opacity);
	auto dim = QColor(0, 0, 0, 90);
	p.fillRect(rect(), dim);
	const auto area = progressRect();
	const auto thick = st::videoPipProgress;
	const auto line = QRectF(area.x(), area.center().y() - thick / 2., area.width(), thick);
	const auto duration = std::max<qint64>(_video.player->duration(), 1);
	const auto progress = std::clamp(double(_video.player->position()) / duration, 0., 1.);
	p.setPen(Qt::NoPen);
	p.setBrush(st::mediaviewPlaybackInactive);
	p.drawRoundedRect(line, thick / 2., thick / 2.);
	p.setBrush(st::mediaviewPlaybackActive);
	p.drawRoundedRect(QRectF(line.x(), line.y(), line.width() * progress, thick), thick / 2., thick / 2.);
}

void VideoPip::resizeEvent(QResizeEvent *e) {
	const auto skip = st::videoPipButtonSkip;
	_close->moveToRight(skip, skip);
	_enlarge->moveToLeft(skip, skip);
	_play->move((width() - _play->width()) / 2, (height() - _play->height()) / 2);
	update();
}

void VideoPip::seekTo(int x) {
	const auto area = progressRect();
	const auto ratio = std::clamp(double(x - area.x()) / std::max(area.width(), 1), 0., 1.);
	_video.player->setPosition(qint64(ratio * _video.player->duration()));
	update();
}

void VideoPip::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto edges = edgesAt(e->pos())) {
		_resizing = edges;
		_resizeWidth = width();
		_dragFrom = e->globalPosition().toPoint();
	} else if (progressRect().contains(e->pos())) {
		_seeking = true;
		seekTo(e->pos().x());
	} else {
		_dragging = true;
		_dragFrom = e->globalPosition().toPoint() - pos();
	}
}

void VideoPip::mouseMoveEvent(QMouseEvent *e) {
	if (_seeking) {
		seekTo(e->pos().x());
		return;
	} else if (_dragging) {
		move(e->globalPosition().toPoint() - _dragFrom);
		return;
	} else if (_resizing) {
		const auto delta = e->globalPosition().toPoint() - _dragFrom;
		const auto ratio = double(height()) / std::max(width(), 1);
		const auto grown = (_resizing & Qt::RightEdge)
			? delta.x()
			: (_resizing & Qt::LeftEdge)
			? -delta.x()
			: (_resizing & Qt::BottomEdge)
			? int(delta.y() / ratio)
			: int(-delta.y() / ratio);
		resizeAround(
			int(std::lround((_resizeWidth + grown) * landscapeFactor())),
			{ (_resizing & Qt::LeftEdge) ? 100 : 0, (_resizing & Qt::TopEdge) ? 100 : 0 });
		return;
	}
	const auto edges = edgesAt(e->pos());
	const auto horizontal = bool(edges & (Qt::LeftEdge | Qt::RightEdge));
	const auto vertical = bool(edges & (Qt::TopEdge | Qt::BottomEdge));
	const auto falling = bool(edges & Qt::LeftEdge) == bool(edges & Qt::TopEdge);
	setCursor((horizontal && vertical)
		? (falling ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor)
		: horizontal
		? Qt::SizeHorCursor
		: vertical
		? Qt::SizeVerCursor
		: progressRect().contains(e->pos())
		? Qt::PointingHandCursor
		: Qt::ArrowCursor);
}

void VideoPip::mouseReleaseEvent(QMouseEvent *e) {
	_dragging = _seeking = false;
	_resizing = {};
}

void VideoPip::mouseDoubleClickEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		expand();
	}
}

void VideoPip::wheelEvent(QWheelEvent *e) {
	if (const auto delta = e->angleDelta().y()) {
		const auto point = e->position().toPoint();
		resizeAround(
			int(std::lround(width() * landscapeFactor() * (delta > 0 ? 1.1 : 1. / 1.1))),
			{ point.x() * 100 / std::max(width(), 1), point.y() * 100 / std::max(height(), 1) });
	}
}

void VideoPip::enterEventHook(QEnterEvent *e) {
	showControls(true);
}

void VideoPip::leaveEventHook(QEvent *e) {
	showControls(false);
}

} // namespace Window
