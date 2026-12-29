// SPDX-License-Identifier: GPL-3.0-or-later
//
// In-app media viewer (tdesktop's Media::View::OverlayWidget, reduced): a
// dark overlay that steps through the chat's photos and videos.
// - Photos: zoom (Ctrl+wheel, +/-), drag to pan, double-click fit / 100%,
//   the plain wheel moves between items (as tdesktop),
//   rotate, copy, save, forward.
// - Videos: play/pause, seek, speed, volume, fullscreen.
// Photos are decrypted into memory; videos stream from the encrypted
// cache chunk by chunk (large ones start at once). Viewing never writes a
// plaintext copy to disk; Save writes one where asked.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"

#include <QtCore/QTimer>
#include "ui/box_chrome.h"
#include "ui/effects/animations.h"
#include "ui/effects/radial_animation.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"

#include <QtCore/QBuffer>
#include <QtCore/QPointer>
#include <QtMultimedia/QVideoFrame>
#include <array>
#include <map>
#include <set>

class QMediaPlayer;
class QAudioOutput;
class QVideoSink;

namespace Ui {
class IconButton;
class PopupMenu;
} // namespace Ui

namespace Ui::Whatagram {
class StickerPlayer;
} // namespace Ui::Whatagram

namespace Window {

class MediaView final : public Ui::RpWidget {
public:
	MediaView(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &chat,
		const Bridge::Message &message,
		uint32_t categoryMask = 0);
	~MediaView();
	[[nodiscard]] int feedbackBottomInset() const;
	// Right click (tdesktop): the bottom bar's actions in one menu.
	void showContextMenu(QPoint globalPosition);
	// The photos and videos shown as one album with a message (itself
	// included, in chat order), or none. The strip shows only those.
	void setAlbumResolver(Fn<std::vector<QString>(const QString &id)> resolver);

	// Forward was clicked: (chat, message id). The viewer closes.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> forwardRequests() const;
	// Show in Chat was clicked: (chat, message id). The viewer closes.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> showInChatRequests() const;
	void debugArriving(); // see --view-arriving
	// Picture in picture wants the viewer back: (chat, message id). Called
	// after this viewer is gone.
	void setReopenHandler(Fn<void(const QString &chat, const QString &id)> handler);
	// Fired when the viewer closes with the last viewed message id.
	[[nodiscard]] rpl::producer<QString> closedAt() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	// Only looked at: disappearing messages and our view-once ones can't be
	// saved, copied or forwarded from here.
	[[nodiscard]] bool viewOnly() const;
	enum class Nav {
		None,
		Previous,
		Next,
	};

