// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/media_view.h"

#include "window/auto_download.h"
#include "settings/settings_preferences.h"
#include "media/audio_output.h"
#include "media/playback.h"

#include "core/application.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/sticker_player.h"
#include "ui/wa_markup.h"
#include "ui/painter.h"
#include "ui/platform/win/ui_window_title_win.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "window/feedback.h"
#include "window/settings_box.h"
#include "window/video_pip.h"
#include "window/viewer_helpers.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QMimeDatabase>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QtEvents>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QToolTip>
#include <crl/crl_async.h>
#include <crl/crl_on_main.h>
#include <QtCore/QPointer>

namespace Window {
namespace {

constexpr auto kMinZoom = 0.05;
constexpr auto kMaxZoom = 8.;
constexpr auto kZoomStep = 1.25;
constexpr auto kSeekThrottle = crl::time(120);
constexpr auto kBufferingDelay = crl::time(300);
// Enough for a player to find its way around the file.
constexpr auto kArrivingMinBytes = int64_t(384 * 1024);
constexpr auto kArrivingRetry = crl::time(700);
constexpr auto kArrivingAttempts = 6;
constexpr auto kArrowSeek = qint64(5000);
constexpr auto kLetterSeek = qint64(10000);
constexpr auto kVolumeStep = 0.05;
// Shorter videos always start over; longer ones go on where they were
// left, unless that was at the very start or end.
constexpr auto kResumeMinDuration = qint64(30000);
constexpr auto kResumeSkipEdge = qint64(5000);
constexpr auto kDecodeAsideBytes = 512 * 1024; // larger photos take a while
constexpr auto kStripWindow = 6;
constexpr auto kMediaWindow = 24;
constexpr auto kRefillThreshold = kStripWindow + 2;

std::unique_ptr<QMediaPlayer> WarmVideoPlayer;
std::map<QString, qint64> VideoPositions; // by message id, this run

[[nodiscard]] std::unique_ptr<QMediaPlayer> TakeWarmVideoPlayer() {
	static const auto registered = [] {
		QObject::connect(qApp, &QCoreApplication::aboutToQuit, [] {
			WarmVideoPlayer.reset();
		});
		return true;
	}();
	Q_UNUSED(registered);
	return std::move(WarmVideoPlayer);
}

void ReturnWarmVideoPlayer(std::unique_ptr<QMediaPlayer> player) {
	if (!player || WarmVideoPlayer) {
		return;
	}
	Bridge::StopStream(const_cast<QIODevice*>(player->sourceDevice()));
	player->stop();
	player->setSourceDevice(nullptr);
	player->disconnect();
	if (const auto sink = player->videoSink()) {
		sink->disconnect();
	}
	WarmVideoPlayer = std::move(player);
}

Core::SettingsFile MediaSettings() {
	return Core::SettingsFile();
}

} // namespace

MediaView::MediaView(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	const Bridge::Message &message,
	uint32_t categoryMask)
: RpWidget(parent)
, _core(core)
, _chat(chat)
, _categoryMask(categoryMask)
, _message(message)
, _closeButton(this, st::mediaViewClose)
, _deleteButton(this, st::mediaViewDelete)
, _saveButton(this, st::mediaViewSave)
, _showInChatButton(this, st::mediaViewShowInChat)
, _copyButton(this, st::mediaViewCopy)
, _faveButton(this, st::mediaViewFave)
, _forwardButton(this, st::mediaViewForward)
, _rotateButton(this, st::mediaViewRotate)
, _playButton(this, st::mediaViewPlay)
, _volumeButton(this, st::mediaViewVolume)
, _pipButton(this, st::mediaViewPip)
, _fullscreenButton(this, st::mediaViewFullscreen) {
	setMouseTracking(true);
	loadSettings();
	// A soft disc fades in behind the button under the pointer.
	for (auto i = 0; i != int(hoverButtons().size()); ++i) {
		const auto button = hoverButtons()[i];
		button->events() | rpl::on_next([=](not_null<QEvent*> e) {
			const auto repaint = [=] { update(button->geometry()); };
			if (e->type() == QEvent::Enter) {
				_buttonHover.setOver(i, repaint);
			} else if (e->type() == QEvent::Leave || e->type() == QEvent::Hide) {
				if (_buttonHover.value(i) > 0.) {
					_buttonHover.clear(repaint);
				}
			}
		}, button->lifetime());
	}
	_closeButton->setClickedCallback([=] { close(); });
	_closeButton->setToolTip(u"Close (Esc)"_q);
	_deleteButton->setClickedCallback([=] { deleteCurrent(); });
	_deleteButton->setToolTip(u"Delete"_q);
	_saveButton->setClickedCallback([=] { save(); });
	_saveButton->setToolTip(u"Save as (Ctrl+S)"_q);
	_showInChatButton->setClickedCallback([=] {
		const auto id = _message.id;
		close();
		_showInChatRequests.fire({ _chat, id });
	});
	_showInChatButton->setToolTip(u"Show in chat"_q);
	_copyButton->setClickedCallback([=] { copy(); });
	_copyButton->setToolTip(u"Copy photo (Ctrl+C)"_q);
	_faveButton->setClickedCallback([=] { toggleFavorite(); });
	_faveButton->setToolTip(u"Favorite sticker"_q);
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
	_forwardButton->setToolTip(u"Forward"_q);
	_rotateButton->setClickedCallback([=] { rotate(); });
	_rotateButton->setToolTip(u"Rotate (R)"_q);
	_playButton->setClickedCallback([=] { togglePlay(); });
	_playButton->setToolTip(u"Play / Pause (Space)"_q);
	_volumeButton->setClickedCallback([=] { toggleMute(); });
	_volumeButton->setToolTip(u"Mute / Unmute (M)"_q);
	_pipButton->setClickedCallback([=] { openPictureInPicture(); });
	_pipButton->setToolTip(u"Picture in picture (P)"_q);
	_fullscreenButton->setClickedCallback([=] { toggleFullscreen(); });
	_fullscreenButton->setToolTip(u"Fullscreen (F)"_q);

	_controlsHideTimer.setSingleShot(true);
	_controlsHideTimer.setInterval(2600);
	connect(&_controlsHideTimer, &QTimer::timeout, this, [=] {
		updateControlsVisibility();
	});
	_seekThrottle.setSingleShot(true);
	_seekThrottle.setInterval(kSeekThrottle);
	connect(&_seekThrottle, &QTimer::timeout, this, [=] { applySeek(); });
	_bufferingTimer.setSingleShot(true);
	_bufferingTimer.setInterval(kBufferingDelay);
	connect(&_bufferingTimer, &QTimer::timeout, this, [=] {
		_videoBuffering = true;
		update(fitRect());
	});
	_zoomBadgeTimer.setSingleShot(true);
	_zoomBadgeTimer.setInterval(1200);
	connect(&_zoomBadgeTimer, &QTimer::timeout, this, [=] {
		_showZoomBadge = false;
		update();
	});
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		const auto avatarId = _message.fromMe ? _core->myJid() : _message.sender;
		if (jid == avatarId) {
			update(metadataRect());
		}
	}, lifetime());

	// A downloading item appears once it is in the cache, and deletions/arrivals update the window.
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &update) {
		if (update.chat != _chat || _closing) {
			return;
		}
		for (const auto &id : update.ids) {
			_pendingDeletes.erase(id);
		}
		const auto row = _core->viewable(_chat, _message.id);
		if (!row || !row->media || row->deleted) {
			removeCurrent();
			return;
		}
		if ((!_message.media || !_message.media->cached) && row->media->cached) {
			_failedDownloads.erase(_message.id);
			_message = *row;
			_downloadProgress = -1.;
			_downloadFailed = false;
			if (_arriving) {
				_arriving = false; // it already plays, from the same file
				resizeEvent(nullptr);
			} else {
				loadCurrent();
			}
		}
		refreshWindow();
		ensureStripThumbs();
		this->update();
	}, lifetime());

	_core->mediaProgress() | rpl::on_next([=](const Bridge::MediaProgress &progress) {
		if (progress.chat != _chat || progress.id != _message.id) {
			return;
		}
		if (progress.done < 0) {
			_downloadProgress = -1.;
			if (_loading) {
				_loading = false;
				_downloadFailed = true;
			}
		} else if (!_arriving) {
			_downloadFailed = false;
		}
		if (progress.done >= 0) {
			_downloadProgress = (progress.total > 0)
				? std::clamp(double(progress.done) / progress.total, 0., 1.)
				: 0.;
			if (_loading && progress.done >= kArrivingMinBytes && startArrivingPlayback()) {
				return;
			} else if (_arriving) {
				update(barRect()); // how much of it can be played
				return;
			}
			if (_loading) {
				// The ring animates toward it; nothing else changed.
				syncLoadingRadial();
				update(loadingRect());
				return;
			}
		}
		_loadingRadial.stop();
		update();
	}, lifetime());
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &failed) {
		if (failed.chat == _chat && _ids.contains(failed.id)) {
			_failedDownloads.insert(failed.id);
			if (failed.permanent) {
				_goneDownloads.insert(failed.id);
			} else {
				_goneDownloads.erase(failed.id);
			}
			update(stripRect());
			if (failed.id == _message.id && _message.media && !_message.media->cached) {
				stopArrivingPlayback();
				_loading = false;
				_downloadFailed = true;
				_downloadProgress = -1.;
				resizeEvent(nullptr);
			}
		}
	}, lifetime());

	refreshWindow();
	setGeometry(parent->rect());
	Ui::Whatagram::BindOverlayGeometry(this);
	showIndex(_index);
	applyControlsOpacity(1.);
	show();
	raise();
	setFocus();
}

MediaView::~MediaView() {
	restoreWindowTitle();
	clearMedia();
	ReturnWarmVideoPlayer(std::move(_player));
}

rpl::producer<std::pair<QString, QString>> MediaView::forwardRequests() const {
	return _forwardRequests.events();
}

rpl::producer<std::pair<QString, QString>> MediaView::showInChatRequests() const {
	return _showInChatRequests.events();
}

void MediaView::setReopenHandler(Fn<void(const QString &chat, const QString &id)> handler) {
	_reopen = std::move(handler);
}

rpl::producer<QString> MediaView::closedAt() const {
	return _closedAt.events();
}

void MediaView::loadSettings() {
	const auto settings = MediaSettings();
	_volume = std::clamp(settings.value(u"mediaview/volume"_q, 1.).toDouble(), 0., 1.);
	_muted = settings.value(u"mediaview/muted"_q, false).toBool();
	_speed = Media::ValidSpeed(settings.value(u"mediaview/speed"_q, 1.).toDouble());
	_volumeButton->setIconOverride(
		_muted ? &st::mediaViewVolumeOffIcon : nullptr,
		_muted ? &st::mediaViewVolumeOffIcon : nullptr);
}

void MediaView::saveSettings() const {
	auto settings = MediaSettings();
	settings.setValue(u"mediaview/volume"_q, _volume);
	settings.setValue(u"mediaview/muted"_q, _muted);
	settings.setValue(u"mediaview/speed"_q, _speed);
}

