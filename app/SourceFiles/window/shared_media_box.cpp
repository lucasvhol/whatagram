// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/shared_media_box.h"

#include "settings/settings_preferences.h"
#include "window/auto_download.h"
#include "ui/image_cache.h"
#include "ui/thumbnail_blur.h"
#include "window/feedback.h"
#include "window/shared_media/shared_media_widget.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "styles/style_whatagram.h"
#include "styles/style_shared_media.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <crl/crl.h>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QFileInfo>
#include <QtCore/QMimeDatabase>
#include <QtCore/QMetaObject>
#include <QtCore/QPointer>
#include <QtCore/QLocale>
#include <QtCore/QStandardPaths>
#include <QtCore/QThread>
#include <QtCore/QTimer>
#include <QtCore/QIODevice>
#include <QtCore/QUrl>
#include <QtGui/QClipboard>
#include <QtGui/QDesktopServices>
#include <QtGui/QGuiApplication>
#include <QtGui/QtEvents>
#include <QtWidgets/QToolTip>
#include <QtWidgets/QFileDialog>
#include <cstdio>

namespace Window {
namespace {

constexpr auto kPage = 80;
constexpr auto kLoadedItemLimit = 4096;
constexpr auto kInitialThumbnails = 16;
constexpr auto kRetainedPreviews = 256;
constexpr auto kPreviewByteLimit = Ui::Whatagram::kSharedMediaPreviewBytes; // ZF7: one header
constexpr auto kSearchBarHeight = 40;
constexpr auto kGridStepMin = -2;
constexpr auto kGridStepMax = 3;
constexpr auto kCalendarNavSteps = std::array{ -12, -1, 1, 12 };

int DateHeaderHeight(SharedKind kind) {
	return SharedMedia::HasDateHeaders(kind) ? st::sharedMediaSectionHeight : 0;
}

} // namespace

QString SharedTitle(SharedKind kind) {
	switch (kind) {
	case SharedKind::Photos: return u"Shared photos"_q;
	case SharedKind::Videos: return u"Shared videos"_q;
	case SharedKind::Gifs: return u"Shared GIFs"_q;
	case SharedKind::Files: return u"Files"_q;
	case SharedKind::Links: return u"Shared links"_q;
	case SharedKind::Audio: return u"Music"_q;
	case SharedKind::Voice: return u"Voice messages"_q;
	case SharedKind::Polls: return u"Shared polls"_q;
	case SharedKind::Media: return u"Photos and videos"_q;
	case SharedKind::CommonGroups: return u"Groups in common"_q;
	}
	return QString();
}

template <typename Read, typename Done>
void SharedMediaBox::readMedia(Read read, Done done) {
	const auto guard = QPointer<SharedMediaBox>(this);
	const auto generation = _generation;
	const auto expected = generation->load();
	_provider.read([guard, generation, expected, read = std::move(read), done = std::move(done)](
			const SharedMedia::Provider &provider) {
		if (generation->load() != expected) {
			return;
		}
		auto result = read(provider);
		crl::on_main([guard, generation, expected, done, result = std::move(result)]() mutable {
			if (guard && generation->load() == expected) {
				done(std::move(result));
			}
		});
	});
}

SharedMediaBox::SharedMediaBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	SharedKind kind)
: LayerPanel(parent, QString())
, _core(core)
, _chat(chat)
, _provider(core, chat)
, _kind(kind)
, _back(this, st::sharedMediaBack)
, _calendar(this, st::sharedMediaCalendar)
, _more(this, st::sharedMediaMore)
, _forward(this, st::sharedMediaForward)
, _close(this, st::sharedMediaClose) {
	setCloseShown(false); // the media header has its own
	setMouseTracking(true);
	setupViewport();
	_back->setAccessibleName(u"Back"_q);
	_back->setToolTip(u"Back"_q);
	_back->setClickedCallback([=] {
		if (!_selectedIds.empty()) {
			clearSelection();
		} else if (_calendarOpen) {
			toggleCalendar();
		} else {
			close();
		}
	});
	_calendar->setAccessibleName(u"Jump to date"_q);
	_calendar->setToolTip(u"Jump to date"_q);
	_calendar->setClickedCallback([=] { toggleCalendar(); });
	_more->setAccessibleName(u"More"_q);
	_more->setToolTip(u"More"_q);
	_more->setClickedCallback([=] { showHeaderMenu(); });
	_forward->hide();
	_forward->setToolTip(u"Forward selected messages"_q);
	_forward->setClickedCallback([=] {
		_forwardRequests.fire(selectedForForward());
	});
	_close->setAccessibleName(u"Close"_q);
	_close->setToolTip(u"Close"_q);
	_close->setClickedCallback([=] { close(); });
	_searchTimer.setSingleShot(true);
	_searchTimer.setInterval(150);
	connect(&_searchTimer, &QTimer::timeout, this, [=] {
		const auto next = _search ? _search->getLastText().trimmed() : QString();
		if (next != _query) {
			_query = next;
			refreshItems(true);
		}
	});
	_scrollSettle.setSingleShot(true);
	_scrollSettle.setInterval(120);
	connect(&_scrollSettle, &QTimer::timeout, this, [=] {
		_fastScroll = false;
		scheduleVisiblePreviews();
		invalidateList();
	});
	_search.create(
		this,
		st::forwardSearchField,
		Ui::InputField::Mode::SingleLine,
		rpl::single(u"Search\u2026"_q));
	_search->hide();
	_search->changes() | rpl::on_next([=] {
		_searchTimer.start();
	}, lifetime());
	if (hasDates()) {
		_tabs.create(this);
		_tabs->setActive(_kind);
		_tabs->requests() | rpl::on_next([=](SharedKind kind) {
			switchKind(kind);
		}, lifetime());
	}
	loadMore();
	_hideGone = Window::CompactMissingMedia();
	Window::SettingsChanges() | rpl::on_next([=] {
		if (const auto on = Window::CompactMissingMedia(); on != _hideGone) {
			_hideGone = on;
			if (grid()) {
				refreshItems(false); // bring them back, or leave them out
			}
		}
	}, lifetime());
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &failed) {
		if (failed.chat == _chat) {
			_requestedDownloads.erase(failed.id); _prefetchedDownloads.erase(failed.id);
			_downloadProgress.remove(failed.id);
			if (failed.permanent) {
				_goneDownloads.insert(failed.id);
				if (grid() && Window::CompactMissingMedia()) {
					dropGone(failed.id);
					return;
				}
			} else {
				_failedDownloads.insert(failed.id);
			}
			if (!failed.permanent) {
				// Offline or timed out: ask again a bit later by itself.
				const auto id = failed.id;
				QTimer::singleShot(20000, this, [=] {
					if (_failedDownloads.erase(id)) {
						scheduleVisiblePreviews();
						invalidateList();
					}
				});
			}
			invalidateList(itemRect(_itemIndex.value(failed.id, -1)));
		}
	}, lifetime());
	_core->mediaProgress() | rpl::on_next([=](const Bridge::MediaProgress &progress) {
		if (progress.chat != _chat) {
			return;
		}
		const auto index = _itemIndex.value(progress.id, -1);
		if (progress.done < 0) {
			_requestedDownloads.erase(progress.id); _prefetchedDownloads.erase(progress.id);
			_downloadProgress.remove(progress.id);
		} else if (index >= 0 && progress.total > 0) {
			_downloadProgress.insert(progress.id, std::clamp(
				double(progress.done) / progress.total, 0., 1.));
		}
		if (index >= 0) {
			invalidateList(itemRect(index));
		}
	}, lifetime());
	if (hasDates()) {
		_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
			if (change.chat != _chat) {
				return;
			}
			if (!change.ids.isEmpty()) {
				applyChanges(change.ids);
			} else if (!std::exchange(_olderArrived, false)) {
				refreshItems();
			} else if (_calendarOpen) {
				updateCalendarDays();
			}
		}, lifetime());
		_core->olderHistoryFinished() | rpl::on_next([=](const Bridge::OlderHistoryFinished &done) {
			if (done.chat != _chat) {
				return;
			}
			const auto asked = std::exchange(_askedPhone, false);
			if (done.added > 0 && hasDates()) {
				// They go after what is shown: the reload announced next
				// would only build the same list again.
				_olderArrived = asked;
				_exhausted = false;
				loadMore(false);
			}
		}, lifetime());
	}
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

SharedMediaBox::~SharedMediaBox() {
	++*_generation;
	if (qEnvironmentVariableIsSet("WHATAGRAM_SHARED_MEDIA_PROBE")) {
		std::fprintf(stderr,
			"[media-probe] decode jobs=%d peak concurrent=%d peak retained bytes=%lld peak items=%lld peak sections=%lld\n",
			_previewJobsStarted,
			_previewJobsHighWater,
			static_cast<long long>(_previewBytesHighWater),
			static_cast<long long>(_itemsHighWater),
			static_cast<long long>(_sectionsHighWater));
	}
}

rpl::producer<std::pair<Bridge::Message, uint32_t>> SharedMediaBox::viewRequests() const {
	return _viewRequests.events();
}

rpl::producer<QString> SharedMediaBox::playAudioRequests() const {
	return _playAudioRequests.events();
}

rpl::producer<QString> SharedMediaBox::showRequests() const {
	return _showRequests.events();
}

rpl::producer<QString> SharedMediaBox::openChatRequests() const {
	return _openChatRequests.events();
}

rpl::producer<QStringList> SharedMediaBox::forwardRequests() const {
	return _forwardRequests.events();
}

void SharedMediaBox::setPlayingAudio(const QString &id) {
	if (_playingAudio != id) {
		const auto previous = _itemIndex.value(std::exchange(_playingAudio, id), -1);
		const auto current = _itemIndex.value(id, -1);
		if (previous >= 0) {
			invalidateList(itemRect(previous));
		}
		if (current >= 0) {
			invalidateList(itemRect(current));
		}
	}
}

void SharedMediaBox::changeSelection(int index, bool range) {
	const auto &item = _items[index];
	const auto select = [&](const Item &row) {
		return _selectedIds.emplace(row.id, SelectedItem{
			.anchor = row.anchor,
			.canExport = row.message && row.message->canExport,
		}).second;
	};
	const auto anchor = _itemIndex.value(_selectionAnchor, -1);
	if (range && anchor >= 0) {
		const auto [first, last] = std::minmax(anchor, index);
		for (auto i = first; i <= last; ++i) {
			select(_items[i]);
		}
	} else {
		_selectionAnchor = item.id;
		if (!select(item)) {
			_selectedIds.erase(item.id);
		}
	}
	selectionChanged();
}

