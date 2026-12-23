// SPDX-License-Identifier: GPL-3.0-or-later
//
// Favorites (WhatsApp's starred messages) across all chats in a dedicated
// collection view with search, category filters, thumbnails, context actions,
// multi-select bulk removal, and direct navigation to the original chat.
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>
#include <QtGui/QImage>

#include <set>
#include <vector>

namespace Ui {
class ElasticScroll;
class IconButton;
class InputField;
class PopupMenu;
} // namespace Ui

namespace Window {

enum class FavoriteFilter {
	All,
	Text,
	Media,
	Files,
	Links,
};

struct FavoriteEntry {
	Bridge::SearchHit hit;
	Bridge::Message message;
	bool hasMessage = false;
	bool isGroup = false;
	QString chatTitle;
	QString senderLabel;
	QString previewText;
	QString typeLabel;
	QString dateLabel;
	QImage thumbnail;
	bool hasMedia = false;
	bool hasFile = false;
	bool hasLink = false;
};

class FavoritesList;

class StarredBox final : public Ui::RpWidget {
public:
	StarredBox(QWidget *parent, not_null<Bridge::Core*> core);

	// (chat, message id); the box closes itself.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> chosen() const;
	// (chat, message id); forwarded via MainWindow::forwardMessage.
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> forwardRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] QRect filterRect(int index) const;
	[[nodiscard]] QRect bulkRemoveRect() const;
	[[nodiscard]] QRect bulkCancelRect() const;
	void reload();
	void applyFilter();
	void setFilter(FavoriteFilter filter);
	void updateControls();
	void close();

	const not_null<Bridge::Core*> _core;
	object_ptr<Ui::InputField> _search;
	object_ptr<Ui::IconButton> _searchClear;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<FavoritesList> _list;
	object_ptr<Ui::IconButton> _close;
	bool _reloadQueued = false;
	std::vector<FavoriteEntry> _allEntries;
	FavoriteFilter _filter = FavoriteFilter::All;
	QString _query;
	int _hoverFilter = -1;
	bool _hoverBulkRemove = false;
	bool _hoverBulkCancel = false;
	rpl::event_stream<std::pair<QString, QString>> _chosen;
	rpl::event_stream<std::pair<QString, QString>> _forwardRequests;
};

} // namespace Window
