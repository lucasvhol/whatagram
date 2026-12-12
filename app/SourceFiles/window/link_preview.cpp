// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/link_preview.h"

#include "core/application.h"

#include <QtCore/QBuffer>
#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtCore/QStringDecoder>
#include <QtCore/QTimer>
#include <QtCore/QUrlQuery>
#include <QtGui/QImage>
#include <QtGui/QTextDocumentFragment>
#include <QtNetwork/QHostAddress>
#include <QtNetwork/QHostInfo>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <list>
#include <memory>
#include <vector>

namespace Window {
namespace {

constexpr auto kMaxPage = 1536 * 1024;
constexpr auto kMaxImage = 3 * 1024 * 1024;
constexpr auto kTimeoutMs = 8000;
constexpr auto kDnsTimeoutMs = 3000;
constexpr auto kThumbnailSide = 300;
constexpr auto kPositiveCacheSecs = 1800; // 30 minutes
constexpr auto kNegativeCacheSecs = 120;  // 2 minutes
constexpr auto kTransientNegativeCacheSecs = 30;
constexpr auto kMaxCacheEntries = 256;
constexpr auto kBrowserUa = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36";
constexpr auto kBotFallbackUa = "WhatsApp/2.24.24.79 A";

bool IsYouTubeUrl(const QUrl &url) {
	const auto host = url.host().toLower();
	return host == u"youtube.com"_q
		|| host.endsWith(u".youtube.com"_q)
		|| host == u"youtu.be"_q;
}

struct CacheSlot {
	std::optional<LinkPreviewData> data;
	qint64 storedAt = 0;
	qint64 ttlSecs = 0;
	std::list<QString>::iterator lruIt;
};

struct CacheStore {
	QHash<QString, CacheSlot> map;
	std::list<QString> lru; // front = most recently used, back = least recently used
};

CacheStore &PreviewCache() {
	static CacheStore cache;
	return cache;
}

void TouchCacheEntry(CacheStore &cache, QHash<QString, CacheSlot>::iterator it) {
	cache.lru.splice(cache.lru.begin(), cache.lru, it->lruIt);
	it->lruIt = cache.lru.begin();
}

void StoreCache(
		const QString &key,
		std::optional<LinkPreviewData> data,
		qint64 ttlSecs = 0) {
	if (key.isEmpty()) {
		return;
	}
	auto &cache = PreviewCache();
	const auto effectiveTtl = ttlSecs > 0
		? ttlSecs
		: (data ? kPositiveCacheSecs : kNegativeCacheSecs);
	if (const auto existing = cache.map.find(key); existing != cache.map.end()) {
		existing->data = std::move(data);
		existing->storedAt = QDateTime::currentSecsSinceEpoch();
		existing->ttlSecs = effectiveTtl;
		TouchCacheEntry(cache, existing);
		return;
	}
	while (cache.map.size() >= kMaxCacheEntries && !cache.lru.empty()) {
		const auto evictKey = cache.lru.back();
		cache.lru.pop_back();
		cache.map.remove(evictKey);
	}
	cache.lru.push_front(key);
	cache.map.insert(key, {
		std::move(data),
		QDateTime::currentSecsSinceEpoch(),
		effectiveTtl,
		cache.lru.begin(),
	});
}

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

bool LooksLikeNumericOrObfuscatedIp(const QString &host) {
	const auto parts = host.split(u'.');
	if (parts.isEmpty()) {
		return false;
	}
	// If every dot-separated label is a decimal/octal/hex integer (e.g. 0177.0.0.1,
	// 0x7f.1, 2130706433) and QHostAddress could not parse it as canonical IPv4,
	// reject it rather than letting the resolver interpret octal/hex IPv4.
	for (const auto &part : parts) {
		if (part.isEmpty()) {
			return true;
		}
		auto ok = false;
		part.toULongLong(&ok, 0);
		if (!ok) {
			return false;
		}
	}
	return true;
}

bool IsHtmlContentType(const QByteArray &contentType) {
	const auto clean = contentType.split(';').first().trimmed().toLower();
	if (clean.isEmpty()) {
		return true; // validated against body below
	}
	return clean == "text/html" || clean == "application/xhtml+xml";
}

bool IsImageContentType(const QByteArray &contentType) {
	const auto clean = contentType.split(';').first().trimmed().toLower();
	return clean.isEmpty() || clean.startsWith("image/");
}

QString DecodeHtml(const QByteArray &raw, const QByteArray &contentType) {
	auto charset = QByteArray();
	static const auto headerRe = QRegularExpression(
		u"charset\\s*=\\s*\"?([A-Za-z0-9._-]+)\"?"_q,
		QRegularExpression::CaseInsensitiveOption);
	if (const auto m = headerRe.match(QString::fromLatin1(contentType)); m.hasMatch()) {
		charset = m.captured(1).toLatin1();
	}
	if (charset.isEmpty()) {
		const auto probe = QString::fromLatin1(raw.left(4096));
		static const auto metaRe = QRegularExpression(
			uR"re(<meta[^>]+charset\s*=\s*["']?\s*([A-Za-z0-9._-]+))re"_q,
			QRegularExpression::CaseInsensitiveOption);
		if (const auto m = metaRe.match(probe); m.hasMatch()) {
			charset = m.captured(1).toLatin1();
		}
	}
	if (!charset.isEmpty()) {
		auto decoder = QStringDecoder(charset.constData());
		if (decoder.isValid()) {
			return decoder.decode(raw);
		}
	}
	auto utf8 = QStringDecoder(QStringDecoder::Utf8);
	const auto text = utf8.decode(raw);
	return utf8.hasError() ? QString::fromLatin1(raw) : text;
}

QString Unescape(QString html) {
	html.replace(u"<"_q, u"&lt;"_q);
	return QTextDocumentFragment::fromHtml(html).toPlainText().simplified();
}

// Finds the real </head> closing tag while skipping comments, <script>, and
// <style> blocks so an inline string like "</head>" in a <script> does not
// truncate <meta> parsing prematurely.
qsizetype FindHeadEnd(const QString &html) {
	const auto n = html.size();
	qsizetype i = 0;
	while (i < n) {
		const auto lt = html.indexOf(u'<', i);
		if (lt < 0) {
			break;
		}
		if (html.mid(lt, 4) == u"<!--"_q) {
			const auto close = html.indexOf(u"-->"_q, lt + 4);
			if (close < 0) {
				return -1;
			}
			i = close + 3;
			continue;
		}
		if (html.mid(lt, 7).compare(u"<script"_q, Qt::CaseInsensitive) == 0
			&& (lt + 7 >= n || !html[lt + 7].isLetterOrNumber())) {
			const auto close = html.indexOf(u"</script>"_q, lt + 7, Qt::CaseInsensitive);
			if (close < 0) {
				return -1;
			}
			i = close + 9;
			continue;
		}
		if (html.mid(lt, 6).compare(u"<style"_q, Qt::CaseInsensitive) == 0
			&& (lt + 6 >= n || !html[lt + 6].isLetterOrNumber())) {
			const auto close = html.indexOf(u"</style>"_q, lt + 6, Qt::CaseInsensitive);
			if (close < 0) {
				return -1;
			}
			i = close + 8;
			continue;
		}
		if (html.mid(lt, 7).compare(u"</head>"_q, Qt::CaseInsensitive) == 0) {
			return lt;
		}
		if (html.mid(lt, 5).compare(u"<body"_q, Qt::CaseInsensitive) == 0
			&& (lt + 5 >= n || !html[lt + 5].isLetterOrNumber())) {
			return lt;
		}
		i = lt + 1;
	}
	return -1;
}

QHash<QString, QString> ReadMetadata(const QString &head) {
	static const auto attribute = QRegularExpression(
		uR"re(([^\s=/'"<>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s<>/]+(?:/+[^\s<>]*)*)))?)re"_q);
	auto metadata = QHash<QString, QString>();
	const auto n = head.size();
	qsizetype i = 0;
	while (i < n) {
		const auto lt = head.indexOf(u'<', i);
		if (lt < 0) {
			break;
		}
		if (head.mid(lt, 4) == u"<!--"_q) {
			const auto close = head.indexOf(u"-->"_q, lt + 4);
			if (close < 0) break;
			i = close + 3;
			continue;
		}
		if (head.mid(lt, 7).compare(u"<script"_q, Qt::CaseInsensitive) == 0
			&& (lt + 7 >= n || !head[lt + 7].isLetterOrNumber())) {
			const auto close = head.indexOf(u"</script>"_q, lt + 7, Qt::CaseInsensitive);
			if (close < 0) break;
			i = close + 9;
			continue;
		}
		if (head.mid(lt, 6).compare(u"<style"_q, Qt::CaseInsensitive) == 0
			&& (lt + 6 >= n || !head[lt + 6].isLetterOrNumber())) {
			const auto close = head.indexOf(u"</style>"_q, lt + 6, Qt::CaseInsensitive);
			if (close < 0) break;
			i = close + 8;
			continue;
		}
		if (head.mid(lt, 5).compare(u"<meta"_q, Qt::CaseInsensitive) == 0
			&& (lt + 5 < n && (head[lt + 5].isSpace() || head[lt + 5] == u'/'))) {
			auto pos = lt + 5;
			QChar quote;
			while (pos < n) {
				const auto ch = head[pos];
				if (!quote.isNull()) {
					if (ch == quote) {
						quote = QChar();
					}
				} else if (ch == u'"' || ch == u'\'') {
					quote = ch;
				} else if (ch == u'>') {
					break;
				}
				++pos;
			}
			if (pos >= n) {
				break;
			}
			auto inside = head.mid(lt + 5, pos - (lt + 5)).trimmed();
			if (inside.endsWith(u'/')) {
				inside.chop(1);
			}
			auto attributes = attribute.globalMatch(inside);
			auto key = QString();
			auto value = QString();
			while (attributes.hasNext()) {
				const auto attr = attributes.next();
				const auto name = attr.captured(1).toLower();
				const auto data = attr.captured(attr.lastCapturedIndex());
				if (name == u"content"_q && attr.lastCapturedIndex() > 1) {
					value = Unescape(data);
				} else if ((name == u"name"_q || name == u"property"_q) && attr.lastCapturedIndex() > 1) {
					key = data.trimmed().toLower();
				}
			}
			if (!key.isEmpty() && !value.isEmpty() && !metadata.contains(key)) {
				metadata.insert(key, value);
			}
			i = pos + 1;
			continue;
		}
		i = lt + 1;
	}
	return metadata;
}