void SharedMediaBox::clearSelection() {
	_selectedIds.clear();
	_selectionAnchor.clear();
	selectionChanged();
}

void SharedMediaBox::selectionChanged() {
	const auto selecting = !_selectedIds.empty();
	_forward->setAccessibleName(u"Forward %1 selected messages"_q.arg(_selectedIds.size()));
	_forward->setVisible(selecting && !selectedForForward().isEmpty());
	_calendar->setVisible(!selecting && !_calendarOpen && hasDates() && !_items.empty());
	update(QRect(panelRect().topLeft(), QSize(panelRect().width(), titleHeight())));
	invalidateList();
}

QStringList SharedMediaBox::selectedForForward() const {
	auto order = std::vector<std::pair<Bridge::Anchor, QString>>();
	order.reserve(_selectedIds.size());
	for (const auto &[id, selected] : _selectedIds) {
		if (!selected.canExport) {
			return {};
		}
		order.emplace_back(selected.anchor, id);
	}
	std::ranges::sort(order, {}, &std::pair<Bridge::Anchor, QString>::first);
	auto result = QStringList();
	result.reserve(order.size());
	for (const auto &[anchor, id] : order) {
		result.push_back(id);
	}
	return result;
}

void SharedMediaBox::removeSelected() {
	const auto selected = std::exchange(_selectedIds, {});
	clearSelection();
	for (const auto &[id, data] : selected) {
		_core->deleteForMe(_chat, id);
	}
	ShowFeedbackToast(parentWidget(), u"Deleted %1 items."_q.arg(selected.size()));
}

void SharedMediaBox::downloadItem(const QString &id) {
	_failedDownloads.erase(id);
	_goneDownloads.erase(id);
	if (_requestedDownloads.insert(id).second) {
		_core->downloadMedia(_chat, id);
	}
	const auto index = _itemIndex.value(id, -1);
	if (index >= 0) {
		invalidateList(itemRect(index));
	}
}

void SharedMediaBox::saveItem(const QString &id, const Bridge::Media &media) {
	const auto suffix = QMimeDatabase().mimeTypeForName(media.mime.section(u';', 0, 0)).preferredSuffix();
	const auto name = media.fileName.isEmpty()
		? u"whatsapp_"_q + QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q)
			+ (suffix.isEmpty() ? QString() : u'.' + suffix)
		: media.fileName;
	const auto folder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
	const auto guard = QPointer<SharedMediaBox>(this);
	const auto path = QFileDialog::getSaveFileName(this, u"Save as"_q, folder + u'/' + name);
	if (!guard || path.isEmpty()) {
		return;
	}
	_core->runSharedMediaStreamRead([guard, core = _core, chat = _chat, id, path] {
		const auto stream = core->openMediaStream(chat, id, true);
		const auto saved = stream && Ui::Whatagram::CopyDeviceToFile(*stream, path);
		crl::on_main([guard, saved, id, path] {
			if (!guard) {
				return;
			}
			if (saved) {
				guard->_savedFiles.insert(id, path);
				ShowFeedbackToast(guard->parentWidget(), u"Saved to "_q + QFileInfo(path).fileName(),
					FeedbackCategory::Storage);
			} else {
				ShowFeedbackToast(guard->parentWidget(), u"Could not save the file."_q,
					FeedbackCategory::Storage, FeedbackSeverity::Warning);
			}
		});
	});
}

void SharedMediaBox::openItem(const QString &id) {
	if (_viewPending) {
		return;
	}
	_viewPending = true;
	readMedia([core = _core, chat = _chat, id](const SharedMedia::Provider&) {
		return core->messagesById(chat, { id });
	}, [=](const std::vector<Bridge::Message> &rows) {
		_viewPending = false;
		if (!rows.empty() && rows.front().media && !rows.front().deleted) {
			_viewRequests.fire({ rows.front(), SharedMedia::Provider::ViewerMask(_kind) });
		}
	});
}

void SharedMediaBox::showHeaderMenu() {
	if (!_selectedIds.empty()) {
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_contextMenu->addAction(u"Delete selected"_q, [=] { removeSelected(); }, &st::menuIconDeleteMe);
		_contextMenu->addAction(u"Clear selection"_q, [=] { clearSelection(); });
		_contextMenu->popup(_more->mapToGlobal(QPoint(0, _more->height())));
		return;
	}
	readMedia([](const SharedMedia::Provider &provider) {
		return provider.categoryCounts();
	}, [=](const std::array<int, 8> &counts) {
		if (_calendarOpen) {
			return;
		}
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto menu = _contextMenu.get();
		if (grid()) {
			// First: the switch people come here for (a check when on).
			const auto hidden = Window::CompactMissingMedia();
			menu->addAction(
				u"Hide unavailable photos"_q + (hidden ? u"  \u2713"_q : QString()),
				[=] {
					Window::SettingsInternal::SetBool(u"data/compact_missing_media"_q, !hidden);
				},
				&st::menuIconPhoto);
			menu->addSeparator();
		}
		for (const auto &[kind, label, count] : {
			std::tuple{ SharedKind::Photos, u"Photos"_q, counts[0] },
			std::tuple{ SharedKind::Videos, u"Videos"_q, counts[1] },
			std::tuple{ SharedKind::Polls, u"Polls"_q, counts[7] },
		}) {
			const auto text = (kind == _kind) ? label + u"  \u2713"_q : label;
			menu->addAction(text, [=] { switchKind(kind); })->setEnabled(count > 0 || kind == _kind);
		}
		menu->popup(_more->mapToGlobal(QPoint(0, _more->height())));
	});
}

void SharedMediaBox::switchKind(SharedKind kind) {
	if (_kind == kind) {
		return;
	}
	_kind = kind;
	if (_tabs) {
		_tabs->setActive(kind);
	}
	_calendarOpen = false;
	setAccessibleDescription(QString());
	_query.clear();
	if (_search) {
		_search->setText(QString());
	}
	_selectedIds.clear();
	_selectionAnchor.clear();
	_askedPhone = false;
	refreshItems(true);
	relayout();
}

int SharedMediaBox::preferredWidth() const {
	// Telegram Desktop's shared media box: a fixed, fairly narrow column
	// whose grid shows four large squares across.
	const auto available = std::max(width() - 2 * st::forwardMargin, 320);
	return std::min(available, style::ConvertScale(490));
}

int SharedMediaBox::titleHeight() const {
	return st::sharedMediaHeaderHeight;
}

bool SharedMediaBox::hasDates() const {
	return _kind != SharedKind::CommonGroups;
}

bool SharedMediaBox::hasSearch() const {
	return _kind == SharedKind::Files
		|| _kind == SharedKind::Links
		|| _kind == SharedKind::Audio
		|| _kind == SharedKind::Voice
		|| _kind == SharedKind::Polls;
}

bool SharedMediaBox::grid() const {
	return _kind == SharedKind::Photos
		|| _kind == SharedKind::Videos
		|| _kind == SharedKind::Gifs
		|| _kind == SharedKind::Media;
}

SharedMedia::GridMetrics SharedMediaBox::gridMetrics(int width, int step) const {
	return SharedMedia::CalculateGrid(
		width,
		style::ConvertScale(110 + step * 16),
		style::ConvertScale(2),
		style::ConvertScale(3));
}

void SharedMediaBox::changeGridDensity(int direction, QPoint anchor) {
	if (!grid() || _items.empty() || _calendarOpen || !direction) {
		return;
	}
	const auto columns = _gridMetrics.columns;
	for (auto step = _gridStep + direction;
		step >= kGridStepMin && step <= kGridStepMax;
		step += direction) {
		const auto next = gridMetrics(_layoutWidth, step).columns;
		if (next == columns) {
			continue;
		}
		const auto viewport = _viewport->geometry();
		const auto pivot = viewport.contains(anchor) ? anchor : viewport.center();
		const auto y = pivot.y() - _listTop;
		const auto at = itemAt(pivot);
		const auto row = visibleRange(_scroll + y, _scroll + y + 1).first;
		const auto index = (at >= 0) ? at : std::min(row, int(_items.size()) - 1);
		const auto oldRect = localItemRect(index);
		const auto fraction = std::clamp(
			double(_scroll + y - oldRect.top()) / std::max(oldRect.height(), 1), 0., 1.);
		const auto ratio = _viewport->devicePixelRatioF();
		const auto animate = !anim::Disabled()
			&& viewport.width() * viewport.height() * ratio * ratio <= 4'000'000.;
		_zoom.stop();
		auto before = animate ? _viewport->viewport()->grab() : QPixmap();
		_gridStep = step;
		resizeSections();
		const auto rect = localItemRect(index);
		_scroll = std::clamp(
			rect.top() + qRound(fraction * (rect.height() - 1)) - y,
			0,
			std::max(contentHeight() - viewportHeight(), 0));
		_over = -1;
		relayout();
		if (animate) {
			_zoom.start(
				std::move(before),
				_viewport->viewport()->grab(),
				pivot,
				double(columns) / next,
				[=] { invalidateList(); });
		}
		invalidateList();
		return;
	}
}

int SharedMediaBox::rowHeight() const {
	return grid() ? _gridMetrics.pitch() : st::forwardRowHeight;
}

int SharedMediaBox::historyFooterHeight() const {
	return (_exhausted && _query.isEmpty() && !_items.empty()
		&& _remoteHistory == Bridge::RemoteHistoryState::MoreAvailable)
		? st::forwardRowHeight
		: 0;
}

int SharedMediaBox::contentHeight() const {
	return _totalContentHeight + historyFooterHeight();
}

int SharedMediaBox::viewportHeight() const {
	const auto extra = (_tabs ? st::sharedMediaTabsHeight : 0)
		+ (hasSearch() ? kSearchBarHeight : 0);
	return std::clamp(
		height() - 2 * st::forwardMargin - titleHeight() - st::sharedMediaBottomHeight - extra,
		0,
		style::ConvertScale(740));
}

void SharedMediaBox::rebuildSections() {
	_sections.clear();
	_itemIndex.clear();
	_itemIndex.reserve(_items.size());
	auto previous = QDate();
	for (auto i = 0; i < int(_items.size()); ++i) {
		const auto &item = _items[i];
		const auto date = SharedMedia::SectionDate(_kind, item.date);
		if (i == 0 || date != previous) {
			_sections.push_back({
				.label = SharedMedia::SectionLabel(_kind, date),
				.firstItem = i,
			});
			previous = date;
		}
		++_sections.back().count;
		_itemIndex.insert(item.id, i);
	}
	std::erase_if(_previewOrder, [&](const QString &id) { return !_itemIndex.contains(id); });
	_itemsHighWater = std::max(_itemsHighWater, qsizetype(_items.size()));
	_sectionsHighWater = std::max(_sectionsHighWater, qsizetype(_sections.size()));
	resizeSections();
}

