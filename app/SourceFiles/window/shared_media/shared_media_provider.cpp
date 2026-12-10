// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/shared_media/shared_media_provider.h"

#include <QtCore/QDateTime>

namespace Window::SharedMedia {
namespace {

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
	case SharedKind::Media: return C::PhotoVideo;
	case SharedKind::CommonGroups: break;
	}
	Unexpected("Shared media category");
}

} // namespace

Provider::Provider(not_null<Bridge::Core*> core, const QString &chat)
: _core(core)
, _chat(chat) {
}

void Provider::read(std::function<void(const Provider &)> work) const {
	_core->runSharedMediaRead([provider = *this, work = std::move(work)] {
		work(provider);
	});
}

uint32_t Provider::ViewerMask(SharedKind kind) {
	using C = Bridge::SharedCategory;
	return (kind == SharedKind::Media)
		? ((1u << int(C::Photos)) | (1u << int(C::Videos)))
		: (kind == SharedKind::CommonGroups)
		? 0
		: (1u << int(Category(kind)));
}

std::array<int, 8> Provider::categoryCounts() const {
	return _core->sharedCategoryCounts(_chat);
}

Bridge::SharedPage Provider::page(
		SharedKind kind,
		std::optional<Bridge::Anchor> cursor,
		int limit,
		bool newestFirst,
		const QString &query) const {
	return _core->sharedMediaPage(_chat, Category(kind), cursor, limit, newestFirst, query);
}

std::vector<Bridge::SharedItem> Provider::items(
		SharedKind kind,
		const QStringList &ids) const {
	return _core->sharedMediaItems(_chat, Category(kind), ids);
}

std::vector<std::pair<QString, QString>> Provider::commonGroups() const {
	const auto ids = _core->commonGroups(_chat);
	auto groups = std::vector<std::pair<QString, QString>>();
	groups.reserve(ids.size());
	for (const auto &id : ids) {
		groups.emplace_back(id, _core->chatTitle(id));
	}
	return groups;
}

std::set<QDate> Provider::indexedDays(SharedKind kind, QDate month) const {
	auto result = std::set<QDate>();
	if (!month.isValid()) {
		return result;
	}
	month = QDate(month.year(), month.month(), 1);
	const auto monthStart = month.startOfDay();
	const auto monthEnd = month.addMonths(1).startOfDay();
	if (!monthStart.isValid() || !monthEnd.isValid()) {
		return result;
	}
	const auto startSec = monthStart.toSecsSinceEpoch();
	auto cursor = std::make_optional(Bridge::Anchor{ monthEnd.toSecsSinceEpoch(), 0 });
	for (auto guard = 0; guard < 16; ++guard) {
		const auto page = this->page(kind, cursor, 128);
		if (page.ids.isEmpty()) {
			break;
		}
		for (const auto &row : items(kind, page.ids)) {
			if (row.anchor.ts >= startSec) {
				result.insert(QDateTime::fromSecsSinceEpoch(row.anchor.ts).toLocalTime().date());
			}
		}
		if (!page.hasMore || page.nextCursor.ts < startSec) {
			break;
		}
		cursor = page.nextCursor;
	}
	return result;
}

Bridge::RemoteHistoryState Provider::historyState() const {
	return _core->chatHistoryState(_chat);
}

} // namespace Window::SharedMedia
