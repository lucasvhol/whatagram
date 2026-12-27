// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_layout.h"

#include <QtCore/QCoreApplication>

#include <algorithm>

namespace Window::Communities {
namespace {

QString Tr(const char *text) {
	return QCoreApplication::translate("Whatagram", text);
}

[[nodiscard]] QString Ellipsis() {
	return QString(QChar(0x2026));
}

// An elision that never comes back empty: at least "…".
[[nodiscard]] QString ElideSome(const ElideFn &elide, const QString &text, int width) {
	const auto result = elide(text, std::max(width, 0));
	return result.isEmpty() ? Ellipsis() : result;
}

} // namespace

std::vector<Topic> Topics(
		const Community &community,
		const std::map<QString, int> &visible) {
	auto result = std::vector<Topic>();
	for (const auto &entry : SwitcherEntries(community, visible)) {
		result.push_back({ entry.title, entry.unread > 0 });
	}
	return result;
}

std::vector<TopicsPart> TopicsLine(
		const std::vector<Topic> &topics,
		int width,
		const MeasureFn &measure,
		const MeasureFn &measureBold,
		const ElideFn &elide,
		const ElideFn &elideBold) {
	auto result = std::vector<TopicsPart>();
	auto x = 0;
	const auto comma = QStringLiteral(", ");
	for (auto i = 0; i != int(topics.size()); ++i) {
		const auto &topic = topics[i];
		const auto last = (i + 1 == int(topics.size()));
		const auto text = last ? topic.title : (topic.title + comma);
		const auto &m = topic.unread ? measureBold : measure;
		const auto w = m(text);
		if (x + w <= width) {
			result.push_back({ text, topic.unread });
			x += w;
			continue;
		}
		// The first that doesn't fit is cut; the rest are dropped.
		const auto room = width - x;
		if (room >= m(Ellipsis())) {
			const auto &e = topic.unread ? elideBold : elide;
			result.push_back({ ElideSome(e, topic.title, room), topic.unread });
		} else if (!result.empty()) {
			auto &previous = result.back();
			if (previous.text.endsWith(comma)) {
				previous.text.chop(comma.size());
			}
			previous.text += Ellipsis();
		}
		break;
	}
	return result;
}

std::vector<DrillRow> DrillRows(
		const Community &community,
		const std::map<QString, int> &visible) {
	auto result = std::vector<DrillRow>();
	for (const auto &entry : SwitcherEntries(community, visible)) {
		result.push_back({
			.kind = entry.announcements ? RowKind::Announcements : RowKind::Group,
			.id = entry.id,
			.title = entry.title,
		});
	}
	const auto split = SplitGroups(community);
	auto joinable = split.joinable;
	if (split.announcements && !split.announcements->joined) {
		joinable.insert(joinable.begin(), *split.announcements);
	}
	if (!joinable.empty()) {
		result.push_back({ .kind = RowKind::Section, .title = Tr("Groups you can join") });
		for (const auto &group : joinable) {
			result.push_back({
				.kind = RowKind::Joinable,
				.id = group.id,
				.title = group.title,
				.members = group.members,
			});
		}
	}
	return result;
}

Action ActionFor(RowKind kind, Part part, bool joined) {
	switch (kind) {
	case RowKind::Community:
		return Action::Overview;
	case RowKind::Announcements:
	case RowKind::Group:
	case RowKind::Joinable:
		if (joined) {
			return Action::Open;
		}
		// Only the button joins: the row shows the group first.
		return (part == Part::JoinButton) ? Action::Join : Action::Preview;
	case RowKind::Create:
		return Action::Create;
	case RowKind::Section:
		break;
	}
	return Action::None;
}

TagPlacement PlaceTag(
		const QString &text,
		int textLeft,
		int badgesLeft,
		int skip,
		int padding,
		int minText,
		const MeasureFn &measure,
		const ElideFn &elide) {
	auto result = TagPlacement{ .textRight = badgesLeft };
	const auto line = badgesLeft - textLeft;
	if (line <= 0) {
		return result;
	}
	const auto badge = LayoutBadge(text, line * 2 / 5, padding, minText, measure, elide);
	if (badge.width <= 0) {
		return result;
	}
	result.text = badge.text;
	result.width = badge.width;
	result.x = badgesLeft - badge.width;
	result.textRight = result.x - skip;
	return result;
}

HeaderStatus LayoutHeaderStatus(
		const QString &community,
		const QString &members,
		int width,
		int arrow,
		const QString &separator,
		const MeasureFn &measure,
		const ElideFn &elide) {
	auto result = HeaderStatus();
	width = std::max(width, 0);
	if (community.isEmpty()) {
		result.members = (members.isEmpty() || measure(members) <= width)
			? members
			: ElideSome(elide, members, width);
		return result;
	}
	const auto full = measure(community) + arrow;
	const auto sep = members.isEmpty() ? 0 : measure(separator);
	const auto membersFull = members.isEmpty() ? 0 : measure(members);
	// Whole up to three quarters of the line: the members are cut first.
	// Longer names get 60%, or more when the members are short.
	const auto cap = (full <= width * 3 / 4) ? full : (width * 3 / 5);
	auto communityWidth = std::min(full, std::max(cap, width - sep - membersFull));
	auto membersRoom = width - communityWidth - sep;
	const auto minMembers = members.isEmpty() ? 0 : measure(members.left(2) + Ellipsis());
	if (members.isEmpty() || membersRoom < minMembers) {
		// No room for the members: they go, the community takes the line.
		communityWidth = std::min(full, width);
		membersRoom = 0;
	}
	result.community = (communityWidth >= full)
		? community
		: ElideSome(elide, community, communityWidth - arrow);
	result.communityWidth = measure(result.community) + arrow;
	if (membersRoom > 0) {
		result.members = (membersFull <= membersRoom) ? members : ElideSome(elide, members, membersRoom);
	}
	return result;
}

StateLook StateView(Ui::Whatagram::CommunitiesState state, bool refreshing) {
	using Ui::Whatagram::CommunitiesState;
	auto result = StateLook();
	switch (state) {
	case CommunitiesState::Loading:
		result.spinner = true;
		break;
	case CommunitiesState::Empty:
		result.label = Tr("You're not in any communities yet.");
		result.link = Tr("New community");
		break;
	case CommunitiesState::Failed:
		result.label = Tr("Couldn't load communities.");
		result.link = Tr("Retry");
		break;
	case CommunitiesState::Cached:
		break;
	}
	if (refreshing && (state == CommunitiesState::Cached || state == CommunitiesState::Empty)) {
		result.headerStatus = Tr("updating…");
	}
	return result;
}

} // namespace Window::Communities