void MediaView::rememberPosition() {
	if (!_player || !isVideo() || isGif()) {
		return;
	}
	const auto duration = _player->duration();
	const auto position = shownPosition();
	if (duration >= kResumeMinDuration
		&& position >= kResumeSkipEdge
		&& position <= duration - kResumeSkipEdge) {
		VideoPositions[_message.id] = position;
	} else {
		VideoPositions.erase(_message.id);
	}
}

void MediaView::clearMedia() {
	rememberPosition();
	_arriving = false;
	_arrivingAttempts = 0;
	_arrivingTried = 0;
	if (_player) {
		Bridge::StopStream(_stream.get());
		_player->stop();
		_player->setSourceDevice(nullptr);
	}
	_speedMenu = nullptr;
	_controlsHideTimer.stop();
	_controlsAnimation.stop();
	_controlsVisible = true;
	applyControlsOpacity(1.);
	_loadingRadial.stop();
	_centerFeedbackAnimation.stop();
	_zoomBadgeTimer.stop();
	_showZoomBadge = false;
	_pressedNav = Nav::None;
	_overSeek = false;
	_stream.reset();
	Ui::Whatagram::ReleaseVideoFrame(_videoFrame);
	_videoFrameStale = false;
	_videoImage = QImage();
	_loop = false;
	_resumeAt = 0;
	_seekTarget = -1;
	_seekThrottle.stop();
	_bufferingTimer.stop();
	_bytes.clear();
	++_photoGeneration;
	_image = QImage();
	_thumbnail = QImage();
	_downloadFailed = false;
	_videoBuffering = false;
	_downloadProgress = -1.;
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
	_zoomAnimation.stop();
	_animCurrentZoom = 0.;
	_rotateAnimation.stop();
	_rotateStartAngle = 0.;
	_rotateStartScale = 1.;
	_rotation = 0;
	if (navRect(_overNav).isEmpty()) {
		_overNav = Nav::None;
		_navHover.clear(nullptr);
	}
	const auto row = _core->viewable(_chat, _ids[index]);
	if (!row || !row->media || row->deleted) {
		// Deleted meanwhile: drop it from the gallery.
		_ids.removeAt(index);
		if (_ids.isEmpty()) {
			close();
		} else {
			showIndex(std::min(index, int(_ids.size()) - 1));
		}
		return;
	}
	_message = *row;
	if (_windowDirty
		|| (_moreOlder && _index < kRefillThreshold)
		|| (_moreNewer && _ids.size() - _index <= kRefillThreshold)) {
		refreshWindow();
	}
	loadCurrent();
	ensureStripThumbs();
}

void MediaView::refreshWindow() {
	_windowDirty = false;
	auto ids = isSticker() ? QStringList() : _core->chatMediaWindow(
		_chat, _categoryMask, Bridge::Anchor{ _message.ts, _message.seq }, kMediaWindow, kMediaWindow);
	const auto index = ids.indexOf(_message.id);
	_moreOlder = index >= kMediaWindow;
	_moreNewer = index >= 0 && ids.size() - index > kMediaWindow;
	if (index < 0) {
		ids = { _message.id };
	}
	ids.removeIf([&](const QString &id) { return _pendingDeletes.contains(id); });
	_hiddenGone = 0;
	if (Window::CompactMissingMedia()) {
		_hiddenGone = int(ids.removeIf([&](const QString &id) {
			return (id != _message.id) && _goneDownloads.contains(id);
		}));
	}
	_index = int(ids.indexOf(_message.id));
	_ids = std::move(ids);
	if (!_moreOlder && !_moreNewer) {
		_totalCount = int(_ids.size());
	} else {
		const auto counts = _core->sharedCategoryCounts(_chat);
		const auto mask = _categoryMask
			? _categoryMask
			: ((1u << int(Bridge::SharedCategory::Photos))
				| (1u << int(Bridge::SharedCategory::Videos))
				| (1u << int(Bridge::SharedCategory::Gifs)));
		auto total = 0;
		for (auto bit = 0; bit < int(counts.size()); ++bit) {
			if (mask & (1u << bit)) {
				total += counts[bit];
			}
		}
		_totalCount = std::max(total - _hiddenGone, int(_ids.size()));
	}
	std::erase_if(_stripThumbs, [&](const auto &entry) { return !_ids.contains(entry.first); });
	std::erase_if(_failedDownloads, [&](const QString &id) { return !_ids.contains(id); });
}

