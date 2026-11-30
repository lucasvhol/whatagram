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

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace Window {

class InfoContent;

class InfoBox final : public Ui::RpWidget {
public:
	InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

	// A member was clicked: open a chat with them.
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	// Shared media: a photo or video to view; a message to show.
	[[nodiscard]] rpl::producer<std::pair<QString, Bridge::Message>> viewRequests() const;
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> showMessageRequests() const;
	// Screenshots: "edit", "add", "invite", "leave", "photo", "sharedN".
	void debugAction(const QString &name);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void positionPanel();
	void close();

	const bool _group = false;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<InfoContent> _content;
	object_ptr<Ui::IconButton> _close;
	Ui::Animations::Simple _slide;
	bool _closing = false;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<std::pair<QString, Bridge::Message>> _viewRequests;
	rpl::event_stream<std::pair<QString, QString>> _showMessageRequests;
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
	[[nodiscard]] rpl::producer<std::pair<QString, Bridge::Message>> viewRequests() const;
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> showMessageRequests() const;
	[[nodiscard]] rpl::producer<> closeRequests() const;
	void setDockGeometry(QRect rect);
	void animateSlide(bool closing);
	[[nodiscard]] bool isClosing() const { return _closing; }

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	const QString _chat;
	const bool _group = false;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<InfoContent> _content;
	object_ptr<Ui::IconButton> _close;
	QRect _dockGeometry;
	Ui::Animations::Simple _slide;
	bool _closing = false;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<std::pair<QString, Bridge::Message>> _viewRequests;
	rpl::event_stream<std::pair<QString, QString>> _showMessageRequests;
	rpl::event_stream<> _closeRequests;
};

} // namespace Window
