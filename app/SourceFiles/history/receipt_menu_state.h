// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"

#include <QtCore/QString>

#include <cstdint>
#include <vector>

namespace History {

[[nodiscard]] QString FormatReceiptTime(int64_t ts);

enum class ReceiptStatusIcon {
	None,
	Sending,
	Sent,
	Delivered,
	Read,
	Failed,
};

struct ReceiptViewerRow {
	QString jid;
	QString name;
	int64_t readTs = 0;
	int64_t playedTs = 0;
	int64_t deliveredTs = 0;
};

struct ReceiptMenuState {
	QString title;
	QString subtitle;
	ReceiptStatusIcon iconKind = ReceiptStatusIcon::None;
	std::vector<ReceiptViewerRow> readers;
	std::vector<ReceiptViewerRow> delivered;
	Bridge::Core::ReceiptSummary summary;
	int awaitingCount = 0;
	bool hasSubmenu = false;
};

// Pure receipt state computation for the message context menu.
// Viewer names are left empty here and resolved by the caller.
[[nodiscard]] ReceiptMenuState BuildReceiptMenuState(
	const std::vector<Bridge::Core::Receipt> &receipts,
	const Bridge::Core::ReceiptSummary &summary,
	int64_t status,
	int64_t ts,
	bool isGroup,
	bool isSelfChat);

} // namespace History
