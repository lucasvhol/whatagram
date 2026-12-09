// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/shared_media_box.h"
#include "window/auto_download.h"
#include "window/feedback.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/pill_tabs.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <crl/crl.h>
#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtCore/QMetaObject>
#include <QtCore/QPointer>
#include <QtCore/QLocale>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtCore/QIODevice>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QtEvents>
#include <QtWidgets/QToolTip>

namespace Window {
namespace {

constexpr auto kPage = 80;
constexpr auto kGridSkip = 2;
constexpr auto kViewport = 480;
constexpr auto kRetainedPreviews = 48;
constexpr auto kDateHeaderHeight = 30;
constexpr auto kSearchBarHeight = 40;
constexpr auto kTabsSkip = 8;

QString DateSectionLabel(const QDate &date) {
	if (!date.isValid()) {
		return u"Unknown date"_q;
	}
	const auto today = QDate::currentDate();
	if (date == today) {
		return u"Today"_q;
	} else if (date == today.addDays(-1)) {
		return u"Yesterday"_q;
	}
	const auto locale = QLocale::system();
	return (date.year() == today.year())
		? locale.toString(date, u"MMMM d"_q)
		: locale.toString(date, u"MMMM d, yyyy"_q);
}

QString DateText(int64_t ts) {
	return Ui::Whatagram::DayTitle(ts); // as the chat's date headers
}

QString SizeText(int64_t bytes) {
	if (bytes >= 1024 * 1024) {
		return QString::number(bytes / (1024. * 1024.), 'f', 1) + u" MB"_q;
	} else if (bytes >= 1024) {
		return QString::number(bytes / 1024) + u" KB"_q;
	}
	return QString::number(bytes) + u" B"_q;
}

Bridge::SharedCategory Category(SharedKind kind) {
	using C = Bridge::SharedCategory;
	switch (kind) {
	case SharedKind::Photos: return C::Photos;
	case SharedKind::Videos: return C::Videos;
	case SharedKind::Gifs: return C::Gifs;
	case SharedKind::Files: return C::Files;
	case SharedKind::Links: return C::Links;
	case SharedKind::Audio: return C::Audio;
	case SharedKind::Voice: return C::Voice;
	case SharedKind::Polls: return C::Polls;
	case SharedKind::Media: return C::Media;
	case SharedKind::CommonGroups: break;
	}
	Unexpected("Shared media category");
}

QString TabLabel(SharedKind kind) {
	switch (kind) {
	case SharedKind::Photos: return u"Photos"_q;
	case SharedKind::Videos: return u"Videos"_q;
	case SharedKind::Gifs: return u"GIFs"_q;
	case SharedKind::Files: return u"Files"_q;
	case SharedKind::Links: return u"Links"_q;
	case SharedKind::Audio: return u"Audio"_q;
	case SharedKind::Voice: return u"Voice"_q;
	case SharedKind::Polls: return u"Polls"_q;
	case SharedKind::Media: return u"Media"_q;
	case SharedKind::CommonGroups: return u"Groups"_q;
	}
	return QString();
}

} // namespace

QString SharedTitle(SharedKind kind) {
	switch (kind) {
	case SharedKind::Photos: return u"Shared Photos"_q;
	case SharedKind::Videos: return u"Shared Videos"_q;
	case SharedKind::Gifs: return u"Shared GIFs"_q;
	case SharedKind::Files: return u"Files"_q;
	case SharedKind::Links: return u"Shared Links"_q;
	case SharedKind::Audio: return u"Audio Files"_q;
	case SharedKind::Voice: return u"Voice Messages"_q;
	case SharedKind::Polls: return u"Shared Polls"_q;
	case SharedKind::Media: return u"Photos and Videos"_q;
	case SharedKind::CommonGroups: return u"Groups in Common"_q;
	}
	return QString();
}

SharedMediaBox::SharedMediaBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	SharedKind kind)
: LayerPanel(parent, SharedTitle(kind))
, _core(core)
, _chat(chat)
, _kind(kind)
, _done(this, rpl::single(u"Close"_q) | rpl::then(_doneTexts.events()), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] {
		if (_calendarOpen) {
			toggleCalendar();
		} else {
			close();
		}
	});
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
		scheduleVisiblePreviews();
		update();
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
	setupTabs();
	loadMore();
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &failed) {
		if (failed.chat == _chat) {
			_requestedDownloads.erase(failed.id);
			if (failed.permanent) {
				_goneDownloads.insert(failed.id);
			} else {
				_failedDownloads.insert(failed.id);
			}
			if (!failed.permanent) {
				// Offline or timed out: ask again a bit later by itself.
				const auto id = failed.id;
				QTimer::singleShot(20000, this, [=] {
					if (_failedDownloads.erase(id)) {
						scheduleVisiblePreviews();
						update();
					}
				});
			}
			update();
		}
	}, lifetime());
	if (hasDates()) {
		_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
			if (change.chat != _chat) {
				return;
			}
			change.ids.isEmpty() ? refreshItems() : applyChanges(change.ids);
		}, lifetime());
		_core->olderHistoryFinished() | rpl::on_next([=](const Bridge::OlderHistoryFinished &done) {
			if (done.chat != _chat) {
				return;
			}
			_askedPhone = false;
			if (done.added > 0 && hasDates()) {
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

void SharedMediaBox::setupTabs() {
	if (_kind == SharedKind::CommonGroups) {
		return;
	}
	const auto counts = _core->sharedCategoryCounts(_chat);
	auto candidates = std::vector<std::pair<SharedKind, int>>{
		{ SharedKind::Photos, counts[0] },
		{ SharedKind::Videos, counts[1] },
		{ SharedKind::Gifs, counts[2] },
		{ SharedKind::Files, counts[3] },
		{ SharedKind::Links, counts[4] },
		{ SharedKind::Audio, counts[5] },
		{ SharedKind::Voice, counts[6] },
		{ SharedKind::Polls, counts[7] },
	};
	if (_kind == SharedKind::Media) {
		candidates.insert(candidates.begin(), { SharedKind::Media, counts[0] + counts[1] + counts[2] });
	}
	auto labels = std::vector<QString>();
	auto active = 0;
	for (const auto &[k, count] : candidates) {
		if (count > 0 || k == _kind) {
			if (k == _kind) {
				active = int(_tabKinds.size());
			}
			_tabKinds.push_back(k);
			labels.push_back(TabLabel(k));
		}
	}
	if (_tabKinds.size() > 1) {
		_tabs.create(this, labels, active);
		_tabs->show();
		_tabs->activeIndexChanges() | rpl::on_next([=](int index) {
			if (index >= 0 && index < int(_tabKinds.size())) {
				switchKind(_tabKinds[index]);
			}
		}, lifetime());
	}
}

void SharedMediaBox::switchKind(SharedKind kind) {
	if (_kind == kind) {
		return;
	}
	_kind = kind;
	setTitle(SharedTitle(_kind));
	_calendarOpen = false;
	_doneTexts.fire(u"Close"_q);
	_query.clear();
	if (_search) {
		_search->setText(QString());
	}
	_selectedIds.clear();
	_askedPhone = false;
	_requestedDownloads.clear();
	_failedDownloads.clear();
	_decodingPreviews.clear();
	_audioReads.clear();
	refreshItems(true);
	relayout();
}

int SharedMediaBox::preferredWidth() const {
	const auto available = std::max(width() - 2 * st::forwardMargin, 320);
	return std::min(available, std::clamp(int(width() * 0.62), 520, 760));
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

uint32_t SharedMediaBox::categoryMask() const {
	if (_kind == SharedKind::Media || _kind == SharedKind::CommonGroups) {
		return 0;
	}
	return 1u << int(Category(_kind));
}

int SharedMediaBox::perRow() const {
	return grid() ? _gridColumns : 1;
}

void SharedMediaBox::setGridColumns(int cols) {
	const auto clamped = std::clamp(cols, 2, 6);
	if (!grid() || _gridColumns == clamped) {
		return;
	}
	const auto anchor = scrollAnchor();
	_gridColumns = clamped;
	rebuildSections();
	restoreScrollAnchor(anchor);
	scheduleVisiblePreviews();
	update();
}

int SharedMediaBox::rowHeight() const {
	if (grid()) {
		const auto w = innerWidth() + st::forwardPadding.left() + st::forwardPadding.right();
		return (w - (perRow() - 1) * kGridSkip) / perRow() + kGridSkip;
	}
	return st::forwardRowHeight;
}

int SharedMediaBox::contentHeight() const {
	return _totalContentHeight;
}

int SharedMediaBox::viewportHeight() const {
	const auto extra = (_tabs ? (_tabs->height() + kTabsSkip) : 0)
		+ (hasSearch() ? kSearchBarHeight : 0);
	return std::clamp(height() - 2 * st::forwardMargin - st::forwardTitleHeight - 70 - extra, 260, 740);
}

void SharedMediaBox::rebuildSections() {
	const auto cols = perRow();
	const auto rowH = rowHeight();
	const auto panelW = innerWidth() + st::forwardPadding.left() + st::forwardPadding.right();
	_layoutWidth = panelW;
	_sections.clear();
	_itemRects.assign(_items.size(), QRect());
	auto y = 0;
	if (!hasDates()) {
		for (auto i = 0; i < int(_items.size()); ++i) {
			const auto row = i / cols;
			const auto col = i % cols;
			if (grid()) {
				const auto size = rowH - kGridSkip;
				_itemRects[i] = QRect(col * (size + kGridSkip), row * rowH, size, size);
			} else {
				_itemRects[i] = QRect(0, row * rowH, panelW, rowH);
			}
		}
		const auto rows = (int(_items.size()) + cols - 1) / cols;
		_totalContentHeight = rows * rowH;
		return;
	}
	auto i = 0;
	while (i < int(_items.size())) {
		const auto d = _items[i].date;
		auto j = i + 1;
		while (j < int(_items.size()) && _items[j].date == d) {
			++j;
		}
		const auto count = j - i;
		const auto rows = (count + cols - 1) / cols;
		auto sec = Section{
			.date = d,
			.label = DateSectionLabel(d),
			.firstItem = i,
			.count = count,
			.top = y,
			.height = kDateHeaderHeight + rows * rowH,
		};
		y += kDateHeaderHeight;
		for (auto k = 0; k < count; ++k) {
			const auto row = k / cols;
			const auto col = k % cols;
			if (grid()) {
				const auto size = rowH - kGridSkip;
				_itemRects[i + k] = QRect(col * (size + kGridSkip), y + row * rowH, size, size);
			} else {
				_itemRects[i + k] = QRect(0, y + row * rowH, panelW, rowH);
			}
		}
		y += rows * rowH;
		_sections.push_back(std::move(sec));
		i = j;
	}
	_totalContentHeight = y;
}

void SharedMediaBox::loadMore(bool newer) {
	if (newer ? !_newerCursor : _exhausted) {
		return;
	}
	if (_kind == SharedKind::CommonGroups) {
		for (const auto &group : _core->commonGroups(_chat)) {
			const auto title = _core->chatTitle(group);
			_items.push_back({ .id = group, .title = title.isEmpty() ? Ui::Whatagram::FallbackTitle(group) : title });
		}
		_exhausted = true;
		rebuildSections();
		return;
	}
	const auto anchor = newer ? scrollAnchor() : std::pair<QString, int>{};
	const auto category = Category(_kind);
	const auto page = _core->sharedMediaPage(_chat, category,
		newer ? _newerCursor : _olderCursor, kPage, !newer, _query);
	if (newer) {
		_newerCursor = page.hasMore ? std::make_optional(page.nextCursor) : std::nullopt;
	} else {
		_exhausted = !page.hasMore;
		_olderCursor = page.nextCursor;
		if (_exhausted && !_askedPhone && _query.isEmpty() && hasDates()) {
			const auto state = _core->chatHistoryState(_chat);
			if (state != Bridge::RemoteHistoryState::NoMore
				&& state != Bridge::RemoteHistoryState::NoAccess) {
				_askedPhone = true;
				_core->loadOlder(_chat);
			}
		}
	}
	auto rows = _core->sharedMediaItems(_chat, category, page.ids);
	if (newer) {
		std::reverse(rows.begin(), rows.end());
	}
	auto loaded = std::vector<Item>();
	loaded.reserve(rows.size());
	for (auto &row : rows) {
		loaded.push_back(makeItem(std::move(row)));
	}
	_items.insert(newer ? _items.begin() : _items.end(),
		std::make_move_iterator(loaded.begin()), std::make_move_iterator(loaded.end()));
	rebuildSections();
	if (newer) {
		restoreScrollAnchor(anchor);
	} else if (contentHeight() < viewportHeight() && !_exhausted) {
		loadMore(false);
		return;
	}
	scheduleVisiblePreviews();
}

SharedMediaBox::Item SharedMediaBox::makeItem(Bridge::SharedItem m) {
	const auto ts = m.anchor.ts;
	auto item = Item{
		.id = m.id,
		.anchor = m.anchor,
		.date = QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date(),
	};
	if (m.media && m.media->cached) {
		_failedDownloads.erase(m.id);
		_goneDownloads.erase(m.id);
		_requestedDownloads.erase(m.id);
	} else if (m.media && m.media->unavailable) {
		_goneDownloads.insert(m.id);
	}
	switch (_kind) {
	case SharedKind::Photos:
	case SharedKind::Videos:
	case SharedKind::Gifs:
	case SharedKind::Media:
		if (const auto feedback = FeedbackController::ForWidget(this);
			m.media && !m.media->cached && feedback && feedback->hasMediaFailure(_chat, m.id)) {
			_failedDownloads.insert(m.id);
		}
		if (m.media && !m.media->thumbnail.isEmpty()) {
			item.thumb.loadFromData(m.media->thumbnail);
		}
		item.video = (m.kind == Bridge::Kind::Video);
		item.gif = (m.media && m.media->gif);
		break;
	case SharedKind::Files:
	case SharedKind::Audio:
		item.audio = (_kind == SharedKind::Audio)
			|| (m.media && Ui::Whatagram::IsAudioMedia(*m.media));
		item.title = (m.media && !m.media->fileName.isEmpty()) ? m.media->fileName
			: item.audio ? u"Audio"_q : u"File"_q;
		item.subtitle = (m.media ? SizeText(m.media->size) + u" · "_q : QString()) + DateText(ts);
		break;
	case SharedKind::Links:
		item.title = m.linkTitle.isEmpty() ? m.text.simplified() : m.linkTitle;
		item.subtitle = m.linkUrl;
		break;
	case SharedKind::Voice: {
		item.audio = true;
		item.title = m.fromMe ? u"You"_q
			: m.senderName.isEmpty() ? Ui::Whatagram::FallbackTitle(m.sender) : m.senderName;
		const auto secs = m.media ? m.media->duration : 0;
		item.subtitle = ((secs > 0)
			? u"%1:%2 · "_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'))
			: QString()) + DateText(ts);
	} break;
	case SharedKind::Polls:
		item.title = m.text.simplified();
		if (item.title.isEmpty()) {
			item.title = u"Poll"_q;
		}
		item.subtitle = (m.fromMe ? u"You"_q
			: m.senderName.isEmpty() ? Ui::Whatagram::FallbackTitle(m.sender) : m.senderName)
			+ u" · "_q + DateText(ts);
		break;
	case SharedKind::CommonGroups:
		break;
	}
	item.message = std::move(m);
	return item;
}

void SharedMediaBox::restoreViewedItem(const QString &id) {
	if (id.isEmpty() || !grid()) {
		return;
	}
	const auto scrollToFound = [&](int idx) {
		if (idx >= 0 && idx < int(_itemRects.size())) {
			_scroll = std::clamp(
				_itemRects[idx].top() - viewportHeight() / 3,
				0,
				std::max(contentHeight() - viewportHeight(), 0));
			scheduleVisiblePreviews();
			update();
		}
	};
	if (const auto it = ranges::find(_items, id, &Item::id); it != _items.end()) {
		scrollToFound(int(it - _items.begin()));
		return;
	}
	while (!_exhausted) {
		const auto prevSize = _items.size();
		loadMore(false);
		if (const auto it = ranges::find(_items, id, &Item::id); it != _items.end()) {
			relayout();
			scrollToFound(int(it - _items.begin()));
			return;
		}
		if (_items.size() == prevSize || _items.size() > 512) {
			break;
		}
	}
	const auto rows = _core->messagesById(_chat, { id });
	if (!rows.empty()) {
		resetAround(Bridge::Anchor{ rows.front().ts, rows.front().seq });
		relayout();
		update();
	}
}

std::pair<QString, int> SharedMediaBox::scrollAnchor() const {
	const auto rect = std::lower_bound(_itemRects.begin(), _itemRects.end(), _scroll,
		[](const QRect &r, int scroll) { return r.bottom() < scroll; });
	if (rect == _itemRects.end()) {
		return {};
	}
	return { _items[rect - _itemRects.begin()].id, _scroll - rect->top() };
}

void SharedMediaBox::restoreScrollAnchor(const std::pair<QString, int> &anchor) {
	const auto item = ranges::find(_items, anchor.first, &Item::id);
	if (item != _items.end()) {
		_scroll = _itemRects[item - _items.begin()].top() + anchor.second;
	}
	_scroll = std::clamp(_scroll, 0, std::max(contentHeight() - viewportHeight(), 0));
	_over = -1;
	relayout();
}

void SharedMediaBox::resetAround(std::optional<Bridge::Anchor> cursor) {
	_items.clear();
	_previewOrder.clear();
	_olderCursor = cursor;
	_newerCursor = cursor;
	_exhausted = false;
	_scroll = 0;
	loadMore();
	if (cursor && !_items.empty()) {
		_newerCursor = _items.front().anchor;
	}
}

void SharedMediaBox::refreshItems(bool resetToNewest) {
	if (resetToNewest) {
		resetAround(std::nullopt);
		relayout();
	} else {
		const auto anchor = scrollAnchor();
		const auto item = ranges::find(_items, anchor.first, &Item::id);
		const auto cursor = (_newerCursor || _scroll > viewportHeight()) && item != _items.end()
			? std::make_optional(Bridge::Anchor{ item->anchor.ts, item->anchor.seq + 1 })
			: _newerCursor;
		resetAround(cursor);
		restoreScrollAnchor(anchor);
	}
	if (_calendarOpen) {
		updateCalendarDays();
	}
}

void SharedMediaBox::applyChanges(const QStringList &ids) {
	const auto rows = _core->sharedMediaItems(_chat, Category(_kind), ids);
	const auto anchor = scrollAnchor();
	const auto followTop = _scroll == 0 && !_newerCursor;
	auto reordered = false;
	for (const auto &id : ids) {
		auto existing = ranges::find(_items, id, &Item::id);
		const auto row = ranges::find(rows, id, &Bridge::SharedItem::id);
		if (row == rows.end()) {
			if (existing != _items.end()) {
				_items.erase(existing);
				reordered = true;
			}
			continue;
		}
		if (existing != _items.end() && existing->anchor == row->anchor) {
			auto replacement = makeItem(*row);
			if (existing->message->media && row->media
				&& existing->message->media->cached == row->media->cached) {
				replacement.preview = std::move(existing->preview);
				replacement.previewSize = existing->previewSize;
				if (existing->audioTagsRequested) {
					replacement.audioTagsRequested = true;
					replacement.title = std::move(existing->title);
					replacement.subtitle = std::move(existing->subtitle);
					replacement.thumb = std::move(existing->thumb);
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
		rebuildSections();
		restoreScrollAnchor(followTop ? std::pair<QString, int>{} : anchor);
		if (_calendarOpen) {
			updateCalendarDays();
		}
	} else {
		update();
	}
}

void SharedMediaBox::requestAudioTags(Item &item) {
	if (!item.audio || item.audioTagsRequested || !item.message || !item.message->media
		|| !item.message->media->cached || item.message->media->kind == Bridge::Kind::Voice
		|| _audioReads.size() >= 3 || !_audioReads.insert(item.id).second) {
		return;
	}
	item.audioTagsRequested = true;
	const auto id = item.id;
	auto stream = _core->openMediaStream(_chat, id);
	if (!stream) {
		_audioReads.erase(id);
		return;
	}
	stream->moveToThread(nullptr);
	const auto guard = QPointer<SharedMediaBox>(this);
	const auto mime = item.message->media->mime;
	const auto rawStream = stream.release();
	QThreadPool::globalInstance()->start([guard, id, mime, rawStream] {
		auto owned = std::unique_ptr<QIODevice>(rawStream);
		auto meta = Ui::Whatagram::ReadAudioMetadata(*owned, mime);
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
			const auto item = ranges::find(guard->_items, id, &Item::id);
			if (item != guard->_items.end() && item->audioTagsRequested) {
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
			}
			guard->update();
		}, Qt::QueuedConnection);
	});
}

void SharedMediaBox::requestPreview(Item &item, int side) {
	constexpr auto kMaxConcurrentDecodes = 4;
	if (!item.message || !item.message->media) {
		return;
	}
	const auto &media = *item.message->media;
	const auto id = item.id;
	if (!media.cached) {
		// Download even when a tiny embedded thumbnail exists: it only
		// stands in (blurry) until the real photo is here.
		if (media.thumbWanted && item.thumb.isNull() && _requestedThumbs.insert(id).second) {
			QTimer::singleShot(0, this, [=] { _core->downloadThumb(_chat, id); });
		}
		if (!_scrollSettle.isActive()
			&& !_failedDownloads.contains(id)
			&& !_goneDownloads.contains(id)
			&& AutoDownload::Allowed(media.kind, media.size, _chat.endsWith(u"@g.us"_q))
			&& _requestedDownloads.insert(id).second) {
			QTimer::singleShot(0, this, [=] { _core->downloadMedia(_chat, id); });
		}
		return;
	}
	constexpr auto kMaxDecodeFailures = 2;
	if (item.previewSize == side
		|| side <= 0
		|| item.decodeFailures >= kMaxDecodeFailures
		|| _decodingPreviews.contains(id)
		|| _decodingPreviews.size() >= kMaxConcurrentDecodes) {
		return;
	}
	item.previewSize = side;
	_decodingPreviews.insert(id);
	const auto isVideo = item.video;
	const auto mime = media.mime;
	QTimer::singleShot(0, this, [=] {
		auto finish = [=](QImage image) {
			_decodingPreviews.erase(id);
			const auto i = ranges::find(_items, id, &Item::id);
			if (i != end(_items) && i->previewSize == side) {
				if (image.isNull()) {
					// Try again on the next pass (up to a limit); the
					// thumbnail, if any, stays meanwhile.
					i->previewSize = 0;
					++i->decodeFailures;
				} else {
					i->decodeFailures = 0;
					i->preview = std::move(image);
				}
				if (!i->preview.isNull()) {
					std::erase(_previewOrder, id);
					_previewOrder.push_back(id);
					if (_previewOrder.size() > kRetainedPreviews) {
						const auto old = ranges::find(_items, _previewOrder.front(), &Item::id);
						if (old != end(_items)) {
							// Retain low-res `thumb` so scrolling back never flashes blank.
							old->preview = {};
							old->previewSize = 0;
						}
						_previewOrder.pop_front();
					}
				}
			}
			update();
		};
		if (isVideo) {
			Ui::Whatagram::ReadVideoPreview(this, _core->openMediaStream(_chat, id), mime, QSize(side, side), std::move(finish));
		} else {
			Ui::Whatagram::ReadMediaPreview(this, _core->openMediaStream(_chat, id), QSize(side, side), false, std::move(finish));
		}
	});
}

int SharedMediaBox::layoutContent(int left, int top, int width) {
	auto y = top;
	if (_tabs) {
		_tabs->resizeToWidth(width);
		_tabs->moveToLeft(left, y);
		y += _tabs->height() + kTabsSkip;
	}
	if (_search) {
		if (hasSearch()) {
			_search->resizeToWidth(width);
			_search->moveToLeft(left, y + (kSearchBarHeight - _search->height()) / 2);
			_search->show();
			y += kSearchBarHeight;
		} else {
			_search->hide();
		}
	}
	_listTop = y;
	const auto panelW = innerWidth() + st::forwardPadding.left() + st::forwardPadding.right();
	if (_layoutWidth != panelW) {
		rebuildSections();
	}
	const auto bodyH = _calendarOpen
		? viewportHeight()
		: (_items.empty() ? 2 * st::forwardRowHeight : std::min(contentHeight(), viewportHeight()));
	if (!_calendarOpen && contentHeight() < viewportHeight() && !_exhausted) {
		loadMore(false);
	}
	scheduleVisiblePreviews();
	y += bodyH;
	y += 16;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

QRect SharedMediaBox::itemRect(int index) const {
	if (index < 0 || index >= int(_itemRects.size())) {
		return QRect();
	}
	const auto panel = panelRect();
	return _itemRects[index].translated(panel.x(), _listTop - _scroll);
}

QRect SharedMediaBox::jumpRect(QRect row, bool audio) const {
	if (!audio || row.isEmpty()) {
		return QRect();
	}
	const auto size = 30;
	const auto right = row.right() + 1 - st::forwardPadding.right() - 4;
	return QRect(right - size, row.y() + (row.height() - size) / 2, size, size);
}

QRect SharedMediaBox::calendarButtonRect(QRect panel) const {
	if (!hasDates() || _items.empty()) {
		return QRect();
	}
	const auto size = 32;
	return QRect(
		panel.right() - st::forwardPadding.right() - size + 4,
		panel.y() + (st::forwardTitleHeight - size) / 2,
		size,
		size);
}

QRect SharedMediaBox::stickyHeaderRect(QRect panel) const {
	if (!hasDates() || _items.empty() || _calendarOpen) {
		return QRect();
	}
	for (const auto &sec : _sections) {
		if (_scroll > sec.top && _scroll < sec.top + sec.height) {
			return QRect(panel.x(), _listTop, panel.width(), kDateHeaderHeight);
		}
	}
	return QRect();
}

QRect SharedMediaBox::calendarPrevRect(QRect area) const {
	return QRect(area.x() + 16, area.y() + 12, 32, 32);
}

QRect SharedMediaBox::calendarNextRect(QRect area) const {
	return QRect(area.right() - 47, area.y() + 12, 32, 32);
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
	if (!hasDates() || _items.empty()) {
		return;
	}
	_calendarOpen = !_calendarOpen;
	_overCalNav = 0;
	_overCalDay = QDate();
	_doneTexts.fire(_calendarOpen ? u"Back"_q : u"Close"_q);
	if (_calendarOpen) {
		auto focusDate = QDate::currentDate();
		for (const auto &sec : _sections) {
			if (sec.top + sec.height > _scroll && sec.date.isValid()) {
				focusDate = sec.date;
				break;
			}
		}
		_calendarMonth = QDate(focusDate.year(), focusDate.month(), 1);
		updateCalendarDays();
	}
	relayout();
}

void SharedMediaBox::stepCalendarMonth(int delta) {
	const auto cur = _calendarMonth.isValid()
		? QDate(_calendarMonth.year(), _calendarMonth.month(), 1)
		: QDate(QDate::currentDate().year(), QDate::currentDate().month(), 1);
	_calendarMonth = cur.addMonths(delta);
	updateCalendarDays();
	update();
}

void SharedMediaBox::updateCalendarDays() {
	_activeDates.clear();
	if (!_calendarMonth.isValid()) {
		return;
	}
	const auto monthStart = QDate(_calendarMonth.year(), _calendarMonth.month(), 1).startOfDay();
	const auto monthEnd = QDate(_calendarMonth.year(), _calendarMonth.month(), _calendarMonth.daysInMonth())
		.addDays(1).startOfDay();
	if (!monthStart.isValid() || !monthEnd.isValid()) {
		return;
	}
	const auto startSec = monthStart.toSecsSinceEpoch();
	const auto category = Category(_kind);
	auto cursor = std::make_optional(Bridge::Anchor{ monthEnd.toSecsSinceEpoch(), 0 });
	for (auto guard = 0; guard < 16; ++guard) {
		const auto page = _core->sharedMediaPage(_chat, category, cursor, 128);
		if (page.ids.isEmpty()) {
			break;
		}
		for (const auto &row : _core->sharedMediaItems(_chat, category, page.ids)) {
			if (row.anchor.ts >= startSec) {
				_activeDates.insert(QDateTime::fromSecsSinceEpoch(row.anchor.ts).toLocalTime().date());
			}
		}
		if (!page.hasMore || page.nextCursor.ts < startSec) {
			break;
		}
		cursor = page.nextCursor;
	}
}

void SharedMediaBox::jumpToDate(const QDate &date) {
	if (!date.isValid()) {
		return;
	}
	_calendarOpen = false;
	_doneTexts.fire(u"Close"_q);
	if (const auto end = date.addDays(1).startOfDay(); end.isValid()) {
		resetAround(Bridge::Anchor{ end.toSecsSinceEpoch(), 0 });
	}
	relayout();
	update();
}

int SharedMediaBox::itemAt(QPoint point) const {
	if (_calendarOpen || point.y() < _listTop || point.y() >= _listTop + viewportHeight()) {
		return -1;
	}
	const auto panel = panelRect();
	if (!stickyHeaderRect(panel).isEmpty() && stickyHeaderRect(panel).contains(point)) {
		return -1;
	}
	for (const auto &sec : _sections) {
		const auto secTop = _listTop + sec.top - _scroll;
		const auto secBot = secTop + sec.height;
		if (secBot < point.y() || secTop > point.y()) {
			continue;
		}
		for (auto i = sec.firstItem; i < sec.firstItem + sec.count; ++i) {
			if (itemRect(i).contains(point)) {
				return i;
			}
		}
	}
	if (!hasDates()) {
		for (auto i = 0; i < int(_items.size()); ++i) {
			if (itemRect(i).contains(point)) {
				return i;
			}
		}
	}
	return -1;
}

void SharedMediaBox::paintCalendar(QPainter &p, QRect area) const {
	p.fillRect(area, st::boxBg);
	const auto month = _calendarMonth.isValid()
		? QDate(_calendarMonth.year(), _calendarMonth.month(), 1)
		: QDate(QDate::currentDate().year(), QDate::currentDate().month(), 1);
	const auto prev = calendarPrevRect(area);
	const auto next = calendarNextRect(area);
	auto hq = PainterHighQualityEnabler(p);
	for (const auto &[dir, r] : { std::pair{ -1, prev }, std::pair{ 1, next } }) {
		if (_overCalNav == dir) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(r);
		}
		auto pen = QPen((_overCalNav == dir) ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 1.8);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		const auto c = r.center();
		p.drawPolyline(QPolygonF({
			QPointF(c.x() + 2 * (-dir), c.y() - 5),
			QPointF(c.x() - 3 * (-dir), c.y()),
			QPointF(c.x() + 2 * (-dir), c.y() + 5),
		}));
	}
	p.setFont(st::semiboldFont);
	p.setPen(st::boxTitleFg);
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
		} else if (cell.day == today) {
			p.setPen(QPen(st::windowSubTextFg, 1.));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(cell.rect);
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
		} else {
			p.setFont(st::normalFont);
			p.setPen(QColor(st::windowSubTextFg->c.red(), st::windowSubTextFg->c.green(), st::windowSubTextFg->c.blue(), 110));
		}
		p.drawText(cell.rect, Qt::AlignCenter, QString::number(cell.day.day()));
	}
}

void SharedMediaBox::scheduleVisiblePreviews() {
	if (_calendarOpen || _items.empty()) {
		return;
	}
	const auto viewTop = _listTop;
	const auto viewBottom = _listTop + viewportHeight();
	const auto pad = rowHeight();
	const auto dpr = devicePixelRatioF();
	for (auto i = 0; i < int(_items.size()); ++i) {
		const auto rect = itemRect(i);
		if (rect.bottom() < viewTop - pad || rect.top() > viewBottom + pad) {
			continue;
		}
		auto &item = _items[i];
		if (grid()) {
			requestPreview(item, qRound(rect.width() * dpr));
		} else {
			requestAudioTags(item);
		}
	}
}

void SharedMediaBox::paintContent(QPainter &p, QRect panel) {
	if (const auto calBtn = calendarButtonRect(panel); !calBtn.isEmpty()) {
		auto hq = PainterHighQualityEnabler(p);
		if (_overCalendarBtn || _calendarOpen) {
			p.setPen(Qt::NoPen);
			p.setBrush(_calendarOpen ? st::windowBgActive : st::windowBgOver);
			p.drawEllipse(calBtn);
		}
		const auto c = calBtn.center();
		const auto iconRect = QRect(c.x() - 7, c.y() - 6, 14, 13);
		const auto fg = (_calendarOpen || _overCalendarBtn) ? st::windowActiveTextFg->c : st::windowSubTextFg->c;
		p.setPen(QPen(fg, 1.5));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(iconRect, 2.5, 2.5);
		p.drawLine(iconRect.x(), iconRect.y() + 4, iconRect.right() + 1, iconRect.y() + 4);
		p.drawLine(iconRect.x() + 4, iconRect.y() - 2, iconRect.x() + 4, iconRect.y() + 1);
		p.drawLine(iconRect.right() - 3, iconRect.y() - 2, iconRect.right() - 3, iconRect.y() + 1);
	}
	if (_items.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * st::forwardRowHeight),
			Qt::AlignCenter,
			(_kind == SharedKind::CommonGroups) ? u"No groups in common."_q : u"Nothing here yet."_q);
		return;
	}
	if (_calendarOpen) {
		paintCalendar(p, QRect(panel.x(), _listTop, panel.width(), viewportHeight()));
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), viewportHeight());
	const auto left = panel.x() + st::forwardPadding.left();
	const auto viewTop = _scroll;
	const auto viewBottom = _scroll + viewportHeight();
	if (hasDates()) {
		for (const auto &sec : _sections) {
			if (sec.top + sec.height < viewTop || sec.top > viewBottom) {
				continue;
			}
			const auto headerY = _listTop + sec.top - _scroll;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				QRect(left, headerY, panel.width() - 2 * st::forwardPadding.left(), kDateHeaderHeight),
				Qt::AlignLeft | Qt::AlignVCenter,
				sec.label);
		}
	}
	for (auto i = 0; i < int(_items.size()); ++i) {
		const auto rect = itemRect(i);
		if (rect.bottom() < _listTop || rect.top() > _listTop + viewportHeight()) {
			continue;
		}
		auto &item = _items[i];
		if (grid()) {
			const auto uncached = item.message && item.message->media && !item.message->media->cached;
			const auto gone = uncached && _goneDownloads.contains(item.id);
			const auto failed = uncached && !gone && _failedDownloads.contains(item.id);
			const auto &image = item.preview.isNull() ? item.thumb : item.preview;
			if (gone) {
				Ui::Whatagram::PaintMediaUnavailable(p, rect, item.thumb, st::windowSubTextFg->c);
			} else if (image.isNull()) {
				p.fillRect(rect, st::windowBgOver);
				if (!item.video && uncached && !failed) {
					st::menuIconDownload.paintInCenter(p, rect);
				}
			} else {
				auto hq = PainterHighQualityEnabler(p);
				p.drawImage(rect, image, Ui::Whatagram::CoverSourceRect(image.size(), rect.size()));
			}
			if ((item.video && !gone) || failed) {
				auto hq = PainterHighQualityEnabler(p);
				const auto r = 18;
				const auto c = rect.center();
				p.setPen(Qt::NoPen);
				auto badgeBg = st::mediaviewControlBg->c;
				badgeBg.setAlpha(std::max(badgeBg.alpha(), 130));
				p.setBrush(badgeBg);
				p.drawEllipse(c, r, r);
				if (failed) {
					p.setFont(st::semiboldFont);
					p.setPen(st::mediaviewControlFg);
					p.drawText(QRect(c.x() - r, c.y() - r, 2 * r, 2 * r), Qt::AlignCenter, u"!"_q);
				} else {
					p.setBrush(st::mediaviewControlFg);
					p.drawPolygon(QPolygonF({ QPointF(c.x() - 5, c.y() - 8), QPointF(c.x() - 5, c.y() + 8), QPointF(c.x() + 9, c.y()) }));
				}
				if (item.video && item.message && item.message->media && item.message->media->duration > 0) {
					const auto secs = item.message->media->duration;
					const auto dur = u"%1:%2"_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'));
					const auto w = st::msgDateFont->width(dur) + 12;
					const auto h = st::msgDateFont->height + 4;
					const auto badge = QRect(rect.right() - w - 5, rect.bottom() - h - 5, w, h);
					p.setPen(Qt::NoPen);
					auto durBg = st::mediaviewCaptionBg->c;
					durBg.setAlpha(std::max(durBg.alpha(), 150));
					p.setBrush(durBg);
					p.drawRoundedRect(badge, h / 2., h / 2.);
					p.setFont(st::msgDateFont);
					p.setPen(st::mediaviewControlFg);
					p.drawText(badge, Qt::AlignCenter, dur);
				}
			}
			if (item.gif) {
				const auto gifLabel = u"GIF"_q;
				const auto w = st::msgDateFont->width(gifLabel) + 12;
				const auto h = st::msgDateFont->height + 4;
				const auto badge = QRect(rect.left() + 5, rect.bottom() - h - 5, w, h);
				p.setPen(Qt::NoPen);
				auto gifBg = st::mediaviewCaptionBg->c;
				gifBg.setAlpha(std::max(gifBg.alpha(), 150));
				p.setBrush(gifBg);
				p.drawRoundedRect(badge, h / 2., h / 2.);
				p.setFont(st::msgDateFont);
				p.setPen(st::mediaviewControlFg);
				p.drawText(badge, Qt::AlignCenter, gifLabel);
			}
			if (i == _over) {
				p.fillRect(rect, st::mediaviewControlBg);
			}
			if (_selectedIds.contains(item.id)) {
				auto hq = PainterHighQualityEnabler(p);
				const auto check = QRect(rect.right() - 24, rect.top() + 6, 18, 18);
				p.setPen(QPen(st::mediaviewControlFg->c, 1.5));
				p.setBrush(st::activeButtonBg);
				p.drawEllipse(check);
				p.setFont(st::semiboldFont);
				p.setPen(st::activeButtonFg);
				p.drawText(check, Qt::AlignCenter, u"\u2713"_q);
			}
			continue;
		}
		const auto h = rect.height();
		if (i == _over || _selectedIds.contains(item.id)) {
			p.fillRect(rect, st::windowBgOver);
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
				? st::sharedIconVoice
				: (_kind == SharedKind::Files)
				? st::sharedIconFile
				: (_kind == SharedKind::Polls)
				? st::menuIconPoll
				: st::sharedIconLink;
			icon.paint(p, shape.x() + (size - icon.width()) / 2, shape.y() + (size - icon.height()) / 2, width());
		}
		const auto jump = jumpRect(rect, item.audio);
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto rightBound = jump.isEmpty() ? (panel.right() - st::forwardPadding.right()) : (jump.x() - 8);
		const auto available = rightBound - textLeft;
		if (!jump.isEmpty()) {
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
		if (item.subtitle.isEmpty()) {
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(textLeft, rect.y() + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, st::semiboldFont->elided(item.title, available));
		} else {
			const auto top = rect.y() + (h - st::semiboldFont->height - st::normalFont->height - 2) / 2;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(textLeft, top + st::semiboldFont->ascent, st::semiboldFont->elided(item.title, available));
			p.setFont(st::normalFont);
			p.setPen((_kind == SharedKind::Links) ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(textLeft, top + st::semiboldFont->height + 2 + st::normalFont->ascent, st::normalFont->elided(item.subtitle, available));
		}
	}
	if (const auto sticky = stickyHeaderRect(panel); !sticky.isEmpty()) {
		for (const auto &sec : _sections) {
			if (_scroll > sec.top && _scroll < sec.top + sec.height) {
				p.fillRect(sticky, st::boxBg);
				p.fillRect(sticky.x(), sticky.bottom(), sticky.width(), st::lineWidth, st::shadowFg);
				p.setFont(st::semiboldFont);
				p.setPen(_overStickyDate ? st::windowActiveTextFg : st::windowSubTextFg);
				p.drawText(
					QRect(left, sticky.y(), sticky.width() - 2 * st::forwardPadding.left(), sticky.height()),
					Qt::AlignLeft | Qt::AlignVCenter,
					sec.label);
				break;
			}
		}
	}
	p.restore();
}

void SharedMediaBox::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	const auto panel = panelRect();
	const auto overCalBtn = calendarButtonRect(panel).contains(pos);
	if (_calendarOpen) {
		const auto area = QRect(panel.x(), _listTop, panel.width(), viewportHeight());
		auto overNav = 0;
		if (calendarPrevRect(area).contains(pos)) overNav = -1;
		else if (calendarNextRect(area).contains(pos)) overNav = 1;
		auto overDay = QDate();
		for (const auto &cell : calendarCells(area)) {
			if (cell.active && cell.rect.contains(pos)) {
				overDay = cell.day;
				break;
			}
		}
		if (_overCalendarBtn != overCalBtn || _overCalNav != overNav || _overCalDay != overDay) {
			_overCalendarBtn = overCalBtn;
			_overCalNav = overNav;
			_overCalDay = overDay;
			setCursor((overCalBtn || overNav != 0 || overDay.isValid()) ? style::cur_pointer : style::cur_default);
			update();
		}
		return;
	}
	const auto sticky = stickyHeaderRect(panel);
	const auto overSticky = !sticky.isEmpty() && sticky.contains(pos);
	const auto over = itemAt(pos);
	const auto overJump = (over >= 0) && jumpRect(itemRect(over), _items[over].audio).contains(pos);
	if (_over != over || _overJump != overJump || _overCalendarBtn != overCalBtn || _overStickyDate != overSticky) {
		_over = over;
		_overJump = overJump;
		_overCalendarBtn = overCalBtn;
		_overStickyDate = overSticky;
		setCursor((over >= 0 || overCalBtn || overSticky) ? style::cur_pointer : style::cur_default);
		if (overJump) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Show in chat"_q, this);
		} else if (overCalBtn || overSticky) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Jump to date"_q, this);
		} else if (over >= 0 && grid() && _goneDownloads.contains(_items[over].id)) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Your phone no longer has this file. Click to ask again."_q, this);
		} else if (over >= 0 && grid() && _failedDownloads.contains(_items[over].id)) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Your phone didn't respond. Open WhatsApp on your phone, then click to retry."_q, this);
		} else if (over >= 0 && grid() && _items[over].date.isValid()) {
			QToolTip::showText(e->globalPosition().toPoint(), DateSectionLabel(_items[over].date), this);
		} else {
			QToolTip::hideText();
		}
		update();
	}
}

