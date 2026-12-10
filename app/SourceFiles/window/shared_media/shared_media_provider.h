// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "window/shared_media/shared_media_types.h"

#include <QtCore/QDate>
#include <set>

namespace Window::SharedMedia {

class Provider final {
public:
	Provider(not_null<Bridge::Core*> core, const QString &chat);

	void read(std::function<void(const Provider &)> work) const;
	[[nodiscard]] static uint32_t ViewerMask(SharedKind kind);
	[[nodiscard]] std::array<int, 8> categoryCounts() const;
	[[nodiscard]] Bridge::SharedPage page(
		SharedKind kind,
		std::optional<Bridge::Anchor> cursor,
		int limit,
		bool newestFirst = true,
		const QString &query = {}) const;
	[[nodiscard]] std::vector<Bridge::SharedItem> items(
		SharedKind kind,
		const QStringList &ids) const;
	[[nodiscard]] std::vector<std::pair<QString, QString>> commonGroups() const;
	[[nodiscard]] std::set<QDate> indexedDays(
		SharedKind kind,
		QDate month,
		const QString &query) const;
	[[nodiscard]] Bridge::RemoteHistoryState historyState() const;

private:
	const not_null<Bridge::Core*> _core;
	const QString _chat;
};

} // namespace Window::SharedMedia
