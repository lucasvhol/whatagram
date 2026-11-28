// SPDX-License-Identifier: GPL-3.0-or-later
//
// Link previews for messages being typed (tdesktop's web page preview
// above the field). The page is fetched from this computer: only its head
// (at most 512 KB, 5 s, 5 redirects), never local or private-network
// addresses; og: / twitter: tags or <title>, and the image shrunk to a
// small JPEG that is sent inline with the text, as WhatsApp does.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QUrl>

#include <functional>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

namespace Window {

struct LinkPreviewData {
	QString url; // as typed in the message
	QString title;
	QString description;
	QString site;
	QByteArray thumbnail; // JPEG, may be empty
};

// The first link in `text`, if any.
[[nodiscard]] QString FirstLink(const QString &text);

// Whether previews are made at all (Settings > Privacy; default on).
[[nodiscard]] bool LinkPreviewsEnabled();
void SetLinkPreviewsEnabled(bool enabled);

// Pure parsing of a page's head (exposed for testing).
[[nodiscard]] LinkPreviewData ParsePreview(const QByteArray &html, const QUrl &url);

class LinkPreviewFetcher final : public QObject {
public:
	LinkPreviewFetcher();
	~LinkPreviewFetcher();

	// Fetches `url` (cancelling the previous request); `done` gets the
	// result, or nothing when the page has no title or can't be read.
	void fetch(const QString &url, std::function<void(std::optional<LinkPreviewData>)> done);
	void cancel();

private:
	void fetchImage(LinkPreviewData data, const QUrl &image);
	void finish(std::optional<LinkPreviewData> result);

	QNetworkAccessManager *_network = nullptr;
	QNetworkReply *_reply = nullptr;
	std::function<void(std::optional<LinkPreviewData>)> _done;
	int _generation = 0;
};

} // namespace Window
