// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/media_view.h"

#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/toast/toast.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtGui/QtEvents>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimediaWidgets/QVideoWidget>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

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
, _message(message)
, _bytes(core->mediaBytes(chat, message.id))
, _closeButton(this, st::mediaViewClose)
, _saveButton(this, st::mediaViewSave)
, _playButton(this, st::mediaViewPlay) {
	setMouseTracking(true);
	_closeButton->setClickedCallback([=] { close(); });
	_saveButton->setClickedCallback([=] { save(); });
	_playButton->setClickedCallback([=] { togglePlay(); });

	if (isVideo()) {
		_buffer.setData(_bytes);
		_buffer.open(QIODevice::ReadOnly);
		_player = std::make_unique<QMediaPlayer>();
		_audio = new QAudioOutput(_player.get());
		_player->setAudioOutput(_audio);
		_video = new QVideoWidget(this);
		_video->setAttribute(Qt::WA_TransparentForMouseEvents);
		_player->setVideoOutput(_video);
		// The mime type tells FFmpeg the container; the data stays in memory.
		const auto mime = _message.media ? _message.media->mime : QString();
		_player->setSourceDevice(&_buffer, QUrl(u"telezap:media."_q + (mime.contains(u"webm"_q) ? u"webm"_q : u"mp4"_q)));
		_video->show();
		connect(_player.get(), &QMediaPlayer::positionChanged, this, [=] { update(barRect()); });
		connect(_player.get(), &QMediaPlayer::playbackStateChanged, this, [=](QMediaPlayer::PlaybackState state) {
			_playButton->setIconOverride(
				(state == QMediaPlayer::PlayingState) ? &st::mediaViewPauseIcon : nullptr,
				(state == QMediaPlayer::PlayingState) ? &st::mediaViewPauseIcon : nullptr);
		});
		connect(_player.get(), &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &text) {
			Ui::Toast::Show(parentWidget(), u"Could not play this video: "_q + text);
		});
		_player->play();
	} else {
		_image.loadFromData(_bytes);
		_playButton->hide();
	}
	setGeometry(parent->rect());
	show();
	raise();
	setFocus();
}

MediaView::~MediaView() {
	if (_player) {
		_player->stop();
	}
}

bool MediaView::isVideo() const {
	return _message.media && _message.media->kind == Bridge::Kind::Video;
}

QRect MediaView::barRect() const {
	return isVideo()
		? QRect(0, height() - st::mediaViewBarHeight, width(), st::mediaViewBarHeight)
		: QRect();
}

QRect MediaView::seekRect() const {
	const auto bar = barRect();
	const auto left = st::mediaViewBarHeight + 8;
	const auto right = 120;
	return QRect(bar.x() + left, bar.y() + bar.height() / 2 - 10, bar.width() - left - right, 20);
}

QRect MediaView::contentRect() const {
	const auto margin = st::mediaViewMargin;
	const auto area = rect().marginsRemoved({ margin, margin, margin, margin + barRect().height() });
	auto size = !_image.isNull()
		? _image.size()
		: (_message.media && _message.media->width > 0)
		? QSize(_message.media->width, _message.media->height)
		: QSize(16, 9);
	size = size.scaled(area.size(), Qt::KeepAspectRatio);
	if (!_image.isNull() && _image.width() <= area.width() && _image.height() <= area.height()) {
		size = _image.size(); // never upscale photos
	}
	return QRect(
		area.x() + (area.width() - size.width()) / 2,
		area.y() + (area.height() - size.height()) / 2,
		size.width(),
		size.height());
}

void MediaView::resizeEvent(QResizeEvent *e) {
	_closeButton->moveToRight(0, 0);
	_saveButton->moveToRight(_closeButton->width(), 0);
	if (_video) {
		_video->setGeometry(contentRect());
	}
	if (isVideo()) {
		const auto bar = barRect();
		_playButton->move(bar.x() + 4, bar.y() + (bar.height() - _playButton->height()) / 2);
	}
}

void MediaView::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::mediaViewBg);
	if (!_image.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		p.drawImage(contentRect(), _image);
	} else if (!isVideo()) {
		p.setPen(st::mediaViewFg);
		p.drawText(rect(), Qt::AlignCenter, u"This file cannot be shown here."_q);
	}
	if (isVideo() && _player) {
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
			QRect(seek.right() + 12, barRect().y(), 110, barRect().height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			text);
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

void MediaView::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (isVideo() && seekRect().contains(e->pos())) {
		_seeking = true;
		seekTo(e->pos().x());
	} else if (isVideo() && contentRect().contains(e->pos())) {
		togglePlay();
	} else if (!contentRect().contains(e->pos()) && !barRect().contains(e->pos())) {
		// tdesktop: a click on the dark area closes the viewer.
		close();
	}
}

void MediaView::mouseMoveEvent(QMouseEvent *e) {
	if (_seeking) {
		seekTo(e->pos().x());
	}
}

void MediaView::mouseReleaseEvent(QMouseEvent *e) {
	_seeking = false;
}

void MediaView::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if (e->key() == Qt::Key_Space) {
		togglePlay();
	} else if (e->matches(QKeySequence::Save)) {
		save();
	}
}

void MediaView::save() {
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
	if (_player) {
		_player->stop();
	}
	hide();
	deleteLater();
}

} // namespace Window
