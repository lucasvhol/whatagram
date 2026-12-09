// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared media of a chat (tdesktop's Info > Media sections): photos and
// videos in a grid; files, links and voice messages as lists; or the
// groups in common with a contact.
#pragma once

#include "window/group_boxes.h"
#include "base/unique_qptr.h"

#include <QtCore/QDate>
#include <QtCore/QTimer>
#include <QtGui/QImage>
#include <deque>
#include <map>
#include <set>
#include <utility>

namespace Ui {
class InputField;
class PillTabs;
class PopupMenu;
} // namespace Ui

namespace Window {

enum class SharedKind {
	Photos,
	Videos,
	Gifs,
	Files,
	Links,
	Audio,
	Voice,
	Polls,
	CommonGroups,
	Media,
};

class SharedMediaBox final : public LayerPanel {
public:
	SharedMediaBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, SharedKind kind);

	// A photo or video to view (with category mask), a voice/audio to play, a message to show, or a group to open.
	[[nodiscard]] rpl::producer<std::pair<Bridge::Message, uint32_t>> viewRequests() const;
	[[nodiscard]] rpl::producer<QString> playAudioRequests() const;
	[[nodiscard]] rpl::producer<QString> showRequests() const;
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	void restoreViewedItem(const QString &id);
	using LayerPanel::close;

protected:
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Item {
		QString id; // message id, or a group's id
		QString title;
		QString subtitle;
		QImage thumb;
		QImage preview;
		int previewSize = 0;
		int decodeFailures = 0;
		bool video = false;
		bool gif = false;
		bool audio = false;
		bool audioTagsRequested = false;
		Bridge::Anchor anchor;
		QDate date;
		std::optional<Bridge::SharedItem> message;
	};
	struct Section {
		QDate date;
		QString label;
		int firstItem = 0;
		int count = 0;
		int top = 0;
		int height = 0;
	};
	struct CalendarHit {
		QRect rect;
		QDate day;
		bool active = false;
	};
	[[nodiscard]] int preferredWidth() const override;
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void paintCalendar(QPainter &p, QRect area) const;
	void setupTabs();
	void switchKind(SharedKind kind);
	void loadMore(bool newer = false);
	void resetAround(std::optional<Bridge::Anchor> cursor);
	void applyChanges(const QStringList &ids);
	[[nodiscard]] Item makeItem(Bridge::SharedItem summary);
	[[nodiscard]] std::pair<QString, int> scrollAnchor() const;
	void restoreScrollAnchor(const std::pair<QString, int> &anchor);
	void updateCalendarDays();
	void refreshItems(bool resetToNewest = false);
	void rebuildSections();
	void scheduleVisiblePreviews();
	void requestPreview(Item &item, int side);
	void requestAudioTags(Item &item);
	void showItemContextMenu(int index, QPoint globalPos);
	void setGridColumns(int cols);
	void toggleCalendar();
	void jumpToDate(const QDate &date);
	void stepCalendarMonth(int delta);
	[[nodiscard]] bool hasDates() const;
	[[nodiscard]] bool hasSearch() const;
	[[nodiscard]] bool grid() const;
	[[nodiscard]] uint32_t categoryMask() const;
	[[nodiscard]] int rowHeight() const;
	[[nodiscard]] int perRow() const;
	[[nodiscard]] int contentHeight() const;
	[[nodiscard]] int viewportHeight() const;
	[[nodiscard]] int itemAt(QPoint point) const;
	[[nodiscard]] QRect itemRect(int index) const;
	[[nodiscard]] QRect jumpRect(QRect row, bool audio = true) const;
	[[nodiscard]] QRect calendarButtonRect(QRect panel) const;
	[[nodiscard]] QRect stickyHeaderRect(QRect panel) const;
	[[nodiscard]] QRect calendarPrevRect(QRect area) const;
	[[nodiscard]] QRect calendarNextRect(QRect area) const;
	[[nodiscard]] std::vector<CalendarHit> calendarCells(QRect area) const;
	void scrollBy(int delta);

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	SharedKind _kind;
	std::vector<SharedKind> _tabKinds;
	object_ptr<Ui::PillTabs> _tabs = { nullptr };
	object_ptr<Ui::InputField> _search = { nullptr };
	QTimer _searchTimer;
	QTimer _scrollSettle;
	QString _query;
	std::vector<Item> _items;
	std::vector<Section> _sections;
	std::vector<QRect> _itemRects;
	std::set<QDate> _activeDates;
	int _totalContentHeight = 0;
	int _layoutWidth = 0;
	bool _exhausted = false;
	bool _askedPhone = false;
	std::optional<Bridge::Anchor> _olderCursor;
	std::optional<Bridge::Anchor> _newerCursor;
	std::set<QString> _decodingPreviews;
	std::set<QString> _audioReads;
	std::deque<QString> _previewOrder;
	std::set<QString> _requestedDownloads;
	std::set<QString> _failedDownloads;
	std::set<QString> _goneDownloads; // the phone no longer has them
	std::set<QString> _requestedThumbs;
	rpl::event_stream<QString> _doneTexts;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
	int _scroll = 0;
	int _over = -1;
	int _gridColumns = 4;
	std::set<QString> _selectedIds;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	bool _calendarOpen = false;
	QDate _calendarMonth;
	bool _overCalendarBtn = false;
	bool _overStickyDate = false;
	int _overCalNav = 0; // -1 prev, +1 next
	QDate _overCalDay;
	rpl::event_stream<std::pair<Bridge::Message, uint32_t>> _viewRequests;
	rpl::event_stream<QString> _playAudioRequests;
	rpl::event_stream<QString> _showRequests;
	rpl::event_stream<QString> _openChatRequests;
	bool _overJump = false;
};

[[nodiscard]] QString SharedTitle(SharedKind kind);

} // namespace Window
