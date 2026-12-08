// SPDX-License-Identifier: GPL-3.0-or-later
//
// Turning picked, dropped or pasted files into outgoing media: photos are
// compressed like tdesktop does (JPEG, long side at most 1600 px) unless
// sent as files; everything else goes as a document.
#pragma once

#include "bridge/bridge.h"

#include <QtCore/QObject>
#include <QtGui/QImage>
#include <base/basic_types.h>

#include <vector>

class QMimeData;

namespace History {

// One thing to send: a file on disk, or an image from the clipboard.
struct PendingFile {
	QString path;
	QImage image;
	bool audioAsFile = false;
	bool hd = false; // photos: WhatsApp's HD quality (larger, sharper)

	[[nodiscard]] bool isImage() const;
	// Playable video formats (MP4, MOV, WebM, MKV, AVI).
	[[nodiscard]] bool isVideo() const;
	// Standalone audio formats (MP3, M4A, AAC, OGG, OPUS, WAV, FLAC).
	[[nodiscard]] bool isAudio() const;
	[[nodiscard]] QString displayName() const;
	[[nodiscard]] qint64 byteSize() const;
};

[[nodiscard]] std::vector<PendingFile> PendingFromPaths(const QStringList &paths);
[[nodiscard]] std::vector<PendingFile> PendingFromMime(const QMimeData *data);

// Non-blocking video/audio metadata & first-frame probe on Qt Multimedia.
void ProbeMediaAsync(
	not_null<QObject*> context,
	const QString &path,
	Fn<void(QImage frame, int durationSecs)> done);

// Reads and prepares a file synchronously (used for small tests / direct callers).
[[nodiscard]] Bridge::Core::OutgoingMedia Prepare(
	const PendingFile &file,
	bool compress,
	QString *error);

// Prepares a batch asynchronously off the UI thread (file reads, image scaling/JPEG,
// and non-blocking video/audio probes).
void PrepareBatchAsync(
	not_null<QObject*> context,
	std::vector<PendingFile> files,
	bool compress,
	Fn<void(std::vector<Bridge::Core::OutgoingMedia> items, QStringList errors)> done);

} // namespace History
