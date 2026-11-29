// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/media_view.h"

#include "ui/helpers.h"
#include "ui/sticker_player.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/toast/toast.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QtEvents>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimediaWidgets/QVideoWidget>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

constexpr auto kMinZoom = 0.05;
constexpr auto kMaxZoom = 8.;
constexpr auto kZoomStep = 1.25;
constexpr auto kSpeeds = std::array{ 1., 1.5, 2. };

QString FormatTime(qint64 ms) {
	const auto s = ms / 1000;
	return u"%1:%2"_q.arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
}

} // namespace

MediaView::MediaView(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	const Bridge::Message &message)
: RpWidget(parent)
, _core(core)
, _chat(chat)
, _ids(core->chatMediaIds(chat))
, _message(message)
, _closeButton(this, st::mediaViewClose)
, _saveButton(this, st::mediaViewSave)
, _copyButton(this, st::mediaViewCopy)
, _faveButton(this, st::mediaViewFave)
, _forwardButton(this, st::mediaViewForward)
, _rotateButton(this, st::mediaViewRotate)
, _playButton(this, st::mediaViewPlay)
, _volumeButton(this, st::mediaViewVolume)
, _fullscreenButton(this, st::mediaViewFullscreen) {
	setMouseTracking(true);
	_closeButton->setClickedCallback([=] { close(); });
	_saveButton->setClickedCallback([=] { save(); });
	_copyButton->setClickedCallback([=] { copy(); });
	_faveButton->setClickedCallback([=] { toggleFavorite(); });
	_stickerTimer.setInterval(16);
	connect(&_stickerTimer, &QTimer::timeout, [=] {
		if (_sticker && _sticker->advance(crl::now())) {
			_image = _sticker->frame();
			update();
		}
	});
	_forwardButton->setClickedCallback([=] {
		const auto id = _message.id;
		close();
		_forwardRequests.fire({ _chat, id });
	});
	_rotateButton->setClickedCallback([=] { rotate(); });
	_playButton->setClickedCallback([=] { togglePlay(); });
	_volumeButton->setClickedCallback([=] { toggleMute(); });
	_fullscreenButton->setClickedCallback([=] { toggleFullscreen(); });

	// A downloading item appears once it is in the cache.
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &update) {
		if (update.chat == _chat && _loading && update.ids.contains(_message.id)) {
			loadCurrent();
		}
	}, lifetime());

	_index = int(_ids.indexOf(message.id));
	if (_index < 0) {
		_ids = QStringList{ message.id };
		_index = 0;
	}
	setGeometry(parent->rect());
	show();
	raise();
	setFocus();
	showIndex(_index);
	_shownAnimation.start([=] { update(); }, 0., 1., 200, anim::easeOutCirc);
}

MediaView::~MediaView() {
	clearMedia();
}

rpl::producer<std::pair<QString, QString>> MediaView::forwardRequests() const {
	return _forwardRequests.events();
}

void MediaView::clearMedia() {
	if (_player) {
		_player->stop();
		_player->setSourceDevice(nullptr);
	}
	_stream.reset();
	if (_video) {
		_video->hide();
	}
	_bytes.clear();
	_image = QImage();
	_thumbnail = QImage();
	_stickerTimer.stop();
	_sticker.reset();
}

void MediaView::showIndex(int index) {
	if (index < 0 || index >= _ids.size()) {
		return;
	}
	clearMedia();
	_index = index;
	_zoom = 0.;
	_pan = {};
	_rotation = 0;
	const auto rows = _core->messagesById(_chat, { _ids[index] });
	if (rows.empty() || !rows.front().media) {
		// Deleted meanwhile: drop it from the gallery.
		_ids.removeAt(index);
		if (_ids.isEmpty()) {
			close();
		} else {
			showIndex(std::min(index, int(_ids.size()) - 1));
		}
		return;
	}
	_message = rows.front();
	loadCurrent();
}

