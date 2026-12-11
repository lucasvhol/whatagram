// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>

#include <functional>
#include <map>
#include <optional>
#include <vector>

// ZF11: what the Communities UI shows, as plain data. Free of the core and
// of lib_ui so QtTests can check it. Behaviour follows ZapFast v0.22.0
// src/ui/communities.rs (MIT); no code copied.
namespace Window::Communities {

// One row as Bridge::Core::communityGroups() gives it.
struct Row {
	QString community;
	QString communityName;
	QString group; // empty: a community with no visible group
	QString subject;
	bool announcements = false;
	int64_t members = -1;
	bool joined = false;
	bool subgroupsKnown = true;
	QString description;
	int64_t communityMembers = -1;
};

struct Group {
	QString id;
	QString title;
	bool announcements = false;
	bool joined = false;
	int64_t members = -1;
};

struct Community {
	QString id;
	QString name;
	QString description;
	int64_t members = -1;
	bool subgroupsKnown = true;
	// The groups the core lists: hidden ones only when we are in them.
	std::vector<Group> groups;
};

[[nodiscard]] std::vector<Community> Build(const std::vector<Row> &rows);
[[nodiscard]] const Community *Find(const std::vector<Community> &list, const QString &id);
[[nodiscard]] const Community *FindByGroup(const std::vector<Community> &list, const QString &group);

[[nodiscard]] QString CommunityTitle(const QString &name);
// "Community · 3 groups · 120 members" (parts left out when unknown).
[[nodiscard]] QString CommunityMeta(int groups, int64_t members);
[[nodiscard]] QString GroupsCount(int groups);
[[nodiscard]] QString MembersCount(int64_t members);

// A subgroup's chat-row badge: its community's name, or "Announcements".
[[nodiscard]] QString BadgeText(const QString &communityName, bool announcements);

struct BadgeLayout {
	QString text;  // elided to fit
	int width = 0; // the whole pill; 0 when there is no room
};
// Fits `text` into a pill at most `maxWidth` wide (padding on both sides).
// Hidden when fewer than `minText` pixels are left for the text.
[[nodiscard]] BadgeLayout LayoutBadge(
	const QString &text,
	int maxWidth,
	int padding,
	int minText,
	const std::function<int(const QString&)> &measure,
	const std::function<QString(const QString&, int)> &elide);

// The overview's sections: Announcements first, then the groups we are
// in, then those we can join.
struct Split {
	std::optional<Group> announcements;
	std::vector<Group> joined;
	std::vector<Group> joinable;
};
[[nodiscard]] Split SplitGroups(const Community &community);

// The header switcher: Announcements, then joined groups, each with its
// unread count. `visible` holds the chats the list shows (so locked and
// left groups stay out) with their unread counts.
struct SwitcherEntry {
	QString id;
	QString title;
	int unread = 0;
	bool announcements = false;
};
[[nodiscard]] std::vector<SwitcherEntry> SwitcherEntries(
	const Community &community,
	const std::map<QString, int> &visible);

// Inline Join results on the overview's rows.
enum class JoinState {
	None,
	Joining,
	Requested, // waiting for an admin's approval
	Joined,
	Failed,
};

class JoinTracker final {
public:
	void start(const QString &group);
	// `state` is the core's word after the tab: "requested" or a reason.
	void finish(const QString &group, bool ok, const QString &state);
	// A Joining group that now shows as joined becomes Joined. True if
	// anything changed.
	bool update(const std::vector<Community> &communities);
	[[nodiscard]] JoinState state(const QString &group) const;
	[[nodiscard]] QString text(const QString &group) const;

private:
	std::map<QString, std::pair<JoinState, QString>> _states;
};

} // namespace Window::Communities