void SharedMediaBox::resizeSections() {
	_layoutWidth = innerWidth() + st::forwardPadding.left() + st::forwardPadding.right();
	const auto isGrid = grid();
	_gridMetrics = gridMetrics(_layoutWidth, _gridStep);
	const auto columns = isGrid ? _gridMetrics.columns : 1;
	const auto pitch = rowHeight();
	const auto header = DateHeaderHeight(_kind);
	const auto topSkip = isGrid ? _gridMetrics.gap : 0;
	auto top = 0;
	for (auto &section : _sections) {
		const auto rows = (section.count + columns - 1) / columns;
		section.top = top;
		section.height = header + topSkip + rows * pitch;
		section.itemsTop = top + header + topSkip;
		top += section.height;
	}
	_totalContentHeight = top;
}

void SharedMediaBox::loadMore(bool newer) {
	if (newer ? (!_newerCursor || _newerLoading) : (_exhausted || _olderLoading)) {
		return;
	}
	if (_kind == SharedKind::CommonGroups) {
		_olderLoading = true;
		readMedia([](const SharedMedia::Provider &provider) {
			return provider.commonGroups();
		}, [=](const std::vector<std::pair<QString, QString>> &groups) {
			for (const auto &[id, title] : groups) {
				_items.push_back({
					.id = id,
					.title = title.isEmpty() ? Ui::Whatagram::FallbackTitle(id) : title,
				});
			}
			_olderLoading = false;
			_exhausted = true;
			rebuildSections();
			relayout();
		});
		return;
	}
	const auto kind = _kind;
	const auto cursor = newer ? _newerCursor : _olderCursor;
	const auto query = _query;
	const auto firstGrid = !newer && _initialPage && grid();
	(newer ? _newerLoading : _olderLoading) = true;
	readMedia([=](const SharedMedia::Provider &provider) {
		auto page = provider.page(kind, cursor, kPage, !newer, query);
		auto rows = provider.items(kind, page.ids);
		auto thumbnails = QHash<QString, QImage>();
		if (firstGrid) {
			const auto limit = std::min(kInitialThumbnails, int(rows.size()));
			for (auto i = 0; i < limit; ++i) {
				const auto &row = rows[i];
				if (row.cachedThumbnail.isEmpty() && row.media && !row.media->thumbnail.isEmpty()) {
					thumbnails.insert(row.id, SharedMedia::DecodeThumbnail(row.media->thumbnail));
				}
			}
		}
		const auto state = !newer && !page.hasMore
			? provider.historyState()
			: Bridge::RemoteHistoryState::Unknown;
		return std::tuple(std::move(page), std::move(rows), std::move(thumbnails), state);
	}, [=](auto result) {
		auto &[page, rows, thumbnails, state] = result;
		appendPage(newer, page, std::move(rows), std::move(thumbnails), state);
	});
}

void SharedMediaBox::appendPage(
		bool newer,
		const Bridge::SharedPage &page,
		std::vector<Bridge::SharedItem> rows,
		QHash<QString, QImage> firstThumbnails,
		Bridge::RemoteHistoryState state) {
	const auto firstPage = !newer && std::exchange(_initialPage, false);
	const auto scroll = scrollAnchor();
	const auto previousIndex = _itemIndex.value(scroll.first, -1);
	const auto anchor = newer
		? scroll
		: std::exchange(_restoreAfterLoad, std::pair<QString, int>());
	if (newer) {
		_newerLoading = false;
		_newerCursor = page.hasMore ? std::make_optional(page.nextCursor) : std::nullopt;
		std::reverse(rows.begin(), rows.end());
	} else {
		_olderLoading = false;
		_exhausted = !page.hasMore;
		_remoteHistory = state;
		if (!page.ids.isEmpty()) {
			_olderCursor = page.nextCursor;
		}
	}
	auto loaded = std::vector<Item>();
	loaded.reserve(rows.size());
	const auto before = rows.size();
	std::erase_if(rows, [&](const Bridge::SharedItem &row) { return hidesGone(row); });
	if (rows.empty() && before > 0 && (newer ? _newerCursor.has_value() : !_exhausted)) {
		// A whole page the phone no longer has: go on to the next one.
		QTimer::singleShot(0, this, [=] { loadMore(newer); });
	}
	for (auto &row : rows) {
		if (!_itemIndex.contains(row.id)) {
			auto item = makeItem(std::move(row));
			if (const auto thumbnail = firstThumbnails.constFind(item.id); thumbnail != firstThumbnails.cend()) {
				item.thumb = *thumbnail;
				item.thumbDecoded = true;
			}
			loaded.push_back(std::move(item));
		}
	}
	_items.insert(newer ? _items.begin() : _items.end(),
		std::make_move_iterator(loaded.begin()), std::make_move_iterator(loaded.end()));
	if (firstPage && _newerCursor && !_items.empty()) {
		_newerCursor = _items.front().anchor;
	}
	const auto current = previousIndex + (newer ? int(loaded.size()) : 0);
	const auto trimmed = trimLoadedItems(current, newer);
	rebuildSections();
	positionScrollAnchor(trimmed && anchor.first.isEmpty() ? scroll : anchor);
	for (auto it = firstThumbnails.cbegin(); it != firstThumbnails.cend(); ++it) {
		const auto index = _itemIndex.value(it.key(), -1);
		if (index >= 0 && !_items[index].thumb.isNull()) {
			rememberPreview(index);
		}
	}
	relayout();
	if (!newer) {
		askPhoneNearEnd();
	}
}

// One page brings the next only while the end of the list is close: a chat's
// whole past is a lot to ask a phone for, and to go through here.
void SharedMediaBox::askPhoneNearEnd() {
	if (!_exhausted || _olderLoading || _askedPhone || !hasDates() || !_query.isEmpty()
		|| _remoteHistory == Bridge::RemoteHistoryState::NoMore
		|| _remoteHistory == Bridge::RemoteHistoryState::NoAccess
		|| _scroll + 2 * viewportHeight() < contentHeight()) {
		return;
	}
	_askedPhone = true;
	_core->loadOlder(_chat);
}

bool SharedMediaBox::trimLoadedItems(int anchorIndex, bool preferBack) {
	const auto excess = int(_items.size()) - kLoadedItemLimit;
	if (excess <= 0) {
		return false;
	}
	const auto canTrimFront = anchorIndex >= excess + kPage;
	const auto canTrimBack = anchorIndex < kLoadedItemLimit - kPage;
	if (canTrimFront && (!preferBack || !canTrimBack)) {
		_items.erase(_items.begin(), _items.begin() + excess);
		_newerCursor = _items.front().anchor;
	} else {
		_items.resize(kLoadedItemLimit);
		_olderCursor = _items.back().anchor;
		_exhausted = false;
	}
	return true;
}

bool SharedMediaBox::hidesGone(const Bridge::SharedItem &m) const {
	return grid()
		&& Window::CompactMissingMedia()
		&& m.media
		&& !m.media->cached
		&& (m.media->unavailable || _goneDownloads.contains(m.id));
}

void SharedMediaBox::dropGone(const QString &id) {
	const auto i = ranges::find(_items, id, &Item::id);
	if (i == _items.end()) {
		return;
	}
	const auto anchor = scrollAnchor();
	_selectedIds.erase(id);
	if (_selectionAnchor == id) {
		_selectionAnchor.clear();
	}
	_items.erase(i);
	rebuildSections();
	positionScrollAnchor(anchor);
	relayout();
}

SharedMediaBox::Item SharedMediaBox::makeItem(Bridge::SharedItem m) {
	if (m.media && m.media->cached) {
		_failedDownloads.erase(m.id);
		_goneDownloads.erase(m.id);
		_requestedDownloads.erase(m.id); _prefetchedDownloads.erase(m.id);
		_downloadProgress.remove(m.id);
	} else if (m.media && m.media->unavailable) {
		_goneDownloads.insert(m.id);
	}
	if (grid()) {
		if (const auto feedback = FeedbackController::ForWidget(this);
			m.media && !m.media->cached && feedback && feedback->hasMediaFailure(_chat, m.id)) {
			_failedDownloads.insert(m.id);
		}
	}
	m.text = _core->withNames(m.text);
	return SharedMedia::MakeItem(_kind, std::move(m));
}

void SharedMediaBox::restoreViewedItem(const QString &id) {
	if (id.isEmpty() || !grid()) {
		return;
	}
	const auto index = _itemIndex.value(id, -1);
	if (index >= 0) {
		const auto rect = localItemRect(index);
		if (rect.top() < _scroll || rect.bottom() >= _scroll + viewportHeight()) {
			_viewport->scrollToY(std::max(rect.top() - viewportHeight() / 3, 0));
		}
		return;
	}
	const auto kind = _kind;
	readMedia([id, kind](const SharedMedia::Provider &provider) {
		return provider.items(kind, { id });
	}, [=](std::vector<Bridge::SharedItem> rows) {
		if (!rows.empty()) {
			const auto anchor = rows.front().anchor;
			resetAround(Bridge::Anchor{ anchor.ts, anchor.seq + 1 }, { id, 0 });
		}
	});
}

std::pair<QString, int> SharedMediaBox::scrollAnchor() const {
	const auto first = visibleRange(_scroll, _scroll + 1).first;
	return (first < int(_items.size()))
		? std::pair{ _items[first].id, _scroll - localItemRect(first).top() }
		: std::pair<QString, int>();
}

void SharedMediaBox::restoreScrollAnchor(const std::pair<QString, int> &anchor) {
	positionScrollAnchor(anchor);
	relayout();
}

void SharedMediaBox::positionScrollAnchor(const std::pair<QString, int> &anchor) {
	const auto index = _itemIndex.value(anchor.first, -1);
	if (index >= 0) {
		const auto rect = localItemRect(index);
		_scroll = rect.top() + std::min(anchor.second, rect.height() - 1);
	}
	_scroll = std::clamp(_scroll, 0, std::max(contentHeight() - viewportHeight(), 0));
	_over = -1;
}