QString Meta(const QHash<QString, QString> &metadata, const QStringList &keys) {
	for (const auto &key : keys) {
		if (const auto value = metadata.value(key); !value.isEmpty()) {
			return value;
		}
	}
	return QString();
}

bool IsChallengeTitle(const QString &title) {
	const auto lower = title.trimmed().toLower();
	if (lower.isEmpty()) {
		return false;
	}
	static const QStringList exactOrPrefix = {
		u"just a moment"_q,
		u"just a moment..."_q,
		u"just a moment…"_q,
		u"attention required!"_q,
		u"access denied"_q,
		u"verify you are human"_q,
		u"checking your browser"_q,
		u"please wait..."_q,
		u"one more step"_q,
		u"ddos-guard"_q,
		u"pardon our interruption"_q,
		u"bot verification"_q,
		u"human verification"_q,
		u"security check to proceed"_q,
	};
	for (const auto &pattern : exactOrPrefix) {
		if (lower == pattern || lower.startsWith(pattern + u" |"_q) || lower.startsWith(pattern + u" -"_q)) {
			return true;
		}
	}
	return lower.contains(u"attention required! | cloudflare"_q)
		|| lower.contains(u"checking your browser before accessing"_q)
		|| lower.contains(u"please wait... | cloudflare"_q);
}

} // namespace

