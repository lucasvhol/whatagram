// SPDX-License-Identifier: GPL-3.0-or-later
//
// The message list of one chat: bubbles laid out top to bottom, only the
// visible ones painted. Bubble geometry, tail and date placement follow
// tdesktop's HistoryView::Message (history/view/history_view_message.cpp).
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "ui/text/text.h"

namespace History {

class Inner final : public Ui::RpWidget {
public:
	Inner(QWidget *parent, bool group);

	// Replaces all items.
	void setMessages(std::vector<Bridge::Message> messages);
	// Adds older items above the current ones.
	void prepend(std::vector<Bridge::Message> messages);
	// Updates items with known ids and inserts new ones in order.
	void upsert(std::vector<Bridge::Message> messages);

	[[nodiscard]] bool empty() const;
	[[nodiscard]] std::optional<Bridge::Anchor> firstAnchor() const;
	[[nodiscard]] std::optional<Bridge::Anchor> lastAnchor() const;
	[[nodiscard]] int itemCount() const;
	// Short chats sit at the bottom of the visible area, as in tdesktop.
	void setMinHeight(int height);

	int resizeGetHeight(int newWidth) override;

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	struct Item {
		Bridge::Message message;
		Ui::Text::String text;
		QString label; // media kind label, drawn above the text
		QString time;
		QString name;
		int nameColor = 0;
		bool showDate = false;
		bool showName = false;
		bool attachedTop = false;
		bool attachedBottom = false;
		int top = 0;
		int height = 0;
		int bubbleTop = 0;
		int bubbleWidth = 0;
		int bubbleHeight = 0;
		int contentWidth = 0;
		int textHeight = 0;
		bool infoOwnLine = false;
	};

	[[nodiscard]] Item makeItem(Bridge::Message &&message) const;
	void refreshNeighbours();
	void layoutItem(Item &item, int width) const;
	void paintItem(QPainter &p, const Item &item) const;
	void paintDate(QPainter &p, const Item &item) const;
	[[nodiscard]] int infoWidth(const Item &item) const;
	[[nodiscard]] int dateHeight() const;

	const bool _group;
	int _minHeight = 0;
	std::vector<Item> _items;
};

} // namespace History