void MediaView::loadCurrent() {
	const auto &media = *_message.media;
	if (!media.cached) {
		// tdesktop: the preview, blurred, while the original downloads.
		_loading = true;
		_thumbnail.loadFromData(media.thumbnail);
		if (!_thumbnail.isNull()) {
			_thumbnail = _thumbnail.scaled(_thumbnail.size() / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
				.scaled(_thumbnail.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		}
		_core->downloadMedia(_chat, _message.id);
		resizeEvent(nullptr);
		update();
		return;
	}
	// Called again by messagesChanged: refresh the cached flag first.
	if (_loading) {
		const auto rows = _core->messagesById(_chat, { _message.id });
		if (rows.empty() || !rows.front().media || !rows.front().media->cached) {
			return;
		}
		_message = rows.front();
	}
	_loading = false;
	if (isVideo()) {
		if (!_player) {
			_player = std::make_unique<QMediaPlayer>();
			_audio = new QAudioOutput(_player.get());
			_player->setAudioOutput(_audio);
			_video = new QVideoWidget(this);
			_video->setAttribute(Qt::WA_TransparentForMouseEvents);
			_player->setVideoOutput(_video);
			connect(_player.get(), &QMediaPlayer::positionChanged, this, [=] { update(barRect()); });
			connect(_player.get(), &QMediaPlayer::playbackStateChanged, this, [=](QMediaPlayer::PlaybackState state) {
				const auto playing = (state == QMediaPlayer::PlayingState);
				_playButton->setIconOverride(
					playing ? &st::mediaViewPauseIcon : nullptr,
					playing ? &st::mediaViewPauseIcon : nullptr);
			});
			connect(_player.get(), &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &text) {
				Ui::Toast::Show(parentWidget(), u"Could not play this video: "_q + text);
			});
		}
		_stream = _core->openMediaStream(_chat, _message.id);
		if (!_stream) {
			Ui::Toast::Show(parentWidget(), u"Could not open this video."_q);
			return;
		}
		// The mime type tells FFmpeg the container.
		const auto mime = _message.media->mime;
		_player->setSourceDevice(_stream.get(), QUrl(u"telezap:media."_q + (mime.contains(u"webm"_q) ? u"webm"_q : u"mp4"_q)));
		if (_player->pitchCompensationAvailability()
			!= QMediaPlayer::PitchCompensationAvailability::Unavailable) {
			_player->setPitchCompensation(true);
		}
		_player->setPlaybackRate(_speed);
		_video->show();
		_player->play();
	} else {
		_bytes = _core->mediaBytes(_chat, _message.id);
		_image.loadFromData(_bytes);
		if (isSticker()) {
			// Animated (and Lottie) stickers play, at a large size.
			const auto side = 512;
			auto player = std::make_unique<Ui::Telezap::StickerPlayer>(_bytes, QSize(side, side));
			if (player->animated() || player->lottie()) {
				_image = player->frame();
				_image.setDevicePixelRatio(1.);
				_sticker = std::move(player);
				if (_sticker->animated()) {
					_stickerTimer.start();
				}
			}
		}
	}
	resizeEvent(nullptr);
	update();
}

bool MediaView::isSticker() const {
	return _message.media && _message.media->kind == Bridge::Kind::Sticker;
}

void MediaView::updateFaveButton() {
	const auto favorite = isSticker() && _core->stickerIsFavorite(_chat, _message.id);
	_faveButton->setIconOverride(
		favorite ? &st::mediaViewUnfaveIcon : nullptr,
		favorite ? &st::mediaViewUnfaveIcon : nullptr);
}

void MediaView::toggleFavorite() {
	if (!isSticker()) {
		return;
	}
	const auto favorite = _core->stickerIsFavorite(_chat, _message.id);
	_core->setFavoriteSticker(_chat, _message.id, !favorite);
	Ui::Toast::Show(parentWidget(), favorite ? u"Removed from favorites."_q : u"Added to favorites."_q);
	// The store answers on the core thread: show the new state now.
	_faveButton->setIconOverride(
		favorite ? nullptr : &st::mediaViewUnfaveIcon,
		favorite ? nullptr : &st::mediaViewUnfaveIcon);
}

bool MediaView::isVideo() const {
	return _message.media && _message.media->kind == Bridge::Kind::Video;
}

bool MediaView::zoomed() const {
	return _zoom > 0.;
}

QRect MediaView::barRect() const {
	return (isVideo() && !_loading)
		? QRect(0, height() - st::mediaViewBarHeight, width(), st::mediaViewBarHeight)
		: QRect();
}

QRect MediaView::speedRect() const {
	const auto bar = barRect();
	const auto w = st::semiboldFont->width(u"1.5X"_q) + 16;
	return QRect(_volumeButton->x() - w, bar.y(), w, bar.height());
}

QRect MediaView::seekRect() const {
	const auto bar = barRect();
	const auto left = _playButton->x() + _playButton->width() + 8;
	const auto right = speedRect().x() - 110;
	return QRect(left, bar.y() + bar.height() / 2 - 10, std::max(right - left, 0), 20);
}

QRect MediaView::fitRect() const {
	const auto margin = st::mediaViewMargin;
	const auto area = rect().marginsRemoved({ margin, st::mediaViewBarHeight, margin, std::max(margin, barRect().height()) });
	const auto &shown = !_image.isNull() ? _image : _thumbnail;
	auto size = !_image.isNull()
		? _image.size()
		: (_message.media && _message.media->width > 0)
		? QSize(_message.media->width, _message.media->height)
		: !shown.isNull()
		? shown.size()
		: QSize(16, 9);
	if (_image.isNull() && (_rotation % 180)) {
		size.transpose();
	}
	if (!_image.isNull() && _image.width() <= area.width() && _image.height() <= area.height()) {
		// Never upscale photos when fitting.
	} else {
		size = size.scaled(area.size(), Qt::KeepAspectRatio);
	}
	return QRect(
		area.x() + (area.width() - size.width()) / 2,
		area.y() + (area.height() - size.height()) / 2,
		size.width(),
		size.height());
}

QRect MediaView::imageRect() const {
	if (!zoomed() || _image.isNull()) {
		return fitRect();
	}
	const auto size = QSizeF(_image.size()) * _zoom;
	const auto center = QPointF(rect().center()) + _pan;
	return QRectF(center - QPointF(size.width() / 2, size.height() / 2), size).toRect();
}

QRect MediaView::navRect(Nav nav) const {
	if (nav == Nav::None
		|| (nav == Nav::Previous && _index <= 0)
		|| (nav == Nav::Next && _index + 1 >= _ids.size())) {
		return QRect();
	}
	const auto top = st::mediaViewBarHeight;
	const auto bottom = height() - std::max(st::mediaViewBarHeight, barRect().height());
	const auto w = st::mediaViewNavWidth;
	return QRect(nav == Nav::Previous ? 0 : width() - w, top, w, std::max(bottom - top, 0));
}

MediaView::Nav MediaView::navAt(QPoint point) const {
	for (const auto nav : { Nav::Previous, Nav::Next }) {
		if (navRect(nav).contains(point)) {
			return nav;
		}
	}
	return Nav::None;
}

void MediaView::resizeEvent(QResizeEvent *e) {
	// Top right, as tdesktop: forward, copy, rotate, save, close.
	auto right = 0;
	_faveButton->setVisible(isSticker());
	for (const auto button : { _closeButton.data(), _saveButton.data(), _faveButton.data(), _rotateButton.data(), _copyButton.data(), _forwardButton.data() }) {
		if (button->isHidden() && button == _faveButton.data()) {
			continue;
		}
		button->moveToRight(right, 0);
		right += button->width();
	}
	updateFaveButton();
	const auto photo = !isVideo();
	_rotateButton->setVisible(photo && !isSticker() && !_image.isNull());
	_copyButton->setVisible(photo && !_image.isNull());
	const auto video = isVideo() && !_loading;
	_playButton->setVisible(video);
	_volumeButton->setVisible(video);
	_fullscreenButton->setVisible(video);
	if (_video) {
		_video->setVisible(video);
		_video->setGeometry(fitRect());
	}
	if (video) {
		const auto bar = barRect();
		const auto y = bar.y() + (bar.height() - _playButton->height()) / 2;
		_playButton->move(bar.x() + 4, y);
		_fullscreenButton->moveToRight(4, y);
		_volumeButton->moveToRight(4 + _fullscreenButton->width(), y);
	}
	update();
}

void MediaView::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto shown = _shownAnimation.value(_closing ? 0. : 1.);
	p.setOpacity(shown);
	p.fillRect(rect(), st::mediaViewBg);
	if (!_image.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		if (shown < 1.) {
			// Grows into place while it fades in (and back out).
			const auto center = QRectF(imageRect()).center();
			const auto scale = 0.9 + 0.1 * shown;
			p.save();
			p.translate(center);
			p.scale(scale, scale);
			p.translate(-center);
			p.drawImage(imageRect(), _image);
			p.restore();
		} else {
			p.drawImage(imageRect(), _image);
		}
	} else if (_loading) {
		const auto r = fitRect();
		if (!_thumbnail.isNull()) {
			auto hq = PainterHighQualityEnabler(p);
			p.drawImage(r, _thumbnail);
		}
		// Busy circle in the middle until the original arrives.
		auto hq = PainterHighQualityEnabler(p);
		const auto size = 54;
		const auto circle = QRect(r.center().x() - size / 2, r.center().y() - size / 2, size, size);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 120));
		p.drawEllipse(circle);
		auto pen = QPen(st::mediaViewFg->c, 3);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto angle = int((QDateTime::currentMSecsSinceEpoch() / 3) % 360);
		p.drawArc(circle.marginsRemoved({ 10, 10, 10, 10 }), -angle * 16, 100 * 16);
		QTimer::singleShot(16, this, [=] { if (_loading) update(); });
	} else if (!isVideo()) {
		p.setPen(st::mediaViewFg);
		p.drawText(rect(), Qt::AlignCenter, u"This file cannot be shown here."_q);
	}

	// Who sent it and when (top left), and where we are (top middle).
	const auto name = _message.fromMe
		? u"You"_q
		: !_message.senderName.isEmpty()
		? _message.senderName
		: Ui::Telezap::FallbackTitle(_message.sender);
	const auto when = QLocale().toString(QDateTime::fromSecsSinceEpoch(_message.ts), QLocale::ShortFormat);
	p.setFont(st::mediaViewTitleFont);
	p.setPen(st::mediaViewFg);
	p.drawText(16, 12 + st::mediaViewTitleFont->ascent, name);
	p.setFont(st::normalFont);
	p.setPen(QColor(255, 255, 255, 150));
	p.drawText(16, 12 + st::mediaViewTitleFont->height + 2 + st::normalFont->ascent, when);
	if (_ids.size() > 1) {
		p.setFont(st::mediaViewTitleFont);
		p.setPen(st::mediaViewFg);
		p.drawText(
			QRect(0, 0, width(), st::mediaViewBarHeight),
			Qt::AlignCenter,
			u"%1 of %2"_q.arg(_index + 1).arg(_ids.size()));
	}

	// Previous / next: arrows on the side being hovered.
	for (const auto nav : { Nav::Previous, Nav::Next }) {
		const auto r = navRect(nav);
		if (r.isEmpty() || _overNav != nav) {
			continue;
		}
		p.fillRect(r, QColor(255, 255, 255, 14));
		const auto &icon = (nav == Nav::Previous) ? st::mediaViewPrevIcon : st::mediaViewNextIcon;
		icon.paint(p, r.x() + (r.width() - icon.width()) / 2, r.y() + (r.height() - icon.height()) / 2, width());
	}

	if (isVideo() && _player && !_loading) {
		const auto seek = seekRect();
		const auto duration = std::max<qint64>(_player->duration(), 1);
		const auto progress = double(_player->position()) / duration;
		const auto line = QRect(seek.x(), seek.center().y() - 2, seek.width(), 4);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, 70));
		p.drawRoundedRect(line, 2, 2);
		p.setBrush(st::mediaViewFg);
		p.drawRoundedRect(QRect(line.x(), line.y(), int(line.width() * progress), line.height()), 2, 2);
		p.drawEllipse(QPoint(line.x() + int(line.width() * progress), line.center().y()), 6, 6);
		p.setFont(st::normalFont);
		p.setPen(st::mediaViewFg);
		const auto text = FormatTime(_player->position()) + u" / "_q + FormatTime(_player->duration());
		p.drawText(
			QRect(seek.right() + 12, barRect().y(), 100, barRect().height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			text);
		p.setFont(st::semiboldFont);
		p.setPen(_speed != 1. ? st::mediaViewFg->c : QColor(255, 255, 255, 150));
		p.drawText(speedRect(), Qt::AlignCenter, (_speed == 1.5) ? u"1.5X"_q : (_speed == 2.) ? u"2X"_q : u"1X"_q);
	}
}

