// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/composer_preview.h"
#include "window/link_preview.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtNetwork/QTcpServer>
#include <QtNetwork/QTcpSocket>
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

namespace {

class FixtureServer final : public QObject {
public:
	struct Response {
		int status = 200;
		QByteArray statusText = "OK";
		QByteArray contentType = "text/html; charset=utf-8";
		QList<QPair<QByteArray, QByteArray>> extraHeaders;
		QByteArray body;
	};

	using Handler = std::function<Response(const QByteArray &request)>;

	FixtureServer() {
		QObject::connect(&_server, &QTcpServer::newConnection, this, [this] {
			while (auto *sock = _server.nextPendingConnection()) {
				QObject::connect(sock, &QTcpSocket::readyRead, sock, [this, sock] {
					auto buf = sock->property("reqBuf").toByteArray();
					buf.append(sock->readAll());
					sock->setProperty("reqBuf", buf);
					if (!buf.contains("\r\n\r\n")) {
						return;
					}
					++requestCount;
					const auto res = handler ? handler(buf) : Response{};
					QByteArray wire;
					wire.append("HTTP/1.1 ");
					wire.append(QByteArray::number(res.status));
					wire.append(' ');
					wire.append(res.statusText);
					wire.append("\r\n");
					if (!res.contentType.isEmpty()) {
						wire.append("Content-Type: ");
						wire.append(res.contentType);
						wire.append("\r\n");
					}
					for (const auto &[k, v] : res.extraHeaders) {
						wire.append(k);
						wire.append(": ");
						wire.append(v);
						wire.append("\r\n");
					}
					wire.append("Content-Length: ");
					wire.append(QByteArray::number(res.body.size()));
					wire.append("\r\nConnection: close\r\n\r\n");
					wire.append(res.body);
					sock->write(wire);
					sock->disconnectFromHost();
				});
				QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
			}
		});
	}

	bool start() {
		return _server.listen(QHostAddress::LocalHost, 0);
	}

	QUrl url(const QString &path = u"/"_q) const {
		return QUrl(u"http://127.0.0.1:%1%2"_q.arg(_server.serverPort()).arg(path));
	}

	Handler handler;
	int requestCount = 0;

private:
	QTcpServer _server;
};

} // namespace

class LinkPreviewTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void initTestCase() {
		_tempDir = std::make_unique<QTemporaryDir>();
		QVERIFY(_tempDir->isValid());
		qputenv("WHATAGRAM_DATA_DIR", _tempDir->path().toUtf8());
		Window::SetLinkPreviewsEnabled(true);
	}

	void init() {
		Window::ClearLinkPreviewCacheForTesting();
		Window::SetLinkPreviewsEnabled(true);
	}

	void firstLinkEarliestAndBoundaries() {
		QCOMPARE(Window::FirstLink(u"see example.com and https://other.com/a"_q), u"example.com"_q);
		QCOMPARE(Window::FirstLink(u"https://first.org/x and example.com"_q), u"https://first.org/x"_q);
		QCOMPARE(Window::FirstLink(u"not a link foo.comrade here"_q), QString());
		QCOMPARE(Window::FirstLink(u"check https://bbc.co.uk/news?a=1."_q), u"https://bbc.co.uk/news?a=1"_q);
		QCOMPARE(Window::FirstLink(u"(*https://example.com/a*)!"_q), u"https://example.com/a"_q);
	}

	void ssrfBlocksPrivateLocalAndObfuscatedHosts() {
		QVERIFY(!Window::AllowedHost(QUrl(u"http://localhost/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"https://127.0.0.1/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://10.0.0.1/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://172.16.5.4/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://192.168.1.1/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://169.254.169.254/latest/meta-data"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://100.64.0.1/cgnat"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://[::1]/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://[::ffff:127.0.0.1]/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://[fc00::1]/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://[fe80::1]/foo"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://0177.0.0.1/"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://2130706433/"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"http://router.local/"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"file:///C:/Windows/win.ini"_q)));
		QVERIFY(!Window::AllowedHost(QUrl(u"https://user:pass@example.com/"_q)));
		QVERIFY(Window::AllowedHost(QUrl(u"https://93.184.216.34/article"_q)));
		QVERIFY(Window::AllowedHost(QUrl(u"https://resetera.com/threads/123/"_q)));
	}

	void parseAndChallengeDetection() {
		const QByteArray normalHtml = R"(
			<html><head>
			<script>var x = "</head>";</script>
			<meta property="og:title" content="Real Article Title" />
			<meta property="og:description" content="Real summary text" />
			<meta property="og:image" content="/thumb.jpg" />
			</head><body>ok</body></html>
		)";
		QUrl img;
		const auto parsed = Window::ParsePreview(normalHtml, QUrl(u"https://example.com/post"_q), &img, "text/html; charset=utf-8");
		QCOMPARE(parsed.title, u"Real Article Title"_q);
		QCOMPARE(parsed.description, u"Real summary text"_q);
		QCOMPARE(img, QUrl(u"https://example.com/thumb.jpg"_q));
		QVERIFY(!Window::IsChallengeOrErrorResponse(200, "text/html", {}, normalHtml, parsed));

		const QByteArray cfChallengeHtml = R"(
			<html><head><title>Just a moment...</title></head>
			<body><script src="/cdn-cgi/challenge-platform/h/b/orchestrate/chl_page/v1"></script></body></html>
		)";
		const auto cfParsed = Window::ParsePreview(cfChallengeHtml, QUrl(u"https://resetera.com/"_q), nullptr, "text/html");
		QVERIFY(Window::IsChallengeOrErrorResponse(403, "text/html", "challenge", cfChallengeHtml, cfParsed));
		// Even if a proxy returns 200 for the challenge shell, challenge title/markers must reject it.
		QVERIFY(Window::IsChallengeOrErrorResponse(200, "text/html", {}, cfChallengeHtml, cfParsed));
		// Non-HTML rejected.
		QVERIFY(Window::IsChallengeOrErrorResponse(200, "application/json", {}, R"({"title":"hi"})", parsed));
	}

	void redditCheckPageIsNotAPreview() {
		// The shape of what www.reddit.com sends a browser User-Agent:
		// a bare "Reddit" title, no OpenGraph, and a js_challenge form.
		const QByteArray redditCheck = R"(
			<!DOCTYPE html><html lang="en"><head><meta charset="UTF-8" />
			<title>Reddit</title><style>main{display:flex}</style></head>
			<body><main><form method="post" action="/r/rust/comments/abc/">
			<input type="hidden" name="solution" />
			<input type="hidden" name="js_challenge" value="1"/>
			<input type="hidden" name="jsc_token" value="x"/></form></main></body></html>
		)";
		const auto url = QUrl(u"https://www.reddit.com/r/rust/comments/abc/"_q);
		const auto parsed = Window::ParsePreview(redditCheck, url, nullptr, "text/html");
		QCOMPARE(parsed.title, u"Reddit"_q);
		QVERIFY(Window::IsChallengeOrErrorResponse(200, "text/html", {}, redditCheck, parsed));
		QVERIFY(Window::IsBareBrandShell(parsed, url));

		// A real post title on the same site is a preview.
		auto post = parsed;
		post.title = u"Rolling Stones tour plane"_q;
		QVERIFY(!Window::IsBareBrandShell(post, url));
		// A bare name with a description is kept.
		auto described = parsed;
		described.description = u"Dive into anything"_q;
		QVERIFY(!Window::IsBareBrandShell(described, url));
		auto x = Window::LinkPreviewData();
		x.title = u"X"_q;
		QVERIFY(Window::IsBareBrandShell(x, QUrl(u"https://x.com/someone/status/1"_q)));

		QVERIFY(Window::PrefersPreviewBot(QUrl(u"https://www.reddit.com/r/rust/"_q)));
		QVERIFY(Window::PrefersPreviewBot(QUrl(u"https://old.reddit.com/r/rust/"_q)));
		QVERIFY(Window::PrefersPreviewBot(QUrl(u"https://redd.it/abc"_q)));
		QVERIFY(!Window::PrefersPreviewBot(QUrl(u"https://notreddit.com/"_q)));
		QVERIFY(!Window::PrefersPreviewBot(QUrl(u"https://example.com/reddit.com"_q)));
	}

	void fetcherRejectsChallengeAndCachesLegitimateDeduplicated() {
		FixtureServer server;
		QVERIFY(server.start());
		server.handler = [&](const QByteArray &req) {
			if (req.startsWith("GET /challenge")) {
				return FixtureServer::Response{
					.status = 403,
					.statusText = "Forbidden",
					.extraHeaders = { { "cf-mitigated", "challenge" } },
					.body = "<html><head><title>Just a moment...</title></head><body>cf</body></html>",
				};
			}
			if (req.startsWith("GET /article")) {
				return FixtureServer::Response{
					.status = 200,
					.body = R"(<html><head><meta property="og:title" content="Fixture Title"/><meta property="og:description" content="Fixture Desc"/></head><body>hi</body></html>)",
				};
			}
			return FixtureServer::Response{ .status = 404, .statusText = "Not Found", .body = "nope" };
		};

		// 1) Challenge page -> returns std::nullopt, never positively cached.
		Window::LinkPreviewFetcher f1;
		f1.setAllowPrivateNetworkForTesting(true);
		const auto challengeUrl = server.url(u"/challenge"_q).toString();
		std::optional<Window::LinkPreviewData> got1 = Window::LinkPreviewData{};
		QEventLoop loop1;
		f1.fetch(challengeUrl, [&](std::optional<Window::LinkPreviewData> res) {
			got1 = std::move(res);
			loop1.quit();
		});
		QTimer::singleShot(3000, &loop1, &QEventLoop::quit);
		loop1.exec();
		QVERIFY(!got1.has_value());
		QVERIFY(!Window::CachedLinkPreview(challengeUrl).has_value());
		QVERIFY(Window::FailedLinkPreviewRecently(challengeUrl));

		// 2) Concurrent deduplicated fetches for legitimate article hit server only once.
		server.requestCount = 0;
		const auto articleUrl = server.url(u"/article"_q).toString();
		Window::LinkPreviewFetcher fa;
		Window::LinkPreviewFetcher fb;
		fa.setAllowPrivateNetworkForTesting(true);
		fb.setAllowPrivateNetworkForTesting(true);
		std::optional<Window::LinkPreviewData> resA;
		std::optional<Window::LinkPreviewData> resB;
		QEventLoop loop2;
		int finished = 0;
		fa.fetch(articleUrl, [&](std::optional<Window::LinkPreviewData> r) {
			resA = std::move(r);
			if (++finished == 2) loop2.quit();
		});
		fb.fetch(articleUrl, [&](std::optional<Window::LinkPreviewData> r) {
			resB = std::move(r);
			if (++finished == 2) loop2.quit();
		});
		QTimer::singleShot(3000, &loop2, &QEventLoop::quit);
		loop2.exec();
		QCOMPARE(server.requestCount, 1);
		QVERIFY(resA.has_value() && resA->title == u"Fixture Title"_q);
		QVERIFY(resB.has_value() && resB->title == u"Fixture Title"_q);
		QVERIFY(Window::CachedLinkPreview(articleUrl).has_value());
	}

	void fetcherCancelPreventsLateDeliveryAndAllowsOtherSubscriber() {
		FixtureServer server;
		QVERIFY(server.start());
		server.handler = [&](const QByteArray &) {
			return FixtureServer::Response{
				.status = 200,
				.body = R"(<html><head><title>Delayed Page</title></head><body>ok</body></html>)",
			};
		};
		const auto url = server.url(u"/slow"_q).toString();
		Window::LinkPreviewFetcher cancelled;
		Window::LinkPreviewFetcher active;
		cancelled.setAllowPrivateNetworkForTesting(true);
		active.setAllowPrivateNetworkForTesting(true);
		bool cancelledCalled = false;
		std::optional<Window::LinkPreviewData> activeResult;
		QEventLoop loop;
		cancelled.fetch(url, [&](std::optional<Window::LinkPreviewData>) {
			cancelledCalled = true;
		});
		active.fetch(url, [&](std::optional<Window::LinkPreviewData> r) {
			activeResult = std::move(r);
			loop.quit();
		});
		cancelled.cancel();
		QTimer::singleShot(3000, &loop, &QEventLoop::quit);
		loop.exec();
		QVERIFY(!cancelledCalled);
		QVERIFY(activeResult.has_value());
		QCOMPARE(activeResult->title, u"Delayed Page"_q);
	}

	void composerLifecycleDismissPendingReadyFailedAndChats() {
		History::ComposerPreviewController ctl;
		ctl.setActiveChat(u"chatA@s.whatsapp.net"_q);

		// Pending -> Dismiss -> late result ignored
		QCOMPARE(ctl.evaluateText(u"look https://example.com/a"_q, false, true),
			History::ComposerPreviewController::UpdateAction::StartFetch);
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Pending);
		QVERIFY(ctl.barVisible());
		QVERIFY(ctl.cancelVisible());
		ctl.dismiss();
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Suppressed);
		QVERIFY(!ctl.barVisible());
		QVERIFY(!ctl.onFetchResult(u"chatA@s.whatsapp.net"_q, u"https://example.com/a"_q,
			Window::LinkPreviewData{ .url = u"https://example.com/a"_q, .title = u"Late"_q }));
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Suppressed);

		// Editing non-URL text keeps suppression
		QCOMPARE(ctl.evaluateText(u"look closely https://example.com/a please"_q, false, true),
			History::ComposerPreviewController::UpdateAction::None);
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Suppressed);

		// Removing URL clears suppression; re-typing fetches again
		QCOMPARE(ctl.evaluateText(u"look closely"_q, false, true),
			History::ComposerPreviewController::UpdateAction::None);
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Idle);
		QCOMPARE(ctl.evaluateText(u"again https://example.com/a"_q, false, true),
			History::ComposerPreviewController::UpdateAction::StartFetch);

		// Failed state allows dismissal
		QVERIFY(ctl.onFetchResult(u"chatA@s.whatsapp.net"_q, u"https://example.com/a"_q, std::nullopt));
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Failed);
		QVERIFY(ctl.barVisible());
		QVERIFY(ctl.cancelVisible());
		ctl.dismiss();
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Suppressed);
		QVERIFY(!ctl.barVisible());

		// Switching to Chat B is independent; Chat B gets Ready preview
		ctl.setActiveChat(u"chatB@s.whatsapp.net"_q);
		QCOMPARE(ctl.evaluateText(u"hi https://example.com/b"_q, false, true),
			History::ComposerPreviewController::UpdateAction::StartFetch);
		QVERIFY(ctl.onFetchResult(u"chatB@s.whatsapp.net"_q, u"https://example.com/b"_q,
			Window::LinkPreviewData{ .url = u"https://example.com/b"_q, .title = u"Page B"_q }));
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Ready);

		// Send on Chat B returns payload & closes bar; suppressed Chat A omits payload
		const auto payloadB = ctl.takePayloadForSend(u"hi https://example.com/b"_q);
		QVERIFY(payloadB.has_value());
		QCOMPARE(payloadB->title, u"Page B"_q);
		QVERIFY(!ctl.barVisible());
		QCOMPARE(ctl.state(), History::ComposerPreviewController::State::Idle);

		ctl.setActiveChat(u"chatA@s.whatsapp.net"_q);
		const auto payloadA = ctl.takePayloadForSend(u"again https://example.com/a"_q);
		QVERIFY(!payloadA.has_value());
		QVERIFY(!ctl.barVisible());
		// After send, re-typing same URL in Chat A is allowed to preview again
		QCOMPARE(ctl.evaluateText(u"fresh https://example.com/a"_q, false, true),
			History::ComposerPreviewController::UpdateAction::StartFetch);
	}

private:
	std::unique_ptr<QTemporaryDir> _tempDir;
};

QTEST_MAIN(LinkPreviewTests)
#include "link_preview_tests.moc"
