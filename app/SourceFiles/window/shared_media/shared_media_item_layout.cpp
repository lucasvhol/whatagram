// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/shared_media/shared_media_item_layout.h"

#include "ui/helpers.h"

#include <QtCore/QDateTime>
#include <QtCore/QUrl>

namespace Window::SharedMedia {
namespace {

QString DateText(int64_t ts) {
	return Ui::Whatagram::DayTitle(ts);
}

QString SizeText(int64_t bytes) {
	if (bytes >= 1024 * 1024) {
		return QString::number(bytes / (1024. * 1024.), 'f', 1) + u" MB"_q;
	} else if (bytes >= 1024) {
		return QString::number(bytes / 1024) + u" KB"_q;
	}
	return QString::number(bytes) + u" B"_q;
}

} // namespace

Item MakeItem(SharedKind kind, Bridge::SharedItem message) {
	const auto ts = message.anchor.ts;
	auto item = Item{
		.id = message.id,
		.anchor = message.anchor,
		.date = QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date(),
	};
	switch (kind) {
	case SharedKind::Photos:
	case SharedKind::Videos:
	case SharedKind::Gifs:
	case SharedKind::Media:
		item.video = (message.kind == Bridge::Kind::Video);
		item.gif = (message.media && message.media->gif);
		break;
	case SharedKind::Files:
	case SharedKind::Audio:
		item.audio = (kind == SharedKind::Audio)
			|| (message.media && Ui::Whatagram::IsAudioMedia(*message.media));
		item.title = (message.media && !message.media->fileName.isEmpty())
			? message.media->fileName
			: item.audio ? u"Audio"_q : u"File"_q;
		item.subtitle = (message.media ? SizeText(message.media->size) + u" · "_q : QString())
			+ DateText(ts);
		break;
	case SharedKind::Links:
		item.title = message.linkTitle.isEmpty()
			? message.text.simplified()
			: message.linkTitle;
		item.subtitle = QUrl::fromUserInput(message.linkUrl).host();
		if (item.subtitle.isEmpty()) {
			item.subtitle = message.linkUrl;
		}
		item.description = message.linkDescription.simplified();
		break;
	case SharedKind::Voice: {
		item.audio = true;
		item.title = message.fromMe ? u"You"_q
			: message.senderName.isEmpty()
			? Ui::Whatagram::FallbackTitle(message.sender)
			: message.senderName;
		const auto secs = message.media ? message.media->duration : 0;
		item.subtitle = ((secs > 0)
			? u"%1:%2 · "_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'))
			: QString()) + DateText(ts);
	} break;
	case SharedKind::Polls:
		item.title = message.text.simplified();
		if (item.title.isEmpty()) {
			item.title = u"Poll"_q;
		}
		item.subtitle = (message.fromMe ? u"You"_q
			: message.senderName.isEmpty()
			? Ui::Whatagram::FallbackTitle(message.sender)
			: message.senderName) + u" · "_q + DateText(ts);
		break;
	case SharedKind::CommonGroups:
		break;
	}
	item.message = std::move(message);
	return item;
}

QImage DecodeThumbnail(const QByteArray &bytes) {
	auto image = QImage::fromData(bytes);
	if (image.width() > 160 || image.height() > 160) {
		image = image.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	}
	return image;
}

} // namespace Window::SharedMedia
