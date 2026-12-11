// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/communities_state.h"

#include <QtCore/QCoreApplication>

namespace Ui::Whatagram {

CommunitiesState CommunitiesViewState(int status, bool hasRows, bool retrying) {
	if (hasRows) {
		return CommunitiesState::Cached;
	} else if (retrying || status == 0) {
		return CommunitiesState::Loading;
	}
	return (status == 2) ? CommunitiesState::Failed : CommunitiesState::Empty;
}

QString CommunitiesEmptyText(CommunitiesState state) {
	switch (state) {
	case CommunitiesState::Loading:
		return QCoreApplication::translate("Whatagram", "Loading communities…");
	case CommunitiesState::Empty:
		return QCoreApplication::translate("Whatagram", "You are not in any community yet. Communities bring related groups together.");
	case CommunitiesState::Failed:
		return QCoreApplication::translate("Whatagram", "Couldn't load your communities. Click to retry.");
	case CommunitiesState::Cached:
		break;
	}
	return QString();
}

QString CommunityNoGroupsText(bool subgroupsKnown) {
	return subgroupsKnown
		? QCoreApplication::translate("Whatagram", "No groups")
		: QCoreApplication::translate("Whatagram", "Loading…");
}

} // namespace Ui::Whatagram
