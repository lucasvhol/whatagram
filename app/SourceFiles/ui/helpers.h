// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtCore/QString>
#include <QtCore/QByteArray>
#include <QtCore/QRect>
#include <QtGui/QColor>

#include <functional>
#include <memory>

class QImage;
class QIODevice;
class QObject;
class QPainter;

namespace Ui::Telezap {

// Stable 0..7 color index for an id (like tdesktop's peer color index).
[[nodiscard]] int ColorIndex(const QString &id);
[[nodiscard]] QColor UserpicBg(int index);
[[nodiscard]] QColor NameFg(int index);

// Where userpics come from: cached picture bytes, and a way to ask for a
// picture not cached yet (the core then reports it changed).
struct UserpicSource {
	std::function<QByteArray(const QString &jid)> bytes;
	std::function<void(const QString &jid)> request;
};
void SetUserpicSource(UserpicSource source);
// The picture of `jid` changed: reload it on the next paint.
void ForgetUserpic(const QString &jid);

// The contact's or group's picture when there is one, else the initials
// circle (tdesktop draws Ui::EmptyUserpic the same way).
// Disappearing messages: "Off", "24 hours", "7 days", "90 days"...
[[nodiscard]] QString TtlText(int64_t secs);
// tdesktop's auto-delete badge on a chat photo ("24h", "7d", "90d"),
// at the photo's bottom right.
void PaintTtlBadge(QPainter &p, QRect photo, int64_t secs);

// A red circle with '!' for a message that could not be sent.
void PaintSendFailed(QPainter &p, int x, int y, int size);

[[nodiscard]] QRectF CoverSourceRect(QSize source, QSize target);
void ReadMediaPreview(
	QObject *context,
	std::unique_ptr<QIODevice> stream,
	QSize target,
	bool contain,
	std::function<void(QImage)> done);

void PaintInitialsUserpic(
	QPainter &p,
	int x,
	int y,
	int size,
	const QString &id,
	const QString &title);

// The text shown for a chat whose name is unknown: its phone number.
[[nodiscard]] QString FallbackTitle(const QString &jid);

// Chat list date: time today, weekday this week, date otherwise.
[[nodiscard]] QString DialogDate(int64_t ts);
// Message time "HH:mm".
[[nodiscard]] QString MessageTime(int64_t ts);
// Day separator text, e.g. "November 26" or "November 26, 2025".
[[nodiscard]] QString DayTitle(int64_t ts);
[[nodiscard]] int64_t DayKey(int64_t ts);

} // namespace Ui::Telezap