void SharedMediaBox::resetAround(
		std::optional<Bridge::Anchor> cursor,
		std::pair<QString, int> restore) {
	++*_generation;
	_zoom.stop();
	_viewPending = false;
	_fastScroll = false;
	_items.clear();
	_itemIndex.clear();
	_sections.clear();
	_previewOrder.clear();
	_totalContentHeight = 0;
	_restoreAfterLoad = std::move(restore);
	_olderCursor = cursor;
	_newerCursor = cursor;
	_olderLoading = _newerLoading = false;
	_initialPage = true;
	_remoteHistory = Bridge::RemoteHistoryState::Unknown;
	_exhausted = false;
	_scroll = 0;
	loadMore();
	relayout();
}

void SharedMediaBox::refreshItems(bool resetToNewest) {
	if (resetToNewest) {
		resetAround(std::nullopt);
	} else {
		const auto anchor = scrollAnchor();
		const auto item = ranges::find(_items, anchor.first, &Item::id);
		const auto cursor = (_newerCursor || _scroll > viewportHeight()) && item != _items.end()
			? std::make_optional(Bridge::Anchor{ item->anchor.ts, item->anchor.seq + 1 })
			: _newerCursor;
		resetAround(cursor, anchor);
	}
	if (_calendarOpen) {
		updateCalendarDays();
	}
}

void SharedMediaBox::applyChanges(const QStringList &ids) {
	const auto kind = _kind;
	const auto query = _query;
	readMedia([=](const SharedMedia::Provider &provider) {
		auto rows = provider.items(kind, ids);
		if (!query.isEmpty()) {
			std::erase_if(rows, [&](const Bridge::SharedItem &item) {
				const auto a = item.anchor;
				const auto page = provider.page(kind, Bridge::Anchor{ a.ts, a.seq + 1 }, 1, true, query);
				return page.ids.isEmpty() || page.ids.front() != item.id;
			});
		}
		return rows;
	}, [=](const std::vector<Bridge::SharedItem> &rows) {
		applyRows(ids, rows);
	});
}

void SharedMediaBox::applyRows(const QStringList &ids, const std::vector<Bridge::SharedItem> &rows) {
	const auto anchor = scrollAnchor();
	const auto followTop = _scroll == 0 && !_newerCursor;
	auto reordered = false;
	for (const auto &id : ids) {
		auto existing = ranges::find(_items, id, &Item::id);
		const auto row = ranges::find(rows, id, &Bridge::SharedItem::id);
		if (row == rows.end() || hidesGone(*row)) {
			_selectedIds.erase(id);
			if (_selectionAnchor == id) {
				_selectionAnchor.clear();
			}
			if (existing != _items.end()) {
				_items.erase(existing);
				reordered = true;
			}
			continue;
		}
		if (const auto selected = _selectedIds.find(id); selected != _selectedIds.end()) {
			selected->second = { row->anchor, row->canExport };
		}
		if (existing != _items.end() && existing->anchor == row->anchor) {
			auto replacement = makeItem(*row);
			if (existing->message->media && row->media
				&& existing->message->media->cached == row->media->cached) {
				replacement.preview = std::move(existing->preview);
				replacement.previewSize = existing->previewSize;
				if (existing->message->media->thumbnail == row->media->thumbnail
					&& existing->message->cachedThumbnail == row->cachedThumbnail) {
					replacement.thumbDecoded = existing->thumbDecoded;
					replacement.thumb = std::move(existing->thumb);
				}
				if (existing->audioTagsRequested) {
					replacement.audioTagsRequested = true;
					replacement.title = std::move(existing->title);
					replacement.subtitle = std::move(existing->subtitle);
				}
			}
			*existing = std::move(replacement);
			continue;
		}
		if (existing != _items.end()) {
			_items.erase(existing);
			reordered = true;
		}
		if ((_newerCursor && row->anchor > *_newerCursor)
			|| (!_exhausted && _olderCursor && row->anchor < *_olderCursor)) {
			continue;
		}
		const auto insertion = std::ranges::lower_bound(_items, row->anchor, std::greater(), &Item::anchor);
		_items.insert(insertion, makeItem(*row));
		reordered = true;
	}
	if (reordered) {
		if (_items.size() > kLoadedItemLimit) {
			const auto current = ranges::find(_items, anchor.first, &Item::id);
			trimLoadedItems(current == _items.end() ? 0 : int(current - _items.begin()), true);
		}
		rebuildSections();
		restoreScrollAnchor(followTop ? std::pair<QString, int>{} : anchor);
		if (_calendarOpen) {
			updateCalendarDays();
		}
	} else {
		scheduleVisiblePreviews();
		invalidateList();
	}
	selectionChanged();
}

void SharedMediaBox::requestAudioTags(Item &item) {
	if (!item.audio || item.audioTagsRequested || !item.message || !item.message->media
		|| !item.message->media->cached || item.message->media->kind == Bridge::Kind::Voice
		|| _audioReads.size() >= 3 || !_audioReads.insert(item.id).second) {
		return;
	}
	item.audioTagsRequested = true;
	const auto id = item.id;
	const auto guard = QPointer<SharedMediaBox>(this);
	const auto mime = item.message->media->mime;
	_core->runSharedMediaStreamRead([guard, core = _core, chat = _chat, id, mime] {
		const auto stream = core->openMediaStream(chat, id);
		auto meta = stream
			? Ui::Whatagram::ReadAudioMetadata(*stream, mime)
			: Ui::Whatagram::AudioMetadata{};
		if (!meta.cover.isNull()) {
			meta.cover = meta.cover.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		}
		// QPointer is not thread-safe: the worker posts to qApp (which outlives
		// the pool) and the guard is tested on the main thread only.
		QMetaObject::invokeMethod(qApp, [guard, id, meta = std::move(meta)]() mutable {
			if (!guard) {
				return;
			}
			guard->_audioReads.erase(id);
			const auto index = guard->_itemIndex.value(id, -1);
			const auto item = index >= 0 ? &guard->_items[index] : nullptr;
			if (item && item->audioTagsRequested) {
				if (!meta.title.isEmpty()) {
					item->title = std::move(meta.title);
				}
				auto tags = QStringList();
				if (!meta.artist.isEmpty()) {
					tags.push_back(std::move(meta.artist));
				}
				if (!meta.album.isEmpty()) {
					tags.push_back(std::move(meta.album));
				}
				if (!tags.isEmpty()) {
					item->subtitle = tags.join(u" · "_q) + u" · "_q + item->subtitle;
				}
				item->thumb = std::move(meta.cover);
				if (!item->thumb.isNull()) {
					guard->rememberPreview(index);
				}
			}
			if (item) {
				guard->invalidateList(guard->itemRect(index));
			}
		}, Qt::QueuedConnection);
	});
}

void SharedMediaBox::rememberPreview(int index) {
	const auto id = _items[index].id;
	std::erase(_previewOrder, id);
	_previewOrder.push_back(id);
	const auto bytes = [&](int at) -> qsizetype {
		return (at >= 0) ? _items[at].thumb.sizeInBytes() + _items[at].preview.sizeInBytes() : 0;
	};
	auto total = qsizetype(0);
	for (const auto &key : _previewOrder) {
		total += bytes(_itemIndex.value(key, -1));
	}
	const auto [first, last] = visibleRange(_scroll, _scroll + viewportHeight());
	while (total > kPreviewByteLimit || _previewOrder.size() > kRetainedPreviews) {
		const auto found = ranges::find_if(_previewOrder, [&](const QString &key) {
			const auto old = _itemIndex.value(key, -1);
			return old < first || old >= last;
		});
		if (found == _previewOrder.end()) {
			break;
		}
		const auto old = _itemIndex.value(*found, -1);
		total -= bytes(old);
		if (old >= 0) {
			auto &item = _items[old];
			item.thumb = {};
			item.thumbDecoded = false;
			item.preview = {};
			item.previewSize = 0;
		}
		_previewOrder.erase(found);
	}
	_previewBytesHighWater = std::max(_previewBytesHighWater, total);
}

void SharedMediaBox::requestPreview(Item &item, int side, bool visible, QStringList *prefetch) {
	constexpr auto kMaxConcurrentDecodes = 4;
	constexpr auto kMaxDecodeFailures = 2;
	if (!item.message || !item.message->media) {
		return;
	}
	const auto &media = *item.message->media;
	const auto id = item.id;
	const auto cachedThumbnail = item.message->cachedThumbnail;
	const auto embedded = !item.thumbDecoded && item.thumb.isNull()
		&& (!media.thumbnail.isEmpty() || !cachedThumbnail.isEmpty());
	if (!media.cached) {
		if (media.thumbWanted && !_scrollSettle.isActive() && _requestedThumbs.insert(id).second) {
			QTimer::singleShot(0, this, [=] { _core->downloadThumb(_chat, id); });
		}
		if (!_scrollSettle.isActive()
			&& !_failedDownloads.contains(id)
			&& !_goneDownloads.contains(id)
			&& AutoDownload::Allowed(media.kind, media.size, _chat.endsWith(u"@g.us"_q))) {
			const auto fresh = _requestedDownloads.insert(id).second;
			if (visible || !prefetch) {
				// A prefetched item coming into view is asked for again:
				// the core moves it ahead of background work.
				if (fresh || _prefetchedDownloads.erase(id)) {
					QTimer::singleShot(0, this, [=] { _core->downloadMedia(_chat, id); });
				}
			} else if (fresh) {
				// ZF6: one row ahead is background work, like the chat's prefetch.
				_prefetchedDownloads.insert(id);
				prefetch->push_back(id);
			}
		}
	}
	side = std::clamp((side + 31) / 32 * 32, 32, 512);
	if ((!embedded && (_fastScroll || !media.cached || item.previewSize >= side
				|| item.decodeFailures >= kMaxDecodeFailures))
		|| _decodingPreviews.size() >= kMaxConcurrentDecodes
		|| !_decodingPreviews.insert(id).second) {
		return;
	}
	++_previewJobsStarted;
	_previewJobsHighWater = std::max(_previewJobsHighWater, int(_decodingPreviews.size()));
	const auto guard = QPointer<SharedMediaBox>(this);
	auto finish = [guard, id, side, embedded](QImage image) {
		if (!guard) {
			return;
		}
		guard->_decodingPreviews.erase(id);
		const auto index = guard->_itemIndex.value(id, -1);
		if (index >= 0) {
			auto &item = guard->_items[index];
			if (embedded && item.thumbDecoded) {
				item.thumb = std::move(image);
			} else if (!embedded && item.previewSize == side) {
				if (image.isNull()) {
					item.previewSize = 0;
					++item.decodeFailures;
				} else {
					item.preview = std::move(image);
					item.decodeFailures = 0;
				}
			}
			if (!item.thumb.isNull() || !item.preview.isNull()) {
				guard->rememberPreview(index);
			}
			guard->invalidateList(guard->itemRect(index));
		}
		guard->scheduleVisiblePreviews();
	};
	if (embedded) {
		item.thumbDecoded = true;
		auto decode = [done = std::move(finish)](const QByteArray &bytes) {
			auto image = SharedMedia::DecodeThumbnail(bytes);
			crl::on_main([done, image = std::move(image)]() mutable {
				done(std::move(image));
			});
		};
		if (cachedThumbnail.isEmpty()) {
			crl::async([decode = std::move(decode), bytes = media.thumbnail] { decode(bytes); });
		} else {
			_core->runSharedMediaStreamRead([decode = std::move(decode), core = _core,
					name = cachedThumbnail, fallback = media.thumbnail] {
				const auto bytes = core->cachedSharedThumbnail(name);
				decode(bytes.isEmpty() ? fallback : bytes);
			});
		}
		return;
	}
	item.previewSize = side;
	const auto isVideo = item.video;
	const auto mime = media.mime;
	_core->runSharedMediaStreamRead([guard, core = _core, chat = _chat, id, side, isVideo, mime,
			done = std::move(finish)]() mutable {
		auto stream = core->openMediaStream(chat, id);
		if (stream) {
			stream->moveToThread(nullptr);
		}
		crl::on_main([guard, stream = std::move(stream), id, side, isVideo, mime,
				done = std::move(done)]() mutable {
			if (!guard) {
				return;
			}
			const auto index = guard->_itemIndex.value(id, -1);
			if (index < 0 || guard->_items[index].previewSize != side) {
				done({});
				return;
			}
			if (stream) {
				stream->moveToThread(QThread::currentThread());
			}
			const auto size = QSize(side, side);
			if (isVideo) {
				Ui::Whatagram::ReadVideoPreview(guard.data(), std::move(stream), mime, size, std::move(done));
			} else {
				Ui::Whatagram::ReadMediaPreview(guard.data(), std::move(stream), size, false, std::move(done));
			}
		});
	});
}

