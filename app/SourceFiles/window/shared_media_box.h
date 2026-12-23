// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared media of a chat (tdesktop's Info > Media sections): photos and
// videos in a grid; files, links and voice messages as lists; or the
// groups in common with a contact.
#pragma once

#include "window/group_boxes.h"
#include "window/shared_media/shared_media_grid_zoom.h"
#include "window/shared_media/shared_media_item_layout.h"
#include "window/shared_media/shared_media_list_section.h"
#include "window/shared_media/shared_media_provider.h"
#include "base/unique_qptr.h"

#include <QtCore/QDate>
#include <QtCore/QHash>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <atomic>
#include <deque>
#include <map>
#include <set>
#include <utility>

namespace Ui {
class IconButton;
class InputField;
class PopupMenu;
class ScrollArea;
} // namespace Ui

namespace Window {
namespace SharedMedia {
class CategoryTabs;
} // namespace SharedMedia

class SharedMediaBox final : public LayerPanel {
public:
	SharedMediaBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, SharedKind kind);
	~SharedMediaBox() override;

	// A photo or video to view (with category mask), a voice/audio to play, a message to show, or a group to open.
	[[nodiscard]] rpl::producer<std::pair<Bridge::Message, uint32_t>> viewRequests() const;
	[[nodiscard]] rpl::producer<QString> playAudioRequests() const;
	[[nodiscard]] rpl::producer<QString> showRequests() const;
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	[[nodiscard]] rpl::producer<QStringList> forwardRequests() const;
	void setPlayingAudio(const QString &id);
	void restoreViewedItem(const QString &id);
	using LayerPanel::close;

protected:
	bool eventHook(QEvent *e) override;
	bool eventFilter(QObject *watched, QEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	using Item = SharedMedia::Item;
	struct Section {
		QString label;
		int firstItem = 0;
		int count = 0;
		int top = 0;
		int height = 0;
		int itemsTop = 0;
	};
	struct CalendarHit {
		QRect rect;
		QDate day;
		bool active = false;
	};
	struct SelectedItem {
		Bridge::Anchor anchor;
		bool canExport = false;
	};
	[[nodiscard]] int preferredWidth() const override;
	[[nodiscard]] int titleHeight() const override;
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void paintHeader(QPainter &p, QRect panel) const;
	void paintSelection(QPainter &p, const Item &item, QRect rect) const;
	void paintCalendar(QPainter &p, QRect area) const;
	void paintList(QPainter &p, QRect panel, QRect clip);
	void setupViewport();
	void layoutViewport(QRect area);
	void invalidateList(QRect area = {});
	void queuePagination(bool newer);
	void askPhoneNearEnd();
	void showHeaderMenu();
	void changeSelection(int index, bool range);
	void clearSelection();
	void selectionChanged();
	void removeSelected();
	[[nodiscard]] QStringList selectedForForward() const;
	void downloadItem(const QString &id);
	void saveItem(const QString &id, const Bridge::Media &media);
	void openItem(const QString &id);
	void switchKind(SharedKind kind);
	template <typename Read, typename Done>
	void readMedia(Read read, Done done);
	void loadMore(bool newer = false);
	void appendPage(
		bool newer,
		const Bridge::SharedPage &page,
		std::vector<Bridge::SharedItem> rows,
		QHash<QString, QImage> firstThumbnails,
		Bridge::RemoteHistoryState state);
	void resetAround(
		std::optional<Bridge::Anchor> cursor,
		std::pair<QString, int> restore = {});
	void applyChanges(const QStringList &ids);
	void applyRows(const QStringList &ids, const std::vector<Bridge::SharedItem> &rows);
	[[nodiscard]] Item makeItem(Bridge::SharedItem summary);
	// A grid photo/video the phone no longer has: left out of the grid
	// (Data and Storage › Compact missing photos).
	[[nodiscard]] bool hidesGone(const Bridge::SharedItem &summary) const;
	void dropGone(const QString &id);
	void addHideGoneAction(not_null<Ui::PopupMenu*> menu);
	bool _hideGone = true;
	[[nodiscard]] std::pair<QString, int> scrollAnchor() const;
	void restoreScrollAnchor(const std::pair<QString, int> &anchor);
	void positionScrollAnchor(const std::pair<QString, int> &anchor);
	void updateCalendarDays();
	void refreshItems(bool resetToNewest = false);
	void rebuildSections();
	bool trimLoadedItems(int anchorIndex, bool preferBack);
	void resizeSections();
	void scheduleVisiblePreviews();
	// `visible`: on screen, downloads first (as in the chat); otherwise the
	// row just outside, which goes to `prefetch` as a quiet download.
	void requestPreview(Item &item, int side, bool visible = true, QStringList *prefetch = nullptr);
	void requestAudioTags(Item &item);
	void rememberPreview(int index);
	void showItemContextMenu(int index, QPoint globalPos);
	void changeGridDensity(int direction, QPoint anchor = {});
	void toggleCalendar();
	void jumpToDate(const QDate &date);
	void stepCalendarMonth(int delta);
	[[nodiscard]] bool hasDates() const;
	[[nodiscard]] bool hasSearch() const;
	[[nodiscard]] bool grid() const;
	[[nodiscard]] int rowHeight() const;
	[[nodiscard]] int historyFooterHeight() const;
	[[nodiscard]] SharedMedia::GridMetrics gridMetrics(int width, int step) const;
	[[nodiscard]] int contentHeight() const;
	[[nodiscard]] int viewportHeight() const;
	[[nodiscard]] int itemAt(QPoint point) const;
	[[nodiscard]] QRect localItemRect(int index) const;
	[[nodiscard]] QRect itemRect(int index) const;
	[[nodiscard]] int sectionAt(int top) const;
	[[nodiscard]] std::pair<int, int> visibleRange(int top, int bottom) const;
	[[nodiscard]] QRect jumpRect(QRect row, bool audio = true) const;
	[[nodiscard]] QRect stickyHeaderRect(QRect panel) const;
	[[nodiscard]] QRect calendarNavRect(QRect area, int months) const;
	[[nodiscard]] int calendarNavAt(QRect area, QPoint pos) const;
	[[nodiscard]] std::vector<CalendarHit> calendarCells(QRect area) const;
	void scrollBy(int delta);

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const SharedMedia::Provider _provider;
	const std::shared_ptr<std::atomic<uint64_t>> _generation =
		std::make_shared<std::atomic<uint64_t>>(0);
	SharedKind _kind;
	object_ptr<SharedMedia::CategoryTabs> _tabs = { nullptr };
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::IconButton> _calendar;
	object_ptr<Ui::IconButton> _more;
	object_ptr<Ui::IconButton> _forward;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::ScrollArea> _viewport = { nullptr };
	QPointer<Ui::RpWidget> _list;
	object_ptr<Ui::InputField> _search = { nullptr };
	QTimer _searchTimer;
	QTimer _scrollSettle;
	QString _query;
	std::vector<Item> _items;
	std::vector<Section> _sections;
	QHash<QString, int> _itemIndex;
	SharedMedia::GridMetrics _gridMetrics;
	SharedMedia::GridZoom _zoom;
	std::set<QDate> _activeDates;
	int _totalContentHeight = 0;
	int _layoutWidth = 0;
	bool _exhausted = false;
	bool _askedPhone = false;
	bool _olderArrived = false; // the page we asked for, before its reload
	Bridge::RemoteHistoryState _remoteHistory = Bridge::RemoteHistoryState::Unknown;
	bool _olderLoading = false;
	bool _newerLoading = false;
	bool _initialPage = true;
	std::optional<Bridge::Anchor> _olderCursor;
	std::optional<Bridge::Anchor> _newerCursor;
	std::pair<QString, int> _restoreAfterLoad;
	std::set<QString> _decodingPreviews;
	std::set<QString> _audioReads;
	std::deque<QString> _previewOrder;
	int _previewJobsStarted = 0;
	int _previewJobsHighWater = 0;
	qsizetype _previewBytesHighWater = 0;
	qsizetype _itemsHighWater = 0;
	qsizetype _sectionsHighWater = 0;
	std::set<QString> _requestedDownloads;
	// Requested as background prefetch, not yet asked for on screen.
	std::set<QString> _prefetchedDownloads;
	std::set<QString> _failedDownloads;
	std::set<QString> _goneDownloads; // the phone no longer has them
	std::set<QString> _requestedThumbs;
	int _listTop = 0;
	int _scroll = 0;
	bool _placingViewport = false;
	bool _paginationScheduled = false;
	bool _viewPending = false;
	bool _fastScroll = false;
	int _over = -1;
	int _gridStep = 0;
	std::map<QString, SelectedItem> _selectedIds;
	QString _selectionAnchor;
	QString _playingAudio;
	QHash<QString, double> _downloadProgress;
	QHash<QString, QString> _savedFiles;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	bool _calendarOpen = false;
	QDate _calendarMonth;
	bool _overStickyDate = false;
	int _overCalNav = 0;
	QDate _overCalDay;
	rpl::event_stream<std::pair<Bridge::Message, uint32_t>> _viewRequests;
	rpl::event_stream<QString> _playAudioRequests;
	rpl::event_stream<QString> _showRequests;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<QStringList> _forwardRequests;
	bool _overJump = false;
};

} // namespace Window
