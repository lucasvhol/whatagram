// SPDX-License-Identifier: GPL-3.0-or-later
//
// In-app media viewer: a dark overlay over the main window that shows a
// photo or plays a video (tdesktop's Media::View::OverlayWidget, reduced).
// Media is read decrypted into memory and played from there, so viewing
// never writes a plaintext copy to disk; Save writes one where asked.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QBuffer>
#include <QtCore/QPointer>

class QMediaPlayer;
class QAudioOutput;
class QVideoWidget;

namespace Ui {
class IconButton;
} // namespace Ui

namespace Window {

class MediaView final : public Ui::RpWidget {
public:
	MediaView(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &chat,
		const Bridge::Message &message);
	~MediaView();

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect contentRect() const;
	[[nodiscard]] QRect barRect() const;
	[[nodiscard]] QRect seekRect() const;
	[[nodiscard]] bool isVideo() const;
	void togglePlay();
	void seekTo(int x);
	void save();
	void close();

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const Bridge::Message _message;
	QByteArray _bytes;
	QImage _image;
	QBuffer _buffer;
	std::unique_ptr<QMediaPlayer> _player;
	QAudioOutput *_audio = nullptr;
	QPointer<QVideoWidget> _video;
	object_ptr<Ui::IconButton> _closeButton;
	object_ptr<Ui::IconButton> _saveButton;
	object_ptr<Ui::IconButton> _playButton;
	bool _seeking = false;
};

} // namespace Window
