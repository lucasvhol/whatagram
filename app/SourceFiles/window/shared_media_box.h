// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared media of a chat (tdesktop's Info > Media sections): photos and
// videos in a grid; files, links and voice messages as lists; or the
// groups in common with a contact.
#pragma once

#include "window/group_boxes.h"

#include <QtGui/QImage>
#include <deque>
#include <set>

namespace Window {

enum class SharedKind {
	Media,
	Files,
	Links,
	Voice,
	CommonGroups,
};

class SharedMediaBox final : public LayerPanel {
public:
	SharedMediaBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, SharedKind kind);

	// A photo or video to view, a message to show, or a group to open.
	[[nodiscard]] rpl::producer<Bridge::Message> viewRequests() const;
	[[nodiscard]] rpl::producer<QString> showRequests() const;
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Item {
		QString id; // message id, or a group's id
		QString title;
		QString subtitle;
		QImage thumb;
		QImage preview;
		int previewSize = 0;
		bool video = false;
		std::optional<Bridge::Message> message;
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void loadMore();
	void refreshItems();
	void requestPreview(Item &item, int side);
	[[nodiscard]] bool grid() const;
	[[nodiscard]] int rowHeight() const;
	[[nodiscard]] int perRow() const;
	[[nodiscard]] int contentHeight() const;
	[[nodiscard]] int viewportHeight() const;
	[[nodiscard]] int itemAt(QPoint point) const;
	[[nodiscard]] QRect itemRect(int index) const;
	void scrollBy(int delta);

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const SharedKind _kind;
	std::vector<Item> _items;
	bool _exhausted = false;
	int _nextOffset = 0;
	bool _previewPending = false;
	std::deque<QString> _previewOrder;
	std::set<QString> _requestedDownloads;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
	rpl::event_stream<Bridge::Message> _viewRequests;
	rpl::event_stream<QString> _showRequests;
	rpl::event_stream<QString> _openChatRequests;
};

[[nodiscard]] QString SharedTitle(SharedKind kind);

} // namespace Window