int SharedMediaBox::layoutContent(int left, int top, int width) {
	auto y = top;
	const auto panelLeft = left - st::forwardPadding.left();
	const auto panelRight = left + width + st::forwardPadding.right();
	const auto headerTop = top - titleHeight();
	_back->moveToLeft(panelLeft, headerTop);
	_close->moveToLeft(panelRight - _close->width(), headerTop);
	_more->moveToLeft(_close->x() - _more->width(), headerTop);
	_calendar->moveToLeft(_more->x() - _calendar->width(), headerTop);
	_forward->moveToLeft(_more->x() - _forward->width(), headerTop);
	_more->setVisible(hasDates() && !_calendarOpen);

	if (_tabs) {
		_tabs->setVisible(!_calendarOpen);
		if (!_calendarOpen) {
			_tabs->resizeToWidth(width);
			_tabs->moveToLeft(left, y);
			y += _tabs->height();
		}
	}
	if (hasSearch() && !_calendarOpen) {
		_search->resizeToWidth(width);
		_search->moveToLeft(left, y + (kSearchBarHeight - _search->height()) / 2);
		_search->show();
		y += kSearchBarHeight;
	} else {
		_search->hide();
	}
	_listTop = y;
	const auto panelW = panelRight - panelLeft;
	if (_layoutWidth != panelW) {
		const auto anchor = scrollAnchor();
		resizeSections();
		positionScrollAnchor(anchor);
	} else {
		_scroll = std::min(_scroll, std::max(contentHeight() - viewportHeight(), 0));
	}
	if (!_calendarOpen && contentHeight() < viewportHeight() && !_exhausted) {
		loadMore(false);
	}
	const auto selecting = !_selectedIds.empty();
	_calendar->setVisible(hasDates() && !_items.empty() && !_calendarOpen && !selecting);
	_forward->setVisible(selecting && !selectedForForward().isEmpty());
	const auto bodyH = _calendarOpen
		? viewportHeight()
		: std::min(_items.empty() ? 2 * st::forwardRowHeight : contentHeight(), viewportHeight());
	if (left || top) {
		layoutViewport(QRect(panelLeft, y, panelW, bodyH));
		scheduleVisiblePreviews();
	}
	return y - top + bodyH + st::sharedMediaBottomHeight;
}

QRect SharedMediaBox::itemRect(int index) const {
	return localItemRect(index).translated(panelRect().x(), _listTop - _scroll);
}

QRect SharedMediaBox::jumpRect(QRect row, bool audio) const {
	if (!audio || row.isEmpty()) {
		return QRect();
	}
	const auto size = 30;
	const auto right = row.right() + 1 - st::forwardPadding.right() - 4;
	return QRect(right - size, row.y() + (row.height() - size) / 2, size, size);
}

QRect SharedMediaBox::stickyHeaderRect(QRect panel) const {
	const auto header = DateHeaderHeight(_kind);
	const auto index = sectionAt(_scroll);
	if (!header || _calendarOpen || index >= int(_sections.size())) {
		return {};
	}
	const auto &section = _sections[index];
	const auto visible = section.top + section.height - _scroll;
	return (_scroll > section.top)
		? QRect(panel.x(), _listTop + std::min(visible - header, 0), panel.width(), header)
		: QRect();
}

QRect SharedMediaBox::calendarNavRect(QRect area, int months) const {
	const auto size = style::ConvertScale(32);
	const auto pad = style::ConvertScale(16);
	const auto skip = std::abs(months) == 1 ? size : 0;
	const auto left = months < 0
		? area.x() + pad + skip
		: area.right() + 1 - pad - size - skip;
	return QRect(left, area.y() + style::ConvertScale(12), size, size);
}

int SharedMediaBox::calendarNavAt(QRect area, QPoint pos) const {
	for (const auto months : kCalendarNavSteps) {
		if (calendarNavRect(area, months).contains(pos)) {
			return months;
		}
	}
	return 0;
}

std::vector<SharedMediaBox::CalendarHit> SharedMediaBox::calendarCells(QRect area) const {
	auto out = std::vector<CalendarHit>();
	const auto month = _calendarMonth.isValid()
		? QDate(_calendarMonth.year(), _calendarMonth.month(), 1)
		: QDate(QDate::currentDate().year(), QDate::currentDate().month(), 1);
	const auto gridTop = area.y() + 82;
	const auto padX = 16;
	const auto cellW = std::max((area.width() - 2 * padX) / 7, 28);
	const auto cellH = std::max((area.bottom() - gridTop - 10) / 6, 28);
	const auto startCol = (month.dayOfWeek() - 1); // Mon=0 .. Sun=6
	const auto days = month.daysInMonth();
	for (auto day = 1; day <= days; ++day) {
		const auto idx = startCol + (day - 1);
		const auto r = idx / 7;
		const auto c = idx % 7;
		const auto d = QDate(month.year(), month.month(), day);
		const auto x = area.x() + padX + c * cellW + (cellW - 32) / 2;
		const auto y = gridTop + r * cellH + (cellH - 32) / 2;
		out.push_back({
			.rect = QRect(x, y, 32, 32),
			.day = d,
			.active = _activeDates.contains(d),
		});
	}
	return out;
}

void SharedMediaBox::toggleCalendar() {
	if (!hasDates() || (!_calendarOpen && _items.empty())) {
		return;
	}
	_calendarOpen = !_calendarOpen;
	_zoom.stop();
	_overCalNav = 0;
	_overCalDay = QDate();
	if (_calendarOpen) {
		const auto anchor = scrollAnchor();
		const auto item = ranges::find(_items, anchor.first, &Item::id);
		const auto focusDate = (item != _items.end() && item->date.isValid())
			? item->date
			: QDate::currentDate();
		_calendarMonth = QDate(focusDate.year(), focusDate.month(), 1);
		setAccessibleDescription(QLocale::system().toString(_calendarMonth, u"MMMM yyyy"_q));
		setFocus(Qt::OtherFocusReason);
		updateCalendarDays();
	} else {
		setAccessibleDescription(QString());
	}
	relayout();
}

void SharedMediaBox::stepCalendarMonth(int delta) {
	const auto cur = _calendarMonth.isValid()
		? QDate(_calendarMonth.year(), _calendarMonth.month(), 1)
		: QDate(QDate::currentDate().year(), QDate::currentDate().month(), 1);
	_calendarMonth = cur.addMonths(delta);
	setAccessibleDescription(QLocale::system().toString(_calendarMonth, u"MMMM yyyy"_q));
	updateCalendarDays();
	update();
}

void SharedMediaBox::updateCalendarDays() {
	_activeDates.clear();
	const auto kind = _kind;
	const auto month = _calendarMonth;
	const auto query = _query;
	readMedia([kind, month, query](const SharedMedia::Provider &provider) {
		return provider.indexedDays(kind, month, query);
	}, [=](std::set<QDate> dates) {
		if (_calendarOpen && _calendarMonth == month) {
			_activeDates = std::move(dates);
			update();
		}
	});
}

void SharedMediaBox::jumpToDate(const QDate &date) {
	if (!date.isValid()) {
		return;
	}
	_calendarOpen = false;
	setAccessibleDescription(QString());
	if (const auto end = date.addDays(1).startOfDay(); end.isValid()) {
		resetAround(Bridge::Anchor{ end.toSecsSinceEpoch(), 0 });
	}
	relayout();
	update();
}

int SharedMediaBox::itemAt(QPoint point) const {
	if (_calendarOpen || !_viewport->geometry().contains(point)) {
		return -1;
	}
	if (stickyHeaderRect(panelRect()).contains(point)) {
		return -1;
	}
	const auto top = point.y() - _listTop + _scroll;
	const auto [first, last] = visibleRange(top, top + 1);
	for (auto i = first; i < last; ++i) {
		if (itemRect(i).contains(point)) {
			return i;
		}
	}
	return -1;
}

