// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>

namespace Ui::Whatagram {

// What the Communities list shows (SY S7).
enum class CommunitiesState {
	Loading, // never listed yet, or a retry is running
	Cached,  // rows to show (refreshed in the background)
	Empty,   // the server confirmed we are in none
	Failed,  // the last list failed and nothing is cached: Retry
};

// `status` is Bridge::Core::communitiesStatus(): 0 never listed, 1 listed,
// 2 the last list failed.
[[nodiscard]] CommunitiesState CommunitiesViewState(int status, bool hasRows, bool retrying);

// The text shown in place of an empty list; empty for Cached.
[[nodiscard]] QString CommunitiesEmptyText(CommunitiesState state);

// A community header's line when it has no visible group.
[[nodiscard]] QString CommunityNoGroupsText(bool subgroupsKnown);

} // namespace Ui::Whatagram
