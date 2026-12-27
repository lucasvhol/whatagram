// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Send files" confirmation (a reduced tdesktop SendFilesBox): a preview of
// what is about to be sent, a caption field, and whether photos are
// compressed or sent as files. Shown as a dimmed overlay over the window.
#pragma once

#include "history/send_files.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <vector>

class QAudioOutput;
class QMediaPlayer;
class QVideoSink;

namespace Ui {
class InputField;
class Checkbox;
class IconButton;
class RoundButton;
} // namespace Ui

namespace History {

struct SendFilesResult {
	QString caption;
	bool compress = true;
	int64_t scheduleAt = 0; // unix seconds; 0: now
	bool viewOnce = false; // one photo or video, opened once
};

class SendFilesBox final : public Ui::RpWidget {
public:
	// `names`: the "@Full Name" mentions in the caption, never mistakes.
	SendFilesBox(
		QWidget *parent,
		std::vector<PendingFile> files,
		const QString &caption,
		const std::vector<QString> &names = {});
	~SendFilesBox() override;

	[[nodiscard]] const std::vector<PendingFile> &files() const;
	[[nodiscard]] rpl::producer<SendFilesResult> confirmed() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	struct PreviewItem {
		QImage thumb;
		int durationSecs = 0;
		bool loading = false;
	};
	enum class RowAction {
		None,
		MoveUp,
		MoveDown,
		Remove,
	};
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] QRect listRect() const;
	[[nodiscard]] int maxPreviewHeight() const;
	[[nodiscard]] int previewHeight() const;
	[[nodiscard]] int maxScroll() const;
	[[nodiscard]] QString title() const;
	void loadPreviewsFrom(int startIndex);
	void updateControls();
	void addMoreFiles();
	void removeAt(int index);
	void moveUp(int index);
	void moveDown(int index);
	void confirm();
	void confirmAt(int64_t at);
	void close();
	[[nodiscard]] bool isSingleVideoPreview() const;
	[[nodiscard]] QRect singleVideoDestRect() const;
	[[nodiscard]] QRect videoPlayButtonRect() const;
	[[nodiscard]] QRect videoMuteButtonRect() const;
	[[nodiscard]] QRect videoSeekBarRect() const;
	void toggleVideoPlayback();
	void toggleVideoMute();
	void seekVideoAt(int x);
	void stopVideoPreview();
	// Photos and videos going as an album are tiles with their pictures;
	// anything else is a list.
	[[nodiscard]] bool gridShown() const;
	[[nodiscard]] int gridColumns() const;
	[[nodiscard]] int gridTile() const;
	[[nodiscard]] int contentHeight() const;
	[[nodiscard]] QRect itemRect(int index) const;
	[[nodiscard]] QRect actionRect(int row, RowAction action) const;
	void paintGrid(QPainter &p, const QRect &area);
	void paintActions(QPainter &p, int index);

	std::vector<PendingFile> _files;
	std::vector<PreviewItem> _previews;
	int _scroll = 0;
	int _overRow = -1;
	RowAction _overAction = RowAction::None;
	int _pressedRow = -1;
	RowAction _pressedAction = RowAction::None;
	bool _overVideoPlay = false;
	bool _overVideoMute = false;
	bool _overVideoSeek = false;
	bool _seekingVideo = false;
	QMediaPlayer *_videoPlayer = nullptr;
	QVideoSink *_videoSink = nullptr;
	QAudioOutput *_videoAudio = nullptr;
	QImage _videoFrame;
	bool _videoPlaying = false;
	bool _videoMuted = false;
	qint64 _videoPositionMs = 0;
	qint64 _videoDurationMs = 0;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	object_ptr<Ui::Checkbox> _compress = { nullptr };
	object_ptr<Ui::Checkbox> _audioAsFile = { nullptr };
	object_ptr<Ui::Checkbox> _viewOnce = { nullptr };
	object_ptr<Ui::Checkbox> _hd = { nullptr };
	object_ptr<Ui::InputField> _caption;
	object_ptr<Ui::RoundButton> _send;
	object_ptr<Ui::RoundButton> _cancel;
	object_ptr<Ui::RoundButton> _schedule;
	object_ptr<Ui::RoundButton> _addMore;
	object_ptr<Ui::IconButton> _close;
	rpl::event_stream<SendFilesResult> _confirmed;
};

} // namespace History
