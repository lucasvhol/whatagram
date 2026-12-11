// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_data.h"

namespace Window::Communities {

std::vector<Community> Load(not_null<Bridge::Core*> core) {
	auto rows = std::vector<Row>();
	for (const auto &g : core->communityGroups()) {
		rows.push_back({
			.community = g.community,
			.communityName = g.communityName,
			.group = g.group,
			.subject = g.subject,
			.announcements = g.announcements,
			.members = g.members,
			.joined = g.joined,
			.subgroupsKnown = g.subgroupsKnown,
			.description = g.communityDescription,
			.communityMembers = g.communityMembers,
		});
	}
	return Build(rows);
}

std::map<QString, int> VisibleUnread(not_null<Bridge::Core*> core) {
	auto result = std::map<QString, int>();
	for (const auto &chat : core->chats(false, 0, 5000)) {
		result.emplace(chat.id, int(chat.unread));
	}
	for (const auto &chat : core->chats(true, 0, 5000)) {
		result.emplace(chat.id, int(chat.unread));
	}
	return result;
}

} // namespace Window::Communities
