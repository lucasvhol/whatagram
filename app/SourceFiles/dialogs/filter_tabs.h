// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat filter tabs over the chat list (tdesktop's folder tabs strip):
// All, Unread, Personal, Groups; the active tab is underlined.
#pragma once

#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"

namespace Dialogs {

enum class Filter {
	All,
	Unread,
	Personal,
	Groups,
	Favorites, // WhatsApp's Favorites list from the phone
	Channels, // followed channels (read-only), kept out of the chats
	Status, // contacts' statuses instead of chats (can be hidden)
	// WhatsApp labels from the phone (FOLD-01): LabelFirst + their index.
	LabelFirst = 100,
};

[[nodiscard]] inline bool IsLabel(Filter filter) {
	return int(filter) >= int(Filter::LabelFirst);
}

class FilterTabs final : public Ui::RpWidget {
public:
	struct CategoryOptions {
		bool unread = true;
		bool personal = true;
		bool groups = true;
		bool favorites = true;
		bool channels = true;
		bool labels = true;
		bool status = true;
	};

	explicit FilterTabs(QWidget *parent);

	void setActive(Filter filter);
	void setStatusUnseen(bool unseen);
	void setCategories(CategoryOptions options);
	// The Status tab is optional (Settings > Chat Settings).
	void setStatusTab(bool shown);
	// Labels synced from the phone, as (id, name), in the phone's order.
	void setLabels(std::vector<std::pair<QString, QString>> labels);
	// The Favorites tab shows once the phone has any favorites.
	void setFavorites(bool any);
	// The label id behind a label filter; empty for the other filters.
	[[nodiscard]] QString labelId(Filter filter) const;
	[[nodiscard]] int requiredWidth() const;
	[[nodiscard]] Filter active() const;
	[[nodiscard]] rpl::producer<Filter> changes() const;
	// Right-click on the bar: the window offers which tabs to show.
	[[nodiscard]] rpl::producer<QPoint> menuRequests() const {
		return _menuRequests.events();
	}

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override {
		_menuRequests.fire_copy(e->globalPos());
	}
	void leaveEventHook(QEvent *e) override;

private:
	struct Tab {
		Filter filter;
		QString text;
		int left = 0;
		int width = 0;
	};
	[[nodiscard]] int tabAt(QPoint point) const;
	[[nodiscard]] int maxScroll() const;
	void scrollToActive();

	std::vector<Tab> _tabs;
	CategoryOptions _options;
	std::vector<std::pair<QString, QString>> _labels;
	bool _statusUnseen = false;
	bool _favorites = false;
	rpl::event_stream<QPoint> _menuRequests;
	Filter _active = Filter::All;
	Ui::Animations::Simple _barAnimation;
	Ui::Animations::Simple _scrollAnimation;
	int _barFrom = 0;
	int _scrollOffset = 0;
	int _scrollFrom = 0;
	int _scrollTarget = 0;
	int _pressed = -1;
	Ui::Telezap::HoverAnimator<int> _hover;
	Ui::Telezap::RowRipple<int> _ripple;
	rpl::event_stream<Filter> _changes;
};

} // namespace Dialogs