bool AllowedAddress(const QHostAddress &address) {
	if (address.isNull()) {
		return false;
	}
	if (address.protocol() == QAbstractSocket::IPv6Protocol) {
		auto ok = false;
		const auto v4 = address.toIPv4Address(&ok);
		if (ok) {
			return AllowedAddress(QHostAddress(v4));
		}
		const auto bytes = address.toIPv6Address();
		// Reject unspecified ::, loopback ::1, link-local fe80::/10, ULA fc00::/7, multicast ff00::/8.
		return !address.isLoopback()
			&& !address.isLinkLocal()
			&& !address.isSiteLocal()
			&& !address.isUniqueLocalUnicast()
			&& !address.isMulticast()
			&& address != QHostAddress::AnyIPv6
			&& (bytes[0] & 0xFE) != 0xFC
			&& !(bytes[0] == 0xFE && (bytes[1] & 0xC0) == 0x80);
	}
	if (address.protocol() != QAbstractSocket::IPv4Protocol) {
		return false;
	}
	if (address.isLoopback()
		|| address.isPrivateUse()
		|| address.isLinkLocal()
		|| address.isSiteLocal()
		|| address.isMulticast()
		|| address.isBroadcast()
		|| address == QHostAddress::AnyIPv4) {
		return false;
	}
	const auto ipv4 = address.toIPv4Address();
	const auto a = (ipv4 >> 24) & 0xFFu;
	const auto b = (ipv4 >> 16) & 0xFFu;
	const auto c = (ipv4 >> 8) & 0xFFu;
	if (a == 0 || a == 10 || a == 127) {
		return false;
	}
	if (a == 100 && (b >= 64 && b <= 127)) { // 100.64.0.0/10 CGNAT
		return false;
	}
	if (a == 169 && b == 254) { // 169.254.0.0/16 link-local
		return false;
	}
	if (a == 172 && (b >= 16 && b <= 31)) { // 172.16.0.0/12
		return false;
	}
	if (a == 192 && b == 0 && (c == 0 || c == 2)) { // 192.0.0.0/24, TEST-NET-1
		return false;
	}
	if (a == 192 && b == 168) { // 192.168.0.0/16
		return false;
	}
	if (a == 198 && (b == 18 || b == 19)) { // 198.18.0.0/15 benchmarking
		return false;
	}
	if ((a == 198 && b == 51 && c == 100) || (a == 203 && b == 0 && c == 113)) { // TEST-NET-2/3
		return false;
	}
	if (a >= 224) { // multicast + reserved + broadcast
		return false;
	}
	return true;
}

bool AllowedHost(const QUrl &url) {
	if (!url.isValid()
		|| (url.scheme() != u"http"_q && url.scheme() != u"https"_q)
		|| !url.userInfo().isEmpty()) {
		return false;
	}
	if (const auto port = url.port(); port != -1 && (port <= 0 || port > 65535)) {
		return false;
	}
	auto host = url.host().toLower();
	if (host.endsWith(u'.')) {
		host.chop(1);
	}
	if (host.isEmpty()
		|| host == u"localhost"_q
		|| host.endsWith(u".local"_q)
		|| host.endsWith(u".localhost"_q)
		|| host.endsWith(u".internal"_q)
		|| host.endsWith(u".localdomain"_q)) {
		return false;
	}
	const auto address = QHostAddress(host);
	if (!address.isNull()) {
		return AllowedAddress(address);
	}
	if (!host.contains(u'.') || LooksLikeNumericOrObfuscatedIp(host)) {
		return false;
	}
	return true;
}

QString FirstLink(const QString &text) {
	// Match explicit http(s):// / www. links and scheme-less domain.tld[/path]
	// tokens, returning whichever valid link appears earliest in `text`.
	static const auto explicitRe = QRegularExpression(
		u"(?:https?://|www\\.)[^\\s<>\"']+"_q,
		QRegularExpression::CaseInsensitiveOption);
	static const auto bareRe = QRegularExpression(
		uR"re((?<![@\w/.-])(?:[a-z0-9-]+\.)+(?:com(?:\.[a-z]{2})?|org(?:\.[a-z]{2})?|net(?:\.[a-z]{2})?|co\.[a-z]{2}|edu|gov|io|co|me|tv|gg|ai|dev|app|ly|be|gl|info|biz|br|uk|de|fr|es|it|ru|jp|in|au|ca)(?=$|[:/?#\s<>"'.,;!?*_~`)\]}])(?::\d{2,5})?(?:/[^\s<>"']*)?)re"_q,
		QRegularExpression::CaseInsensitiveOption);
	const auto explicitMatch = explicitRe.match(text);
	const auto bareMatch = bareRe.match(text);
	auto match = explicitMatch;
	if (!explicitMatch.hasMatch()
		|| (bareMatch.hasMatch() && bareMatch.capturedStart() < explicitMatch.capturedStart())) {
		match = bareMatch;
	}
	if (!match.hasMatch()) {
		return QString();
	}
	auto link = match.captured(0);
	while (!link.isEmpty() && QStringView(u"*_~`").contains(link.front())) {
		link.remove(0, 1);
	}
	auto parentheses = link.count(u')') - link.count(u'(');
	auto brackets = link.count(u']') - link.count(u'[');
	auto braces = link.count(u'}') - link.count(u'{');
	while (!link.isEmpty()) {
		const auto last = link.back();
		if (QStringView(u".,;:!?*_~`").contains(last)
			|| (last == u')' && parentheses-- > 0)
			|| (last == u']' && brackets-- > 0)
			|| (last == u'}' && braces-- > 0)) {
			link.chop(1);
		} else {
			break;
		}
	}
	return link;
}

