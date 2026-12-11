// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"

#include <vector>

namespace Ui {
class ToggleRow;
} // namespace Ui

namespace Intro {

// The side menu as a card that is also its control: a profile cover, then
// every entry of Window::MainMenuItems() in the menu's own order. Entries
// with a setting are toggle rows (Tab, Space); My Profile, Archived Chats
// and Settings are shown as they are. Entries that depend on the account
// (other accounts, locked chats...) say when they appear.
class MenuCard final : public Ui::RpWidget {
public:
	explicit MenuCard(QWidget *parent);

	// The customizable rows, in menu order (for tests).
	[[nodiscard]] const std::vector<Ui::ToggleRow*> &rows() const {
		return _rows;
	}

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	struct Fixed {
		int index = 0; // into MainMenuItems()
		QRect rect;
	};

	void refresh();

	std::vector<Ui::ToggleRow*> _rows;
	std::vector<Fixed> _fixed;
};

} // namespace Intro