void MediaView::setZoom(double zoom, QPointF around) {
	if (_image.isNull()) {
		return;
	}
	const auto before = imageRect();
	const auto fitScale = double(fitRect().width()) / std::max(_image.width(), 1);
	zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
	if (std::abs(zoom - fitScale) < 0.01) {
		_zoom = 0.;
		_pan = {};
		update();
		return;
	}
	// Keep the point under the cursor where it is.
	const auto old = zoomed() ? _zoom : fitScale;
	const auto ratio = zoom / old;
	const auto center = QPointF(before.center());
	const auto newCenter = around + (center - around) * ratio;
	_zoom = zoom;
	_pan = newCenter - QPointF(rect().center());
	update();
}

void MediaView::step(int delta) {
	const auto next = _index + delta;
	if (next >= 0 && next < _ids.size()) {
		showIndex(next);
	}
}

void MediaView::togglePlay() {
	if (!_player) {
		return;
	}
	if (_player->playbackState() == QMediaPlayer::PlayingState) {
		_player->pause();
	} else {
		_player->play();
	}
}

void MediaView::seekTo(int x) {
	const auto seek = seekRect();
	const auto ratio = std::clamp(double(x - seek.x()) / std::max(seek.width(), 1), 0., 1.);
	_player->setPosition(qint64(ratio * _player->duration()));
	update(barRect());
}

