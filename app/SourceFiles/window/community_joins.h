// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF15: the inline Join state, shared by the Communities folder's drill-in
// list and the overview so both show the same "Joining" / "Requested" /
// "Couldn't join" for a group. Joins go through the same
// Core::joinCommunityGroup as before; the results come from the same
// "community_join" sync status.
#pragma once

#include "bridge/bridge.h"
#include "window/communities_model.h"

#include <map>

namespace Window {

class CommunityJoins final {
public:
	explicit CommunityJoins(not_null<Bridge::Core*> core);

	// Joins (or asks to), unless a join is already running or done.
	void join(const QString &community, const QString &group);
	// A Joining group the list now shows as joined becomes Joined.
	void update(const std::vector<Communities::Community> &communities);

	[[nodiscard]] Communities::JoinState state(const QString &group) const;
	[[nodiscard]] QString text(const QString &group) const;
	// True once a preview said an admin approves new members ("Request").
	[[nodiscard]] bool approval(const QString &group) const;

	[[nodiscard]] rpl::producer<> changes() const;

private:
	const not_null<Bridge::Core*> _core;
	Communities::JoinTracker _tracker;
	std::map<QString, bool> _approval;
	rpl::event_stream<> _changes;
	rpl::lifetime _lifetime;
};

} // namespace Window
