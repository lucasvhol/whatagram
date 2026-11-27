// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"
#include "ui/emoji_config.h"
#include "base/object_ptr.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class IconButton;
} // namespace Ui

namespace History {

class EmojiList;

// Content of the compose area's emoji dropdown (tdesktop's emoji tab of
// ChatHelpers::TabbedSelector, simplified): a grid by category, with a
// "frequently used" section and a category strip at the bottom.
class EmojiPanel final : public Ui::RpWidget {
public:
	explicit EmojiPanel(QWidget *parent);

	// Width that fits the grid; the container should give us this.
	[[nodiscard]] static int NaturalWidth();
	[[nodiscard]] rpl::producer<EmojiPtr> chosen() const;

	// Re-reads the recently used list; call before showing.
	void refreshRecent();

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	void updateActiveTab();

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<EmojiList> _list;
	std::vector<object_ptr<Ui::IconButton>> _tabs;
	int _active = -1;
};

// Most recently used first; persisted in the app's settings.
void RememberEmoji(EmojiPtr emoji);

} // namespace History
