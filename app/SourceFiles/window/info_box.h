// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat info (tdesktop's Info::Profile in a layer): a cover with the photo,
// name and status; labeled info rows (phone, bio / description); action
// rows (notifications, pin, archive); and a group's members. Opened by
// clicking the chat header or its profile button.
#pragma once

#include "ui/effects/animations.h"

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>
#include <optional>
#include <utility>
#include <vector>

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace Window {

class InfoContent;
enum class SharedKind;

class InfoBox final : public Ui::RpWidget {
public:
	InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

	// A member was clicked: open a chat with them.
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	[[nodiscard]] rpl::producer<std::pair<QString, SharedKind>> sharedMediaRequests() const;
	// The tiles under the photo: a call (true: video), a search in the chat.
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const;
	[[nodiscard]] rpl::producer<QString> searchRequests() const;
	void close();
	// Screenshots: "edit", "add", "invite", "leave", "photo", "sharedN".
	void debugAction(const QString &name);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] QPixmap capturePanel();
	void slidePanel(QPixmap from, bool forward);
	void positionPanel();
	void pushChat(const QString &chat);
	void popChat();
	void rebuildContent(const QString &chat);

	const not_null<Bridge::Core*> _core;
	std::vector<QString> _stack;
	bool _group = false;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<InfoContent> _content;
	rpl::lifetime _contentLifetime;
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _close;
	Ui::Animations::Simple _slide;
	bool _closing = false;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<std::pair<QString, SharedKind>> _sharedMediaRequests;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
	rpl::event_stream<QString> _searchRequests;
};

// The same details as tdesktop's third column: beside the chat on wide
// windows, following the open chat.
class InfoColumn final : public Ui::RpWidget {
public:
	InfoColumn(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

	[[nodiscard]] const QString &chat() const {
		return _chat;
	}
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	[[nodiscard]] rpl::producer<std::pair<QString, SharedKind>> sharedMediaRequests() const;
	// The tiles under the photo: a call (true: video), a search in the chat.
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const;
	[[nodiscard]] rpl::producer<QString> searchRequests() const;
	[[nodiscard]] rpl::producer<> closeRequests() const;
	// The header's button: the same info in a window at the center.
	[[nodiscard]] rpl::producer<> popoutRequests() const;
	// Dragging the left edge: the width asked for, then the drag's end.
	[[nodiscard]] rpl::producer<int> widthRequests() const;
	[[nodiscard]] rpl::producer<> widthChosen() const;
	void setDockGeometry(QRect rect);
	void animateSlide(bool closing);
	[[nodiscard]] bool isClosing() const { return _closing; }

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void pushChat(const QString &chat);
	void popChat();
	void rebuildContent(const QString &chat);

	const not_null<Bridge::Core*> _core;
	std::vector<QString> _stack;
	QString _chat;
	bool _group = false;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<InfoContent> _content;
	rpl::lifetime _contentLifetime;
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::IconButton> _popout;
	object_ptr<Ui::RpWidget> _resizer;
	std::optional<std::pair<float64, int>> _resizeStart; // global x, width
	QRect _dockGeometry;
	Ui::Animations::Simple _slide;
	bool _closing = false;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<std::pair<QString, SharedKind>> _sharedMediaRequests;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
	rpl::event_stream<QString> _searchRequests;
	rpl::event_stream<> _closeRequests;
	rpl::event_stream<> _popoutRequests;
	rpl::event_stream<int> _widthRequests;
	rpl::event_stream<> _widthChosen;
};

} // namespace Window
