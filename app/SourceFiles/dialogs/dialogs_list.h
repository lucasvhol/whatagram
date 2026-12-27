// SPDX-License-Identifier: GPL-3.0-or-later
//
// The chat list: fixed-height rows, only visible rows are painted
// (layout adapted from tdesktop dialogs/ui/dialogs_layout.cpp). In the main
// list, archived chats sit behind an "Archived chats" folder row at the top.
#pragma once

#include <map>
#include <set>

#include "dialogs/filter_tabs.h"
#include "history/send_files.h"

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/animations.h"

#include <QtCore/QTimer>

namespace Bridge {
class Core;
} // namespace Bridge

namespace Dialogs {

// A chat's last message as one line: "Sticker", "Photo, caption", a
// call's title... (no sender or draft).
[[nodiscard]] QString LastMessagePreview(const Bridge::Chat &chat);

// Whether a chat belongs in a category tab (the main list's rule).
[[nodiscard]] Fn<bool(const Bridge::Chat&)> FilterMatcher(
	not_null<Bridge::Core*> core,
	Filter filter,
	const QString &labelId,
	const QString &active);
// How many of `unread` (List::unreadChats) are in each category, given as
// (filter, label id): the tabs' counters.
[[nodiscard]] std::vector<int> UnreadChatsIn(
	not_null<Bridge::Core*> core,
	const std::vector<Bridge::Chat> &unread,
	const std::vector<std::pair<Filter, QString>> &filters);

// What the list shows: the main chats, or a folder's.
enum class Folder {
	None,
	Archive,
	// Chats locked on the phone, after Windows Hello.
	Locked,
	// The communities you're in, with their groups (its own list).
	Communities,
};

struct ChatContextRequest {
	QString chatId;
	QPoint globalPosition;
};

class List final : public Ui::RpWidget {
public:
	List(QWidget *parent, not_null<Bridge::Core*> core);

	void refresh();
	void setActive(const QString &chat);
	// Shows the archive folder's chats instead of the main list.
	void setArchiveMode(bool archive);
	void setFolder(Folder folder);
	void setFilter(Filter filter, const QString &labelId = QString());
	// Inside a folder (archive or locked chats): no search, a back button.
	[[nodiscard]] bool archiveMode() const;
	[[nodiscard]] Folder folder() const;
	// Unmuted chats of the main list with something unread, as last read.
	[[nodiscard]] const std::vector<Bridge::Chat> &unreadChats() const;
	[[nodiscard]] rpl::producer<QString> chosen() const;
	[[nodiscard]] rpl::producer<> archiveChosen() const;
	[[nodiscard]] rpl::producer<ChatContextRequest> contextRequests() const;
	// Right click on the archive folder row (global position).
	[[nodiscard]] rpl::producer<QPoint> archiveMenuRequests() const;
	[[nodiscard]] rpl::producer<std::pair<QString, std::vector<History::PendingFile>>> fileDrops() const;
	[[nodiscard]] int count() const;
	// Someone typing in a chat: shown instead of its last message.
	void typing(const Bridge::Typing &update);
	// tdesktop's online dot on a contact's photo (for contacts whose
	// presence WhatsApp tells us: the chats followed this session).
	void setOnline(const QString &chat, bool online);

	// Several chats at once (tdesktop): Ctrl+click or the menu starts, then
	// a click on a row adds or removes it. Ends with the last one.
	void toggleSelected(const QString &chat);
	void clearSelection();
	[[nodiscard]] bool selecting() const;
	[[nodiscard]] std::vector<Bridge::Chat> selected() const;
	[[nodiscard]] rpl::producer<> selectionChanges() const;

	// The chat `delta` rows from `id` (or the first one), empty if none.
	[[nodiscard]] QString neighbour(const QString &id, int delta) const;

	// Fills at least the visible area (the scroll shows nothing below).
	void setMinHeight(int height);
	// tdesktop's narrow column: photos only.
	void setNarrow(bool narrow);