void MediaView::loadCurrent() {
	if (_message.expiresAt > 0) {
		const auto id = _message.id;
		const auto remaining = (_message.expiresAt * 1000) - QDateTime::currentMSecsSinceEpoch();
		QTimer::singleShot(std::chrono::milliseconds(std::max<qint64>(0, remaining)), this, [=] {
			if (!_closing && id == _message.id && _message.expiresAt <= QDateTime::currentSecsSinceEpoch()) {
				removeCurrent();
			}
		});
	}
	const auto &media = *_message.media;
	if (!media.cached) {
		// tdesktop: the preview, blurred, while the original downloads.
		if (media.unavailable) {
			// Known gone: no spinner, no request until a click.
			_goneDownloads.insert(_message.id);
			_failedDownloads.insert(_message.id);
		}
		_downloadFailed = _failedDownloads.contains(_message.id);
		_loading = !_downloadFailed;
		_downloadProgress = -1.;
		_thumbnail.loadFromData(media.thumbnail);
		if (!_thumbnail.isNull()) {
			_thumbnail = _thumbnail.scaled(_thumbnail.size() / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
				.scaled(_thumbnail.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		}
		if (_loading) {
			_core->downloadMedia(_chat, _message.id);
			syncLoadingRadial();
		} else {
			_loadingRadial.stop();
		}
		resizeEvent(nullptr);
		update();
		return;
	}
	_loadingRadial.stop();
	_loading = false;
	_downloadFailed = false;
	_failedDownloads.erase(_message.id);
	_downloadProgress = -1.;
	if (isVideo()) {
		if (!_message.media->thumbnail.isEmpty()) {
			_thumbnail.loadFromData(_message.media->thumbnail);
		}
		startVideoPlayback();
	} else {
		_bytes = _core->mediaBytes(_chat, _message.id);
		if (!isSticker() && _bytes.size() > kDecodeAsideBytes) {
			decodePhotoAside();
		} else {
			_image.loadFromData(_bytes);
		}
		if (isSticker()) {
			// Animated (and Lottie) stickers play, at a large size.
			const auto side = 512;
			auto player = std::make_unique<Ui::Whatagram::StickerPlayer>(_bytes, QSize(side, side));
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

// The window goes on while a large photo is decoded, with its preview in
// its place until then.
void MediaView::decodePhotoAside() {
	if (const auto i = _stripThumbs.find(_message.id); i != end(_stripThumbs)) {
		_thumbnail = i->second;
	} else {
		_thumbnail.loadFromData(_message.media->thumbnail);
	}
	crl::async([=, guard = QPointer<MediaView>(this), bytes = _bytes, generation = _photoGeneration] {
		auto image = QImage();
		image.loadFromData(bytes);
		crl::on_main([=, image = std::move(image)]() mutable {
			if (guard && !guard->_closing && guard->_photoGeneration == generation) {
				guard->_image = std::move(image);
				guard->resizeEvent(nullptr);
				guard->update();
			}
		});
	});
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
	ShowFeedbackToast(parentWidget(), favorite ? u"Removed from favorites."_q : u"Added to favorites."_q);
	// The store answers on the core thread: show the new state now.
	_faveButton->setIconOverride(
		favorite ? nullptr : &st::mediaViewUnfaveIcon,
		favorite ? nullptr : &st::mediaViewUnfaveIcon);
}

bool MediaView::viewOnly() const {
	return _message.expiresAt > 0 || _message.kind == Bridge::Kind::ViewOnce;
}

bool MediaView::isVideo() const {
	return _message.media && _message.media->kind == Bridge::Kind::Video;
}

bool MediaView::isGif() const {
	return isVideo() && _message.media->gif;
}

bool MediaView::videoReady() const {
	return isVideo() && !_loading && !_downloadFailed;
}

bool MediaView::immersive() const {
	return isVideo() && window()->isFullScreen();
}

QString MediaView::mediaNoun() const {
	return isGif() ? u"GIF"_q : isVideo() ? u"video"_q : isSticker() ? u"sticker"_q : u"photo"_q;
}

bool MediaView::overControl(QPoint point) const {
	return (navAt(point) != Nav::None && (!zoomed() || !imageRect().contains(point)))
		|| (stripIndexAt(point) >= 0)
		|| retryRect().contains(point)
		|| barRect().contains(point);
}

qint64 MediaView::durationMs() const {
	const auto known = _player ? _player->duration() : qint64(0);
	return (known > 0)
		? known
		: _message.media
		? qint64(_message.media->duration) * 1000
		: 0;
}

qint64 MediaView::shownPosition() const {
	return (_seekTarget >= 0)
		? _seekTarget
		: (_resumeAt > 0)
		? _resumeAt
		: _player
		? _player->position()
		: 0;
}

int MediaView::timeWidth() const {
	// Of the longest time, so the seek line keeps its length.
	const auto total = Media::FormatDuration(durationMs());
	return st::normalFont->width(total + u" / "_q + total) + 2 * st::mediaViewSkip;
}

bool MediaView::zoomed() const {
	return _zoom > 0.;
}

int MediaView::bottomFooterHeight() const {
	return st::mediaViewBarHeight + st::mediaViewFooterSkip;
}

QRect MediaView::metadataRect() const {
	const auto h = st::mediaViewBarHeight;
	const auto edge = st::mediaViewEdge;
	const auto maxRight = (_bottomActionsLeft > 0) ? (_bottomActionsLeft - edge) : (width() / 2);
	const auto w = std::max(maxRight - edge, 120);
	return QRect(edge, height() - h - st::mediaViewSkip, w, h);
}

QRect MediaView::barRect() const {
	// A GIF plays in a loop without sound: a click pauses it.
	if (!videoReady() || isGif()) {
		return QRect();
	}
	const auto w = std::min(
		std::clamp(width() * 7 / 10, int(st::mediaViewBarMinWidth), int(st::mediaViewBarMaxWidth)),
		width() - 2 * st::mediaViewEdge);
	const auto h = st::mediaViewBarHeight;
	return QRect((width() - w) / 2, height() - bottomFooterHeight() - h - st::mediaViewSkip, w, h);
}

int MediaView::feedbackBottomInset() const {
	// Reserve footer + video bar + strip rows while moving between photos and videos.
	return bottomFooterHeight() + st::mediaViewBarHeight + 2 * st::mediaViewSkip + st::mediaViewStripCell + 2 * st::mediaViewStripPadding;
}

void MediaView::setAlbumResolver(Fn<std::vector<QString>(const QString &id)> resolver) {
	_albumOf = std::move(resolver);
	_albumFor.clear();
	ensureStripThumbs();
	update();
}

std::pair<int, int> MediaView::stripRange() const {
	// As tdesktop: the strip is the current album's, and only an album's.
	// ←/→ still walk all of the chat's media.
	const auto total = int(_ids.size());
	if (!_albumOf || _index < 0 || _index >= total) {
		return { 0, 0 };
	}
	if (_albumFor != _ids[_index] || _albumWindow != _ids) {
		_albumFor = _ids[_index];
		_albumWindow = _ids;
		_albumRange = { 0, 0 };
		const auto album = _albumOf(_albumFor);
		if (album.size() > 1) {
			// Its members sit side by side in the chat, so in _ids too;
			// the part of it in the window is what can be shown.
			auto first = _index;
			while (first > 0 && ranges::contains(album, _ids[first - 1])) {
				--first;
			}
			auto last = _index + 1;
			while (last < total && ranges::contains(album, _ids[last])) {
				++last;
			}
			if (last - first > 1) {
				_albumRange = { first, last };
			}
		}
	}
	const auto [first, last] = _albumRange;
	if (last - first <= 1) {
		return { 0, 0 };
	}
	const auto maxFit = std::max(1, (width() - 2 * st::mediaViewMargin - 2 * st::mediaViewStripPadding + st::mediaViewStripGap) / (st::mediaViewStripCell + st::mediaViewStripGap));
	const auto count = std::min(last - first, maxFit);
	const auto start = std::clamp(_index - count / 2, first, last - count);
	return { start, start + count };
}

QRect MediaView::stripRect() const {
	const auto [first, last] = stripRange();
	const auto count = last - first;
	if (count <= 1) {
		return QRect();
	}
	const auto w = count * st::mediaViewStripCell + (count - 1) * st::mediaViewStripGap + 2 * st::mediaViewStripPadding;
	const auto h = st::mediaViewStripCell + 2 * st::mediaViewStripPadding;
	const auto bar = barRect();
	const auto bottom = bar.isEmpty() ? (height() - bottomFooterHeight()) : bar.top();
	return QRect((width() - w) / 2, bottom - st::mediaViewSkip - h, w, h);
}

QRect MediaView::stripCellRect(int stripPos) const {
	const auto strip = stripRect();
	if (strip.isEmpty()) {
		return QRect();
	}
	return QRect(
		strip.x() + st::mediaViewStripPadding + stripPos * (st::mediaViewStripCell + st::mediaViewStripGap),
		strip.y() + st::mediaViewStripPadding,
		st::mediaViewStripCell,
		st::mediaViewStripCell);
}

int MediaView::stripIndexAt(QPoint point) const {
	const auto strip = stripRect();
	if (!strip.contains(point)) {
		return -1;
	}
	const auto [first, last] = stripRange();
	for (auto i = first; i < last; ++i) {
		if (stripCellRect(i - first).contains(point)) {
			return i;
		}
	}
	return -1;
}

QRect MediaView::captionRect() const {
	const auto plain = Ui::Whatagram::WhatsAppPlain(_message.text).trimmed();
	if (plain.isEmpty()) {
		return QRect();
	}
	const auto maxW = std::clamp(width() - 2 * st::mediaViewMargin - 24, 160, int(st::mediaViewCaptionMaxWidth));
	const auto fm = QFontMetrics(st::normalFont);
	const auto bounds = fm.boundingRect(QRect(0, 0, maxW, 4 * st::normalFont->height + 8), Qt::AlignHCenter | Qt::TextWordWrap, plain);
	const auto w = std::min(maxW + 24, bounds.width() + 28);
	const auto h = std::min(bounds.height() + 14, 4 * st::normalFont->height + 16);
	const auto strip = stripRect();
	const auto bar = barRect();
	const auto bottom = !strip.isEmpty() ? (strip.top() - 8) : !bar.isEmpty() ? (bar.top() - 8) : (height() - 14);
	return QRect((width() - w) / 2, bottom - h, w, h);
}

QRect MediaView::retryRect() const {
	if (!_downloadFailed) {
		return QRect();
	}
	const auto h = st::mediaViewPillHeight;
	const auto w = st::semiboldFont->width(retryText()) + h;
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

QString MediaView::retryText() const {
	return _goneDownloads.contains(_message.id)
		? u"Your phone no longer has this %1 \u00B7 Click to ask again"_q.arg(mediaNoun())
		: u"Your phone didn't respond \u00B7 Open WhatsApp there, then click"_q;
}

int MediaView::bottomChromeHeight() const {
	auto h = bottomFooterHeight() + 8;
	if (const auto bar = barRect(); !bar.isEmpty()) {
		h = std::max(h, height() - bar.top() + 8);
	}
	if (const auto strip = stripRect(); !strip.isEmpty()) {
		h = std::max(h, height() - strip.top() + 8);
	}
	return h;
}

QRect MediaView::speedRect() const {
	const auto bar = barRect();
	if (bar.isEmpty()) {
		return QRect();
	}
	const auto w = st::semiboldFont->width(Media::FormatSpeed(1.75)) + 2 * st::mediaViewSkip;
	return QRect(_pipButton->x() - w, bar.y(), w, bar.height());
}

QRect MediaView::volumeSliderRect() const {
	const auto bar = barRect();
	if (bar.isEmpty()) {
		return QRect();
	}
	const auto w = (bar.width() < st::mediaViewVolumeMinBar) ? 0 : int(st::mediaViewVolumeWidth);
	const auto h = st::mediaViewSeekHeight;
	return QRect(speedRect().x() - w - st::mediaViewSkip, bar.y() + (bar.height() - h) / 2, w, h);
}

QRect MediaView::seekRect() const {
	const auto bar = barRect();
	if (bar.isEmpty()) {
		return QRect();
	}
	const auto left = _playButton->x() + _playButton->width() + st::mediaViewSkip;
	const auto right = _volumeButton->x() - timeWidth();
	const auto h = st::mediaViewSeekHeight;
	return QRect(left, bar.y() + (bar.height() - h) / 2, std::max(right - left, 0), h);
}

QRect MediaView::fitRect() const {
	auto size = !_image.isNull()
		? _image.size()
		: !_videoImage.isNull()
		? _videoImage.size()
		: (_message.media && _message.media->width > 0)
		? QSize(_message.media->width, _message.media->height)
		: !_thumbnail.isNull()
		? _thumbnail.size()
		: QSize(16, 9);
	if (_image.isNull() && _videoImage.isNull() && (_rotation % 180)) {
		size.transpose();
	}
	if (immersive()) {
		return Viewer::FillRect(rect(), size);
	}
	const auto margin = st::mediaViewMargin;
	const auto area = rect().marginsRemoved({ margin, st::mediaViewTop, margin, bottomChromeHeight() });
	// Small videos grow up to twice their size, as profile photos do.
	return Viewer::FitRect(area, size, isVideo());
}

double MediaView::fitScale() const {
	return _image.isNull() ? 1. : Viewer::FitScale(fitRect(), _image.size());
}

QRect MediaView::rectForZoom(double zoom, QPointF pan) const {
	if (zoom <= 0. || _image.isNull()) {
		return fitRect();
	}
	return Viewer::RectForZoom(rect(), _image.size(), zoom, pan);
}

QRect MediaView::imageRect() const {
	if (_image.isNull()) {
		return fitRect();
	}
	if (_zoomAnimation.animating() && _animCurrentZoom > 0.) {
		return rectForZoom(_animCurrentZoom, _animCurrentPan);
	}
	return zoomed() ? rectForZoom(_zoom, _pan) : fitRect();
}

void MediaView::animateZoomTo(double targetZoom, QPointF targetPan) {
	if (_image.isNull()) {
		return;
	}
	const auto fromScale = (_zoomAnimation.animating() && _animCurrentZoom > 0.)
		? _animCurrentZoom
		: (zoomed() ? _zoom : fitScale());
	const auto fromPan = (_zoomAnimation.animating() && _animCurrentZoom > 0.)
		? _animCurrentPan
		: (zoomed() ? _pan : QPointF());
	_zoom = targetZoom;
	_pan = targetPan;
	const auto destScale = zoomed() ? _zoom : fitScale();
	const auto destPan = zoomed() ? _pan : QPointF();
	if (anim::Disabled() || !isVisible()) {
		_zoomAnimation.stop();
		_animCurrentZoom = 0.;
		update();
		return;
	}
	_animFromZoom = fromScale;
	_animFromPan = fromPan;
	_animCurrentZoom = fromScale;
	_animCurrentPan = fromPan;
	_zoomAnimation.start([=](double progress) {
		_animCurrentZoom = _animFromZoom + (destScale - _animFromZoom) * progress;
		_animCurrentPan = QPointF(
			_animFromPan.x() + (destPan.x() - _animFromPan.x()) * progress,
			_animFromPan.y() + (destPan.y() - _animFromPan.y()) * progress);
		if (!_zoomAnimation.animating()) {
			_animCurrentZoom = 0.;
		}
		update();
	}, 0., 1., Ui::Whatagram::TelegramAnimationProfile() ? 1 : 160, anim::easeOutCirc); // tdesktop zooms at once
}

QRect MediaView::navRect(Nav nav) const {
	if (nav == Nav::None
		|| (nav == Nav::Previous && _index <= 0)
		|| (nav == Nav::Next && _index + 1 >= _ids.size())) {
		return QRect();
	}
	const auto top = st::mediaViewBarHeight;
	const auto bottom = height() - bottomChromeHeight();
	const auto w = st::mediaViewNavWidth;
	return QRect(nav == Nav::Previous ? 0 : width() - w, top, w, std::max(bottom - top, 0));
}

QRect MediaView::navPillRect(Nav nav) const {
	const auto r = navRect(nav);
	if (r.isEmpty()) {
		return QRect();
	}
	const auto size = int(st::mediaViewNavSize);
	return QRect(
		r.x() + (r.width() - size) / 2,
		r.y() + (r.height() - size) / 2,
		size,
		size);
}

MediaView::Nav MediaView::navAt(QPoint point) const {
	for (const auto nav : { Nav::Previous, Nav::Next }) {
		if (navRect(nav).contains(point)) {
			return nav;
		}
	}
	return Nav::None;
}

void MediaView::applyControlsOpacity(qreal opacity) {
	const auto visible = (opacity > 0.01);
	for (const auto button : {
		_closeButton.data(),
		_deleteButton.data(),
		_saveButton.data(),
		_showInChatButton.data(),
		_faveButton.data(),
		_rotateButton.data(),
		_copyButton.data(),
		_forwardButton.data(),
		_playButton.data(),
		_volumeButton.data(),
		_pipButton.data(),
		_fullscreenButton.data(),
	}) {
		if (!button) {
			continue;
		}
		auto effect = qobject_cast<QGraphicsOpacityEffect*>(button->graphicsEffect());
		if (opacity >= 0.999) {
			if (effect && effect->isEnabled()) {
				effect->setOpacity(1.);
				effect->setEnabled(false);
			}
		} else {
			if (!effect) {
				effect = new QGraphicsOpacityEffect(button);
				button->setGraphicsEffect(effect);
			}
			if (!effect->isEnabled()) {
				effect->setEnabled(true);
			}
			if (std::abs(effect->opacity() - opacity) > 0.005) {
				effect->setOpacity(opacity);
			}
		}
		button->setAttribute(Qt::WA_TransparentForMouseEvents, !visible);
	}
}

void MediaView::resizeEvent(QResizeEvent *e) {
	// Top right: close button.
	_closeButton->moveToRight(0, 0);

	// Bottom right (tdesktop): forward, copy, rotate, favorite, show in chat, save, delete.
	auto right = int(st::mediaViewSkip);
	const auto bottom = int(st::mediaViewSkip);
	_faveButton->setVisible(isSticker());
	const auto photo = !isVideo();
	_rotateButton->setVisible(photo && !isSticker() && !_image.isNull());
	const auto viewOnce = (_message.kind == Bridge::Kind::ViewOnce);
	_copyButton->setVisible(photo && !_image.isNull() && !viewOnce);
	_saveButton->setVisible(!viewOnce);
	_forwardButton->setVisible(!viewOnce);
	for (const auto button : {
		_deleteButton.data(),
		_saveButton.data(),
		_showInChatButton.data(),
		_faveButton.data(),
		_rotateButton.data(),
		_copyButton.data(),
		_forwardButton.data(),
	}) {
		if (button->isHidden()) {
			continue;
		}
		button->moveToRight(right, height() - bottom - button->height());
		right += button->width();
	}
	_bottomActionsLeft = width() - right;
	updateFaveButton();
	const auto bar = barRect();
	const auto video = !bar.isEmpty();
	_playButton->setVisible(video);
	_volumeButton->setVisible(video);
	_pipButton->setVisible(video);
	_fullscreenButton->setVisible(video);
	if (video) {
		const auto y = bar.y() + (bar.height() - _playButton->height()) / 2;
		const auto padding = st::mediaViewBarPadding;
		_playButton->move(bar.x() + padding, y);
		_fullscreenButton->move(bar.right() + 1 - _fullscreenButton->width() - padding, y);
		_pipButton->move(_fullscreenButton->x() - _pipButton->width(), y);
		_volumeButton->move(volumeSliderRect().x() - _volumeButton->width(), y);
	}
	applyControlsOpacity(_controlsAnimation.value(_controlsVisible ? 1. : 0.));
	update();
}

void MediaView::syncLoadingRadial() {
	if (!_loading || _downloadFailed) {
		_loadingRadial.stop();
		return;
	}
	const auto progress = std::max(_downloadProgress, 0.);
	if (!_loadingRadial.animating()) {
		_loadingRadial.start(progress);
	} else {
		_loadingRadial.update(progress, false, crl::now());
	}
}

bool MediaView::loadingTick(crl::time now) {
	if (!_loading || _downloadFailed) {
		return false;
	}
	_loadingRadial.update(std::max(_downloadProgress, 0.), false, now);
	update(loadingRect());
	return true;
}

QRect MediaView::loadingRect() const {
	// The busy circle (58 px) in the middle of the media, with the pen.
	const auto c = fitRect().center();
	return QRect(c.x() - 32, c.y() - 32, 64, 64);
}

void MediaView::refreshVideoImage() {
	// Converted once per shown frame, and only for frames that get painted:
	// a window that can't keep up skips some instead of falling behind.
	// toImage() also turns the frame upright (phones record rotated).
	if (std::exchange(_videoFrameStale, false)) {
		_videoImage = _videoFrame.toImage();
	}
}

void MediaView::paintEvent(QPaintEvent *e) {
	refreshVideoImage();
	auto p = QPainter(this);
	p.fillRect(rect(), immersive() ? st::mediaviewVideoBg : st::mediaviewBg);
	const auto hasVideoFrame = _image.isNull() && !_videoImage.isNull();
	const auto &staticVisual = !_image.isNull()
		? _image
		: ((!_loading && !_downloadFailed && !hasVideoFrame && !_thumbnail.isNull())
			? _thumbnail
			: QImage());
	if (hasVideoFrame || !staticVisual.isNull()) {
		const auto target = !_image.isNull() ? imageRect() : fitRect();
		const auto rotProgress = _rotateAnimation.animating() ? _rotateAnimation.value(1.) : 1.;
		const auto rotAngle = (rotProgress < 1.) ? (_rotateStartAngle * (1. - rotProgress)) : 0.;
		const auto rotScale = (rotProgress < 1.)
			? (_rotateStartScale + (1. - _rotateStartScale) * rotProgress)
			: 1.;
		const auto drawVisual = [&] {
			auto hq = PainterHighQualityEnabler(p);
			p.drawImage(target, hasVideoFrame ? _videoImage : staticVisual);
		};
		if (rotAngle != 0. || rotScale != 1.) {
			const auto center = QRectF(target).center();
			p.save();
			p.translate(center);
			p.scale(rotScale, rotScale);
			if (rotAngle != 0.) {
				p.rotate(rotAngle);
			}
			p.translate(-center);
			drawVisual();
			p.restore();
		} else {
			drawVisual();
		}
		if (isVideo() && _videoBuffering) {
			const auto label = u"Buffering\u2026"_q;
			const auto w = st::semiboldFont->width(label) + 28;
			const auto h = st::semiboldFont->height + 12;
			const auto pill = QRect(target.center().x() - w / 2, target.center().y() - h / 2, w, h);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			auto bg = st::mediaviewControlBg->c;
			bg.setAlpha(std::max(bg.alpha(), 165));
			p.setBrush(bg);
			p.drawRoundedRect(pill, h / 2., h / 2.);
			p.setFont(st::semiboldFont);
			p.setPen(st::mediaviewControlFg);
			p.drawText(pill, Qt::AlignCenter, label);
		}
	} else if (_downloadFailed) {
		if (_goneDownloads.contains(_message.id)) {
			Ui::Whatagram::PaintMediaUnavailable(p, fitRect(), _thumbnail, st::mediaviewControlFg->c);
		} else if (!_thumbnail.isNull()) {
			auto hq = PainterHighQualityEnabler(p);
			p.drawImage(fitRect(), _thumbnail);
		}
		const auto retry = retryRect();
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		auto pillBg = st::mediaviewControlBg->c;
		pillBg.setAlpha(std::max(pillBg.alpha(), 165));
		p.setBrush(pillBg);
		p.drawRoundedRect(retry, retry.height() / 2., retry.height() / 2.);
		p.setFont(st::semiboldFont);
		p.setPen(st::mediaviewControlFg);
		p.drawText(retry, Qt::AlignCenter, retryText());
	} else if (_loading) {
		const auto r = fitRect();
		if (!_thumbnail.isNull()) {
			auto hq = PainterHighQualityEnabler(p);
			p.drawImage(r, _thumbnail);
		}
		// Busy circle in the middle until the original arrives (with live progress when known).
		auto hq = PainterHighQualityEnabler(p);
		const auto size = 58;
		const auto circle = QRect(r.center().x() - size / 2, r.center().y() - size / 2, size, size);
		p.setPen(Qt::NoPen);
		auto circleBg = st::mediaviewControlBg->c;
		circleBg.setAlpha(std::max(circleBg.alpha(), 130));
		p.setBrush(circleBg);
		p.drawEllipse(circle);
		auto pen = QPen(st::mediaviewControlFg->c, 3);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		if (!_loadingRadial.animating()) {
			syncLoadingRadial();
		}
		const auto state = _loadingRadial.computeState();
		p.drawArc(circle.marginsRemoved({ 10, 10, 10, 10 }), state.arcFrom, state.arcLength);
	} else if (!isVideo()) {
		p.setPen(st::mediaviewControlFg);
		p.drawText(rect(), Qt::AlignCenter, u"This file cannot be shown here."_q);
	}

	const auto controlsOpacity = _controlsAnimation.value(_controlsVisible ? 1. : 0.);

	// Bottom gradient scrim + bottom-left sender avatar, name, timestamp, filename, and counter.
	if (controlsOpacity > 0.01) {
		p.save();
		p.setOpacity(p.opacity() * controlsOpacity);
		const auto scrimH = int(st::mediaViewScrimHeight) + (immersive() ? int(st::mediaViewBarHeight) : 0);
		auto grad = QLinearGradient(0, height() - scrimH, 0, height());
		auto edge = st::mediaviewControlBg->c;
		edge.setAlpha(std::max(edge.alpha(), 175));
		auto clear = edge;
		clear.setAlpha(0);
		grad.setColorAt(0., clear);
		grad.setColorAt(1., edge);
		p.fillRect(0, height() - scrimH, width(), scrimH, grad);
		p.restore();

		const auto name = _message.fromMe
			? u"You"_q
			: !_message.senderName.isEmpty()
			? _message.senderName
			: Ui::Whatagram::FallbackTitle(_message.sender);
		const auto avatarId = _message.fromMe ? _core->myJid() : _message.sender;
		// The chat's own formats (tdesktop: "December 7 at 7:16 AM").
		const auto when = Ui::Whatagram::DayTitle(_message.ts) + u" at "_q + Ui::Whatagram::MessageTime(_message.ts);
		auto parts = QStringList{ when };
		if (_message.media && !_message.media->fileName.isEmpty()) {
			parts.push_back(_message.media->fileName);
		}
		if (_ids.size() > 1) {
			const auto total = std::max(_totalCount, int(_ids.size()));
			parts.push_back(u"%1 of %2"_q.arg(_index + 1).arg(total));
		}
		Viewer::PaintMetadata(p, metadataRect(), avatarId, name, parts.join(u" \u00B7 "_q), controlsOpacity);
	}

	// Center Play/Pause flash glyph when toggling playback on video.
	if (_centerFeedbackAnimation.animating()) {
		const auto prog = _centerFeedbackAnimation.value(1.);
		const auto alpha = (1. - prog);
		const auto r = int(std::lround(56 + 18 * prog));
		const auto c = isVideo() ? fitRect().center() : rect().center();
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(p.opacity() * alpha);
		p.setPen(Qt::NoPen);
		auto fbBg = st::mediaviewControlBg->c;
		fbBg.setAlpha(std::max(fbBg.alpha(), 150));
		p.setBrush(fbBg);
		p.drawEllipse(QRect(c.x() - r / 2, c.y() - r / 2, r, r));
		const auto &glyph = _centerFeedbackPlaying ? st::mediaViewPlay.icon : st::mediaViewPauseIcon;
		glyph.paint(p, c.x() - glyph.width() / 2, c.y() - glyph.height() / 2, width());
		p.restore();
	}

	// Zoom level badge.
	if (_showZoomBadge && (!_image.isNull() || !_badgeText.isEmpty())) {
		const auto scale = zoomed() ? _zoom : fitScale();
		const auto label = !_badgeText.isEmpty()
			? _badgeText
			: u"%1%"_q.arg(int(std::lround(scale * 100.)));
		const auto h = st::semiboldFont->height + st::mediaViewSkip;
		const auto w = st::semiboldFont->width(label) + h;
		const auto badge = QRect((width() - w) / 2, st::mediaViewEdge, w, h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		auto badgeBg = st::mediaviewCaptionBg->c;
		badgeBg.setAlpha(std::max(badgeBg.alpha(), 170));
		p.setBrush(badgeBg);
		p.drawRoundedRect(badge, h / 2., h / 2.);
		p.setFont(st::semiboldFont);
		p.setPen(st::mediaviewControlFg);
		p.drawText(badge, Qt::AlignCenter, label);
	}

	// Previous / next: vertically centered circular pill buttons with hover & pressed feedback.
	for (const auto nav : { Nav::Previous, Nav::Next }) {
		const auto pill = navPillRect(nav);
		if (pill.isEmpty()) {
			continue;
		}
		const auto hover = _navHover.value(int(nav));
		const auto opacity = std::max(controlsOpacity * 0.45, hover) * ((hover > 0. || controlsOpacity > 0.01) ? 1. : 0.);
		if (opacity <= 0.01) {
			continue;
		}
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(p.opacity() * opacity);
		const auto pressed = (_pressedNav == nav);
		const auto drawPill = pressed ? pill.adjusted(2, 2, -2, -2) : pill;
		auto border = st::mediaviewControlFg->c;
		border.setAlpha(pressed ? 90 : 40);
		p.setPen(QPen(border, 1.));
		auto pillBg = st::mediaviewControlBg->c;
		pillBg.setAlpha(std::max(pillBg.alpha(), pressed ? 200 : 145));
		p.setBrush(pillBg);
		p.drawEllipse(drawPill);
		const auto &icon = (nav == Nav::Previous) ? st::mediaViewPrevIcon : st::mediaViewNextIcon;
		icon.paint(p, drawPill.x() + (drawPill.width() - icon.width()) / 2, drawPill.y() + (drawPill.height() - icon.height()) / 2, width());
		p.restore();
	}

	// Caption scrim above the bottom strip / video controls.
	if (const auto cap = captionRect(); !cap.isEmpty() && controlsOpacity > 0.01) {
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(p.opacity() * controlsOpacity);
		p.setPen(Qt::NoPen);
		p.setBrush(st::mediaviewCaptionBg);
		p.drawRoundedRect(cap, 10, 10);
		p.setFont(st::normalFont);
		p.setPen(st::mediaviewCaptionFg);
		p.drawText(cap.marginsRemoved({ 12, 6, 12, 6 }), Qt::AlignCenter | Qt::TextWordWrap, Ui::Whatagram::WhatsAppPlain(_message.text).trimmed());
		p.restore();
	}

	// Thumbnail strip for switching quickly across album/gallery items.
	if (const auto strip = stripRect(); !strip.isEmpty() && controlsOpacity > 0.01) {
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(p.opacity() * controlsOpacity);
		p.setPen(Qt::NoPen);
		auto stripBg = st::mediaviewMenuBg->c;
		stripBg.setAlpha(200);
		auto stripBorder = st::mediaviewControlFg->c;
		stripBorder.setAlpha(24);
		p.setPen(QPen(stripBorder, 1.));
		p.setBrush(stripBg);
		p.drawRoundedRect(QRectF(strip).adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
		p.setPen(Qt::NoPen);
		const auto [first, last] = stripRange();
		for (auto i = first; i < last; ++i) {
			const auto cell = stripCellRect(i - first);
			auto clip = QPainterPath();
			clip.addRoundedRect(cell, 7, 7);
			p.save();
			p.setClipPath(clip);
			if (i != _index) {
				p.setOpacity(p.opacity() * 0.55); // the others stay quiet
			}
			const auto it = _stripThumbs.find(_ids[i]);
			if (_goneDownloads.contains(_ids[i]) && !_stripSharp.contains(_ids[i])) {
				Ui::Whatagram::PaintMediaUnavailable(
					p,
					cell,
					(it != _stripThumbs.end()) ? it->second : QImage(),
					st::mediaviewControlFg->c);
			} else if (it != _stripThumbs.end() && !it->second.isNull()) {
				p.drawImage(cell, it->second, Ui::Whatagram::CoverSourceRect(it->second.size(), cell.size()));
			} else {
				auto placeholder = st::mediaviewControlFg->c;
				placeholder.setAlpha(32);
				p.fillRect(cell, placeholder);
			}
			p.restore();
			if (i == _index) {
				p.setPen(QPen(st::mediaviewControlFg->c, 2.));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(QRectF(cell).adjusted(1, 1, -1, -1), 6, 6);
				p.setPen(Qt::NoPen);
			}
		}
		p.restore();
	}

	if (const auto bar = barRect(); !bar.isEmpty() && controlsOpacity > 0.01) {
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(p.opacity() * controlsOpacity);
		auto barBorder = st::mediaviewControlFg->c;
		barBorder.setAlpha(28);
		p.setPen(QPen(barBorder, 1.));
		auto barBg = st::mediaviewMenuBg->c;
		barBg.setAlpha(220);
		p.setBrush(barBg);
		p.drawRoundedRect(bar, st::mediaViewRadius, st::mediaViewRadius);

		const auto seek = seekRect();
		const auto totalMs = durationMs();
		const auto posMs = std::min(shownPosition(), std::max<qint64>(totalMs, 0));
		const auto progress = std::clamp(double(posMs) / std::max<qint64>(totalMs, 1), 0., 1.);
		const auto over = _overSeek || _seeking;
		const auto slider = [&](QRect area, double value, int thick, int knob, bool over, double loaded = 0.) {
			const auto line = QRectF(area.x(), area.y() + (area.height() - thick) / 2., area.width(), thick);
			p.setPen(Qt::NoPen);
			p.setBrush(over ? st::mediaviewPlaybackInactiveOver : st::mediaviewPlaybackInactive);
			p.drawRoundedRect(line, thick / 2., thick / 2.);
			if (loaded > value) {
				p.drawRoundedRect(QRectF(line.x(), line.y(), line.width() * loaded, thick), thick / 2., thick / 2.);
			}
			p.setBrush(over ? st::mediaviewPlaybackActiveOver : st::mediaviewPlaybackActive);
			const auto filled = line.width() * value;
			p.drawRoundedRect(QRectF(line.x(), line.y(), filled, thick), thick / 2., thick / 2.);
			p.drawEllipse(QPointF(line.x() + filled, line.center().y()), knob, knob);
		};
		if (seek.width() > 0) {
			slider(
				seek,
				progress,
				over ? st::mediaViewSeekLineOver : st::mediaViewSeekLine,
				over ? st::mediaViewSeekKnobOver : st::mediaViewSeekKnob,
				over,
				_arriving ? _downloadProgress : 0.);
		}
		p.setFont(st::normalFont);
		p.setPen(st::mediaviewPlaybackProgressFg);
		p.drawText(
			QRect(seek.x() + seek.width(), bar.y(), timeWidth(), bar.height()),
			Qt::AlignCenter,
			Media::FormatDuration(posMs) + u" / "_q + Media::FormatDuration(totalMs));
		if (const auto volume = volumeSliderRect(); volume.width() > 0) {
			slider(
				volume,
				_muted ? 0. : std::clamp(_volume, 0., 1.),
				st::mediaViewSeekLine,
				st::mediaViewSeekKnob,
				_adjustingVolume);
		}
		p.setFont(st::semiboldFont);
		p.setPen(_speed != 1. ? st::mediaviewTextLinkFg : st::mediaviewPlaybackProgressFg);
		p.drawText(speedRect(), Qt::AlignCenter, Media::FormatSpeed(_speed));
		p.restore();
	}

	// Under the buttons (they are child widgets, painted after this).
	for (auto i = 0; i != int(hoverButtons().size()); ++i) {
		const auto level = _buttonHover.value(i);
		const auto button = hoverButtons()[i];
		if (level <= 0. || button->isHidden()) {
			continue;
		}
		auto hq = PainterHighQualityEnabler(p);
		auto disc = st::mediaviewControlFg->c;
		disc.setAlphaF(0.16 * level);
		p.setPen(Qt::NoPen);
		p.setBrush(disc);
		const auto side = st::mediaViewClose.rippleAreaSize;
		const auto center = button->geometry().center();
		p.drawEllipse(QRectF(center.x() + 0.5 - side / 2., center.y() + 0.5 - side / 2., side, side));
	}
}

std::array<Ui::IconButton*, 12> MediaView::hoverButtons() const {
	return {
		_closeButton.data(),
		_deleteButton.data(),
		_saveButton.data(),
		_showInChatButton.data(),
		_copyButton.data(),
		_faveButton.data(),
		_forwardButton.data(),
		_rotateButton.data(),
		_playButton.data(),
		_volumeButton.data(),
		_pipButton.data(),
		_fullscreenButton.data(),
	};
}

void MediaView::setZoom(double zoom, QPointF around) {
	if (_image.isNull()) {
		return;
	}
	const auto before = zoomed() ? rectForZoom(_zoom, _pan) : fitRect();
	const auto fs = fitScale();
	zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
	showBadge(QString());
	if (std::abs(zoom - fs) < 0.01) {
		animateZoomTo(0., {});
		return;
	}
	// Keep the point under the cursor where it is.
	const auto old = zoomed() ? _zoom : fs;
	const auto ratio = zoom / old;
	const auto center = QPointF(before.center());
	const auto newCenter = around + (center - around) * ratio;
	animateZoomTo(zoom, newCenter - QPointF(rect().center()));
}

void MediaView::showBadge(const QString &text) {
	_badgeText = text;
	_showZoomBadge = true;
	_zoomBadgeTimer.start();
	update();
}

void MediaView::step(int delta) {
	if (_windowDirty && (_index + delta < 0 || _index + delta >= _ids.size())) {
		refreshWindow();
	}
	for (auto refilled = false;;) {
		const auto next = _index + delta;
		if (next < 0 || next >= _ids.size()) {
			// Skipped to the window's edge: load more once, then stop.
			const auto more = (delta < 0) ? _moreOlder : _moreNewer;
			if (refilled || !more) {
				return;
			}
			refilled = true;
			refreshWindow();
			continue;
		}
		if (!hidesGone(_ids[next])) {
			showIndex(next);
			return;
		}
		dropFromWindow(next);
	}
}

bool MediaView::hidesGone(const QString &id) {
	if (!Window::CompactMissingMedia() || id == _message.id) {
		return false;
	} else if (_goneDownloads.contains(id)) {
		return true;
	}
	// The one row a step would read anyway (showIndex does the same).
	const auto rows = _core->messagesById(_chat, { id });
	if (rows.empty() || !rows.front().media) {
		return false;
	}
	const auto &media = *rows.front().media;
	if (!media.cached && media.unavailable) {
		_goneDownloads.insert(id);
		return true;
	}
	return false;
}

void MediaView::dropFromWindow(int index) {
	const auto id = _ids[index];
	_ids.removeAt(index);
	_stripThumbs.erase(id);
	_stripSharp.erase(id);
	if (index < _index) {
		--_index;
	}
	++_hiddenGone;
	_totalCount = (!_moreOlder && !_moreNewer)
		? int(_ids.size())
		: std::max(_totalCount - 1, int(_ids.size()));
}

void MediaView::dropGoneNeighbours() {
	if (!Window::CompactMissingMedia()) {
		return;
	}
	auto dropped = false;
	for (auto i = int(_ids.size()) - 1; i >= 0; --i) {
		if (_ids[i] != _message.id && _goneDownloads.contains(_ids[i])) {
			dropFromWindow(i);
			dropped = true;
		}
	}
	if (dropped) {
		update();
	}
}

bool MediaView::startArrivingPlayback() {
	const auto now = crl::now();
	if (_closing
		|| !isVideo()
		|| _arrivingAttempts >= kArrivingAttempts
		|| (_arrivingTried && now - _arrivingTried < kArrivingRetry)) {
		return false;
	}
	++_arrivingAttempts;
	_arrivingTried = now;
	auto stream = _core->openArrivingStream(_chat, _message.id);
	if (!stream) {
		return false;
	}
	preparePlayer();
	_stream = std::move(stream);
	_arriving = true;
	_loading = false;
	_loadingRadial.stop();
	playStream();
	resizeEvent(nullptr);
	update();
	return true;
}

void MediaView::debugArriving() {
	if (!_player || !_stream) {
		_downloadFailed = false;
		_loading = true;
		_arrivingAttempts = 0;
		_arrivingTried = 0;
		if (!startArrivingPlayback()) {
			std::fprintf(stderr, "[arriving] nothing to play yet\n");
			return;
		}
	}
	std::fprintf(
		stderr,
		"[arriving] position=%lld of %lld status=%d frame=%dx%d\n",
		static_cast<long long>(_player->position()),
		static_cast<long long>(_player->duration()),
		int(_player->mediaStatus()),
		_videoImage.width(),
		_videoImage.height());
}

void MediaView::stopArrivingPlayback() {
	if (!std::exchange(_arriving, false)) {
		return;
	}
	rememberPosition();
	Bridge::StopStream(_stream.get());
	_player->stop();
	_player->setSourceDevice(nullptr);
	_stream.reset();
	_bufferingTimer.stop();
	_videoBuffering = false;
}

void MediaView::startVideoPlayback() {
	if (_closing || !isVideo() || !_message.media || !_message.media->cached) {
		return;
	}
	preparePlayer();
	_stream = _core->openMediaStream(_chat, _message.id);
	if (!_stream) {
		ShowFeedbackToast(
			parentWidget(),
			u"Could not open this %1."_q.arg(mediaNoun()),
			FeedbackCategory::MediaDownload,
			FeedbackSeverity::Warning);
		return;
	}
	playStream();
}

void MediaView::preparePlayer() {
	if (!_player) {
		_player = TakeWarmVideoPlayer();
		if (!_player) {
			_player = std::make_unique<QMediaPlayer>();
			_audio = new QAudioOutput(_player.get());
			Media::ApplyOutputDevice(_audio);
			_player->setAudioOutput(_audio);
			_videoSink = new QVideoSink(_player.get());
			_player->setVideoSink(_videoSink);
		} else {
			_audio = _player->audioOutput();
			_videoSink = _player->videoSink();
		}
		connect(_videoSink, &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
			if (_closing || !frame.isValid()) {
				return;
			}
			_videoFrame = frame;
			_videoFrameStale = true;
			if (_videoImage.isNull()) {
				// Its real shape may differ from what the message said.
				refreshVideoImage();
				update();
			} else {
				update(fitRect());
			}
		});
		connect(_player.get(), &QMediaPlayer::positionChanged, this, [=] {
			if (!_seeking && !_seekThrottle.isActive()) {
				_seekTarget = -1;
			}
			update(barRect());
		});
		connect(_player.get(), &QMediaPlayer::durationChanged, this, [=] { resizeEvent(nullptr); });
		connect(_player.get(), &QMediaPlayer::playbackStateChanged, this, [=](QMediaPlayer::PlaybackState state) {
			const auto playing = (state == QMediaPlayer::PlayingState);
			_playButton->setIconOverride(
				playing ? &st::mediaViewPauseIcon : nullptr,
				playing ? &st::mediaViewPauseIcon : nullptr);
			if (playing) {
				_controlsHideTimer.start();
			} else {
				_controlsHideTimer.stop();
				wakeControls();
			}
		});
		connect(_player.get(), &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &text) {
			_bufferingTimer.stop();
			_videoBuffering = false;
			if (_arriving) {
				// Its index may be at the file's end: it plays once all of
				// it is here, as before.
				QTimer::singleShot(0, this, [=] {
					if (_arriving) {
						stopArrivingPlayback();
						_arrivingAttempts = kArrivingAttempts;
						_loading = true;
						syncLoadingRadial();
						resizeEvent(nullptr);
						update();
					}
				});
				return;
			}
			ShowFeedbackToast(
				parentWidget(),
				text.isEmpty() ? u"Could not play this %1."_q.arg(mediaNoun()) : u"Could not play this %1: %2"_q.arg(mediaNoun(), text),
				FeedbackCategory::MediaDownload,
				FeedbackSeverity::Warning);
		});
		connect(_player.get(), &QMediaPlayer::mediaStatusChanged, this, [=](QMediaPlayer::MediaStatus status) {
			const auto buffering = (status == QMediaPlayer::BufferingMedia
				|| status == QMediaPlayer::StalledMedia
				|| status == QMediaPlayer::LoadingMedia);
			if (!buffering) {
				_bufferingTimer.stop();
				if (std::exchange(_videoBuffering, false)) {
					update(fitRect());
				}
			} else if (!_videoBuffering && !_bufferingTimer.isActive()) {
				_bufferingTimer.start(); // a short one isn't worth a notice
			}
			if ((status == QMediaPlayer::LoadedMedia || status == QMediaPlayer::BufferedMedia) && _resumeAt > 0) {
				_player->setPosition(std::exchange(_resumeAt, 0));
			}
		});
	}
}

void MediaView::playStream() {
	if (_audio) {
		// The player may come from an earlier video: the speakers chosen in
		// Settings may have changed since.
		Media::RefreshOutputDevice(_audio);
	}
	applyVolume();
	const auto speed = isGif() ? 1. : _speed;
	if (_player->pitchCompensationAvailability()
		!= QMediaPlayer::PitchCompensationAvailability::Unavailable) {
		_player->setPitchCompensation(speed != 1.);
	}
	_player->setPlaybackRate(speed);
	applyLoop();
	const auto left = VideoPositions.find(_message.id);
	_resumeAt = (left != VideoPositions.end()) ? left->second : 0;
	_player->setSourceDevice(_stream.get(), Ui::Whatagram::MediaHintUrl(_message.media->mime));
	_player->play();
}

void MediaView::applyVolume() {
	if (_audio) {
		_audio->setVolume(Media::OutputVolume(_volume));
		_audio->setMuted(_muted || isGif());
	}
	_volumeButton->setIconOverride(
		_muted ? &st::mediaViewVolumeOffIcon : nullptr,
		_muted ? &st::mediaViewVolumeOffIcon : nullptr);
}

void MediaView::applyLoop() {
	if (_player) {
		_player->setLoops((_loop || isGif()) ? QMediaPlayer::Infinite : QMediaPlayer::Once);
	}
}

void MediaView::setLoop(bool loop) {
	_loop = loop;
	applyLoop();
	showBadge(loop ? u"Loop on"_q : u"Loop off"_q);
}

void MediaView::openPictureInPicture() {
	if (!_player || !videoReady() || isGif()) {
		return;
	}
	refreshVideoImage();
	_player->disconnect(this);
	if (_videoSink) {
		_videoSink->disconnect(this);
	}
	const auto id = _message.id;
	VideoPip::Open(window(), {
		.stream = std::move(_stream),
		.player = std::move(_player),
		.frame = !_videoImage.isNull() ? _videoImage : _thumbnail,
		.expand = [chat = _chat, id, reopen = _reopen](qint64 position) {
			if (position > 0) {
				VideoPositions[id] = position;
			}
			if (reopen) {
				reopen(chat, id);
			}
		},
	});
	_audio = nullptr;
	_videoSink = nullptr;
	close();
}

void MediaView::togglePlay(bool feedback) {
	if (!_player) {
		return;
	}
	wakeControls();
	const auto willPlay = (_player->playbackState() != QMediaPlayer::PlayingState);
	if (willPlay) {
		_player->play();
	} else {
		_player->pause();
	}
	_centerFeedbackPlaying = willPlay;
	if (!feedback) {
		_centerFeedbackAnimation.stop();
	} else if (!Ui::Whatagram::TelegramAnimationProfile()) { // tdesktop shows no play/pause bubble
		_centerFeedbackAnimation.start([=] { update(); }, 0., 1., 340, anim::easeOutCirc);
	}
}

void MediaView::seekTo(int x) {
	const auto seek = seekRect();
	const auto ratio = std::clamp(double(x - seek.x()) / std::max(seek.width(), 1), 0., 1.);
	seekToPosition(qint64(ratio * durationMs()));
}

void MediaView::seekToPosition(qint64 position) {
	if (!_player || durationMs() <= 0) {
		return;
	}
	_resumeAt = 0;
	_seekTarget = std::clamp<qint64>(position, 0, durationMs());
	// Every seek decodes from the last key frame: while dragging, only some
	// of the positions are worth it. The last one always is.
	if (!_seekThrottle.isActive()) {
		applySeek();
	}
	update(barRect());
}

void MediaView::applySeek() {
	if (_player && _seekTarget >= 0 && _player->position() != _seekTarget) {
		// Back from the end: it goes on playing from there.
		const auto resume = (_player->mediaStatus() == QMediaPlayer::EndOfMedia)
			&& (_seekTarget < durationMs() - 200);
		_player->setPosition(_seekTarget);
		if (resume) {
			_player->play();
		}
		_seekThrottle.start();
	}
}

void MediaView::seekBy(qint64 delta) {
	if (!_player) {
		return;
	}
	wakeControls();
	seekToPosition(shownPosition() + delta);
	showBadge((delta < 0 ? u"\u2212%1 s"_q : u"+%1 s"_q).arg(std::abs(delta) / 1000));
}

void MediaView::setSpeed(double speed) {
	_speed = speed;
	if (_player) {
		if (_player->pitchCompensationAvailability()
			!= QMediaPlayer::PitchCompensationAvailability::Unavailable) {
			_player->setPitchCompensation(_speed != 1.);
		}
		_player->setPlaybackRate(_speed);
	}
	saveSettings();
	update(barRect());
}

void MediaView::showSpeedMenu() {
	_speedMenu.reset(new Ui::PopupMenu(this, st::popupMenuWithIcons));
	Media::FillSpeedMenu(_speedMenu.get(), _speed, [=](double speed) { setSpeed(speed); });
	_speedMenu->setDestroyedCallback([=] { wakeControls(); });
	// Above the button, its right edge on the button's.
	const auto r = speedRect();
	_speedMenu->setForcedOrigin(Ui::PanelAnimation::Origin::BottomRight);
	_speedMenu->popup(mapToGlobal(QPoint(r.x() + r.width(), r.y())));
}

void MediaView::wakeControls() {
	if (!_controlsVisible) {
		_controlsVisible = true;
		setCursor(style::cur_default);
		const auto from = _controlsAnimation.value(0.);
		_controlsAnimation.start([=] {
			applyControlsOpacity(_controlsAnimation.value(1.));
			update();
		}, from, 1., 160, anim::easeOutCirc);
	}
	if (_player && _player->playbackState() == QMediaPlayer::PlayingState) {
		_controlsHideTimer.start();
	} else {
		_controlsHideTimer.stop();
	}
}

void MediaView::updateControlsVisibility() {
	const auto playing = _player && (_player->playbackState() == QMediaPlayer::PlayingState);
	const auto cursorLocal = mapFromGlobal(QCursor::pos());
	const auto inBottomFooter = cursorLocal.y() >= height() - bottomFooterHeight();
	const auto inClose = _closeButton && _closeButton->geometry().contains(cursorLocal);
	const auto keepOpen = _seeking || _adjustingVolume || _speedMenu
		|| barRect().contains(cursorLocal)
		|| stripRect().contains(cursorLocal)
		|| inBottomFooter
		|| inClose;
	if (playing && isVideo() && keepOpen) {
		_controlsHideTimer.start(); // look again later
	} else if (playing && isVideo() && _controlsVisible) {
		_controlsVisible = false;
		setCursor(Qt::BlankCursor);
		const auto from = _controlsAnimation.value(1.);
		_controlsAnimation.start([=] {
			applyControlsOpacity(_controlsAnimation.value(0.));
			update();
		}, from, 0., 220, anim::easeOutCirc);
	}
}

void MediaView::setVolume(int x) {
	const auto vRect = volumeSliderRect();
	_volume = std::clamp(double(x - vRect.x()) / std::max(vRect.width(), 1), 0., 1.);
	_muted = (_volume <= 0.);
	applyVolume(); // saved when the button is released
	update(barRect());
}

void MediaView::setVolumeTo(double volume) {
	_volume = std::clamp(volume, 0., 1.);
	_muted = (_volume <= 0.);
	applyVolume();
	saveSettings();
	wakeControls();
	showBadge(u"Volume %1%"_q.arg(int(std::lround(_volume * 100))));
}

void MediaView::toggleMute() {
	_muted = !_muted;
	if (!_muted && _volume <= 0.) {
		_volume = 0.5;
	}
	applyVolume();
	saveSettings();
	update(barRect());
}

void MediaView::toggleFullscreen() {
	const auto w = window();
	if (w->isFullScreen()) {
		leaveFullscreen();
	} else {
		_restoreMaximized = w->isMaximized();
		w->showFullScreen();
		_madeFullscreen = true;
		hideWindowTitle();
	}
	_fullscreenButton->setIconOverride(
		_madeFullscreen ? &st::mediaViewMinimizeIcon : nullptr,
		_madeFullscreen ? &st::mediaViewMinimizeIcon : nullptr);
	// The overlay follows the window's new size.
	QTimer::singleShot(0, this, [=] {
		setGeometry(parentWidget()->rect());
		resizeEvent(nullptr);
	});
}

// Fullscreen is the picture only. The window lays its content out again
// whenever its title bar goes or comes back.
void MediaView::hideWindowTitle() {
	for (const auto child : window()->children()) {
		const auto title = dynamic_cast<Ui::Platform::TitleWidget*>(child);
		if (title && !title->isHidden()) {
			_hiddenTitle = title;
			title->hide();
		}
	}
}

void MediaView::restoreWindowTitle() {
	if (const auto title = _hiddenTitle.data()) {
		_hiddenTitle = nullptr;
		title->show();
	}
}

void MediaView::leaveFullscreen() {
	restoreWindowTitle();
	if (_restoreMaximized) {
		window()->showMaximized();
	} else {
		window()->showNormal();
	}
	_madeFullscreen = false;
	_restoreMaximized = false;
}

void MediaView::rotate() {
	if (_image.isNull()) {
		return;
	}
	const auto prevFit = fitRect();
	// tdesktop: rotate counter-clockwise by 90 degrees.
	_rotation = (_rotation + 270) % 360;
	_image = _image.transformed(QTransform().rotate(-90));
	_zoom = 0.;
	_pan = {};
	_zoomAnimation.stop();
	_animCurrentZoom = 0.;
	if (anim::Disabled() || !isVisible()) {
		_rotateAnimation.stop();
		_rotateStartAngle = 0.;
		_rotateStartScale = 1.;
		update();
		return;
	}
	const auto nextFit = fitRect();
	_rotateStartScale = prevFit.width() / double(std::max(nextFit.height(), 1));
	_rotateStartAngle = (_rotateAnimation.animating() ? (1. - _rotateAnimation.value(1.)) * _rotateStartAngle : 0.) + 90.;
	_rotateAnimation.start([=] { update(); }, 0., 1., Ui::Whatagram::TelegramAnimationProfile() ? 1 : 180, anim::easeOutCirc);
}

void MediaView::copy() {
	if (viewOnly()) {
		return;
	}
	Viewer::CopyImage(parentWidget(), _image);
}

void MediaView::contextMenuEvent(QContextMenuEvent *e) {
	if (speedRect().contains(e->pos())) {
		showSpeedMenu();
		e->accept();
		return;
	}
	showContextMenu(e->globalPos());
	e->accept();
}

void MediaView::showContextMenu(QPoint globalPosition) {
	if (_closing) {
		return;
	}
	wakeControls();
	_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto menu = _contextMenu.get();
	const auto viewOnce = viewOnly();
	const auto photo = !isVideo();
	const auto ready = !_loading && !_downloadFailed && !_arriving;
	if (!viewOnce && ready) {
		menu->addAction(u"Save as…"_q, [=] { save(); }, &st::menuIconDownload);
	}
	if (!viewOnce && photo && !_image.isNull()) {
		menu->addAction(isSticker() ? u"Copy sticker"_q : u"Copy photo"_q, [=] { copy(); }, &st::menuIconCopy);
	}
	if (!viewOnce) {
		menu->addAction(u"Forward"_q, [=] {
			const auto id = _message.id;
			close();
			_forwardRequests.fire({ _chat, id });
		}, &st::menuIconForward);
	}
	menu->addAction(u"Show in chat"_q, [=] {
		const auto id = _message.id;
		close();
		_showInChatRequests.fire({ _chat, id });
	}, &st::menuIconShowInChat);
	if (isSticker()) {
		const auto favorite = _core->stickerIsFavorite(_chat, _message.id);
		menu->addAction(
			favorite ? u"Remove from favorites"_q : u"Add to favorites"_q,
			[=] { toggleFavorite(); },
			favorite ? &st::menuIconUnfave : &st::menuIconFave);
	} else if (photo && !_image.isNull()) {
		menu->addAction(u"Rotate"_q, [=] { rotate(); }, &st::menuIconRotate);
	} else if (videoReady() && !isGif() && _player) {
		menu->addAction(u"Picture in picture"_q, [=] { openPictureInPicture(); }, &st::menuIconPip);
		menu->addAction(
			_loop ? u"Play once"_q : u"Loop"_q,
			[=] { setLoop(!_loop); },
			&st::menuIconLoop);
	}
	menu->addSeparator();
	Ui::Menu::CreateAddActionCallback(menu)({
		.text = u"Delete"_q,
		.handler = [=] { deleteCurrent(); },
		.icon = &st::menuIconDeleteAttention,
		.isAttention = true,
	});
	menu->popup(globalPosition);
}

void MediaView::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	wakeControls();
	if (seekRect().contains(pos)) {
		_seeking = true;
		seekTo(pos.x());
	} else if (volumeSliderRect().contains(pos)) {
		_adjustingVolume = true;
		setVolume(pos.x());
	} else if (speedRect().contains(pos)) {
		setSpeed(Media::NextSpeed(_speed));
	} else if (barRect().contains(pos)) {
		// Between the controls: nothing, not the video under them.
	} else if (const auto idx = stripIndexAt(pos); idx >= 0) {
		showIndex(idx);
	} else if (_downloadFailed && retryRect().contains(pos)) {
		_failedDownloads.erase(_message.id);
		_goneDownloads.erase(_message.id);
		_downloadFailed = false;
		_loading = true;
		_downloadProgress = -1.;
		_core->downloadMedia(_chat, _message.id);
		syncLoadingRadial();
		resizeEvent(nullptr);
		update();
	} else if (const auto nav = navAt(pos); nav != Nav::None && (!zoomed() || !imageRect().contains(pos))) {
		_pressedNav = nav;
		update(navPillRect(nav));
	} else if (zoomed() && imageRect().contains(pos)) {
		if (_zoomAnimation.animating()) {
			_zoom = (_animCurrentZoom > 0.) ? _animCurrentZoom : _zoom;
			_pan = _animCurrentPan;
			_zoomAnimation.stop();
			_animCurrentZoom = 0.;
		}
		_panning = true;
		_panStart = pos;
		_panFrom = _pan;
		setCursor(style::cur_pointer);
	} else if (videoReady() && (immersive() || fitRect().contains(pos))) {
		togglePlay();
	} else if (!imageRect().contains(pos)
		&& !barRect().contains(pos)
		&& !stripRect().contains(pos)
		&& !captionRect().contains(pos)
		&& pos.y() < height() - bottomFooterHeight()) {
		// tdesktop: a click on the dark area closes the viewer.
		close();
	}
}

void MediaView::mouseMoveEvent(QMouseEvent *e) {
	// Hiding the cursor makes Windows report a move that wasn't one.
	const auto global = e->globalPosition().toPoint();
	if (std::exchange(_lastMouse, global) == global) {
		return;
	}
	wakeControls();
	if (_seeking) {
		seekTo(e->pos().x());
		if (_player && seekRect().width() > 0) {
			const auto r = std::clamp(double(e->pos().x() - seekRect().x()) / seekRect().width(), 0., 1.);
			QToolTip::showText(global, Media::FormatDuration(qint64(r * durationMs())), this);
		}
		return;
	} else if (_adjustingVolume) {
		setVolume(e->pos().x());
		return;
	} else if (_panning) {
		_pan = _panFrom + QPointF(e->pos() - _panStart);
		update();
		return;
	}
	const auto overSeek = seekRect().contains(e->pos());
	if (_overSeek != overSeek) {
		_overSeek = overSeek;
		update(barRect());
	}
	const auto nav = navAt(e->pos());
	if (_overNav != nav) {
		_overNav = nav;
		_navHover.setOver((nav != Nav::None) ? std::optional(int(nav)) : std::nullopt, [=] { update(); });
	}
	if (overSeek && _player && seekRect().width() > 0) {
		const auto r = std::clamp(double(e->pos().x() - seekRect().x()) / seekRect().width(), 0., 1.);
		QToolTip::showText(global, Media::FormatDuration(qint64(r * durationMs())), this);
	} else if (speedRect().contains(e->pos())) {
		QToolTip::showText(global, u"Speed (right-click for all)"_q, this);
	} else if (nav != Nav::None && navPillRect(nav).contains(e->pos())) {
		QToolTip::showText(
			e->globalPosition().toPoint(),
			(nav == Nav::Previous) ? u"Previous (Left)"_q : u"Next (Right)"_q,
			this);
	} else {
		QToolTip::hideText();
	}
	const auto clickable = (nav != Nav::None)
		|| (stripIndexAt(e->pos()) >= 0)
		|| (_downloadFailed && retryRect().contains(e->pos()))
		|| overSeek
		|| volumeSliderRect().contains(e->pos())
		|| speedRect().contains(e->pos())
		|| (zoomed() && imageRect().contains(e->pos()));
	setCursor(clickable ? style::cur_pointer : style::cur_default);
}

void MediaView::mouseReleaseEvent(QMouseEvent *e) {
	if (std::exchange(_seeking, false)) {
		applySeek();
	}
	if (std::exchange(_adjustingVolume, false)) {
		saveSettings();
	}
	if (_pressedNav != Nav::None) {
		const auto pressed = _pressedNav;
		_pressedNav = Nav::None;
		update(navPillRect(pressed));
		if (navAt(e->pos()) == pressed) {
			step(pressed == Nav::Previous ? -1 : 1);
		}
	}
	if (_panning) {
		_panning = false;
		setCursor(style::cur_default);
	}
}

void MediaView::mouseDoubleClickEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	} else if (overControl(e->pos())) {
		mousePressEvent(e); // two quick clicks on a control are two clicks
		return;
	} else if (isVideo()) {
		if (videoReady() && (immersive() || fitRect().contains(e->pos()))) {
			togglePlay(false); // the first click paused or resumed it
			toggleFullscreen();
		}
		return;
	}
	// Fit <-> actual size (or twice the fit for small photos), zoomed around click point.
	if (_image.isNull() || !imageRect().contains(e->pos())) {
		return;
	}
	const auto fs = fitScale();
	if (zoomed()) {
		animateZoomTo(0., {});
	} else {
		setZoom(fs < 1. ? 1. : fs * 2., QPointF(e->pos()));
	}
}

void MediaView::wheelEvent(QWheelEvent *e) {
	const auto delta = e->angleDelta().y();
	if (!delta) {
		return;
	}
	if (barRect().contains(e->position().toPoint())) {
		setVolumeTo((_muted ? 0. : _volume) + kVolumeStep * delta / 120.);
		return;
	}
	// tdesktop: Ctrl+wheel zooms around the cursor; plain wheel scrolls a
	// zoomed photo or steps between items.
	if ((e->modifiers() & Qt::ControlModifier) && !_image.isNull()) {
		const auto current = zoomed() ? _zoom : fitScale();
		setZoom(delta > 0 ? current * kZoomStep : current / kZoomStep, e->position());
		return;
	}
	if (!_image.isNull()) {
		const auto shown = imageRect();
		if (zoomed() && (shown.height() > height() || shown.width() > width())) {
			_zoomAnimation.stop();
			_animCurrentZoom = 0.;
			_pan += QPointF(e->angleDelta().x(), delta) / 2.;
			update();
			return;
		}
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
		_navHover.clear([=] { update(); });
	}
}

bool MediaView::videoKeyPress(QKeyEvent *e) {
	const auto key = e->key();
	if (!videoReady() || isGif() || (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
		return false;
	}
	// The arrows walk the chat's media; with Shift, or where there is
	// nothing to walk to, they seek.
	const auto seeks = (e->modifiers() & Qt::ShiftModifier) || immersive() || (_ids.size() < 2);
	if (seeks && (key == Qt::Key_Left || key == Qt::Key_Right)) {
		seekBy(key == Qt::Key_Left ? -kArrowSeek : kArrowSeek);
	} else if (key == Qt::Key_J || key == Qt::Key_L) {
		seekBy(key == Qt::Key_J ? -kLetterSeek : kLetterSeek);
	} else if (key == Qt::Key_K) {
		togglePlay();
	} else if (key == Qt::Key_Up || key == Qt::Key_Down) {
		setVolumeTo((_muted ? 0. : _volume) + (key == Qt::Key_Up ? kVolumeStep : -kVolumeStep));
	} else if (key == Qt::Key_Less || key == Qt::Key_Greater) {
		setSpeed(Media::StepSpeed(_speed, key == Qt::Key_Less ? -1 : 1));
		wakeControls();
		showBadge(Media::FormatSpeed(_speed));
	} else if (key >= Qt::Key_0 && key <= Qt::Key_9) {
		wakeControls();
		seekToPosition(durationMs() * (key - Qt::Key_0) / 10);
	} else if (key == Qt::Key_Home) {
		wakeControls();
		seekToPosition(0);
	} else if (key == Qt::Key_P) {
		openPictureInPicture();
	} else {
		return false;
	}
	return true;
}

void MediaView::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if (videoKeyPress(e)) {
		return;
	} else if (key == Qt::Key_Escape) {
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
		const auto current = zoomed() ? _zoom : fitScale();
		setZoom(current * kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_Minus) {
		const auto current = zoomed() ? _zoom : fitScale();
		setZoom(current / kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_R && !isVideo() && !isSticker()) {
		rotate();
	} else if (key == Qt::Key_0) {
		animateZoomTo(0., {});
	} else if (e->matches(QKeySequence::Copy)) {
		copy();
	} else if (e->matches(QKeySequence::Save)) {
		save();
	}
}

void MediaView::ensureStripThumbs() {
	const auto [first, last] = stripRange();
	auto wanted = std::vector<int>();
	for (auto i = first; i < last; ++i) {
		wanted.push_back(i);
	}
	// The next and previous items are fetched ahead, so ←/→ stay quick
	// without a strip of the whole chat around them.
	for (const auto i : { _index - 1, _index + 1 }) {
		if (i >= 0 && i < int(_ids.size()) && !ranges::contains(wanted, i)) {
			wanted.push_back(i);
		}
	}
	auto missing = QStringList();
	for (const auto i : wanted) {
		// Until the real image is decoded (a blurry embedded thumbnail
		// only stands in), keep looking at it.
		if (!_stripSharp.contains(_ids[i])) {
			missing.push_back(_ids[i]);
		}
	}
	if (missing.isEmpty()) {
		return;
	}
	const auto target = QSize(st::mediaViewStripCell * 2, st::mediaViewStripCell * 2);
	for (const auto &msg : _core->messagesById(_chat, missing)) {
		if (!msg.media) {
			continue;
		}
		if (!msg.media->cached) {
			// Not here yet: fetch it like a bubble on screen would.
			if (msg.media->unavailable) {
				_goneDownloads.insert(msg.id);
			}
			if (!_stripRequested.contains(msg.id)
				&& !_failedDownloads.contains(msg.id)
				&& !msg.media->unavailable
				&& AutoDownload::Allowed(msg.media->kind, msg.media->size, _chat.endsWith(u"@g.us"_q))) {
				_stripRequested.insert(msg.id);
				const auto id = msg.id;
				QTimer::singleShot(0, this, [=] { _core->downloadMedia(_chat, id); });
			}
		}
		if (!msg.media->thumbnail.isEmpty() && !_stripThumbs.contains(msg.id)) {
			QImage thumb;
			thumb.loadFromData(msg.media->thumbnail);
			if (!thumb.isNull()) {
				_stripThumbs[msg.id] = std::move(thumb);
			}
		}
		if (msg.media->cached && _stripLoading.size() < 2 * kStripWindow + 1) {
			const auto isVid = (msg.media->kind == Bridge::Kind::Video);
			if (isVid && _stripVideoExtracting.size() >= 2) {
				continue;
			}
			if (!_stripLoading.insert(msg.id).second) {
				continue;
			}
			if (isVid) {
				_stripVideoExtracting.insert(msg.id);
			}
			const auto id = msg.id;
			const auto mime = msg.media->mime;
			auto done = [=](QImage image) {
				_stripLoading.erase(id);
				_stripVideoExtracting.erase(id);
				if (!image.isNull() && _ids.contains(id)) {
					_stripSharp.insert(id);
					_stripThumbs[id] = std::move(image);
					update(stripRect());
				}
			};
			if (isVid) {
				Ui::Whatagram::ReadVideoPreview(this, _core->openMediaStream(_chat, id), mime, target, std::move(done));
			} else {
				Ui::Whatagram::ReadMediaPreview(this, _core->openMediaStream(_chat, id), target, false, std::move(done));
			}
		}
	}
	dropGoneNeighbours();
	update(stripRect());
}

void MediaView::deleteCurrent() {
	if (_message.id.isEmpty()) {
		return;
	}
	const auto id = _message.id;
	_pendingDeletes.insert(id);
	_core->deleteForMe(_chat, id);
	ShowFeedbackToast(parentWidget(), u"Message deleted."_q);
	removeCurrent();
}

void MediaView::removeCurrent() {
	_stripThumbs.erase(_message.id);
	_stripSharp.erase(_message.id);
	_ids.removeAt(_index);
	if (_ids.isEmpty()) {
		close();
	} else {
		showIndex(std::min(_index, int(_ids.size()) - 1));
	}
}

void MediaView::save() {
	if (viewOnly()) {
		return;
	}
	if (_loading || _arriving || _downloadFailed) {
		ShowFeedbackToast(parentWidget(), u"The file is not downloaded yet."_q, FeedbackCategory::Storage, FeedbackSeverity::Warning);
		return;
	}
	auto stream = _core->openMediaStream(_chat, _message.id);
	if (!stream) {
		ShowFeedbackToast(parentWidget(), u"The file is not downloaded yet."_q, FeedbackCategory::Storage, FeedbackSeverity::Warning);
		return;
	}
	const auto media = _message.media;
	const auto suffix = media
		? QMimeDatabase().mimeTypeForName(media->mime.section(u';', 0, 0)).preferredSuffix()
		: QString();
	const auto ext = suffix.isEmpty() ? (isVideo() ? u"mp4"_q : u"jpg"_q) : suffix;
	const auto name = (media && !media->fileName.isEmpty())
		? media->fileName
		: u"whatsapp_%1.%2"_q
			.arg(QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q))
			.arg(ext);
	const auto sharedStream = std::shared_ptr<QIODevice>(std::move(stream));
	Viewer::SaveMedia(
		this,
		parentWidget(),
		name,
		isVideo(),
		[sharedStream](const QString &path) {
			return Ui::Whatagram::CopyDeviceToFile(*sharedStream, path);
		});
}

void MediaView::close() {
	if (_closing) {
		return;
	}
	_closing = true;
	_closedAt.fire_copy(_message.id);
	rememberPosition();
	if (_player) {
		Bridge::StopStream(_stream.get());
		_player->stop();
	}
	if (_madeFullscreen) {
		leaveFullscreen();
	}
	setAttribute(Qt::WA_TransparentForMouseEvents);
	// Controls go at once; the picture and the dimming fade out.
	for (const auto child : findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
		child->hide();
	}
	hide();
	deleteLater();
}

} // namespace Window
