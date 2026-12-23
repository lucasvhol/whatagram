// SPDX-License-Identifier: GPL-3.0-or-later
//
// A WhatsApp GIF (a short, silent video) playing in a loop inside a chat.
#pragma once

#include "base/basic_types.h"

#include <QtCore/QIODevice>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtGui/QImage>

#include <memory>

namespace Media {

// The media player lives on a thread of its own, shared by all GIFs: it
// waits for its own threads when a file is closed, and its frames have to
// be converted. The chat scrolls on meanwhile.
class GifPlayer final : public QObject {
public:
	// `updated`: there is a new frame() to paint.
	GifPlayer(std::unique_ptr<QIODevice> stream, const QString &mime, Fn<void()> updated);
	~GifPlayer();

	void setPlaying(bool playing);
	[[nodiscard]] bool failed() const;
	// The newest frame, upright, at most `size` large; null before the first.
	[[nodiscard]] const QImage &frame(QSize size);

private:
	struct Shared;
	class Worker;

	const std::shared_ptr<Shared> _shared;
	QPointer<Worker> _worker;
	QImage _frame;
	bool _playing = true;

};

} // namespace Media
