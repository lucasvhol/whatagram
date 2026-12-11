// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/receipt_menu_state.h"

#include "ui/helpers.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>

#include <algorithm>

namespace History {

QString FormatReceiptTime(int64_t ts) {
	if (ts <= 0) {
		return {};
	}
	const auto date = QDateTime::fromSecsSinceEpoch(ts);
	const auto today = QDate::currentDate();
	const auto time = Ui::Whatagram::MessageTime(ts);
	if (date.date() == today) {
		return time;
	} else if (date.date() == today.addDays(-1)) {
		return u"Yesterday, "_q + time;
	}
	return QLocale().toString(date.date(), QLocale::ShortFormat) + u", "_q + time;
}

ReceiptMenuState BuildReceiptMenuState(
		const std::vector<Bridge::Core::Receipt> &receipts,
		const Bridge::Core::ReceiptSummary &summary,
		int64_t status,
		int64_t ts,
		bool isGroup,
		bool isSelfChat) {
	auto state = ReceiptMenuState();
	state.summary = summary;

	const auto effectiveStatus = (summary.aggregateStatus != Bridge::Status::None)
		? summary.aggregateStatus
		: status;

	if (effectiveStatus == Bridge::Status::Failed) {
		state.title = u"Failed to send"_q;
		state.subtitle = (ts > 0) ? FormatReceiptTime(ts) : QString();
		state.iconKind = ReceiptStatusIcon::Failed;
		return state;
	}
	if (effectiveStatus == Bridge::Status::Pending) {
		state.title = u"Sending…"_q;
		state.iconKind = ReceiptStatusIcon::Sending;
		return state;
	}
	if (isSelfChat) {
		state.title = u"Sent"_q;
		state.subtitle = (ts > 0) ? FormatReceiptTime(ts) : QString();
		state.iconKind = ReceiptStatusIcon::Sent;
		return state;
	}

	auto latestDelivered = int64_t(0);
	for (const auto &r : receipts) {
		if (r.read > 0 || r.played > 0) {
			state.readers.push_back({ r.participant, QString(), r.read, r.played, r.delivered });
		} else if (r.delivered > 0) {
			state.delivered.push_back({ r.participant, QString(), 0, 0, r.delivered });
			latestDelivered = std::max(latestDelivered, r.delivered);
		}
	}
	std::sort(state.readers.begin(), state.readers.end(), [](const ReceiptViewerRow &a, const ReceiptViewerRow &b) {
		return std::max(a.playedTs, a.readTs) > std::max(b.playedTs, b.readTs);
	});
	std::sort(state.delivered.begin(), state.delivered.end(), [](const ReceiptViewerRow &a, const ReceiptViewerRow &b) {
		return a.deliveredTs > b.deliveredTs;
	});

	state.iconKind = (effectiveStatus == Bridge::Status::Read)
		? ReceiptStatusIcon::Read
		: (effectiveStatus >= Bridge::Status::Delivered)
		? ReceiptStatusIcon::Delivered
		: ReceiptStatusIcon::Sent;

	if (!isGroup) {
		if (!state.readers.empty()) {
			const auto &v = state.readers.front();
			state.title = (v.playedTs > 0) ? u"Played"_q : u"Read"_q;
			const auto readOrPlayedTs = (v.playedTs > 0) ? v.playedTs : v.readTs;
			state.subtitle = (readOrPlayedTs > 0) ? FormatReceiptTime(readOrPlayedTs) : QString();
			state.iconKind = ReceiptStatusIcon::Read;
		} else if (latestDelivered > 0) {
			state.title = u"Delivered"_q;
			state.subtitle = FormatReceiptTime(latestDelivered);
			state.iconKind = ReceiptStatusIcon::Delivered;
		} else if (effectiveStatus == Bridge::Status::Read) {
			state.title = u"Read"_q;
		} else if (effectiveStatus >= Bridge::Status::Delivered) {
			state.title = u"Delivered"_q;
		} else {
			state.title = u"Sent"_q;
			if (ts > 0) {
				state.subtitle = FormatReceiptTime(ts);
			}
		}
		state.hasSubmenu = false;
		return state;
	}

	const auto total = summary.applicableRecipients;
	const auto known = summary.membershipKnown && total > 0;
	const auto readCount = std::max(summary.readCount, int(state.readers.size()));
	const auto delivCount = std::max({
		summary.deliveredCount,
		readCount,
		int(state.readers.size() + state.delivered.size()),
	});
	state.awaitingCount = known ? std::max(total - delivCount, 0) : 0;

	if (known && (effectiveStatus == Bridge::Status::Read || readCount >= total)) {
		state.title = u"Read by everyone"_q;
		state.subtitle = (total == 1)
			? u"1 of 1 participant"_q
			: u"%1 of %2 participants"_q.arg(readCount).arg(total);
		state.iconKind = ReceiptStatusIcon::Read;
	} else if (readCount > 0) {
		if (known) {
			state.title = u"Read by %1 of %2"_q.arg(readCount).arg(total);
			state.subtitle = (state.awaitingCount == 0)
				? u"Delivered to everyone"_q
				: u"Awaiting delivery to %1"_q.arg(state.awaitingCount);
		} else {
			state.title = u"Read by %1"_q.arg(readCount);
			if (delivCount > readCount) {
				state.subtitle = u"Delivered to %1"_q.arg(delivCount);
			}
		}
	} else if (delivCount > 0) {
		if (known) {
			if (state.awaitingCount == 0) {
				state.title = u"Delivered to everyone"_q;
				state.subtitle = (total == 1)
					? u"1 of 1 participant"_q
					: u"%1 of %2 participants"_q.arg(delivCount).arg(total);
			} else {
				state.title = u"Delivered to %1 of %2"_q.arg(delivCount).arg(total);
				state.subtitle = u"Awaiting delivery to %1"_q.arg(state.awaitingCount);
			}
		} else {
			state.title = u"Delivered to %1"_q.arg(delivCount);
		}
	} else if (effectiveStatus == Bridge::Status::Read) {
		state.title = u"Read"_q;
	} else if (effectiveStatus >= Bridge::Status::Delivered) {
		state.title = u"Delivered"_q;
	} else {
		state.title = u"Sent"_q;
		if (ts > 0) {
			state.subtitle = FormatReceiptTime(ts);
		}
	}

	state.hasSubmenu = !state.readers.empty()
		|| !state.delivered.empty()
		|| state.awaitingCount > 0;
	return state;
}

} // namespace History