void MediaView::cycleSpeed() {
	const auto i = ranges::find(kSpeeds, _speed);
	_speed = (i == kSpeeds.end() || i + 1 == kSpeeds.end()) ? kSpeeds.front() : *(i + 1);
	if (_player) {
		_player->setPlaybackRate(_speed);
	}
	update(barRect());
}

void MediaView::toggleMute() {
	if (!_audio) {
		return;
	}
	_audio->setMuted(!_audio->isMuted());
	_volumeButton->setIconOverride(
		_audio->isMuted() ? &st::mediaViewVolumeOffIcon : nullptr,
		_audio->isMuted() ? &st::mediaViewVolumeOffIcon : nullptr);
}

void MediaView::toggleFullscreen() {
	const auto w = window();
	if (w->isFullScreen()) {
		w->showNormal();
		_madeFullscreen = false;
	} else {
		w->showFullScreen();
		_madeFullscreen = true;
	}
	_fullscreenButton->setIconOverride(
		_madeFullscreen ? &st::mediaViewMinimizeIcon : nullptr,
		_madeFullscreen ? &st::mediaViewMinimizeIcon : nullptr);
	// The overlay follows the window's new size.
	QTimer::singleShot(0, this, [=] { setGeometry(parentWidget()->rect()); });
}

void MediaView::rotate() {
	if (_image.isNull()) {
		return;
	}
	// tdesktop: rotate counter-clockwise by 90 degrees.
	_rotation = (_rotation + 270) % 360;
	_image = _image.transformed(QTransform().rotate(-90));
	_zoom = 0.;
	_pan = {};
	update();
}

