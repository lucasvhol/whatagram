// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/community_joins.h"

namespace Window {

CommunityJoins::CommunityJoins(not_null<Bridge::Core*> core)
: _core(core) {
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"community_join"_q) {
			const auto parts = status.text.split(QChar('\t'));
			_tracker.finish(parts.value(0), status.ok, parts.value(1));
			_changes.fire({});
		} else if (status.kind == u"community_preview"_q && status.ok) {
			// "group\tmembers\tapproval\tdescription": remember the
			// approval rule so the row's button can say "Request".
			const auto group = status.text.section(QChar('\t'), 0, 0);
			const auto approval = (status.text.section(QChar('\t'), 2, 2) == u"1"_q);
			if (!group.isEmpty() && _approval[group] != approval) {
				_approval[group] = approval;
				_changes.fire({});
			}
		}
	}, _lifetime);
}

void CommunityJoins::join(const QString &community, const QString &group) {
	using Communities::JoinState;
	const auto state = _tracker.state(group);
	if (state == JoinState::None || state == JoinState::Failed) {
		_tracker.start(group);
		_core->joinCommunityGroup(community, group);
		_changes.fire({});
	}
}

void CommunityJoins::update(const std::vector<Communities::Community> &communities) {
	if (_tracker.update(communities)) {
		_changes.fire({});
	}
}

Communities::JoinState CommunityJoins::state(const QString &group) const {
	return _tracker.state(group);
}

QString CommunityJoins::text(const QString &group) const {
	return _tracker.text(group);
}

bool CommunityJoins::approval(const QString &group) const {
	const auto i = _approval.find(group);
	return (i != _approval.end()) && i->second;
}

rpl::producer<> CommunityJoins::changes() const {
	return _changes.events();
}

} // namespace Window