void SharedMediaBox::paintCalendar(QPainter &p, QRect area) const {
	p.fillRect(area, st::sharedMediaSurfaceBg);
	const auto month = _calendarMonth.isValid()
		? QDate(_calendarMonth.year(), _calendarMonth.month(), 1)
		: QDate(QDate::currentDate().year(), QDate::currentDate().month(), 1);
	const auto prev = calendarNavRect(area, -1);
	const auto next = calendarNavRect(area, 1);
	auto hq = PainterHighQualityEnabler(p);
	for (const auto months : kCalendarNavSteps) {
		const auto r = calendarNavRect(area, months);
		const auto dir = months < 0 ? -1 : 1;
		if (_overCalNav == months) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::sharedMediaRowHoverBg);
			p.drawEllipse(r);
		}
		auto pen = QPen((_overCalNav == months) ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 1.8);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		const auto chevron = [&](QPoint c) {
			p.drawPolyline(QPolygonF({
				QPointF(c.x() - 2 * dir, c.y() - 5),
				QPointF(c.x() + 3 * dir, c.y()),
				QPointF(c.x() - 2 * dir, c.y() + 5),
			}));
		};
		const auto center = r.center();
		if (std::abs(months) == 12) {
			chevron(center - QPoint(3, 0));
			chevron(center + QPoint(3, 0));
		} else {
			chevron(center);
		}
	}
	p.setFont(st::semiboldFont);
	p.setPen(st::sharedMediaHeaderFg);
	p.drawText(
		QRect(prev.right(), prev.y(), next.x() - prev.right(), prev.height()),
		Qt::AlignCenter,
		QLocale::system().toString(month, u"MMMM yyyy"_q));

	const auto padX = 16;
	const auto cellW = std::max((area.width() - 2 * padX) / 7, 28);
	const auto weekTop = area.y() + 54;
	const auto locale = QLocale::system();
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	for (auto c = 0; c < 7; ++c) {
		p.drawText(
			QRect(area.x() + padX + c * cellW, weekTop, cellW, 22),
			Qt::AlignCenter,
			locale.dayName(c + 1, QLocale::ShortFormat).left(2));
	}
	const auto today = QDate::currentDate();
	for (const auto &cell : calendarCells(area)) {
		const auto hovered = (_overCalDay == cell.day);
		if (cell.active) {
			p.setPen(Qt::NoPen);
			p.setBrush(hovered ? st::windowActiveTextFg->c : st::activeButtonBg->c);
			p.drawEllipse(cell.rect);
			p.setFont(st::semiboldFont);
			p.setPen(st::activeButtonFg);
			if (grid()) {
				const auto end = cell.day.addDays(1).startOfDay();
				const auto first = std::partition_point(_items.begin(), _items.end(),
					[end](const Item &item) { return end.isValid() && item.anchor.ts >= end.toSecsSinceEpoch(); });
				if (first != _items.end() && first->date == cell.day) {
					const auto &image = first->preview.isNull() ? first->thumb : first->preview;
					if (!image.isNull()) {
						p.save();
						auto shape = QPainterPath();
						shape.addEllipse(cell.rect);
						p.setClipPath(shape, Qt::IntersectClip);
						p.drawImage(cell.rect, image, Ui::Whatagram::CoverSourceRect(image.size(), cell.rect.size()));
						const auto size = style::ConvertScale(20);
						const auto center = cell.rect.center();
						p.setPen(Qt::NoPen);
						p.setBrush(st::sharedMediaBadgeBg);
						p.drawEllipse(QRect(center.x() - size / 2, center.y() - size / 2, size, size));
						p.restore();
						p.setPen(st::sharedMediaBadgeFg);
					}
				}
			}
		} else if (cell.day == today) {
			p.setPen(QPen(st::windowSubTextFg, 1.));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(cell.rect);
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
		} else {
			p.setFont(st::normalFont);
			p.setPen(st::sharedMediaInactiveDateFg);
		}
		p.drawText(cell.rect, Qt::AlignCenter, QString::number(cell.day.day()));
	}
}

void SharedMediaBox::scheduleVisiblePreviews() {
	if (_calendarOpen || _items.empty()) {
		return;
	}
	const auto dpr = devicePixelRatioF();
	const auto pad = rowHeight();
	const auto bottom = _scroll + viewportHeight();
	const auto [first, last] = visibleRange(_scroll, bottom);
	auto prefetch = QStringList();
	const auto request = [&](int index, bool visible) {
		auto &item = _items[index];
		if (grid()) {
			requestPreview(item, qRound(_gridMetrics.side * dpr), visible, &prefetch);
		} else {
			requestAudioTags(item);
		}
	};
	for (auto i = first; i < last; ++i) {
		request(i, true);
	}
	// One row around the page, never more (ZF6).
	if (!_scrollSettle.isActive()) {
		const auto [before, after] = visibleRange(_scroll - pad, bottom + pad);
		for (auto i = before; i < first; ++i) {
			request(i, false);
		}
		for (auto i = last; i < after; ++i) {
			request(i, false);
		}
	}
	if (!prefetch.isEmpty()) {
		QTimer::singleShot(0, this, [=] { _core->prefetchMedia(_chat, prefetch); });
	}
}

void SharedMediaBox::paintHeader(QPainter &p, QRect panel) const {
	const auto title = !_selectedIds.empty()
		? u"%1 selected"_q.arg(_selectedIds.size())
		: _calendarOpen ? u"Jump to date"_q : SharedTitle(_kind);
	const auto left = _back->x() + _back->width();
	const auto right = !_forward->isHidden()
		? _forward->x()
		: !_calendar->isHidden()
		? _calendar->x()
		: !_more->isHidden()
		? _more->x()
		: _close->x();
	p.setFont(st::sharedMediaHeaderFont);
	p.setPen(st::sharedMediaHeaderFg);
	p.drawText(
		QRect(left, panel.y(), right - left, titleHeight()),
		Qt::AlignVCenter | Qt::AlignLeft,
		st::sharedMediaHeaderFont->elided(title, right - left));
}

void SharedMediaBox::paintSelection(QPainter &p, const Item &item, QRect rect) const {
	const auto size = style::ConvertScale(18);
	const auto skip = style::ConvertScale(6);
	if (_selectedIds.empty()) {
		return;
	}
	const auto checked = _selectedIds.contains(item.id);
	const auto mark = QRect(rect.right() - size - skip, rect.top() + skip, size, size);
	auto quality = PainterHighQualityEnabler(p);
	p.setPen(QPen(st::mediaviewControlFg->c, 1.5));
	p.setBrush(checked ? st::sharedMediaSelectionBg : st::sharedMediaBadgeBg);
	p.drawEllipse(mark);
	if (checked) {
		p.setFont(st::semiboldFont);
		p.setPen(st::sharedMediaSelectionFg);
		p.drawText(mark, Qt::AlignCenter, u"\u2713"_q);
	}
}

void SharedMediaBox::paintContent(QPainter &p, QRect panel) {
	paintHeader(p, panel);
	if (_calendarOpen) {
		paintCalendar(p, QRect(panel.x(), _listTop, panel.width(), viewportHeight()));
		return;
	}
	if (_items.empty()) {
		const auto inset = st::forwardPadding.left();
		const auto body = QRect(panel.x() + inset, _listTop,
			panel.width() - 2 * inset, 2 * st::forwardRowHeight);
		const auto text = _olderLoading ? u"Loading…"_q
			: (_kind == SharedKind::CommonGroups) ? u"No groups in common."_q
			: !_query.isEmpty() ? u"No matching media."_q
			: (_remoteHistory == Bridge::RemoteHistoryState::MoreAvailable)
			? u"No media in synced history. Older history is available."_q
			: (_remoteHistory == Bridge::RemoteHistoryState::NoAccess)
			? u"No indexed media. Older history is unavailable."_q
			: u"No indexed media."_q;
		const auto &icon = (_kind == SharedKind::CommonGroups) ? st::infoIconCommonGroups
			: (_kind == SharedKind::Files) ? st::infoIconMediaFile
			: (_kind == SharedKind::Links) ? st::infoIconMediaLink
			: (_kind == SharedKind::Audio) ? st::infoIconMediaAudio
			: (_kind == SharedKind::Voice) ? st::infoIconMediaVoice
			: (_kind == SharedKind::Polls) ? st::menuIconPoll
			: st::infoIconMediaPhoto;
		if (!_olderLoading) {
			icon.paintInCenter(p, QRect(body.x(), body.y(), body.width(), body.height() / 2));
		}
		p.setFont(st::normalFont);
		p.setPen(st::sharedMediaEmptyFg);
		p.drawText(_olderLoading ? body : body.adjusted(0, body.height() / 2, 0, 0),
			Qt::AlignHCenter | Qt::AlignVCenter | Qt::TextWordWrap, text);
	}
}