void MediaView::copy() {
	if (!_image.isNull()) {
		QGuiApplication::clipboard()->setImage(_image);
		Ui::Toast::Show(parentWidget(), u"Photo copied to clipboard."_q);
	}
}

void MediaView::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	if (isVideo() && !_loading && seekRect().contains(pos)) {
		_seeking = true;
		seekTo(pos.x());
	} else if (isVideo() && !_loading && speedRect().contains(pos)) {
		cycleSpeed();
	} else if (const auto nav = navAt(pos); nav != Nav::None && !imageRect().contains(pos)) {
		step(nav == Nav::Previous ? -1 : 1);
	} else if (zoomed() && imageRect().contains(pos)) {
		_panning = true;
		_panStart = pos;
		_panFrom = _pan;
		setCursor(style::cur_pointer);
	} else if (isVideo() && fitRect().contains(pos)) {
		togglePlay();
	} else if (!imageRect().contains(pos) && !barRect().contains(pos) && pos.y() > st::mediaViewBarHeight) {
		// tdesktop: a click on the dark area closes the viewer.
		close();
	}
}

void MediaView::mouseMoveEvent(QMouseEvent *e) {
	if (_seeking) {
		seekTo(e->pos().x());
		return;
	} else if (_panning) {
		_pan = _panFrom + QPointF(e->pos() - _panStart);
		update();
		return;
	}
	const auto nav = navAt(e->pos());
	if (_overNav != nav) {
		_overNav = nav;
		update();
	}
	const auto clickable = (nav != Nav::None)
		|| (isVideo() && (seekRect().contains(e->pos()) || speedRect().contains(e->pos())));
	setCursor(clickable ? style::cur_pointer : style::cur_default);
}

void MediaView::mouseReleaseEvent(QMouseEvent *e) {
	_seeking = false;
	if (_panning) {
		_panning = false;
		setCursor(style::cur_default);
	}
}

