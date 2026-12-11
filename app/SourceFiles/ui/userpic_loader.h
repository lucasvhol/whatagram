// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF7: avatars load off the UI thread. A paint that finds no cached circle
// draws the initials and asks for one; two long-lived pool threads read the
// picture (SQLite + decrypt in the core) and decode it at the drawn size,
// then the circle joins a byte-budgeted cache and the windows repaint.
// (The approach of ZapFast v0.22.0 da29afc/8ab5143; no code copied.)
#pragma once

#include "ui/image_cache.h"

#include <QtCore/QByteArray>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QThreadPool>
#include <QtGui/QImage>
#include <QtGui/QPixmap>

#include <functional>
#include <map>
#include <set>

namespace Ui::Whatagram {

// The picture in `bytes`, decoded near `pixels` (rounded up to 64) and
// circle-cropped to exactly `pixels`. Null when it does not decode.
[[nodiscard]] QImage DecodeCircleUserpic(const QByteArray &bytes, int pixels);

class UserpicLoader final {
public:
	// Called on a pool thread: must be safe there (the core's reader is).
	using Bytes = std::function<QByteArray(const QString &id)>;

	UserpicLoader(
		Bytes bytes,
		std::function<void(const QString &id)> loaded,
		qint64 budget = kAvatarCacheBytes,
		int threads = 2);
	~UserpicLoader();

	[[nodiscard]] const QPixmap *find(const QString &id, int pixels);
	// Schedules one load per (id, pixels) unless it is pending or the id is
	// known to have no picture. `memory`: bytes already at hand (decoded on
	// the pool all the same).
	void request(const QString &id, int pixels, qreal ratio, QByteArray memory = {});
	[[nodiscard]] bool missing(const QString &id) const;
	// The picture changed: every size goes, pending loads are ignored.
	void forget(const QString &id);

	// Tests and shutdown.
	void waitForIdle();
	[[nodiscard]] qint64 bytes() const;
	[[nodiscard]] int pending() const;
	[[nodiscard]] int loadsStarted() const;

private:
	using Key = std::pair<QString, int>;

	void finished(const QString &id, int pixels, qreal ratio, quint64 generation, QImage image);

	Bytes _bytes;
	std::function<void(const QString &id)> _loaded;
	ByteLru<Key, QPixmap> _cache;
	std::map<Key, quint64> _pending; // → generation it was asked under
	std::set<QString> _missing;
	std::map<QString, quint64> _generation;
	QThreadPool _pool;
	QObject _context;
	int _loadsStarted = 0;
};

} // namespace Ui::Whatagram