void SharedMediaBox::leaveEventHook(QEvent *e) {
	_over = -1;
	_overJump = false;
	_overCalendarBtn = false;
	_overStickyDate = false;
	_overCalNav = 0;
	_overCalDay = QDate();
	QToolTip::hideText();
	update();
}

void SharedMediaBox::showItemContextMenu(int index, QPoint globalPos) {
	if (index < 0 || index >= int(_items.size()) || _kind == SharedKind::CommonGroups) {
		return;
	}
	const auto &item = _items[index];
	const auto id = item.id;
	_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto menu = _contextMenu.get();
	if (grid()) {
		menu->addAction(u"View"_q, [=] {
			const auto rows = _core->messagesById(_chat, { id });
			if (!rows.empty() && rows.front().media && !rows.front().deleted) {
				_viewRequests.fire({ rows.front(), categoryMask() });
			}
		});
	}
	menu->addAction(u"Show in chat"_q, [=] {
		close();
		_showRequests.fire_copy(id);
	}, &st::menuIconShowInChat);
	if (_kind == SharedKind::Links && !item.subtitle.isEmpty()) {
		const auto url = item.subtitle;
		menu->addAction(u"Copy link"_q, [=] {
			QGuiApplication::clipboard()->setText(url);
			ShowFeedbackToast(parentWidget(), u"Link copied."_q, FeedbackCategory::Clipboard);
		}, &st::menuIconCopy);
	}
	const auto selected = _selectedIds.contains(id);
	menu->addAction(selected ? u"Deselect"_q : u"Select"_q, [=] {
		if (selected) {
			_selectedIds.erase(id);
		} else {
			_selectedIds.insert(id);
		}
		update();
	});
	if (!_selectedIds.empty()) {
		const auto count = int(_selectedIds.size());
		menu->addAction(u"Delete selected (%1)"_q.arg(count), [=] {
			const auto ids = std::vector<QString>(_selectedIds.begin(), _selectedIds.end());
			_selectedIds.clear();
			for (const auto &delId : ids) {
				_core->deleteForMe(_chat, delId);
			}
			ShowFeedbackToast(parentWidget(), u"Deleted %1 items."_q.arg(count));
		}, &st::menuIconDelete);
		menu->addAction(u"Clear selection"_q, [=] {
			_selectedIds.clear();
			update();
		});
	} else {
		menu->addAction(u"Delete"_q, [=] {
			_core->deleteForMe(_chat, id);
			ShowFeedbackToast(parentWidget(), u"Message deleted."_q);
		}, &st::menuIconDelete);
	}
	menu->popup(globalPos);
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
	if (calendarButtonRect(panel).contains(pos)) {
		toggleCalendar();
		return;
	}
	if (_calendarOpen) {
		const auto area = QRect(panel.x(), _listTop, panel.width(), viewportHeight());
		if (calendarPrevRect(area).contains(pos)) {
			stepCalendarMonth(-1);
			return;
		} else if (calendarNextRect(area).contains(pos)) {
			stepCalendarMonth(1);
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
	if (hasDates() && pos.y() >= _listTop && pos.y() < _listTop + viewportHeight()) {
		for (const auto &sec : _sections) {
			const auto hy = _listTop + sec.top - _scroll;
			if (pos.x() >= panel.x() && pos.x() <= panel.right() && pos.y() >= hy && pos.y() < hy + kDateHeaderHeight) {
				toggleCalendar();
				return;
			}
		}
	}
	const auto index = itemAt(pos);
	if (index < 0) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	const auto &item = _items[index];
	if ((e->modifiers() & Qt::ControlModifier) || (!_selectedIds.empty() && _kind != SharedKind::CommonGroups)) {
		if (!_selectedIds.insert(item.id).second) {
			_selectedIds.erase(item.id);
		}
		update();
		return;
	}
	if (_kind == SharedKind::CommonGroups) {
		const auto id = item.id;
		close();
		_openChatRequests.fire_copy(id);
	} else if (grid() && item.message && item.message->media) {
		if (!item.message->media->cached
			&& (_failedDownloads.contains(item.id) || _goneDownloads.contains(item.id))) {
			_failedDownloads.erase(item.id);
			_goneDownloads.erase(item.id);
			_requestedDownloads.insert(item.id);
			_core->downloadMedia(_chat, item.id);
			update();
			return;
		}
		const auto rows = _core->messagesById(_chat, { item.id });
		if (!rows.empty() && rows.front().media && !rows.front().deleted) {
			_viewRequests.fire({ rows.front(), categoryMask() });
		}
	} else if (item.audio && !jumpRect(itemRect(index), true).contains(pos)) {
		_playAudioRequests.fire_copy(item.id);
	} else {
		const auto id = item.id;
		close();
		_showRequests.fire_copy(id);
	}
}

void SharedMediaBox::scrollBy(int delta) {
	if (_calendarOpen) {
		return;
	}
	if (delta < 0 && _scroll <= rowHeight() * 2 && _newerCursor) {
		loadMore(true);
	}
	const auto max = std::max(contentHeight() - viewportHeight(), 0);
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		_scrollSettle.start();
		scheduleVisiblePreviews();
		update();
	}
	if (delta > 0 && _scroll >= max - rowHeight() * 2 && !_exhausted) {
		loadMore();
		relayout();
	}
}

void SharedMediaBox::wheelEvent(QWheelEvent *e) {
	if ((e->modifiers() & Qt::ControlModifier) && grid() && !_calendarOpen) {
		const auto d = e->angleDelta().y();
		if (d != 0) {
			setGridColumns(_gridColumns + (d > 0 ? -1 : 1));
		}
		return;
	}
	if (_calendarOpen) {
		const auto d = e->angleDelta().y();
		if (d != 0) {
			stepCalendarMonth(d > 0 ? 1 : -1);
		}
		return;
	}
	scrollBy(e->pixelDelta().isNull() ? -e->angleDelta().y() / 2 : -e->pixelDelta().y());
}

void SharedMediaBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape && !_selectedIds.empty()) {
		_selectedIds.clear();
		update();
		return;
	}
	if (e->key() == Qt::Key_Escape && _calendarOpen) {
		toggleCalendar();
		return;
	}
	if ((e->key() == Qt::Key_Plus || e->key() == Qt::Key_Equal) && grid() && !_calendarOpen) {
		setGridColumns(_gridColumns - 1);
		return;
	}
	if (e->key() == Qt::Key_Minus && grid() && !_calendarOpen) {
		setGridColumns(_gridColumns + 1);
		return;
	}
	LayerPanel::keyPressEvent(e);
}

} // namespace Window