void SharedMediaBox::paintList(QPainter &p, QRect panel, QRect clip) {
	clip = clip.intersected(_viewport->geometry());
	if (clip.isEmpty()) {
		return;
	}
	p.save();
	p.setClipRect(clip, Qt::IntersectClip);
	if (_zoom.paint(p, _viewport->geometry())) {
		p.restore();
		return;
	}
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	const auto left = panel.x() + st::forwardPadding.left();
	const auto viewTop = clip.y() - _listTop + _scroll;
	const auto viewBottom = viewTop + clip.height();
	if (const auto headerHeight = DateHeaderHeight(_kind)) {
		for (auto index = sectionAt(viewTop); index < int(_sections.size()); ++index) {
			const auto &sec = _sections[index];
			if (sec.top >= viewBottom) {
				break;
			}
			const auto headerY = _listTop + sec.top - _scroll;
			p.setFont(st::semiboldFont);
			p.setPen(st::sharedMediaSectionFg);
			p.drawText(
				QRect(panel.x() + st::sharedMediaSectionLeft, headerY,
					panel.width() - 2 * st::sharedMediaSectionLeft, headerHeight),
				Qt::AlignLeft | Qt::AlignVCenter,
				sec.label);
		}
	}
	const auto [first, last] = visibleRange(viewTop, viewBottom);
	for (auto i = first; i < last; ++i) {
		const auto rect = itemRect(i);
		if (!rect.intersects(clip)) {
			continue;
		}
		auto &item = _items[i];
		if (grid()) {
			const auto media = item.message && item.message->media ? &*item.message->media : nullptr;
			const auto uncached = media && !media->cached;
			const auto gone = uncached && _goneDownloads.contains(item.id);
			const auto failed = uncached && !gone && _failedDownloads.contains(item.id);
			const auto downloading = uncached && !failed && !gone
				&& _requestedDownloads.contains(item.id);
			const auto &image = item.preview.isNull() ? item.thumb : item.preview;
			if (gone) {
				Ui::Whatagram::PaintMediaUnavailable(p, rect, item.thumb, st::windowSubTextFg->c);
			} else if (image.isNull()) {
				if (uncached) {
					// No preview came with it: a soft blurred wash.
					p.setRenderHint(QPainter::SmoothPixmapTransform);
					p.drawImage(rect, Ui::Whatagram::PlaceholderBlur(item.id, st::sharedMediaPlaceholderBg->c));
				} else {
					p.fillRect(rect, st::sharedMediaPlaceholderBg);
				}
				if (!uncached && !item.video) {
					st::infoIconMediaPhoto.paintInCenter(p, rect);
				}
			} else {
				p.drawImage(rect, image, Ui::Whatagram::CoverSourceRect(image.size(), rect.size()));
			}
			if (!gone && (uncached || item.video)) {
				auto quality = PainterHighQualityEnabler(p);
				const auto side = std::min(style::ConvertScale(34), rect.width() - 4);
				const auto center = rect.center();
				const auto badge = QRect(center.x() - side / 2, center.y() - side / 2, side, side);
				p.setPen(Qt::NoPen);
				p.setBrush(st::sharedMediaBadgeBg);
				p.drawEllipse(badge);
				if (failed) {
					p.setFont(st::semiboldFont);
					p.setPen(st::sharedMediaBadgeFg);
					p.drawText(badge, Qt::AlignCenter, u"!"_q);
				} else if (downloading) {
					const auto progress = _downloadProgress.value(item.id, 0.);
					p.setPen(QPen(st::mediaviewControlFg, 2.));
					p.drawArc(badge.adjusted(5, 5, -5, -5), 90 * 16, -qRound(std::max(progress, .15) * 360 * 16));
				} else if (uncached) {
					st::sharedMediaDownloadBadge.paintInCenter(p, badge);
				} else {
					p.setBrush(st::sharedMediaBadgeFg);
					p.drawPolygon(QPolygonF({
						QPointF(center.x() - 4, center.y() - 6),
						QPointF(center.x() - 4, center.y() + 6),
						QPointF(center.x() + 7, center.y()),
					}));
				}
			}
			if (!gone && item.video && media && media->duration > 0) {
				auto quality = PainterHighQualityEnabler(p);
				const auto secs = media->duration;
				const auto duration = u"%1:%2"_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'));
				const auto w = st::msgDateFont->width(duration) + 10;
				const auto h = st::msgDateFont->height + 4;
				if (w + 4 < rect.width()) {
					const auto badge = QRect(rect.right() - w - 3, rect.bottom() - h - 3, w, h);
					p.setPen(Qt::NoPen);
					p.setBrush(st::sharedMediaBadgeBg);
					p.drawRoundedRect(badge, h / 2., h / 2.);
					p.setFont(st::msgDateFont);
					p.setPen(st::sharedMediaBadgeFg);
					p.drawText(badge, Qt::AlignCenter, duration);
				}
			}
			if (item.gif) {
				const auto gifLabel = u"GIF"_q;
				const auto w = st::msgDateFont->width(gifLabel) + 12;
				const auto h = st::msgDateFont->height + 4;
				const auto badge = QRect(rect.left() + 5, rect.bottom() - h - 5, w, h);
				p.setPen(Qt::NoPen);
				p.setBrush(st::sharedMediaBadgeBg);
				p.drawRoundedRect(badge, h / 2., h / 2.);
				p.setFont(st::msgDateFont);
				p.setPen(st::sharedMediaBadgeFg);
				p.drawText(badge, Qt::AlignCenter, gifLabel);
			}
			if (i == _over) {
				p.fillRect(rect, st::mediaviewControlBg);
			}
			paintSelection(p, item, rect);
			continue;
		}
		const auto h = rect.height();
		if (i == _over || _selectedIds.contains(item.id)) {
			p.fillRect(rect, st::sharedMediaRowHoverBg);
		}
		const auto size = st::forwardPhotoSize;
		if (_kind == SharedKind::CommonGroups) {
			Ui::Whatagram::PaintInitialsUserpic(p, left, rect.y() + (h - size) / 2, size, item.id, item.title);
		} else {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::activeButtonBg);
			const auto shape = QRect(left, rect.y() + (h - size) / 2, size, size);
			if (item.audio) {
				p.drawEllipse(shape);
				if (!item.thumb.isNull()) {
					auto path = QPainterPath();
					path.addEllipse(shape);
					p.save();
					p.setClipPath(path);
					p.setRenderHint(QPainter::SmoothPixmapTransform);
					p.drawImage(shape, item.thumb, Ui::Whatagram::CoverSourceRect(item.thumb.size(), shape.size()));
					p.fillRect(shape, st::mediaviewControlBg);
					p.restore();
				}
			} else {
				p.drawRoundedRect(shape, 6, 6);
			}
			const auto &icon = item.audio
				? (_playingAudio == item.id ? st::sharedMediaPause : st::sharedIconVoice)
				: (_kind == SharedKind::Files)
				? st::sharedIconFile
				: (_kind == SharedKind::Polls)
				? st::menuIconPoll
				: st::sharedIconLink;
			icon.paint(p, shape.x() + (size - icon.width()) / 2, shape.y() + (size - icon.height()) / 2, width());
		}
		const auto jump = jumpRect(rect, item.audio);
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto reserve = _selectedIds.empty() ? 0 : style::ConvertScale(24);
		const auto rightBound = jump.isEmpty()
			? panel.right() - st::forwardPadding.right() - reserve
			: jump.x() - 8;
		const auto available = std::max(0, rightBound - textLeft);
		if (!jump.isEmpty() && _selectedIds.empty()) {
			auto hq = PainterHighQualityEnabler(p);
			if (i == _over && _overJump) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgRipple);
				p.drawEllipse(jump);
			}
			const auto c = jump.center();
			auto pen = QPen((i == _over && _overJump) ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 1.8);
			pen.setCapStyle(Qt::RoundCap);
			pen.setJoinStyle(Qt::RoundJoin);
			p.setPen(pen);
			p.setBrush(Qt::NoBrush);
			// Telegram-style quick jump-to-message arrow.
			p.drawLine(QPointF(c.x() - 5, c.y() + 4), QPointF(c.x() + 4, c.y() - 5));
			p.drawPolyline(QPolygonF({
				QPointF(c.x() - 1, c.y() - 5),
				QPointF(c.x() + 4, c.y() - 5),
				QPointF(c.x() + 4, c.y()),
			}));
		}
		const auto progress = _downloadProgress.value(item.id, -1.);
		const auto subtitle = (_kind == SharedKind::Files && progress >= 0.)
			? u"Downloading %1%"_q.arg(qRound(progress * 100.))
			: (_kind == SharedKind::Files && _requestedDownloads.contains(item.id))
			? u"Downloading…"_q
			: (_kind == SharedKind::Files && _goneDownloads.contains(item.id))
			? u"Media unavailable"_q
			: (_kind == SharedKind::Files && _failedDownloads.contains(item.id))
			? u"Download failed"_q
			: item.subtitle;
		const auto lines = item.description.isEmpty() ? (subtitle.isEmpty() ? 0 : 1) : 2;
		const auto height = st::semiboldFont->height + lines * (st::normalFont->height + 1);
		auto baseline = rect.y() + (h - height) / 2 + st::semiboldFont->ascent;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(textLeft, baseline, st::semiboldFont->elided(item.title, available));
		if (lines) {
			baseline += st::semiboldFont->height - st::semiboldFont->ascent + 1
				+ st::normalFont->ascent;
			p.setFont(st::normalFont);
			if (lines == 2) {
				p.setPen(st::windowSubTextFg);
				p.drawText(textLeft, baseline, st::normalFont->elided(item.description, available));
				baseline += st::normalFont->height + 1;
			}
			p.setPen(st::sharedMediaDetailFg);
			p.drawText(textLeft, baseline, st::normalFont->elided(subtitle, available));
		}
		if (progress >= 0. && _kind == SharedKind::Files) {
			p.fillRect(textLeft, rect.bottom() - st::lineWidth,
				qRound(available * progress), st::lineWidth, st::sharedMediaTransferFg);
		}
		paintSelection(p, item, rect);

	}
	if (const auto footer = historyFooterHeight()) {
		const auto rect = QRect(panel.x(), _listTop + _totalContentHeight - _scroll, panel.width(), footer);
		if (rect.intersects(clip)) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect, Qt::AlignCenter, u"Older history is available on your phone."_q);
		}
	}
	if (const auto sticky = stickyHeaderRect(panel); sticky.intersects(clip)) {
		const auto &section = _sections[sectionAt(_scroll)];
		p.fillRect(sticky, st::sharedMediaSurfaceBg);
		p.fillRect(sticky.x(), sticky.bottom(), sticky.width(), st::lineWidth, st::shadowFg);
		p.setFont(st::semiboldFont);
		p.setPen(_overStickyDate ? st::sharedMediaTransferFg : st::sharedMediaSectionFg);
		p.drawText(
			QRect(panel.x() + st::sharedMediaSectionLeft, sticky.y(),
				sticky.width() - 2 * st::sharedMediaSectionLeft, sticky.height()),
			Qt::AlignLeft | Qt::AlignVCenter,
			section.label);
	}

	p.restore();
}

void SharedMediaBox::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	const auto panel = panelRect();
	if (_calendarOpen) {
		const auto area = QRect(panel.x(), _listTop, panel.width(), viewportHeight());
		const auto overNav = calendarNavAt(area, pos);
		auto overDay = QDate();
		for (const auto &cell : calendarCells(area)) {
			if (cell.active && cell.rect.contains(pos)) {
				overDay = cell.day;
				break;
			}
		}
		if (_overCalNav != overNav || _overCalDay != overDay) {
			_overCalNav = overNav;
			_overCalDay = overDay;
			setCursor((overNav != 0 || overDay.isValid()) ? style::cur_pointer : style::cur_default);
			if (overNav) {
				const auto label = overNav == -12 ? u"Previous year"_q
					: overNav == 12 ? u"Next year"_q
					: overNav < 0 ? u"Previous month"_q
					: u"Next month"_q;
				QToolTip::showText(e->globalPosition().toPoint(), label, this);
			} else {
				QToolTip::hideText();
			}
			update();
		}
		return;
	}
	const auto sticky = stickyHeaderRect(panel);
	const auto overSticky = !sticky.isEmpty() && sticky.contains(pos);
	const auto over = itemAt(pos);
	const auto overJump = (over >= 0) && jumpRect(itemRect(over), _items[over].audio).contains(pos);
	if (_over != over || _overJump != overJump || _overStickyDate != overSticky) {
		if (_over >= 0) {
			invalidateList(itemRect(_over));
		}
		if (over >= 0) {
			invalidateList(itemRect(over));
		}
		if (_overStickyDate != overSticky) {
			invalidateList(sticky);
		}
		_over = over;
		_overJump = overJump;
		_overStickyDate = overSticky;
		setCursor((over >= 0 || overSticky) ? style::cur_pointer : style::cur_default);
		if (overJump) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Show in chat"_q, this);
		} else if (overSticky) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Jump to date"_q, this);
		} else if (over >= 0 && grid() && _goneDownloads.contains(_items[over].id)) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Your phone no longer has this file. Click to ask again."_q, this);
		} else if (over >= 0 && grid() && _failedDownloads.contains(_items[over].id)) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Your phone didn't respond. Open WhatsApp on your phone, then click to retry."_q, this);
		} else if (over >= 0 && grid() && _items[over].message && _items[over].message->media
			&& !_items[over].message->media->cached) {
			const auto &item = _items[over];
			const auto label = _requestedDownloads.contains(item.id)
				? u"Downloading…"_q
				: item.thumb.isNull() ? u"Download media"_q : u"Thumbnail available. Download media."_q;
			QToolTip::showText(e->globalPosition().toPoint(), label, this);
		} else if (over >= 0 && grid() && _items[over].date.isValid()) {
			const auto exact = QDateTime::fromSecsSinceEpoch(_items[over].anchor.ts).toLocalTime();
			QToolTip::showText(e->globalPosition().toPoint(), QLocale::system().toString(exact, QLocale::ShortFormat), this);
		} else {
			QToolTip::hideText();
		}
	}
}

