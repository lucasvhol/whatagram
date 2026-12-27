// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat filter tabs over the chat list (tdesktop's folder tabs strip):
// All, Unread, Personal, Groups...; the active tab is underlined. Tabs
// that don't fit the sidebar's width move into a "more" chip at the end.
#pragma once

#include "base/unique_qptr.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"

#include <optional>

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Dialogs {

enum class Filter {
	All,
	Unread,
	Personal,
	Groups,
	Favorites, // WhatsApp's Favorites list from the phone
	Channels, // followed channels (read-only), kept out of the chats
	Status, // contacts' statuses instead of chats (can be hidden)
	Communities, // the groups of the communities you're in
	// WhatsApp labels from the phone (FOLD-01): LabelFirst + their index.
	LabelFirst = 100,
};

[[nodiscard]] inline bool IsLabel(Filter filter) {
	return int(filter) >= int(Filter::LabelFirst);
}

class FilterTabs final : public Ui::RpWidget {
public:
	// A tab after All chats: its key ("unread", "communities", "label:<id>"
	// as in Window::CategoryOrder) and its title.
	struct Category {
		QString key;
		QString text;

		friend inline bool operator==(const Category &, const Category &) = default;
	};

	explicit FilterTabs(QWidget *parent);

	// The tabs after All chats, in order. The active one stays selected
	// while it is still there; otherwise All chats is.
	void setCategories(std::vector<Category> categories);
	void setActive(Filter filter);
	void setStatusUnseen(bool unseen);
	// Unread chats per category, given as (filter, label id): shown after
	// the tabs' names, and beside them in the "more" menu.
	using UnreadCounter = Fn<std::vector<int>(const std::vector<std::pair<Filter, QString>> &)>;
	void setUnreadCounter(UnreadCounter counter);
	void refreshUnread();
	// The label id behind a label filter; empty for the other filters.
	[[nodiscard]] QString labelId(Filter filter) const;
	// The width that shows every tab without the "more" chip. Unread
	// counts are left out: the sidebar must not resize with every message.
	[[nodiscard]] int requiredWidth() const;
	[[nodiscard]] Filter active() const;
	// The tab in this place, counting from All chats (0).
	[[nodiscard]] std::optional<Filter> tabInPlace(int place) const;
	[[nodiscard]] rpl::producer<Filter> changes() const;
	// Right-click on the bar: the window offers which tabs to show.
	[[nodiscard]] rpl::producer<QPoint> menuRequests() const {
		return _menuRequests.events();
	}

	[[nodiscard]] static Filter FilterForKey(const QString &key);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override {
		_menuRequests.fire_copy(e->globalPos());
	}
	void leaveEventHook(QEvent *e) override;

private:
	struct Tab {
		Filter filter = Filter::All;
		QString key;
		QString text;
		int textWidth = 0; // its natural width
		int unread = 0; // chats
		int width = 0; // with the count, if counts are shown
		int left = 0; // where it is laid out, when visible
		bool visible = true;
	};
	// The "more" chip's index in hover / ripple keys.
	static constexpr auto kMore = -2;

	void relayout();
	void showMore();
	[[nodiscard]] int tabAt(QPoint point) const;
	[[nodiscard]] int moreWidth() const;
	[[nodiscard]] QRect moreRect() const;
	[[nodiscard]] std::pair<double, double> barOf(Filter filter) const;
	[[nodiscard]] int indexOf(Filter filter) const;
	[[nodiscard]] static QString CountText(int count);
	[[nodiscard]] static int CountWidth(int count);
	void paintDot(QPainter &p, int right) const;

	std::vector<Tab> _tabs;
	std::vector<Category> _categories;
	// Label filters are LabelFirst + an index into this.
	std::vector<QString> _labelIds;
	bool _more = false; // some tabs don't fit
	bool _counts = false; // the unread counts fit: else a dot marks the tab
	int _visibleCount = 0;
	bool _statusUnseen = false;
	UnreadCounter _unreadCounter;
	rpl::event_stream<QPoint> _menuRequests;
	Filter _active = Filter::All;
	Ui::Animations::Simple _barAnimation;
	std::pair<double, double> _barFrom;
	// Tabs coming back from the "more" chip as the sidebar grows.
	Ui::Animations::Simple _reveal;
	int _revealFrom = 0;
	int _pressed = -1;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	base::unique_qptr<Ui::PopupMenu> _menu;
	rpl::event_stream<Filter> _changes;
};

} // namespace Dialogs
