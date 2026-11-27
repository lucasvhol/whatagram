// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat info (tdesktop's Info::Profile, reduced to a box): large userpic,
// name, phone number or member count, About / description, group members,
// and mute / pin / archive buttons. Opened by clicking the chat header.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class RoundButton;
} // namespace Ui

namespace Window {

class InfoMembers;

class InfoBox final : public Ui::RpWidget {
public:
	InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat);

	// A member was clicked: open a chat with them.
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] int headerHeight() const;
	[[nodiscard]] int aboutHeight(int width) const;
	void refreshChat();
	void updateButtons();
	void close();

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	Bridge::Chat _info;
	bool _group = false;
	bool _archived = false;
	QString _about;
	bool _loaded = false;
	std::vector<std::pair<QString, int>> _members;
	object_ptr<Ui::RoundButton> _mute;
	object_ptr<Ui::RoundButton> _pin;
	object_ptr<Ui::RoundButton> _archive;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<InfoMembers> _list;
	rpl::event_stream<QString> _openChatRequests;
};

} // namespace Window
