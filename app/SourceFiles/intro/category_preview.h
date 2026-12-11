// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"

namespace Dialogs {
class FilterTabs;
} // namespace Dialogs

namespace Intro {

// The top of the chat list as the chosen categories make it: the real
// Dialogs::FilterTabs over two placeholder chats, following Settings.
// Faded while the category bar is switched off. Not interactive.
class CategoryPreview final : public Ui::RpWidget {
public:
	explicit CategoryPreview(QWidget *parent);

	// The tab titles shown, All chats first (for tests).
	[[nodiscard]] Dialogs::FilterTabs *tabs() const {
		return _tabs;
	}

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	void refresh();

	Dialogs::FilterTabs *_tabs = nullptr;
	Ui::RpWidget *_fade = nullptr;
	bool _shown = true;
};

} // namespace Intro
