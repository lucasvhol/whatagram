// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "window/group_boxes.h"
#include "window/status_layout.h"
#include "ui/box_chrome.h"
#include "ui/effects/animations.h"
#include "base/unique_qptr.h"

#include <QtCore/QCache>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtGui/QPixmap>
#include <QtMultimedia/QVideoFrame>
#include <array>
#include <map>

class QAudioOutput;
class QIODevice;
class QLabel;
class QMediaPlayer;

namespace Ui {
class ElasticScroll;
class IconButton;
class InputField;
class PopupMenu;
} // namespace Ui

namespace Window {

enum class StatusSection { Mine, Recent, Viewed, Muted, Empty };

struct StatusAuthor {
	QString sender;
	QString name;
	int count = 0;
	int unseen = 0;
	int64_t newest = 0;
	StatusSection section = StatusSection::Mine;
	bool heading = false;
	std::vector<bool> segments;
};

[[nodiscard]] bool HasUnseenStatuses(not_null<Bridge::Core*> core);
// Whether a contact has a status to open, seen or not.
[[nodiscard]] bool HasStatuses(not_null<Bridge::Core*> core, const QString &sender);
[[nodiscard]] std::map<QString, std::vector<bool>> StatusRings(not_null<Bridge::Core*> core);
void PaintStatusRing(QPainter &p, QRectF rect, const std::vector<bool> &unseen);

class StatusList final : public Ui::RpWidget {
public:
	// Where it is shown: the sidebar's Status tab, looking like the chat
	// list, or the Status popup, looking like the info panel.
	enum class Place { Sidebar, Popup };

	StatusList(
		Ui::ElasticScroll *scroll,
		QWidget *overlayParent,
		not_null<Bridge::Core*> core,
		Place place = Place::Sidebar);
	void refresh();
	// The height of all the rows, whatever the visible area.
	[[nodiscard]] int rowsHeight() const;
	[[nodiscard]] rpl::producer<> rowsHeightChanges() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	int resizeGetHeight(int newWidth) override;
	void activate(int row);
	void updateHover(QPoint point);
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] bool selectable(int row) const;
	// The part of a row under the band that separates popup sections.
	[[nodiscard]] QRect rowRect(int row) const;

	const not_null<Ui::ElasticScroll*> _scroll;
	const not_null<QWidget*> _overlayParent;
	const not_null<Bridge::Core*> _core;
	const Place _place;
	object_ptr<Ui::IconButton> _add;
	std::vector<StatusAuthor> _rows;
	std::vector<int> _tops;
	QCache<QString, QImage> _avatars{128};
	int _selected = -1;
	bool _showMuted = false;
	Ui::Animations::Simple _disclosure;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	int _pressed = -1;
	rpl::event_stream<> _rowsHeightChanges;
};

class StatusLayer final : public LayerPanel {
public:
	StatusLayer(QWidget *parent, not_null<Bridge::Core*> core);
	void focusList();
	void dismiss();

private:
	int layoutContent(int left, int top, int width) override;

	object_ptr<Ui::ElasticScroll> _scroll;
	object_ptr<Ui::IconButton> _close;
	QPointer<StatusList> _list;
};

class StatusViewer final : public Ui::RpWidget {
public:
	// Which statuses it plays: on to the next contacts' after this one's
	// (from the list), or only this contact's (from their chat).
	enum class Range { Everyone, OneContact };

	StatusViewer(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &sender,
		Range range = Range::Everyone);
	~StatusViewer() override;
	[[nodiscard]] int feedbackBottomInset() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	bool eventFilter(QObject *watched, QEvent *e) override;

private:
	void setAuthor(const QString &sender, bool startAtEnd = false);
	void showAt(int index);
	void next();
	void previous();
	// To the person before or after, their status sliding in.
	void moveToAuthor(const QString &sender, int step);
	void close();
	void load();
	void ready();
	void failed();
	void stopPlayback();
	void updatePause();
	void updateTickTimer();
	void layoutControls();
	void showMenu();
	void showViewers();
	void save();
	void reconcile();
	void refreshViewers();
	void loadAudioSettings();
	void saveAudioSettings() const;
	void toggleAudioMute();
	void setAudioVolumeAt(int x);
	void updateAudioControls();
	void updateSendState();
	void toggleEmojiPicker();
	void closeEmojiPicker();
	[[nodiscard]] bool hasAudio() const;
	[[nodiscard]] std::vector<QString> playableAuthors() const;
	[[nodiscard]] double progress() const;
	[[nodiscard]] StatusMetrics metrics() const;
	// The frame, following the shape of what it shows.
	[[nodiscard]] QRect contentRect() const;
	[[nodiscard]] QSize largestMedia() const; // device pixels
	void updateArrows();
	void setShape(QSize media);
	void setImage(QImage image);
	// The frame's picture (media, backdrop, shades, caption), painted once
	// for each video frame and otherwise kept.
	void refreshCard();
	void paintBackdrop(QPainter &p, QSize size, const QImage &media);
	[[nodiscard]] QRect loadingRect() const;
	[[nodiscard]] QRect wavesRect() const;
	[[nodiscard]] QRect composerRect() const;
	[[nodiscard]] QRect volumeSliderRect() const;
	[[nodiscard]] QRect retryRect() const;
	[[nodiscard]] QRect viewersRect() const;

	const not_null<Bridge::Core*> _core;
	const Range _range;
	QString _sender;
	QString _owner;
	std::vector<Bridge::Message> _items;
	int _index = 0;
	QString _title; // the sender's name, looked up once per status
	int _generation = 0;
	int _viewerCount = 0;
	QImage _image;
	QVideoFrame _videoFrame;
	QImage _videoImage; // the frame, upright
	bool _videoStale = false;
	QSize _shape;
	QImage _backdrop;
	QImage _card;
	bool _cardStale = true;
	std::array<QImage, 4> _corners;
	// Everyone's statuses in the order they were in when it opened.
	std::vector<QString> _order;
	Ui::Animations::Simple _slide;
	QPixmap _slideFrom;
	QPoint _slideFromAt;
	int _slideBy = 0;
	bool _grabbing = false;
	bool _arrowsFit = false;
	QTimer _timer;
	QTimer _tick;
	int _remaining = 0;
	int _duration = 0;
	crl::time _pressedAt = 0;
	std::unique_ptr<QIODevice> _stream;
	QMediaPlayer *_player = nullptr;
	QAudioOutput *_audio = nullptr;
	double _volume = 1.;
	bool _muted = false;
	bool _adjustingVolume = false;
	bool _volumeOver = false;
	bool _saveWhenReady = false;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::IconButton> _menu;
	object_ptr<Ui::IconButton> _mute;
	object_ptr<Ui::IconButton> _download;
	object_ptr<Ui::IconButton> _previousButton;
	object_ptr<Ui::IconButton> _nextButton;
	object_ptr<Ui::IconButton> _react;
	object_ptr<Ui::IconButton> _send;
	object_ptr<Ui::InputField> _reply;
	QLabel *_text = nullptr;
	QString _hoveredLink;
	base::unique_qptr<Ui::PopupMenu> _popupMenu;
	base::unique_qptr<Ui::RpWidget> _emojiPopup;
	double _downloadProgress = 0.;
	bool _loading = false;
	bool _failed = false;
	bool _ready = false;
	bool _paused = false;
	bool _held = false;
	bool _popup = false;
	bool _closing = false;
};

} // namespace Window
