// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/emoji_config.h"
#include "base/object_ptr.h"
#include "bridge/bridge.h"

#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class IconButton;
class InputField;
} // namespace Ui

namespace History {

class EmojiList;
class StickerList;

// Where the sticker tab gets its stickers and their images.
struct StickerSource {
	Fn<std::vector<Bridge::Sticker>()> list;
	Fn<QByteArray(const Bridge::Sticker &)> bytes;
	Fn<void(const Bridge::Sticker &)> download;
};

// Content of the compose area's emoji dropdown (tdesktop's emoji tab of
// ChatHelpers::TabbedSelector, simplified): a grid by category, with a
// "frequently used" section and a category strip at the bottom.
class EmojiPanel final : public Ui::RpWidget {
public:
	explicit EmojiPanel(QWidget *parent);

	// Width that fits the grid; the container should give us this.
	[[nodiscard]] static int NaturalWidth();
	[[nodiscard]] rpl::producer<EmojiPtr> chosen() const;
	[[nodiscard]] rpl::producer<Bridge::Sticker> stickerChosen() const;
	// Right-click > Add to / Remove from Favorites.
	[[nodiscard]] rpl::producer<Bridge::Sticker> favoriteToggles() const;
	// A sticker's context menu is open, or the emoji search has focus
	// (the dropdown must not auto-hide).
	[[nodiscard]] rpl::producer<bool> menuShown() const;
	void setStickerSource(StickerSource source);
	// The favorites or recents changed (or a file arrived).
	void refreshStickers();
	void setStickersMode(bool stickers);
	void setEmojiOnly(bool emojiOnly);
	// Types an emoji search (debug hooks: --emoji-search).
	void setEmojiSearch(const QString &query);

	// Re-reads the recently used list; call before showing.
	void refreshRecent();

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void updateActiveTab();
	void scrollToCategory(int index);
	[[nodiscard]] QRect modeTabRect(bool stickers) const;

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<EmojiList> _list;
	std::vector<object_ptr<Ui::IconButton>> _tabs;
	int _active = -1;
	object_ptr<Ui::ElasticScroll> _stickerScroll;
	QPointer<StickerList> _stickers;
	// Finds emoji by name ("heart", "laugh"), in the emoji tab and when
	// picking a reaction.
	object_ptr<Ui::InputField> _search;
	bool _stickersMode = false;
	bool _emojiOnly = false;
	Ui::Animations::Simple _modeBarAnim;
	Ui::Animations::Simple _scrollAnim;
	int _modeOver = -1;
};

// Most recently used first; persisted in the app's settings.
void RememberEmoji(EmojiPtr emoji);

} // namespace History
