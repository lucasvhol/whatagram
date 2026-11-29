// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/link_preview.h"

#include "core/application.h"

#include <QtCore/QBuffer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QImage>
#include <QtGui/QTextDocumentFragment>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

namespace Window {
namespace {

constexpr auto kMaxPage = 512 * 1024;
constexpr auto kMaxImage = 2 * 1024 * 1024;
constexpr auto kTimeoutMs = 5000;
constexpr auto kThumbnailSide = 300;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

// Never fetch from this machine or the local network.
bool AllowedHost(const QUrl &url) {
	if (url.scheme() != u"http"_q && url.scheme() != u"https"_q) {
		return false;
	}
	const auto host = url.host().toLower();
	if (host.isEmpty()
		|| host == u"localhost"_q
		|| host.endsWith(u".local"_q)
		|| host.endsWith(u".localhost"_q)
		|| host.endsWith(u".internal"_q)
		|| !host.contains(u'.')) {
		return false;
	}
	const auto address = QHostAddress(host);
	if (!address.isNull()) {
		return !address.isLoopback()
			&& !address.isPrivateUse()
			&& !address.isLinkLocal()
			&& !address.isSiteLocal()
			&& !address.isUniqueLocalUnicast()
			&& !address.isMulticast()
			&& !address.isNull()
			&& address != QHostAddress::AnyIPv4;
	}
	return true;
}

QString Unescape(const QString &html) {
	return QTextDocumentFragment::fromHtml(html).toPlainText().simplified();
}

// <meta property|name="key" content="value"> in either attribute order.
QString Meta(const QString &head, const QStringList &keys) {
	for (const auto &key : keys) {
		const auto escaped = QRegularExpression::escape(key);
		const auto patterns = {
			u"<meta[^>]+(?:property|name)\\s*=\\s*[\"']%1[\"'][^>]*content\\s*=\\s*[\"']([^\"']*)[\"']"_q,
			u"<meta[^>]+content\\s*=\\s*[\"']([^\"']*)[\"'][^>]*(?:property|name)\\s*=\\s*[\"']%1[\"']"_q,
		};
		for (const auto &pattern : patterns) {
			const auto re = QRegularExpression(
				pattern.arg(escaped),
				QRegularExpression::CaseInsensitiveOption);
			if (const auto match = re.match(head); match.hasMatch()) {
				const auto value = Unescape(match.captured(1));
				if (!value.isEmpty()) {
					return value;
				}
			}
		}
	}
	return QString();
}

} // namespace

QString FirstLink(const QString &text) {
	static const auto re = QRegularExpression(
		u"(?:https?://|www\\.)[^\\s<>\"']+[^\\s<>\"'.,;:!?)\\]]"_q,
		QRegularExpression::CaseInsensitiveOption);
	const auto match = re.match(text);
	return match.hasMatch() ? match.captured(0) : QString();
}

bool LinkPreviewsEnabled() {
	return Settings().value(u"privacy/link_previews"_q, true).toBool();
}

void SetLinkPreviewsEnabled(bool enabled) {
	auto settings = Settings();
	settings.setValue(u"privacy/link_previews"_q, enabled);
}

LinkPreviewData ParsePreview(const QByteArray &html, const QUrl &url) {
	const auto text = QString::fromUtf8(html);
	const auto end = text.indexOf(u"</head>"_q, 0, Qt::CaseInsensitive);
	const auto head = (end > 0) ? text.left(end) : text.left(64 * 1024);
	auto result = LinkPreviewData();
	result.title = Meta(head, { u"og:title"_q, u"twitter:title"_q });
	if (result.title.isEmpty()) {
		static const auto re = QRegularExpression(
			u"<title[^>]*>([^<]*)</title>"_q,
			QRegularExpression::CaseInsensitiveOption);
		if (const auto match = re.match(head); match.hasMatch()) {
			result.title = Unescape(match.captured(1));
		}
	}
	result.description = Meta(head, { u"og:description"_q, u"twitter:description"_q, u"description"_q });
	result.site = Meta(head, { u"og:site_name"_q });
	if (result.site.isEmpty()) {
		result.site = url.host().startsWith(u"www."_q) ? url.host().mid(4) : url.host();
	}
	result.title = result.title.left(200);
	result.description = result.description.left(400);
	return result;
}

LinkPreviewFetcher::LinkPreviewFetcher()
: _network(new QNetworkAccessManager(this)) {
	_network->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
}

LinkPreviewFetcher::~LinkPreviewFetcher() {
	cancel();
}

void LinkPreviewFetcher::cancel() {
	++_generation;
	if (_reply) {
		_reply->disconnect(this);
		_reply->abort();
		_reply->deleteLater();
		_reply = nullptr;
	}
	_done = nullptr;
}

void LinkPreviewFetcher::finish(std::optional<LinkPreviewData> result) {
	if (_reply) {
		_reply->deleteLater();
		_reply = nullptr;
	}
	if (const auto done = std::exchange(_done, nullptr)) {
		done(std::move(result));
	}
}

void LinkPreviewFetcher::fetch(
		const QString &typed,
		std::function<void(std::optional<LinkPreviewData>)> done) {
	cancel();
	_done = std::move(done);
	auto url = QUrl::fromUserInput(typed);
	if (!url.isValid() || !AllowedHost(url)) {
		finish(std::nullopt);
		return;
	}
	auto request = QNetworkRequest(url);
	request.setMaximumRedirectsAllowed(5);
	request.setTransferTimeout(kTimeoutMs);
	request.setHeader(QNetworkRequest::UserAgentHeader, u"Mozilla/5.0 (compatible; Whatagram link preview)"_q);
	request.setRawHeader("Accept", "text/html");
	_reply = _network->get(request);
	const auto generation = _generation;
	connect(_reply, &QNetworkReply::readyRead, this, [=] {
		// Only the head matters: stop once it is in (or too much came).
		if (generation == _generation && _reply && _reply->bytesAvailable() > kMaxPage) {
			_reply->abort();
		}
	});
	connect(_reply, &QNetworkReply::finished, this, [=] {
		if (generation != _generation || !_reply) {
			return;
		}
		// Every hop must stay public too.
		const auto final = _reply->url();
		const auto ok = (_reply->error() == QNetworkReply::NoError || _reply->error() == QNetworkReply::OperationCanceledError)
			&& AllowedHost(final);
		const auto body = ok ? _reply->read(kMaxPage) : QByteArray();
		if (!ok || body.isEmpty()) {
			finish(std::nullopt);
			return;
		}
		auto data = ParsePreview(body, final);
		data.url = typed;
		if (data.title.isEmpty() && data.description.isEmpty()) {
			finish(std::nullopt);
			return;
		}
		const auto image = Meta(QString::fromUtf8(body.left(kMaxPage)), { u"og:image"_q, u"og:image:url"_q, u"twitter:image"_q });
		const auto imageUrl = image.isEmpty() ? QUrl() : final.resolved(QUrl(image));
		if (imageUrl.isValid() && AllowedHost(imageUrl)) {
			fetchImage(std::move(data), imageUrl);
		} else {
			finish(std::move(data));
		}
	});
}

void LinkPreviewFetcher::fetchImage(LinkPreviewData data, const QUrl &image) {
	if (_reply) {
		_reply->deleteLater();
	}
	auto request = QNetworkRequest(image);
	request.setMaximumRedirectsAllowed(5);
	request.setTransferTimeout(kTimeoutMs);
	_reply = _network->get(request);
	const auto generation = _generation;
	connect(_reply, &QNetworkReply::downloadProgress, this, [=](qint64 received, qint64) {
		if (generation == _generation && _reply && received > kMaxImage) {
			_reply->abort();
		}
	});
	connect(_reply, &QNetworkReply::finished, this, [=, data = std::move(data)]() mutable {
		if (generation != _generation || !_reply) {
			return;
		}
		if (_reply->error() == QNetworkReply::NoError && AllowedHost(_reply->url())) {
			auto picture = QImage::fromData(_reply->readAll());
			if (!picture.isNull()) {
				if (std::max(picture.width(), picture.height()) > kThumbnailSide) {
					picture = picture.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
				}
				auto buffer = QBuffer(&data.thumbnail);
				buffer.open(QIODevice::WriteOnly);
				picture.convertToFormat(QImage::Format_RGB32).save(&buffer, "JPEG", 70);
			}
		}
		finish(std::move(data));
	});
}

} // namespace Window