	void showIndex(int index);
	void refreshWindow();
	void removeCurrent();
	void loadCurrent();
	void decodePhotoAside();
	void clearMedia();
	[[nodiscard]] QRect fitRect() const; // photo or video fitted to the view
	[[nodiscard]] QRect imageRect() const; // the photo with zoom and pan
	[[nodiscard]] QRect metadataRect() const;
	[[nodiscard]] QRect barRect() const;
	[[nodiscard]] QRect stripRect() const;
	[[nodiscard]] QString captionText() const;
	[[nodiscard]] QRect captionRect() const;
	[[nodiscard]] QRect retryRect() const;
	[[nodiscard]] QString retryText() const;
	[[nodiscard]] QString mediaNoun() const; // "photo", "video", "GIF"...
	[[nodiscard]] bool isGif() const;
	[[nodiscard]] bool videoReady() const; // its controls are on screen
	// A video in a fullscreen window: it fills the screen, controls over it.
	[[nodiscard]] bool immersive() const;
	// A click here belongs to a control, not to the photo or video.
	[[nodiscard]] bool overControl(QPoint point) const;
	[[nodiscard]] int timeWidth() const;
	[[nodiscard]] qint64 durationMs() const;
	[[nodiscard]] qint64 shownPosition() const;
	[[nodiscard]] QRect seekRect() const;
	[[nodiscard]] QRect volumeSliderRect() const;
	[[nodiscard]] QRect speedRect() const;
	[[nodiscard]] QRect navRect(Nav nav) const;
	[[nodiscard]] QRect navPillRect(Nav nav) const;
	[[nodiscard]] Nav navAt(QPoint point) const;
	[[nodiscard]] int bottomFooterHeight() const;
	[[nodiscard]] int bottomChromeHeight() const;
	void applyControlsOpacity(qreal opacity);
	[[nodiscard]] std::pair<int, int> stripRange() const;
	[[nodiscard]] QRect stripCellRect(int stripPos) const;
	[[nodiscard]] int stripIndexAt(QPoint point) const;
	[[nodiscard]] bool isVideo() const;
	[[nodiscard]] bool isSticker() const;
	// Stickers: add to or remove from favorites (synced to the phone).
	void toggleFavorite();
	void updateFaveButton();
	[[nodiscard]] bool zoomed() const;
	[[nodiscard]] double fitScale() const;
	[[nodiscard]] QRect rectForZoom(double zoom, QPointF pan) const;
	void animateZoomTo(double targetZoom, QPointF targetPan);
	void setZoom(double zoom, QPointF around);
	void step(int delta);
	// Compact missing photos: neighbours the phone no longer has are left
	// out of ←/→ and the strip (the one opened stays).
	[[nodiscard]] bool hidesGone(const QString &id);
	void dropFromWindow(int index);
	void dropGoneNeighbours();
	void startVideoPlayback();
	// Plays a video whose start has arrived; false: not yet, or not possible.
	bool startArrivingPlayback();
	void stopArrivingPlayback(); // the file is broken or its download ended
	void preparePlayer();
	void playStream();
	void togglePlay(bool feedback = true);
	void seekTo(int x);
	void seekToPosition(qint64 position);
	void seekBy(qint64 delta);
	void applySeek();
	void setVolume(int x);
	void setVolumeTo(double volume);
	void applyVolume();
	void showSpeedMenu();
	void setSpeed(double speed);
	void setLoop(bool loop);
	void applyLoop();
	void rememberPosition();
	void openPictureInPicture();
	void refreshVideoImage();
	void showBadge(const QString &text);
	[[nodiscard]] bool videoKeyPress(QKeyEvent *e);
	void wakeControls();
	void updateControlsVisibility();
	void toggleMute();
	void toggleFullscreen();
	void leaveFullscreen();
	void hideWindowTitle();
	void restoreWindowTitle();
	void rotate();
	void copy();
	void save();
	void deleteCurrent();
	void ensureStripThumbs();
	void loadSettings();
	void saveSettings() const;
	void close();

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const uint32_t _categoryMask = 0;
	QStringList _ids; // bounded window around the current item, oldest first
	Fn<std::vector<QString>(const QString &id)> _albumOf;
	// stripRange()'s album lookup, kept until the current item changes.
	mutable QString _albumFor;
	mutable QStringList _albumWindow;
	mutable std::pair<int, int> _albumRange;
	int _index = 0;
	int _totalCount = 0;
	int _hiddenGone = 0; // left out of the window by dropGoneNeighbours
	bool _moreOlder = false;
	bool _moreNewer = false;
	bool _windowDirty = false;
	std::set<QString> _pendingDeletes;
	Bridge::Message _message;
	QByteArray _bytes;
	QImage _image;
	// The last frame, turned upright and converted when it is painted.
	QVideoFrame _videoFrame;
	bool _videoFrameStale = false;
	QImage _videoImage;
	QImage _thumbnail; // shown blurred while the full media downloads
	int _photoGeneration = 0; // a photo decoded aside is still the current one
	// Animated stickers (WebP or Lottie) play here too.
	std::unique_ptr<Ui::Whatagram::StickerPlayer> _sticker;
	QTimer _stickerTimer;
	bool _loading = false;
	bool _videoBuffering = false;
	bool _downloadFailed = false;
	std::set<QString> _failedDownloads;
	std::set<QString> _goneDownloads; // the phone no longer has them
	double _downloadProgress = -1.;
	int _rotation = 0; // degrees, photos only
	double _zoom = 0.; // 0: fit to the view
	QPointF _pan;
	bool _panning = false;
	QPoint _panStart;
	QPointF _panFrom;
	Nav _overNav = Nav::None;
	Nav _pressedNav = Nav::None;
	Ui::Whatagram::HoverAnimator<int> _navHover;
	Ui::Whatagram::HoverAnimator<int> _buttonHover; // by hoverButtons() index
	[[nodiscard]] std::array<Ui::IconButton*, 12> hoverButtons() const;
	// The busy ring: tdesktop's radial animation, ticking with the other
	// animations and repainting only itself.
	Ui::RadialAnimation _loadingRadial{ [this](crl::time now) { return loadingTick(now); } };
	void syncLoadingRadial();
	bool loadingTick(crl::time now);
	[[nodiscard]] QRect loadingRect() const;
	int _bottomActionsLeft = 0;
	int _wheelAccumulated = 0; // plain wheel: one item per notch
	std::unique_ptr<QIODevice> _stream; // video, decrypted as played
	std::unique_ptr<QMediaPlayer> _player;
	QAudioOutput *_audio = nullptr;
	QVideoSink *_videoSink = nullptr;
	double _speed = 1.;
	double _volume = 1.;
	bool _muted = false;
	bool _loop = false;
	bool _arriving = false; // plays while it downloads
	int _arrivingAttempts = 0;
	crl::time _arrivingTried = 0;
	qint64 _resumeAt = 0; // applied once the video is loaded
	qint64 _seekTarget = -1; // where the user wants it, -1: nowhere else
	QTimer _seekThrottle;
	QTimer _bufferingTimer;
	Fn<void(const QString &chat, const QString &id)> _reopen;
	std::map<QString, QImage> _stripThumbs;
	std::set<QString> _stripLoading;
	std::set<QString> _stripSharp;
	std::set<QString> _stripRequested;
	std::set<QString> _stripVideoExtracting;
	Ui::Animations::Simple _zoomAnimation;
	double _animFromZoom = 0.;
	QPointF _animFromPan;
	double _animCurrentZoom = 0.;
	QPointF _animCurrentPan;
	Ui::Animations::Simple _rotateAnimation;
	double _rotateStartAngle = 0.;
	double _rotateStartScale = 1.;
	bool _closing = false;
	bool _madeFullscreen = false;
	QPointer<QWidget> _hiddenTitle; // the window's title bar, in fullscreen
	bool _restoreMaximized = false;
	QPoint _lastMouse;
	object_ptr<Ui::IconButton> _closeButton;
	object_ptr<Ui::IconButton> _deleteButton;
	object_ptr<Ui::IconButton> _saveButton;
	object_ptr<Ui::IconButton> _showInChatButton;
	object_ptr<Ui::IconButton> _copyButton;
	object_ptr<Ui::IconButton> _faveButton;
	object_ptr<Ui::IconButton> _forwardButton;
	object_ptr<Ui::IconButton> _rotateButton;
	object_ptr<Ui::IconButton> _playButton;
	object_ptr<Ui::IconButton> _volumeButton;
	object_ptr<Ui::IconButton> _pipButton;
	object_ptr<Ui::IconButton> _fullscreenButton;
	bool _seeking = false;
	bool _adjustingVolume = false;
	bool _overSeek = false;
	base::unique_qptr<Ui::PopupMenu> _speedMenu;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	QTimer _controlsHideTimer;
	bool _controlsVisible = true;
	Ui::Animations::Simple _controlsAnimation;
	QTimer _zoomBadgeTimer;
	bool _showZoomBadge = false;
	QString _badgeText; // empty: the zoom level
	Ui::Animations::Simple _centerFeedbackAnimation;
	bool _centerFeedbackPlaying = false;
	rpl::event_stream<std::pair<QString, QString>> _forwardRequests;
	rpl::event_stream<std::pair<QString, QString>> _showInChatRequests;
	rpl::event_stream<QString> _closedAt;
};

} // namespace Window
