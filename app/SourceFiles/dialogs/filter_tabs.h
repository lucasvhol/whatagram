// SPDX-License-Identifier: GPL-3.0-or-later
//
// Chat filter tabs over the chat list (tdesktop's folder tabs strip):
// All, Unread, Personal, Groups; the active tab is underlined.
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"

namespace Dialogs {

enum class Filter {
	All,
	Unread,
	Personal,
	Groups,
	Status, // contacts' statuses instead of chats (can be hidden)
};

class FilterTabs final : public Ui::RpWidget {
public:
	explicit FilterTabs(QWidget *parent);

	void setActive(Filter filter);
	// The Status tab is optional (Settings > Chat Settings).
	void setStatusTab(bool shown);
	[[nodiscard]] Filter active() const;
	[[nodiscard]] rpl::producer<Filter> changes() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Tab {
		Filter filter;
		QString text;
		int left = 0;
		int width = 0;
	};
	[[nodiscard]] int tabAt(QPoint point) const;

	std::vector<Tab> _tabs;
	Filter _active = Filter::All;
	Ui::Animations::Simple _barAnimation;
	int _barFrom = 0;
	int _over = -1;
	rpl::event_stream<Filter> _changes;
};

} // namespace Dialogs
