// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF15: how the Communities UI lays out, as plain data (Telegram Desktop's
// forum list, topic header and filter tags, reimplemented). Free of the core
// and of lib_ui so QtTests can check it; the painters only draw what these
// return.
#pragma once

#include "ui/communities_state.h"
#include "window/communities_model.h"

#include <QtCore/QString>

#include <functional>
#include <map>
#include <vector>

namespace Window::Communities {

using MeasureFn = std::function<int(const QString&)>;
using ElideFn = std::function<QString(const QString&, int)>;

// ---- the forum row's topics line ("Announcements, Ants, Bees")

struct Topic {
	QString title;
	bool unread = false;
};
// The groups a community row lists: Announcements, then the groups we are
// in, as SwitcherEntries shows them (so hidden and locked groups stay out).
[[nodiscard]] std::vector<Topic> Topics(
	const Community &community,
	const std::map<QString, int> &visible);

struct TopicsPart {
	QString text; // a name, its comma included when another follows
	bool unread = false;
};
// Lays the names out in `width`: unread ones measured with `measureBold`.
// The first that doesn't fit is cut with "…" and the rest dropped. Empty
// with no topics.
[[nodiscard]] std::vector<TopicsPart> TopicsLine(
	const std::vector<Topic> &topics,
	int width,
	const MeasureFn &measure,
	const MeasureFn &measureBold,
	const ElideFn &elide,
	const ElideFn &elideBold);

// ---- the drill-in list of one community

enum class RowKind {
	Community, // a forum row in the folder: opens the drill-in and overview
	Announcements,
	Group, // a group we are in
	Section, // "Groups you can join"
	Joinable,
	Create, // "New community"
};

struct DrillRow {
	RowKind kind = RowKind::Group;
	QString id;
	QString title;
	int64_t members = -1;
};
// Announcements first, then the groups we are in (both as SwitcherEntries
// lists them), then a section bar and the groups we can join (an
// Announcements group we are not in among them). The parent never shows.
[[nodiscard]] std::vector<DrillRow> DrillRows(
	const Community &community,
	const std::map<QString, int> &visible);

// ---- the click contract

enum class Part {
	Row,
	JoinButton,
};
enum class Action {
	None,
	Overview, // a community row
	Open, // a group we are in
	Preview, // a group we can join: shows it first, never joins
	Join, // only the Join button
	Create,
};
[[nodiscard]] Action ActionFor(RowKind kind, Part part, bool joined);

// ---- the chat list's community tag (tdesktop's chats filter tag)

struct TagPlacement {
	QString text;
	int x = 0;
	int width = 0; // 0: hidden
	int textRight = 0; // where the preview text must end
};
// Places the tag on the message line, right-aligned before `badgesLeft`
// (the unread, mute and pin badges start there; `skip` apart from them),
// never narrower than `minText` for its text and never taking more than
// 2/5 of the line from `textLeft`.
[[nodiscard]] TagPlacement PlaceTag(
	const QString &text,
	int textLeft,
	int badgesLeft,
	int skip,
	int padding,
	int minText,
	const MeasureFn &measure,
	const ElideFn &elide);

// ---- the group header's status ("Garden club › · 12 members")

struct HeaderStatus {
	QString community; // with its arrow room, see `arrow`
	QString members;
	int communityWidth = 0; // text and arrow together
};
// The community comes first and keeps priority: it gets its full width up
// to 60% of `width` (or all that is left when the members don't fit); the
// members part elides first. Never empty while `community` isn't.
[[nodiscard]] HeaderStatus LayoutHeaderStatus(
	const QString &community,
	const QString &members,
	int width,
	int arrow,
	const QString &separator,
	const MeasureFn &measure,
	const ElideFn &elide);

// ---- the four states as drawn

struct StateLook {
	bool spinner = false;
	QString label;
	QString link; // clickable: "New community" or "Retry"
	QString headerStatus; // under the folder's title: "updating…"
};
[[nodiscard]] StateLook StateView(Ui::Whatagram::CommunitiesState state, bool refreshing);

} // namespace Window::Communities
