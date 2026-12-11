// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_model.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QStringList>

#include <algorithm>

namespace Window::Communities {
namespace {

QString Tr(const char *text) {
	return QCoreApplication::translate("Whatagram", text);
}

QString GroupTitle(const Row &row) {
	if (row.announcements) {
		return Tr("Announcements");
	}
	return row.subject.trimmed().isEmpty() ? Tr("Group") : row.subject;
}

} // namespace

std::vector<Community> Build(const std::vector<Row> &rows) {
	auto result = std::vector<Community>();
	for (const auto &row : rows) {
		if (result.empty() || result.back().id != row.community) {
			result.push_back({
				.id = row.community,
				.name = row.communityName,
				.description = row.description,
				.members = row.communityMembers,
				.subgroupsKnown = row.subgroupsKnown,
			});
		}
		if (!row.group.isEmpty()) {
			result.back().groups.push_back({
				.id = row.group,
				.title = GroupTitle(row),
				.announcements = row.announcements,
				.joined = row.joined,
				.members = row.members,
			});
		}
	}
	return result;
}

const Community *Find(const std::vector<Community> &list, const QString &id) {
	const auto i = std::find_if(list.begin(), list.end(), [&](const Community &c) { return c.id == id; });
	return (i != list.end()) ? &*i : nullptr;
}

const Community *FindByGroup(const std::vector<Community> &list, const QString &group) {
	for (const auto &community : list) {
		for (const auto &g : community.groups) {
			if (g.id == group) {
				return &community;
			}
		}
	}
	return nullptr;
}

QString CommunityTitle(const QString &name) {
	return name.trimmed().isEmpty() ? Tr("Community") : name;
}

QString GroupsCount(int groups) {
	return (groups == 1) ? Tr("1 group") : Tr("%1 groups").arg(groups);
}

QString MembersCount(int64_t members) {
	return (members == 1) ? Tr("1 member") : Tr("%1 members").arg(members);
}

QString CommunityMeta(int groups, int64_t members) {
	auto parts = QStringList{ Tr("Community") };
	if (groups > 0) {
		parts.push_back(GroupsCount(groups));
	}
	if (members > 0) {
		parts.push_back(MembersCount(members));
	}
	return parts.join(QStringLiteral(" · "));
}

QString BadgeText(const QString &communityName, bool announcements) {
	return announcements ? Tr("Announcements") : CommunityTitle(communityName);
}

BadgeLayout LayoutBadge(
		const QString &text,
		int maxWidth,
		int padding,
		int minText,
		const std::function<int(const QString&)> &measure,
		const std::function<QString(const QString&, int)> &elide) {
	const auto room = maxWidth - 2 * padding;
	if (text.isEmpty() || room < minText) {
		return {};
	}
	const auto full = measure(text);
	const auto shown = (full <= room) ? text : elide(text, room);
	return { .text = shown, .width = std::min(measure(shown), room) + 2 * padding };
}

Split SplitGroups(const Community &community) {
	auto result = Split();
	for (const auto &group : community.groups) {
		if (group.announcements && !result.announcements) {
			result.announcements = group;
		} else if (group.joined) {
			result.joined.push_back(group);
		} else {
			result.joinable.push_back(group);
		}
	}
	const auto byTitle = [](const Group &a, const Group &b) {
		return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
	};
	std::stable_sort(result.joined.begin(), result.joined.end(), byTitle);
	std::stable_sort(result.joinable.begin(), result.joinable.end(), byTitle);
	return result;
}

std::vector<SwitcherEntry> SwitcherEntries(
		const Community &community,
		const std::map<QString, int> &visible) {
	auto result = std::vector<SwitcherEntry>();
	const auto split = SplitGroups(community);
	const auto add = [&](const Group &group) {
		const auto i = visible.find(group.id);
		if (group.joined && i != visible.end()) {
			result.push_back({ group.id, group.title, i->second, group.announcements });
		}
	};
	if (split.announcements) {
		add(*split.announcements);
	}
	for (const auto &group : split.joined) {
		add(group);
	}
	return result;
}

void JoinTracker::start(const QString &group) {
	_states[group] = { JoinState::Joining, QString() };
}

void JoinTracker::finish(const QString &group, bool ok, const QString &state) {
	const auto i = _states.find(group);
	if (i == _states.end()) {
		return;
	}
	i->second = !ok
		? std::pair{ JoinState::Failed, state }
		: (state == QStringLiteral("requested"))
		? std::pair{ JoinState::Requested, QString() }
		: std::pair{ JoinState::Joined, QString() };
}

bool JoinTracker::update(const std::vector<Community> &communities) {
	auto changed = false;
	for (auto &[group, state] : _states) {
		if (state.first != JoinState::Joining
			&& state.first != JoinState::Requested
			&& state.first != JoinState::Joined) {
			continue;
		}
		const auto community = FindByGroup(communities, group);
		if (!community) {
			continue;
		}
		for (const auto &g : community->groups) {
			if (g.id == group && g.joined && state.first != JoinState::Joined) {
				state = { JoinState::Joined, QString() };
				changed = true;
			}
		}
	}
	return changed;
}

JoinState JoinTracker::state(const QString &group) const {
	const auto i = _states.find(group);
	return (i != _states.end()) ? i->second.first : JoinState::None;
}

QString JoinTracker::text(const QString &group) const {
	const auto i = _states.find(group);
	if (i == _states.end()) {
		return QString();
	}
	switch (i->second.first) {
	case JoinState::Joining: return Tr("Joining…");
	case JoinState::Requested: return Tr("Requested");
	case JoinState::Joined: return Tr("Joined");
	case JoinState::Failed: return i->second.second.isEmpty()
		? Tr("Couldn't join")
		: Tr("Couldn't join: %1").arg(i->second.second);
	case JoinState::None: break;
	}
	return QString();
}

} // namespace Window::Communities
