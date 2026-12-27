// SPDX-License-Identifier: GPL-3.0-or-later
//
// Search results under the chat list's search field (tdesktop
// dialogs_inner_widget's search mode, reduced): matching chats, contacts
// without one, then matching messages newest first.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"

namespace Dialogs {

struct SearchChosen {
	QString chat;
	QString messageId; // empty: open the chat at its end
};

class SearchResults final : public Ui::RpWidget {
public:
	SearchResults(QWidget *parent, not_null<Bridge::Core*> core);

	bool setQuery(const QString &query);
	[[nodiscard]] bool hasQuery() const { return !_query.isEmpty(); }
	[[nodiscard]] std::optional<QRect> moveSelection(int delta);
	void chooseSelection();
	// A fixed list instead of a search (starred messages).
	void setHits(const QString &header, std::vector<Bridge::SearchHit> hits);
	[[nodiscard]] rpl::producer<SearchChosen> chosen() const;
	void setMinHeight(int height);

	int resizeGetHeight(int newWidth) override;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	// Rows: [chats header] chats... [contacts header] contacts...
	// [messages header] messages...
	struct Row {
		enum class Type { Header, Chat, Message } type = Type::Header;
		QString header;
		Bridge::Chat chat;
		QString about; // a contact with no chat: the number
		Bridge::SearchHit hit;
		mutable std::optional<QString> snippet; // the hit's text near the match
		int top = 0;
		int height = 0;
	};
	void rebuild();
	void requestMessages();
	void applyMessages();
	void chooseRow(int index);
	[[nodiscard]] QString snippet(const Row &row) const;
	[[nodiscard]] int rowAt(int y) const;
	void paintChat(QPainter &p, const Row &row, const QColor &bg) const;
	void paintHit(QPainter &p, const Row &row, const QColor &bg) const;

	const not_null<Bridge::Core*> _core;
	QString _query;
	std::vector<Row> _rows;
	int _messagesFrom = 0; // the first row of the messages part
	std::vector<Bridge::SearchHit> _hits; // the last ones that arrived
	bool _hitsLoaded = false;
	bool _hitsOutdated = false; // still the previous query's
	bool _chooseWhenFound = false; // Enter came before the messages
	std::vector<Bridge::Contact> _contacts; // read once per search
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	int _pressed = -1;
	int _selected = -1;
	int _minHeight = 0;
	rpl::event_stream<SearchChosen> _chosen;
};

} // namespace Dialogs