void MediaView::mouseDoubleClickEvent(QMouseEvent *e) {
	// Fit <-> actual size (or twice the fit for small photos).
	if (_image.isNull() || !imageRect().contains(e->pos())) {
		return;
	}
	const auto fitScale = double(fitRect().width()) / std::max(_image.width(), 1);
	if (zoomed()) {
		_zoom = 0.;
		_pan = {};
		update();
	} else {
		setZoom(fitScale < 1. ? 1. : fitScale * 2., QPointF(rect().center()));
	}
}

void MediaView::wheelEvent(QWheelEvent *e) {
	if (_image.isNull()) {
		return;
	}
	const auto delta = e->angleDelta().y();
	if (!delta) {
		return;
	}
	// tdesktop: Ctrl+wheel zooms (around the middle of the screen); the
	// plain wheel scrolls a zoomed photo, otherwise goes to the
	// previous / next item.
	if (e->modifiers() & Qt::ControlModifier) {
		const auto current = zoomed() ? _zoom : double(fitRect().width()) / std::max(_image.width(), 1);
		setZoom(delta > 0 ? current * kZoomStep : current / kZoomStep, QPointF(rect().center()));
		return;
	}
	const auto shown = imageRect();
	if (zoomed() && (shown.height() > height() || shown.width() > width())) {
		_pan += QPointF(e->angleDelta().x(), delta) / 2.;
		update();
		return;
	}
	_wheelAccumulated += delta;
	if (std::abs(_wheelAccumulated) >= 120) {
		const auto direction = (_wheelAccumulated > 0) ? -1 : 1;
		_wheelAccumulated = 0;
		step(direction);
	}
}

void MediaView::leaveEventHook(QEvent *e) {
	if (_overNav != Nav::None) {
		_overNav = Nav::None;
		update();
	}
}

void MediaView::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if (key == Qt::Key_Escape) {
		if (_madeFullscreen) {
			toggleFullscreen();
		} else {
			close();
		}
	} else if (key == Qt::Key_Left || key == Qt::Key_PageUp) {
		step(-1);
	} else if (key == Qt::Key_Right || key == Qt::Key_PageDown) {
		step(1);
	} else if (key == Qt::Key_Space) {
		togglePlay();
	} else if (key == Qt::Key_M) {
		toggleMute();
	} else if (key == Qt::Key_F && isVideo()) {
		toggleFullscreen();
	} else if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
		const auto current = zoomed() ? _zoom : double(fitRect().width()) / std::max(_image.width(), 1);
		setZoom(current * kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_Minus) {
		const auto current = zoomed() ? _zoom : double(fitRect().width()) / std::max(_image.width(), 1);
		setZoom(current / kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_0) {
		_zoom = 0.;
		_pan = {};
		update();
	} else if (e->matches(QKeySequence::Copy)) {
		copy();
	} else if (e->matches(QKeySequence::Save)) {
		save();
	}
}

void MediaView::save() {
	if (_bytes.isEmpty()) {
		_bytes = _core->mediaBytes(_chat, _message.id); // videos stream
	}
	if (_bytes.isEmpty()) {
		return;
	}
	const auto media = _message.media;
	auto name = (media && !media->fileName.isEmpty())
		? media->fileName
		: isVideo()
		? u"video.mp4"_q
		: u"photo.jpg"_q;
	const auto folder = QStandardPaths::writableLocation(isVideo()
		? QStandardPaths::MoviesLocation
		: QStandardPaths::PicturesLocation);
	const auto path = QFileDialog::getSaveFileName(this, u"Save As"_q, folder + u'/' + name);
	if (path.isEmpty()) {
		return;
	}
	auto file = QFile(path);
	if (!file.open(QIODevice::WriteOnly) || file.write(_bytes) != _bytes.size()) {
		Ui::Toast::Show(parentWidget(), u"Could not save the file."_q);
		return;
	}
	Ui::Toast::Show(parentWidget(), u"Saved to "_q + QFileInfo(path).fileName());
}

void MediaView::close() {
	if (_closing) {
		return;
	}
	_closing = true;
	if (_player) {
		_player->stop();
	}
	if (_madeFullscreen) {
		window()->showNormal();
		_madeFullscreen = false;
	}
	setAttribute(Qt::WA_TransparentForMouseEvents);
	// Controls go at once; the picture and the dimming fade out.
	for (const auto child : findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
		child->hide();
	}
	const auto from = _shownAnimation.value(1.);
	_shownAnimation.start([=] {
		update();
		if (!_shownAnimation.animating()) {
			hide();
			deleteLater();
		}
	}, from, 0., 160);
}

} // namespace Window
