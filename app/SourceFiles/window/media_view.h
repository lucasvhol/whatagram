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
#include "ui/effects/animations.h"
#include "base/object_ptr.h"

#include <QtCore/QBuffer>
#include <QtCore/QPointer>

class QMediaPlayer;
class QAudioOutput;
class QVideoWidget;

namespace Ui {
class IconButton;
} // namespace Ui

namespace Ui::Telezap {
class StickerPlayer;
} // namespace Ui::Telezap

namespace Window {

class MediaView final : public Ui::RpWidget {
public:
	MediaView(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &chat,
		const Bridge::Message &message);
	~MediaView();

	// Forward was clicked: (chat, message id). The viewer closes.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> forwardRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	enum class Nav {
		None,
		Previous,
		Next,
	};

	void showIndex(int index);
	void loadCurrent();
	void clearMedia();
	[[nodiscard]] QRect fitRect() const; // photo or video fitted to the view
	[[nodiscard]] QRect imageRect() const; // the photo with zoom and pan
	[[nodiscard]] QRect barRect() const;
	[[nodiscard]] QRect seekRect() const;
	[[nodiscard]] QRect speedRect() const;
	[[nodiscard]] QRect navRect(Nav nav) const;
	[[nodiscard]] Nav navAt(QPoint point) const;
	[[nodiscard]] bool isVideo() const;
	[[nodiscard]] bool isSticker() const;
	// Stickers: add to or remove from favorites (synced to the phone).
	void toggleFavorite();
	void updateFaveButton();
	[[nodiscard]] bool zoomed() const;
	void setZoom(double zoom, QPointF around);
	void step(int delta);
	void togglePlay();
	void seekTo(int x);
	void cycleSpeed();
	void toggleMute();
	void toggleFullscreen();
	void rotate();
	void copy();
	void save();
	void close();

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	QStringList _ids; // the chat's photos and videos, oldest first
	int _index = 0;
	Bridge::Message _message;
	QByteArray _bytes;
	QImage _image;
	QImage _thumbnail; // shown blurred while the full media downloads
	// Animated stickers (WebP or Lottie) play here too.
	std::unique_ptr<Ui::Telezap::StickerPlayer> _sticker;
	QTimer _stickerTimer;
	bool _loading = false;
	int _rotation = 0; // degrees, photos only
	double _zoom = 0.; // 0: fit to the view
	QPointF _pan;
	bool _panning = false;
	QPoint _panStart;
	QPointF _panFrom;
	Nav _overNav = Nav::None;
	int _wheelAccumulated = 0; // plain wheel: one item per notch
	std::unique_ptr<QIODevice> _stream; // video, decrypted as played
	std::unique_ptr<QMediaPlayer> _player;
	QAudioOutput *_audio = nullptr;
	QPointer<QVideoWidget> _video;
	double _speed = 1.;
	// tdesktop's viewer opens and closes with a quick fade and zoom.
	Ui::Animations::Simple _shownAnimation;
	bool _closing = false;
	bool _madeFullscreen = false;
	object_ptr<Ui::IconButton> _closeButton;
	object_ptr<Ui::IconButton> _saveButton;
	object_ptr<Ui::IconButton> _copyButton;
	object_ptr<Ui::IconButton> _faveButton;
	object_ptr<Ui::IconButton> _forwardButton;
	object_ptr<Ui::IconButton> _rotateButton;
	object_ptr<Ui::IconButton> _playButton;
	object_ptr<Ui::IconButton> _volumeButton;
	object_ptr<Ui::IconButton> _fullscreenButton;
	bool _seeking = false;
	rpl::event_stream<std::pair<QString, QString>> _forwardRequests;
};

} // namespace Window
