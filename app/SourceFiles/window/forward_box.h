// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Forward to…" chooser: a dimmed overlay over the main window with a
// searchable list of chats (a simplified tdesktop ShareBox / PeerListBox).
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class InputField;
class ElasticScroll;
class IconButton;
class RoundButton;
} // namespace Ui

namespace Window {

class ForwardList;

class ForwardBox final : public Ui::RpWidget {
public:
	enum class Mode {
		Forward, // chats
		NewChat, // contacts, and any phone number typed
		Members, // several contacts (new group, add members)
	};
	ForwardBox(QWidget *parent, not_null<Bridge::Core*> core, Mode mode = Mode::Forward);
	// Members: pick several people (not `exclude`), then `confirm`.
	ForwardBox(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &title,
		const QString &confirm,
		const QStringList &exclude);

	// Members: the people picked, when confirmed.
	[[nodiscard]] rpl::producer<QStringList> chosenMany() const;

	// The chosen chat; the box closes itself afterwards.
	[[nodiscard]] rpl::producer<QString> chosen() const;
	[[nodiscard]] rpl::producer<> closed() const;
	void setQuery(const QString &query);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void close();

	void init(not_null<Bridge::Core*> core, std::vector<Bridge::Chat> chats);

	const Mode _mode;
	const QString _title;
	QString _pendingNumber;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<ForwardList> _list;
	rpl::event_stream<QString> _chosen;
	rpl::event_stream<> _closed;
	object_ptr<Ui::RoundButton> _confirm = { nullptr };
	rpl::event_stream<QStringList> _chosenMany;
};

} // namespace Window
