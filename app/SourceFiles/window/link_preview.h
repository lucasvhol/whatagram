// SPDX-License-Identifier: GPL-3.0-or-later
//
// Link previews for messages being typed (tdesktop's web page preview
// above the field). The page is fetched from this computer: only its head
// (bounded size, bounded timeout, max 5 redirects), never local or
// private-network addresses (checked before request, across DNS resolution,
// and on redirects); challenge/error pages are rejected and never cached as
// valid previews; og:/twitter: tags or <title>, and the image shrunk to a
// small JPEG that is sent inline with the text, as WhatsApp does.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QObject>
#include <QtCore/QString>
#include <QtCore/QUrl>
#include <QtNetwork/QHostAddress>

#include <functional>
#include <optional>
#include <vector>

class QNetworkAccessManager;
class QNetworkReply;

namespace Window {

struct LinkPreviewData {
	QString url; // as typed in the message
	QString title;
	QString description;
	QString site;
	QByteArray thumbnail; // JPEG, may be empty
	bool pendingImage = false;
};

// The earliest link in `text`, if any.
[[nodiscard]] QString FirstLink(const QString &text);
[[nodiscard]] QString NormalizePreviewUrl(const QString &link);

// Whether previews are made at all (Settings > Privacy; default on).
[[nodiscard]] bool LinkPreviewsEnabled();
void SetLinkPreviewsEnabled(bool enabled);

// SSRF / host / address validation (exposed for testing).
[[nodiscard]] bool AllowedAddress(const QHostAddress &address);
[[nodiscard]] bool AllowedHost(const QUrl &url);

// Pure parsing of a page's head (exposed for testing).
[[nodiscard]] LinkPreviewData ParsePreview(
	const QByteArray &html,
	const QUrl &url,
	QUrl *image = nullptr,
	const QByteArray &contentType = {});

// Detects HTTP errors, non-HTML responses, and anti-bot challenge/interstitial pages.
[[nodiscard]] bool PrefersPreviewBot(const QUrl &url);
[[nodiscard]] bool IsBareBrandShell(const LinkPreviewData &parsed, const QUrl &url);
[[nodiscard]] bool IsChallengeOrErrorResponse(
	int httpStatus,
	const QByteArray &contentType,
	const QByteArray &cfMitigated,
	const QByteArray &html,
	const LinkPreviewData &parsed);

[[nodiscard]] std::optional<LinkPreviewData> CachedLinkPreview(const QString &url);
[[nodiscard]] bool FailedLinkPreviewRecently(const QString &url);
void ClearLinkPreviewCacheForTesting();

class LinkPreviewFetcher final : public QObject {
public:
	LinkPreviewFetcher();
	~LinkPreviewFetcher();

	// Fetches `url` (cancelling the previous request); `done` gets the
	// text first, followed by the result with a thumbnail when available.
	// Concurrent requests to the same normalized URL are deduplicated across
	// fetchers while preserving independent per-fetcher cancellation.
	void fetch(const QString &url, std::function<void(std::optional<LinkPreviewData>)> done);
	void cancel();

	// Unit-test hook to allow 127.0.0.1 / localhost QTcpServer HTTP fixtures.
	void setAllowPrivateNetworkForTesting(bool allow);

private:
	class Hub;
	void finish(std::optional<LinkPreviewData> result);

	int _generation = 0;
	quint64 _subscriptionId = 0;
	std::function<void(std::optional<LinkPreviewData>)> _done;
	bool _allowPrivateForTesting = false;
};

} // namespace Window