	int resizeGetHeight(int newWidth) override;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void dragEnterEvent(QDragEnterEvent *e) override;
	void dragMoveEvent(QDragMoveEvent *e) override;
	void dragLeaveEvent(QDragLeaveEvent *e) override;
	void dropEvent(QDropEvent *e) override;

private:
	void paintRow(QPainter &p, const Bridge::Chat &chat, int top, bool active, double hover);
	void paintArchiveRow(QPainter &p, int top, double hover);
	void paintArchiveCollapsed(QPainter &p, int top, int height, double hover);
	void paintArchiveBadge(QPainter &p, int right, int centerY);
	// The folder row's height now (animated between full and collapsed).
	[[nodiscard]] int folderHeight() const;
	[[nodiscard]] int rowTop(int row) const;
	[[nodiscard]] int rowHeight(int row) const;
	[[nodiscard]] int rowOffset(int row) const;
	void archiveDisplayChanged();
	[[nodiscard]] int layoutRowAt(int y) const;
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QString rowId(int row) const;
	void updateHover();
	[[nodiscard]] bool hasFolderRow() const;
	// Index into _chats for a row, or -1 for the folder row.
	[[nodiscard]] int chatIndex(int row) const;
	[[nodiscard]] int rowCount() const;

	const not_null<Bridge::Core*> _core;
	// ZF11: linked groups' community pills, re-read on each refresh.
	std::map<QString, Bridge::Core::CommunityBadge> _communityBadges;
	std::map<QString, std::vector<bool>> _statusRings;
	bool _communityTags = true; // Chat Settings › Communities
	std::vector<Bridge::Chat> _chats;
	Bridge::Core::ArchiveSummary _archive;
	Folder _folder = Folder::None;
	QString _labelId;
	Filter _filter = Filter::All;
	QString _active;
	std::set<QString> _selected;
	std::vector<Bridge::Chat> _unread;
	rpl::event_stream<> _selectionChanges;
	std::optional<QPoint> _pointer;
	std::optional<QString> _over;
	Ui::Whatagram::HoverAnimator<QString> _hover;
	int _minHeight = 0;
	// tdesktop: a ripple spreads from the click in the pressed row.
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	QString _rippleId;
	// tdesktop: rows slide to their new places when the order changes.
	std::map<int, int> _shifts; // chat index -> starting offset (px)
	Ui::Animations::Simple _moveAnimation;
	std::pair<Folder, Filter> _shownMode = { Folder::None, Filter::All };
	// Chat -> (who is typing, when it expires).
	std::map<QString, std::pair<QString, crl::time>> _typing;
	Ui::Animations::Basic _typingAnimation;
	[[nodiscard]] QString typingText(const QString &chat) const;
	rpl::event_stream<QString> _chosen;
	rpl::event_stream<> _archiveChosen;
	rpl::event_stream<ChatContextRequest> _contextRequests;
	rpl::event_stream<QPoint> _archiveMenuRequests;
	rpl::event_stream<std::pair<QString, std::vector<History::PendingFile>>> _fileDrops;
	std::optional<QString> _dropTarget;
	bool _archiveCollapsed = false;
	bool _archiveIcon = false; // the collapsed line shows an icon
	bool _archiveInMenu = false; // in the main menu or the top button
	bool _narrow = false;
	bool _archiveTop = false; // the button next to search (none when narrow)
	void paintNarrowRow(QPainter &p, const Bridge::Chat &chat, int top, bool active, double hover);
	// Screen privacy: a row's photo, name and text as gray shapes.
	bool _screenPrivacy = false;
	// Chat -> its dot's animation (0 hidden .. 1 shown) and whether online.
	std::map<QString, std::pair<std::shared_ptr<Ui::Animations::Simple>, bool>> _online;
	void paintSelected(QPainter &p, int photoLeft, int photoTop, const QColor &rowBg);
	void paintOnline(QPainter &p, const QString &chat, int photoLeft, int photoTop, const QColor &rowBg, bool active);
	Ui::Animations::Simple _collapseAnimation;
};

} // namespace Dialogs