void SharedMediaBox::leaveEventHook(QEvent *e) {
	_over = -1;
	_overJump = false;
	_overStickyDate = false;
	_overCalNav = 0;
	_overCalDay = QDate();
	QToolTip::hideText();
	invalidateList();
	if (_calendarOpen) {
		update();
	}
}

void SharedMediaBox::showItemContextMenu(int index, QPoint globalPos) {
	if (index < 0 || index >= int(_items.size()) || _kind == SharedKind::CommonGroups) {
		return;
	}
	const auto &item = _items[index];
	const auto id = item.id;
	const auto &summary = item.message;
	_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto menu = _contextMenu.get();
	if (grid() && summary && summary->media) {
		menu->addAction(u"View"_q, [=] { openItem(id); });
	}
	menu->addAction(u"Show in chat"_q, [=] {
		close();
		_showRequests.fire_copy(id);
	}, &st::menuIconShowInChat);
	if (summary && summary->canExport) {
		menu->addAction(u"Forward"_q, [=] {
			_forwardRequests.fire(QStringList{ id });
		}, &st::menuIconForward);
	}
	if (summary && summary->media) {
		const auto &media = *summary->media;
		if (media.cached && summary->canExport) {
			menu->addAction(u"Save as…"_q, [=] { saveItem(id, media); }, &st::menuIconDownload);
		} else if (!media.cached && !_requestedDownloads.contains(id)) {
			const auto failed = _failedDownloads.contains(id) || _goneDownloads.contains(id);
			menu->addAction(failed ? u"Retry download"_q : u"Download"_q,
				[=] { downloadItem(id); }, &st::menuIconDownload);
		}
	}
	const auto saved = _savedFiles.value(id);
	if (!saved.isEmpty() && QFileInfo(saved).isFile()) {
		menu->addAction(u"Show in folder"_q, [=] {
			QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(saved).absolutePath()));
		}, &st::menuIconShowInFolder);
	}
	if (_kind == SharedKind::Links && summary && !summary->linkUrl.isEmpty()) {
		const auto url = summary->linkUrl;
		const auto target = QUrl::fromUserInput(url);
		if (target.isValid() && !target.host().isEmpty()
			&& (target.scheme() == u"http"_q || target.scheme() == u"https"_q)) {
			menu->addAction(u"Open link"_q, [=] { QDesktopServices::openUrl(target); });
		}
		menu->addAction(u"Copy link"_q, [=] {
			QGuiApplication::clipboard()->setText(url);
			ShowFeedbackToast(parentWidget(), u"Link copied."_q, FeedbackCategory::Clipboard);
		}, &st::menuIconCopy);
	}
	const auto selected = _selectedIds.contains(id);
	menu->addAction(selected ? u"Deselect"_q : u"Select"_q, [=] {
		if (const auto row = _itemIndex.value(id, -1); row >= 0) {
			changeSelection(row, false);
		}
	}, &st::menuIconSelect);
	if (!_selectedIds.empty()) {
		menu->addAction(u"Delete selected (%1)"_q.arg(_selectedIds.size()),
			[=] { removeSelected(); }, &st::menuIconDeleteMe);
		menu->addAction(u"Clear selection"_q, [=] { clearSelection(); });
	} else {
		menu->addAction(u"Delete"_q, [=] {
			_core->deleteForMe(_chat, id);
			ShowFeedbackToast(parentWidget(), u"Message deleted."_q);
		}, &st::menuIconDeleteMe);
	}
	if (grid()) {
		menu->addSeparator();
		addHideGoneAction(menu);
	}
	menu->popup(globalPos);
}

void SharedMediaBox::addHideGoneAction(not_null<Ui::PopupMenu*> menu) {
	// The same switch as Data and Storage › Compact missing photos.
	const auto hidden = Window::CompactMissingMedia();
	menu->addAction(
		hidden ? u"Show unavailable photos"_q : u"Hide unavailable photos"_q,
		[] {
			Window::SettingsInternal::SetBool(
				u"data/compact_missing_media"_q,
				!Window::CompactMissingMedia());
		},
		hidden ? &st::menuIconShowInChat : &st::menuIconPhoto);
}

void SharedMediaBox::mousePressEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	const auto panel = panelRect();
	if (e->button() == Qt::RightButton && !_calendarOpen) {
		const auto index = itemAt(pos);
		if (index >= 0) {
			showItemContextMenu(index, e->globalPosition().toPoint());
		}
		return;
	}
	if (_calendarOpen) {
		const auto area = QRect(panel.x(), _listTop, panel.width(), viewportHeight());
		if (const auto months = calendarNavAt(area, pos)) {
			stepCalendarMonth(months);
			return;
		}
		for (const auto &cell : calendarCells(area)) {
			if (cell.active && cell.rect.contains(pos)) {
				jumpToDate(cell.day);
				return;
			}
		}
		if (!panel.contains(pos)) {
			close();
		}
		return;
	}
	const auto sticky = stickyHeaderRect(panel);
	if (!sticky.isEmpty() && sticky.contains(pos)) {
		toggleCalendar();
		return;
	}
	// Clicking any visible date header opens the calendar jump view at that month.
	const auto headerHeight = DateHeaderHeight(_kind);
	if (headerHeight && pos.y() >= _listTop && pos.y() < _listTop + viewportHeight()) {
		const auto top = pos.y() - _listTop + _scroll;
		const auto index = sectionAt(top);
		if (index < int(_sections.size())
			&& pos.x() >= panel.x() && pos.x() <= panel.right()
			&& top < _sections[index].top + headerHeight) {
			toggleCalendar();
			return;
		}
	}
	const auto index = itemAt(pos);
	if (index < 0) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	const auto &item = _items[index];
	const auto range = e->modifiers().testFlag(Qt::ShiftModifier);
	if (_kind != SharedKind::CommonGroups
		&& (range || e->modifiers().testFlag(Qt::ControlModifier) || !_selectedIds.empty())) {
		changeSelection(index, range);
		return;
	}
	if (_kind == SharedKind::CommonGroups) {
		const auto id = item.id;
		close();
		_openChatRequests.fire_copy(id);
	} else if (grid() && item.message && item.message->media) {
		if (!item.message->media->cached
			&& (_failedDownloads.contains(item.id) || _goneDownloads.contains(item.id))) {
			downloadItem(item.id);
			return;
		}
		openItem(item.id);
	} else if (item.audio && !jumpRect(itemRect(index), true).contains(pos)) {
		_playAudioRequests.fire_copy(item.id);
	} else {
		const auto id = item.id;
		close();
		_showRequests.fire_copy(id);
	}
}

void SharedMediaBox::queuePagination(bool newer) {
	if (!newer) {
		askPhoneNearEnd();
	}
	const auto needed = [=] {
		const auto edge = rowHeight() * 2;
		return !_calendarOpen && (newer
			? _newerCursor.has_value() && _scroll <= edge
			: !_exhausted && _scroll + viewportHeight() >= contentHeight() - edge);
	};
	if (_paginationScheduled || !needed()) {
		return;
	}
	_paginationScheduled = true;
	const auto kind = _kind;
	QTimer::singleShot(0, this, [=] {
		_paginationScheduled = false;
		if (_kind == kind && needed()) {
			loadMore(newer);
			relayout();
		}
	});
}

void SharedMediaBox::scrollBy(int delta) {
	if (_calendarOpen || !delta) {
		return;
	}
	const auto max = std::max(contentHeight() - viewportHeight(), 0);
	_viewport->scrollToY(std::clamp(_scroll + delta, 0, max));
	queuePagination(delta < 0);
}

void SharedMediaBox::wheelEvent(QWheelEvent *e) {
	if ((e->modifiers() & Qt::ControlModifier) && grid() && !_calendarOpen) {
		const auto d = e->angleDelta().y();
		if (d != 0) {
			changeGridDensity(d > 0 ? 1 : -1, e->position().toPoint());
		}
		return;
	}
	if (_calendarOpen) {
		const auto d = e->angleDelta().y();
		if (d != 0) {
			const auto step = e->modifiers().testFlag(Qt::ControlModifier) ? 12 : 1;
			stepCalendarMonth(d > 0 ? step : -step);
		}
		return;
	}
	scrollBy(e->pixelDelta().isNull() ? -e->angleDelta().y() / 2 : -e->pixelDelta().y());
}

bool SharedMediaBox::eventHook(QEvent *e) {
	if (_calendarOpen && e->type() == QEvent::ShortcutOverride) {
		const auto key = static_cast<QKeyEvent*>(e)->key();
		if (key == Qt::Key_PageUp || key == Qt::Key_PageDown) {
			e->accept();
			return true;
		}
	}
	return LayerPanel::eventHook(e);
}

void SharedMediaBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape && !_selectedIds.empty()) {
		clearSelection();
		return;
	}
	if (_calendarOpen && (e->key() == Qt::Key_PageUp || e->key() == Qt::Key_PageDown)) {
		const auto step = e->modifiers().testFlag(Qt::ControlModifier) ? 12 : 1;
		stepCalendarMonth(e->key() == Qt::Key_PageUp ? -step : step);
		return;
	}
	if (e->key() == Qt::Key_Escape && _calendarOpen) {
		toggleCalendar();
		return;
	}
	if ((e->key() == Qt::Key_Plus || e->key() == Qt::Key_Equal) && grid() && !_calendarOpen) {
		changeGridDensity(1);
		return;
	}
	if (e->key() == Qt::Key_Minus && grid() && !_calendarOpen) {
		changeGridDensity(-1);
		return;
	}
	LayerPanel::keyPressEvent(e);
}

} // namespace Window
