// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "window/shared_media/shared_media_types.h"

#include <QtCore/QDate>
#include <QtGui/QImage>

namespace Window::SharedMedia {

struct Item {
	QString id;
	QString title;
	QString subtitle;
	QString description;
	QImage thumb;
	QImage preview;
	int previewSize = 0;
	int decodeFailures = 0;
	bool video = false;
	bool gif = false;
	bool audio = false;
	bool audioTagsRequested = false;
	bool thumbDecoded = false;
	Bridge::Anchor anchor;
	QDate date;
	std::optional<Bridge::SharedItem> message;
};

[[nodiscard]] Item MakeItem(SharedKind kind, Bridge::SharedItem message);
[[nodiscard]] QImage DecodeThumbnail(const QByteArray &bytes);

} // namespace Window::SharedMedia
