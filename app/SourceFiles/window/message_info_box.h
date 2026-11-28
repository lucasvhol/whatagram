// SPDX-License-Identifier: GPL-3.0-or-later
//
// Message info (WhatsApp's "Message info"): who our message was delivered
// to, who read it and who played it (voice notes), with the times.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace Window {

class MessageInfoList;

class MessageInfoBox final : public Ui::RpWidget {
public:
	MessageInfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, const QString &id);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void close();

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<MessageInfoList> _list;
	object_ptr<Ui::IconButton> _close;
};

} // namespace Window