QString NormalizePreviewUrl(const QString &link) {
	const auto trimmed = link.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	const auto parsed = QUrl::fromUserInput(trimmed);
	return parsed.isValid() ? parsed.toString() : trimmed;
}

bool LinkPreviewsEnabled() {
	return Settings().value(u"privacy/link_previews"_q, true).toBool();
}

void SetLinkPreviewsEnabled(bool enabled) {
	auto settings = Settings();
	settings.setValue(u"privacy/link_previews"_q, enabled);
}

LinkPreviewData ParsePreview(
		const QByteArray &html,
		const QUrl &url,
		QUrl *image,
		const QByteArray &contentType) {
	const auto text = DecodeHtml(html, contentType);
	const auto end = FindHeadEnd(text);
	const auto head = (end >= 0) ? text.left(end) : text;
	const auto metadata = ReadMetadata(head);
	auto result = LinkPreviewData();
	result.title = Meta(metadata, { u"og:title"_q, u"twitter:title"_q, u"title"_q });
	if (result.title.isEmpty()) {
		static const auto re = QRegularExpression(
			u"<title[^>]*>([^<]*)</title>"_q,
			QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
		if (const auto match = re.match(head); match.hasMatch()) {
			result.title = Unescape(match.captured(1));
		}
	}
	result.description = Meta(metadata, { u"og:description"_q, u"twitter:description"_q, u"description"_q });
	result.site = Meta(metadata, { u"og:site_name"_q, u"twitter:site"_q });
	if (result.site.startsWith(u'@')) {
		result.site.clear();
	}
	if (result.site.isEmpty()) {
		result.site = url.host().startsWith(u"www."_q) ? url.host().mid(4) : url.host();
	}
	result.title = result.title.left(200);
	result.description = result.description.left(400);
	if (image) {
		const auto source = Meta(metadata, {
			u"og:image:secure_url"_q,
			u"og:image"_q,
			u"og:image:url"_q,
			u"twitter:image"_q,
			u"twitter:image:src"_q,
		});
		*image = source.isEmpty() ? QUrl() : url.resolved(QUrl(source));
	}
	return result;
}

bool PrefersPreviewBot(const QUrl &url) {
	// Sites that answer browsers with a script-only check page but give
	// link-preview bots the page's OpenGraph tags. Ask as a bot first.
	const auto host = url.host().toLower();
	return host == u"reddit.com"_q
		|| host.endsWith(u".reddit.com"_q)
		|| host == u"redd.it"_q;
}

bool IsBareBrandShell(const LinkPreviewData &parsed, const QUrl &url) {
	// "Reddit", "X", "Instagram": a title that is only the site's name,
	// with nothing else, is a script shell or check page, not a preview.
	if (!parsed.description.isEmpty() || parsed.title.isEmpty()) {
		return false;
	}
	auto labels = url.host().toLower().split(u'.', Qt::SkipEmptyParts);
	if (labels.size() < 2) {
		return false;
	}
	const auto name = labels.at(labels.size() - 2);
	auto title = parsed.title.trimmed().toLower();
	title.remove(u' ');
	return (title == name) || (title == name + u"."_q + labels.back());
}

bool IsChallengeOrErrorResponse(
		int httpStatus,
		const QByteArray &contentType,
		const QByteArray &cfMitigated,
		const QByteArray &html,
		const LinkPreviewData &parsed) {
	if (httpStatus > 0 && (httpStatus < 200 || httpStatus >= 400)) {
		return true;
	}
	if (!IsHtmlContentType(contentType)) {
		return true;
	}
	if (!cfMitigated.trimmed().isEmpty()
		&& cfMitigated.toLower().contains("challenge")) {
		return true;
	}
	if (IsChallengeTitle(parsed.title)) {
		return true;
	}
	const auto lower = html.left(64 * 1024).toLower();
	if (contentType.trimmed().isEmpty()) {
		const auto looksHtml = lower.contains("<html")
			|| lower.contains("<!doctype html")
			|| lower.contains("<head")
			|| lower.contains("<meta")
			|| lower.contains("<title");
		if (!looksHtml) {
			return true;
		}
	}
	if (lower.contains("/cdn-cgi/challenge-platform")
		|| lower.contains("window._cf_chl_opt")
		|| lower.contains("cf_chl_opt")
		|| lower.contains("ddos-guard")
		|| lower.contains("px-captcha")
		|| lower.contains("name=\"js_challenge\"") // Reddit
		|| lower.contains("name=\"jsc_token\"")) {
		return true;
	}
	// Captcha interstitial shells without real OpenGraph description.
	if (parsed.description.isEmpty()
		&& (lower.contains("challenges.cloudflare.com/turnstile")
			|| lower.contains("hcaptcha.com/1/api.js")
			|| lower.contains("www.google.com/recaptcha/api.js"))) {
		return true;
	}
	return false;
}

std::optional<LinkPreviewData> CachedLinkPreview(const QString &url) {
	const auto key = NormalizePreviewUrl(url);
	auto &cache = PreviewCache();
	if (const auto it = cache.map.find(key); it != cache.map.end() && it->data) {
		const auto age = QDateTime::currentSecsSinceEpoch() - it->storedAt;
		if (age < it->ttlSecs) {
			TouchCacheEntry(cache, it);
			return it->data;
		}
		cache.lru.erase(it->lruIt);
		cache.map.erase(it);
	}
	return std::nullopt;
}

bool FailedLinkPreviewRecently(const QString &url) {
	const auto key = NormalizePreviewUrl(url);
	auto &cache = PreviewCache();
	if (const auto it = cache.map.find(key); it != cache.map.end() && !it->data) {
		const auto age = QDateTime::currentSecsSinceEpoch() - it->storedAt;
		if (age < it->ttlSecs) {
			return true;
		}
		cache.lru.erase(it->lruIt);
		cache.map.erase(it);
	}
	return false;
}

void ClearLinkPreviewCacheForTesting() {
	auto &cache = PreviewCache();
	cache.map.clear();
	cache.lru.clear();
}

// Shared per-URL network hub deduplicating concurrent in-flight requests
// across composer and message hydration while honoring per-fetcher cancellation.
class LinkPreviewFetcher::Hub final : public QObject {
public:
	static Hub &Instance() {
		static Hub hub;
		return hub;
	}

	struct Subscriber {
		quint64 id = 0;
		QPointer<LinkPreviewFetcher> owner;
		std::function<void(std::optional<LinkPreviewData>, bool isFinal)> deliver;
	};

	struct InFlight {
		QString key;
		QUrl initialUrl;
		bool allowPrivateForTesting = false;
		bool cancelled = false;
		bool retriedCompat = false;
		bool botFirst = false; // PrefersPreviewBot(initialUrl)
		QNetworkReply *reply = nullptr;
		int dnsLookupId = -1;
		QTimer *dnsTimer = nullptr;
		QByteArray pageBuffer;
		bool fetchingImage = false;
		std::optional<LinkPreviewData> partialData;
		std::vector<Subscriber> subscribers;
	};

	quint64 subscribe(
			const QString &key,
			const QUrl &url,
			bool allowPrivateForTesting,
			LinkPreviewFetcher *owner,
			std::function<void(std::optional<LinkPreviewData>, bool isFinal)> deliver) {
		const auto subId = ++_nextSubId;
		if (const auto it = _active.find(key); it != _active.end()) {
			auto &job = it.value();
			job->subscribers.push_back({ subId, owner, std::move(deliver) });
			if (job->fetchingImage && job->partialData) {
				auto partial = *job->partialData;
				partial.pendingImage = true;
				const auto &last = job->subscribers.back();
				if (last.deliver) {
					last.deliver(std::move(partial), false);
				}
			}
			return subId;
		}
		auto job = std::make_shared<InFlight>();
		job->key = key;
		job->initialUrl = url;
		job->allowPrivateForTesting = allowPrivateForTesting;
		job->subscribers.push_back({ subId, owner, std::move(deliver) });
		_active.insert(key, job);
		startJob(job);
		return subId;
	}

	void unsubscribe(quint64 subId) {
		if (!subId) {
			return;
		}
		for (auto it = _active.begin(); it != _active.end(); ++it) {
			auto &subs = it.value()->subscribers;
			const auto found = std::find_if(subs.begin(), subs.end(), [&](const Subscriber &s) {
				return s.id == subId;
			});
			if (found != subs.end()) {
				subs.erase(found);
				if (subs.empty()) {
					abortJob(it.value());
					_active.erase(it);
				}
				return;
			}
		}
	}

private:
	Hub() : _network(new QNetworkAccessManager(this)) {
		_network->setRedirectPolicy(QNetworkRequest::UserVerifiedRedirectPolicy);
	}

	bool hostPermitted(const QUrl &url, bool allowPrivateForTesting) const {
		if (allowPrivateForTesting) {
			return url.isValid() && (url.scheme() == u"http"_q || url.scheme() == u"https"_q);
		}
		return AllowedHost(url);
	}

	bool addressPermitted(const QHostAddress &addr, bool allowPrivateForTesting) const {
		if (allowPrivateForTesting && addr.isLoopback()) {
			return true;
		}
		return AllowedAddress(addr);
	}

	void verifyHostAsync(
			const std::shared_ptr<InFlight> &job,
			const QUrl &url,
			std::function<void(bool ok)> onVerified) {
		if (!hostPermitted(url, job->allowPrivateForTesting)) {
			onVerified(false);
			return;
		}
		const auto host = url.host();
		const auto literal = QHostAddress(host);
		if (!literal.isNull()) {
			onVerified(addressPermitted(literal, job->allowPrivateForTesting));
			return;
		}
		if (job->allowPrivateForTesting && host.compare(u"localhost"_q, Qt::CaseInsensitive) == 0) {
			onVerified(true);
			return;
		}
		if (job->dnsTimer) {
			job->dnsTimer->stop();
			job->dnsTimer->deleteLater();
			job->dnsTimer = nullptr;
		}
		auto doneFlag = std::make_shared<bool>(false);
		auto timer = new QTimer(this);
		timer->setSingleShot(true);
		job->dnsTimer = timer;
		const auto allowPrivate = job->allowPrivateForTesting;
		std::weak_ptr<InFlight> weakJob = job;
		const auto lookupId = QHostInfo::lookupHost(host, this, [this, weakJob, doneFlag, timer, allowPrivate, onVerified](const QHostInfo &info) {
			if (*doneFlag) {
				return;
			}
			*doneFlag = true;
			timer->stop();
			timer->deleteLater();
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled) {
				return;
			}
			if (locked->dnsTimer == timer) {
				locked->dnsTimer = nullptr;
			}
			locked->dnsLookupId = -1;
			if (info.error() != QHostInfo::NoError || info.addresses().isEmpty()) {
				onVerified(false);
				return;
			}
			for (const auto &addr : info.addresses()) {
				if (!addressPermitted(addr, allowPrivate)) {
					onVerified(false);
					return;
				}
			}
			onVerified(true);
		});
		if (!*doneFlag) {
			job->dnsLookupId = lookupId;
			connect(timer, &QTimer::timeout, this, [weakJob, doneFlag, lookupId, timer, onVerified] {
				if (*doneFlag) {
					return;
				}
				*doneFlag = true;
				QHostInfo::abortHostLookup(lookupId);
				timer->deleteLater();
				const auto locked = weakJob.lock();
				if (!locked || locked->cancelled) {
					return;
				}
				if (locked->dnsTimer == timer) {
					locked->dnsTimer = nullptr;
				}
				locked->dnsLookupId = -1;
				onVerified(false);
			});
			timer->start(kDnsTimeoutMs);
		}
	}

	void attachRedirectGuard(const std::shared_ptr<InFlight> &job, QNetworkReply *reply) {
		QPointer<QNetworkReply> guardedReply(reply);
		std::weak_ptr<InFlight> weakJob = job;
		connect(reply, &QNetworkReply::redirected, this, [this, weakJob, guardedReply](const QUrl &target) {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled || !guardedReply || guardedReply != locked->reply) {
				return;
			}
			const auto from = guardedReply->url();
			const auto to = from.resolved(target);
			if (!hostPermitted(to, locked->allowPrivateForTesting)
				|| (from.scheme() == u"https"_q && to.scheme() != u"https"_q)) {
				guardedReply->abort();
				return;
			}
			verifyHostAsync(locked, to, [weakJob, guardedReply](bool ok) {
				const auto lockedInner = weakJob.lock();
				if (!lockedInner || lockedInner->cancelled || !guardedReply || guardedReply != lockedInner->reply) {
					return;
				}
				if (ok) {
					guardedReply->redirectAllowed();
				} else {
					guardedReply->abort();
				}
			});
		});
	}

	void startJob(const std::shared_ptr<InFlight> &job) {
		std::weak_ptr<InFlight> weakJob = job;
		verifyHostAsync(job, job->initialUrl, [this, weakJob](bool ok) {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled) {
				return;
			}
			if (!ok) {
				StoreCache(locked->key, std::nullopt, kNegativeCacheSecs);
				finishJob(locked, std::nullopt);
				return;
			}
			locked->botFirst = PrefersPreviewBot(locked->initialUrl);
			beginPageRequest(locked);
		});
	}

	// `retry` is the second try, with the other User-Agent: the bot one
	// after the browser one, or the reverse for PrefersPreviewBot sites.
	void beginPageRequest(const std::shared_ptr<InFlight> &job, bool retry = false) {
		const auto asBot = (retry != job->botFirst);
		job->pageBuffer.clear();
		auto request = QNetworkRequest(job->initialUrl);
		request.setMaximumRedirectsAllowed(5);
		request.setTransferTimeout(kTimeoutMs);
		request.setRawHeader("User-Agent", asBot ? kBotFallbackUa : kBrowserUa);
		request.setRawHeader("Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
		request.setRawHeader("Accept-Language", "en-US,en;q=0.9");
		if (asBot) {
			request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
		}
		auto *reply = _network->get(request);
		job->reply = reply;
		attachRedirectGuard(job, reply);

		std::weak_ptr<InFlight> weakJob = job;
		connect(reply, &QNetworkReply::metaDataChanged, this, [weakJob, reply] {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled || reply != locked->reply) {
				return;
			}
			const auto statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
			if (statusAttr.isValid()) {
				const auto code = statusAttr.toInt();
				if (code >= 300 && code < 400) {
					return; // redirect handled by redirected()
				}
				if (code < 200 || code >= 400) {
					reply->setProperty("previewHttpRejected", true);
					reply->abort();
					return;
				}
			}
			const auto contentType = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
			if (!IsHtmlContentType(contentType)) {
				reply->setProperty("previewHttpRejected", true);
				reply->abort();
			}
		});

		connect(reply, &QNetworkReply::readyRead, this, [weakJob, reply] {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled || reply != locked->reply) {
				return;
			}
			const auto statusAttr = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
			if (statusAttr.isValid()) {
				const auto code = statusAttr.toInt();
				if (code < 200 || code >= 400) {
					reply->setProperty("previewHttpRejected", true);
					reply->abort();
					return;
				}
			}
			const auto remaining = kMaxPage - locked->pageBuffer.size();
			if (remaining > 0) {
				locked->pageBuffer.append(reply->read(remaining));
			}
			if (locked->pageBuffer.size() >= kMaxPage) {
				reply->setProperty("previewStopped", true);
				reply->abort();
				return;
			}
			const auto lower = locked->pageBuffer.toLower();
			if (lower.contains("</head>") || lower.contains("<body")) {
				const auto probe = DecodeHtml(locked->pageBuffer, reply->header(QNetworkRequest::ContentTypeHeader).toByteArray());
				if (FindHeadEnd(probe) >= 0) {
					reply->setProperty("previewStopped", true);
					reply->abort();
				}
			}
		});

		connect(reply, &QNetworkReply::finished, this, [this, weakJob, reply, retry] {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled || reply != locked->reply) {
				reply->deleteLater();
				return;
			}
			if (reply->isOpen() && locked->pageBuffer.size() < kMaxPage) {
				locked->pageBuffer.append(reply->read(kMaxPage - locked->pageBuffer.size()));
			}
			const auto finalUrl = reply->url();
			const auto statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const auto httpRejected = reply->property("previewHttpRejected").toBool();
			const auto stopped = reply->property("previewStopped").toBool();
			const auto netError = reply->error();
			const auto contentType = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
			const auto cfMitigated = reply->rawHeader("cf-mitigated");
			const auto body = std::move(locked->pageBuffer);
			locked->reply = nullptr;
			reply->deleteLater();

			const auto statusOk = (statusCode == 0) || (statusCode >= 200 && statusCode < 300);
			const auto transferOk = !httpRejected
				&& statusOk
				&& (netError == QNetworkReply::NoError || stopped)
				&& hostPermitted(finalUrl, locked->allowPrivateForTesting);

			auto imageUrl = QUrl();
			auto data = LinkPreviewData();
			auto parsedOk = false;
			if (transferOk && !body.isEmpty()) {
				data = ParsePreview(body, finalUrl, &imageUrl, contentType);
				parsedOk = !IsChallengeOrErrorResponse(statusCode, contentType, cfMitigated, body, data)
					&& (!data.title.isEmpty() || !data.description.isEmpty())
					// A bare site name is worth the other User-Agent first.
					&& (retry || locked->allowPrivateForTesting || !IsBareBrandShell(data, finalUrl));
			}
			if (!parsedOk) {
				if (!retry && !locked->retriedCompat && !locked->allowPrivateForTesting) {
					locked->retriedCompat = true;
					beginPageRequest(locked, true);
					return;
				}
				if (!locked->allowPrivateForTesting && IsYouTubeUrl(locked->initialUrl)) {
					beginYouTubeOembed(locked);
					return;
				}
				const auto transient = (statusCode >= 500 || netError == QNetworkReply::TimeoutError || netError == QNetworkReply::OperationCanceledError);
				StoreCache(locked->key, std::nullopt, transient ? kTransientNegativeCacheSecs : kNegativeCacheSecs);
				finishJob(locked, std::nullopt);
				return;
			}
			data.url = locked->key;
			StoreCache(locked->key, data, kPositiveCacheSecs);
			if (imageUrl.isValid() && hostPermitted(imageUrl, locked->allowPrivateForTesting)) {
				locked->fetchingImage = true;
				locked->partialData = data;
				auto partial = data;
				partial.pendingImage = true;
				notifyProgress(locked, std::move(partial));
				beginImageRequest(locked, std::move(data), imageUrl);
			} else {
				finishJob(locked, std::move(data));
			}
		});
	}

	void beginYouTubeOembed(const std::shared_ptr<InFlight> &job) {
		auto endpoint = QUrl(u"https://www.youtube.com/oembed"_q);
		auto query = QUrlQuery();
		query.addQueryItem(u"url"_q, job->initialUrl.toString());
		query.addQueryItem(u"format"_q, u"json"_q);
		endpoint.setQuery(query);
		auto request = QNetworkRequest(endpoint);
		request.setTransferTimeout(kTimeoutMs);
		request.setRawHeader("User-Agent", kBotFallbackUa);
		auto *reply = _network->get(request);
		job->reply = reply;
		std::weak_ptr<InFlight> weakJob = job;
		connect(reply, &QNetworkReply::finished, this, [this, weakJob, reply] {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled || reply != locked->reply) {
				reply->deleteLater();
				return;
			}
			const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
			const auto payload = (reply->error() == QNetworkReply::NoError && status >= 200 && status < 300)
				? reply->readAll()
				: QByteArray();
			locked->reply = nullptr;
			reply->deleteLater();
			const auto doc = QJsonDocument::fromJson(payload);
			if (!doc.isObject()) {
				StoreCache(locked->key, std::nullopt, kNegativeCacheSecs);
				finishJob(locked, std::nullopt);
				return;
			}
			const auto obj = doc.object();
			auto data = LinkPreviewData();
			data.url = locked->key;
			data.site = u"YouTube"_q;
			data.title = obj.value(u"title"_q).toString().left(200);
			data.description = obj.value(u"author_name"_q).toString().left(400);
			const auto thumb = QUrl(obj.value(u"thumbnail_url"_q).toString());
			if (data.title.isEmpty()) {
				StoreCache(locked->key, std::nullopt, kNegativeCacheSecs);
				finishJob(locked, std::nullopt);
				return;
			}
			StoreCache(locked->key, data, kPositiveCacheSecs);
			if (thumb.isValid() && hostPermitted(thumb, locked->allowPrivateForTesting)) {
				locked->fetchingImage = true;
				locked->partialData = data;
				auto partial = data;
				partial.pendingImage = true;
				notifyProgress(locked, std::move(partial));
				beginImageRequest(locked, std::move(data), thumb);
			} else {
				finishJob(locked, std::move(data));
			}
		});
	}

	void beginImageRequest(const std::shared_ptr<InFlight> &job, LinkPreviewData data, const QUrl &imageUrl) {
		std::weak_ptr<InFlight> weakJob = job;
		verifyHostAsync(job, imageUrl, [this, weakJob, data = std::move(data), imageUrl](bool ok) mutable {
			const auto locked = weakJob.lock();
			if (!locked || locked->cancelled) {
				return;
			}
			if (!ok) {
				finishJob(locked, std::move(data));
				return;
			}
			auto request = QNetworkRequest(imageUrl);
			request.setMaximumRedirectsAllowed(5);
			request.setTransferTimeout(kTimeoutMs);
			request.setRawHeader("User-Agent", kBrowserUa);
			request.setRawHeader("Accept", "image/avif,image/webp,image/png,image/jpeg,*/*;q=0.8");
			auto *reply = _network->get(request);
			locked->reply = reply;
			attachRedirectGuard(locked, reply);

			connect(reply, &QNetworkReply::downloadProgress, this, [weakJob, reply](qint64 received, qint64) {
				const auto lockedInner = weakJob.lock();
				if (lockedInner && !lockedInner->cancelled && reply == lockedInner->reply && received > kMaxImage) {
					reply->abort();
				}
			});
			connect(reply, &QNetworkReply::finished, this, [this, weakJob, reply, data = std::move(data)]() mutable {
				const auto lockedInner = weakJob.lock();
				if (!lockedInner || lockedInner->cancelled || reply != lockedInner->reply) {
					reply->deleteLater();
					return;
				}
				const auto statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
				const auto statusOk = (statusCode == 0) || (statusCode >= 200 && statusCode < 300);
				const auto contentType = reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
				const auto ok = statusOk
					&& reply->error() == QNetworkReply::NoError
					&& IsImageContentType(contentType)
					&& hostPermitted(reply->url(), lockedInner->allowPrivateForTesting);
				const auto rawImage = ok ? reply->readAll() : QByteArray();
				lockedInner->reply = nullptr;
				reply->deleteLater();
				if (!rawImage.isEmpty() && rawImage.size() <= kMaxImage) {
					auto picture = QImage::fromData(rawImage);
					if (!picture.isNull()) {
						if (std::max(picture.width(), picture.height()) > kThumbnailSide) {
							picture = picture.scaled(kThumbnailSide, kThumbnailSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
						}
						auto buffer = QBuffer(&data.thumbnail);
						buffer.open(QIODevice::WriteOnly);
						picture.convertToFormat(QImage::Format_RGB32).save(&buffer, "JPEG", 75);
					}
				}
				StoreCache(lockedInner->key, data, kPositiveCacheSecs);
				finishJob(lockedInner, std::move(data));
			});
		});
	}

	void notifyProgress(const std::shared_ptr<InFlight> &job, LinkPreviewData data) {
		const auto subs = job->subscribers;
		for (const auto &sub : subs) {
			if (sub.owner && sub.deliver) {
				sub.deliver(data, false);
			}
		}
	}

	void finishJob(const std::shared_ptr<InFlight> &job, std::optional<LinkPreviewData> result) {
		_active.remove(job->key);
		const auto subs = std::move(job->subscribers);
		for (const auto &sub : subs) {
			if (sub.owner && sub.deliver) {
				sub.deliver(result, true);
			}
		}
	}

	void abortJob(const std::shared_ptr<InFlight> &job) {
		job->cancelled = true;
		if (job->dnsLookupId >= 0) {
			QHostInfo::abortHostLookup(job->dnsLookupId);
			job->dnsLookupId = -1;
		}
		if (job->dnsTimer) {
			job->dnsTimer->stop();
			job->dnsTimer->deleteLater();
			job->dnsTimer = nullptr;
		}
		if (job->reply) {
			job->reply->disconnect(this);
			job->reply->abort();
			job->reply->deleteLater();
			job->reply = nullptr;
		}
		job->pageBuffer.clear();
	}

	QNetworkAccessManager *_network = nullptr;
	QHash<QString, std::shared_ptr<InFlight>> _active;
	quint64 _nextSubId = 0;
};

