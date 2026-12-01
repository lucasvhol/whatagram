// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "window/group_boxes.h"
#include "ui/box_chrome.h"
#include "base/unique_qptr.h"

#include <QtCore/QTimer>
#include <map>

class QAudioOutput;
class QIODevice;
class QLabel;
class QLineEdit;
class QMediaPlayer;
class QPushButton;

namespace Ui {
class ElasticScroll;
class PopupMenu;
} // namespace Ui

namespace Window {

struct StatusAuthor {
	QString sender;
	QString name;
	int count = 0;
	int unseen = 0;
	int64_t newest = 0;
	bool mine = false;
	bool add = false;
	bool mutedHeader = false;
	std::vector<bool> segments;
};

[[nodiscard]] bool HasUnseenStatuses(not_null<Bridge::Core*> core);
[[nodiscard]] std::map<QString, std::vector<bool>> StatusRings(not_null<Bridge::Core*> core);
void PaintStatusRing(QPainter &p, QRectF rect, const std::vector<bool> &unseen);

class StatusBox final : public LayerPanel {
public:
	StatusBox(QWidget *parent, not_null<Bridge::Core*> core);

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void refresh();
	void activate(int row);
	[[nodiscard]] int visibleRows() const;
	[[nodiscard]] int rowAt(QPoint point) const;

	const not_null<Bridge::Core*> _core;
	std::vector<StatusAuthor> _rows;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _selected = -1;
	bool _showMuted = false;
	Ui::Telezap::HoverAnimator<int> _hover;
	Ui::Telezap::RowRipple<int> _ripple;
	int _pressed = -1;
};

class StatusList final : public Ui::RpWidget {
public:
	StatusList(QWidget *parent, not_null<Bridge::Core*> core);
	void refresh();

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void activate(int row);
	[[nodiscard]] int maxScroll() const;
	[[nodiscard]] int rowAt(QPoint point) const;

	const not_null<Bridge::Core*> _core;
	std::vector<StatusAuthor> _rows;
	int _scroll = 0;
	int _selected = -1;
	bool _showMuted = false;
	Ui::Telezap::HoverAnimator<int> _hover;
	Ui::Telezap::RowRipple<int> _ripple;
	int _pressed = -1;
};

class StatusViewer final : public Ui::RpWidget {
public:
	StatusViewer(QWidget *parent, not_null<Bridge::Core*> core, const QString &sender);
	~StatusViewer() override;
	[[nodiscard]] static bool Seen(const QString &id);
	[[nodiscard]] int feedbackBottomInset() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	bool eventFilter(QObject *watched, QEvent *e) override;

private:
	void setAuthor(const QString &sender);
	void showAt(int index);
	void next();
	void previous();
	void close();
	void load();
	void ready();
	void failed();
	void stopPlayback();
	void updatePause();
	void layoutControls();
	void showMenu();
	void showViewers();
	void save();
	void refreshCurrent();
	[[nodiscard]] double progress() const;
	[[nodiscard]] QRect contentRect() const;

	const not_null<Bridge::Core*> _core;
	QString _sender;
	std::vector<Bridge::Message> _items;
	int _index = 0;
	int _generation = 0;
	QImage _image;
	QTimer _timer;
	QTimer _tick;
	int _remaining = 0;
	int _duration = 0;
	crl::time _pressedAt = 0;
	std::unique_ptr<QIODevice> _stream;
	QMediaPlayer *_player = nullptr;
	QAudioOutput *_audio = nullptr;
	QPushButton *_menu = nullptr;
	QPushButton *_mute = nullptr;
	QPushButton *_retry = nullptr;
	QPushButton *_react = nullptr;
	QPushButton *_send = nullptr;
	QPushButton *_viewers = nullptr;
	QLineEdit *_reply = nullptr;
	QLabel *_text = nullptr;
	base::unique_qptr<Ui::PopupMenu> _popupMenu;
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
