// SPDX-License-Identifier: GPL-3.0-or-later
//
// Turning picked, dropped or pasted files into outgoing media: photos are
// compressed like tdesktop does (JPEG, long side at most 1600 px) unless
// sent as files; everything else goes as a document.
#pragma once

#include "bridge/bridge.h"

#include <QtGui/QImage>

namespace History {

// One thing to send: a file on disk, or an image from the clipboard.
struct PendingFile {
	QString path;
	QImage image;

	[[nodiscard]] bool isImage() const;
	// MP4/MOV, sent as a playable video (others go as files).
	[[nodiscard]] bool isVideo() const;
	[[nodiscard]] QString displayName() const;
};

[[nodiscard]] std::vector<PendingFile> PendingFromPaths(const QStringList &paths);

// Reads and prepares a file; empty bytes with `error` set on failure.
[[nodiscard]] Bridge::Core::OutgoingMedia Prepare(
	const PendingFile &file,
	bool compress,
	QString *error);

} // namespace History