LinkPreviewFetcher::LinkPreviewFetcher() = default;

LinkPreviewFetcher::~LinkPreviewFetcher() {
	cancel();
}

void LinkPreviewFetcher::setAllowPrivateNetworkForTesting(bool allow) {
	_allowPrivateForTesting = allow;
}

void LinkPreviewFetcher::cancel() {
	++_generation;
	if (_subscriptionId) {
		Hub::Instance().unsubscribe(_subscriptionId);
		_subscriptionId = 0;
	}
	_done = nullptr;
}

void LinkPreviewFetcher::finish(std::optional<LinkPreviewData> result) {
	_subscriptionId = 0;
	if (const auto done = std::exchange(_done, nullptr)) {
		done(std::move(result));
	}
}

void LinkPreviewFetcher::fetch(
		const QString &typed,
		std::function<void(std::optional<LinkPreviewData>)> done) {
	cancel();
	_done = std::move(done);
	const auto url = QUrl::fromUserInput(typed.trimmed());
	const auto allowed = _allowPrivateForTesting
		? (url.isValid() && (url.scheme() == u"http"_q || url.scheme() == u"https"_q))
		: AllowedHost(url);
	if (!allowed) {
		finish(std::nullopt);
		return;
	}
	const auto key = url.toString();
	if (const auto cached = CachedLinkPreview(key)) {
		auto copy = *cached;
		copy.url = typed;
		finish(std::move(copy));
		return;
	}
	if (FailedLinkPreviewRecently(key)) {
		finish(std::nullopt);
		return;
	}
	const auto generation = _generation;
	const auto allowPrivate = _allowPrivateForTesting;
	QPointer<LinkPreviewFetcher> self(this);
	_subscriptionId = Hub::Instance().subscribe(
		key,
		url,
		allowPrivate,
		this,
		[self, generation, typed](std::optional<LinkPreviewData> data, bool isFinal) {
			if (!self || generation != self->_generation) {
				return;
			}
			if (data) {
				data->url = typed;
			}
			if (isFinal) {
				self->finish(std::move(data));
			} else if (self->_done) {
				self->_done(std::move(data));
			}
		});
}

} // namespace Window
