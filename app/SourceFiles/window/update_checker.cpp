// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/update_checker.h"

#include "settings/settings_preferences.h"
#include "ui/helpers.h"
#include "ui/qt_object_factory.h"
#include "ui/ui_utility.h"
#include "window/confirm_box.h"
#include "window/feedback.h"
#include "window/update_progress.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtCore/QStandardPaths>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QWidget>

namespace Window {
namespace {

constexpr auto kStartupCheckDelayMs = 8 * 1000;
constexpr auto kPeriodicCheckIntervalMs = 12 * 60 * 60 * 1000;
constexpr auto kApiTimeoutMs = 15 * 1000;
constexpr auto kDownloadTimeoutMs = 10 * 60 * 1000;
constexpr auto kMaxJsonBytes = 1024 * 1024;
// "Installing" stays readable this long before the window closes.
constexpr auto kInstallNoticeMs = 1200;

[[nodiscard]] QString FileSha256Hex(const QString &path) {
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return QString();
	}
	QCryptographicHash hash(QCryptographicHash::Sha256);
	if (!hash.addData(&file)) {
		return QString();
	}
	return QString::fromLatin1(hash.result().toHex()).toLower();
}

} // namespace

UpdateChecker::UpdateChecker(
	not_null<QWidget*> host,
	rpl::producer<int> bottomInset,
	Fn<void(QString installer)> install)
: QObject(host.get())
, _host(host)
, _bottomInset(std::move(bottomInset))
, _install(std::move(install))
, _network(new QNetworkAccessManager(this)) {
	_startupTimer.setSingleShot(true);
	connect(&_startupTimer, &QTimer::timeout, this, [=] {
		if (AutoCheckUpdates()) {
			check(false, _host);
		}
	});
	_periodicTimer.setInterval(kPeriodicCheckIntervalMs);
	connect(&_periodicTimer, &QTimer::timeout, this, [=] {
		if (AutoCheckUpdates()) {
			check(false, _host);
		}
	});
}

UpdateChecker::~UpdateChecker() = default;

void UpdateChecker::startAutoCheck() {
	if (!AutoCheckUpdates()) {
		return;
	}
	_startupTimer.start(kStartupCheckDelayMs);
	_periodicTimer.start();
}

void UpdateChecker::setAutoCheckEnabled(bool enabled) {
	if (enabled) {
		if (!_periodicTimer.isActive()) {
			_periodicTimer.start();
		}
	} else {
		_startupTimer.stop();
		_periodicTimer.stop();
	}
}

void UpdateChecker::checkNow(QWidget *toastHost) {
	if (_downloading) {
		ShowFeedbackToast(
			toastHost ? toastHost : _host.get(),
			u"An update is already downloading…"_q,
			FeedbackCategory::Update,
			FeedbackSeverity::RoutineInfo);
		return;
	}
	if (_checking) {
		return;
	}
	ShowFeedbackToast(
		toastHost ? toastHost : _host.get(),
		u"Checking for updates…"_q,
		FeedbackCategory::Update,
		FeedbackSeverity::RoutineInfo);
	check(true, toastHost);
}

void UpdateChecker::check(bool manual, QWidget *toastHost) {
	if (_checking || _downloading) {
		return;
	}
	_checking = true;
	const QPointer<QWidget> targetHost = toastHost ? toastHost : _host.get();

	auto request = QNetworkRequest(QUrl(u"https://api.github.com/repos/lucasvhol/whatagram/releases/latest"_q));
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setRawHeader("User-Agent", "Whatagram");
	request.setTransferTimeout(kApiTimeoutMs);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);

	const auto reply = _network->get(request);
	reply->setReadBufferSize(kMaxJsonBytes + 1);
	connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (reply->bytesAvailable() > kMaxJsonBytes) {
			reply->abort();
		}
	});
	connect(reply, &QNetworkReply::finished, this, [=] {
		_checking = false;
		reply->deleteLater();
		const auto info = (reply->error() == QNetworkReply::NoError
				&& reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
			? Bridge::ParseReleaseUpdate(QCoreApplication::applicationVersion(), reply->readAll())
			: std::nullopt;
		if (!info) {
			if (manual && targetHost) {
				ShowFeedbackToast(
					targetHost,
					u"Could not check for updates. Try again later."_q,
					FeedbackCategory::Update,
					FeedbackSeverity::Warning);
			}
			return;
		}
		if (info->tag.isEmpty()) {
			if (manual && targetHost) {
				ShowFeedbackToast(
					targetHost,
					u"Whatagram is up to date."_q,
					FeedbackCategory::Update,
					FeedbackSeverity::RoutineInfo);
			}
			return;
		}
		if (!manual && _promptedTag == info->tag) {
			return;
		}
		_promptedTag = info->tag;
		const auto parent = _host->window();
		if (!info->setupUrl.isEmpty() && !info->checksumsUrl.isEmpty()) {
			Ui::CreateChild<ConfirmBox>(
				parent,
				u"Update available"_q,
				u"Whatagram %1 is available (you have %2).\n\nDownload and install now?"_q.arg(
					info->tag,
					QCoreApplication::applicationVersion()),
				u"Update now"_q,
				[this, update = *info, targetHost] {
					downloadAndInstall(update, targetHost ? targetHost.data() : _host.get());
				},
				false);
		} else {
			Ui::CreateChild<ConfirmBox>(
				parent,
				u"Update available"_q,
				u"Whatagram %1 is available."_q.arg(info->tag),
				u"Open release page"_q,
				[tag = info->tag] {
					QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram/releases/tag/"_q + tag));
				},
				false);
		}
	});
}

void UpdateChecker::downloadAndInstall(const Bridge::ReleaseUpdate &info, QWidget *toastHost) {
	if (_downloading) {
		return;
	}
	_downloading = true;
	const QPointer<QWidget> targetHost = toastHost ? toastHost : _host.get();
	auto version = info.tag;
	if (version.startsWith(u'v')) {
		version.remove(0, 1);
	}
	_progress = Ui::CreateChild<UpdateProgress>(_host.get(), version, _bottomInset.value());

	auto request = QNetworkRequest(QUrl(info.checksumsUrl));
	request.setRawHeader("User-Agent", "Whatagram");
	request.setTransferTimeout(kApiTimeoutMs);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

	const auto reply = _network->get(request);
	reply->setReadBufferSize(kMaxJsonBytes + 1);
	connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (reply->bytesAvailable() > kMaxJsonBytes) {
			reply->abort();
		}
	});
	connect(reply, &QNetworkReply::finished, this, [=] {
		reply->deleteLater();
		const auto ok = (reply->error() == QNetworkReply::NoError
			&& reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200);
		const auto expected = ok
			? Bridge::ExpectedAssetSha256(reply->readAll(), info.setupName)
			: std::nullopt;
		if (!expected) {
			downloadFailed(targetHost, u"Could not verify update checksums. Try again later."_q);
			return;
		}
		downloadInstaller(info, *expected, targetHost ? targetHost.data() : _host.get());
	});
}

void UpdateChecker::downloadInstaller(
		const Bridge::ReleaseUpdate &info,
		const QString &expectedSha256,
		QWidget *toastHost) {
	const QPointer<QWidget> targetHost = toastHost ? toastHost : _host.get();
	const auto tempDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
	const auto installerPath = QDir(tempDir).filePath(info.setupName);
	auto file = std::make_shared<QFile>(installerPath);
	if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		downloadFailed(targetHost, u"Could not write update installer to temp folder."_q);
		return;
	}

	auto request = QNetworkRequest(QUrl(info.setupUrl));
	request.setRawHeader("User-Agent", "Whatagram");
	request.setTransferTimeout(kDownloadTimeoutMs);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

	const auto reply = _network->get(request);

	connect(reply, &QNetworkReply::readyRead, reply, [reply, file] {
		if (file->isOpen()) {
			file->write(reply->readAll());
		}
	});
	connect(reply, &QNetworkReply::downloadProgress, this, [=](qint64 received, qint64 total) {
		if (_progress) {
			_progress->setProgress(received, total);
		}
	});
	connect(reply, &QNetworkReply::finished, this, [this, reply, file, installerPath, expectedSha256, targetHost] {
		reply->deleteLater();
		if (file->isOpen()) {
			file->write(reply->readAll());
			file->flush();
			file->close();
		}
		const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
		if (reply->error() != QNetworkReply::NoError || status != 200) {
			QFile::remove(installerPath);
			downloadFailed(targetHost, u"Could not download update. Try again later."_q);
			return;
		}
		if (FileSha256Hex(installerPath) != expectedSha256) {
			QFile::remove(installerPath);
			downloadFailed(targetHost, u"Update checksum verification failed."_q);
			return;
		}
		// `_downloading` stays set: the app is about to quit.
		if (_progress) {
			_progress->setInstalling();
		}
		QTimer::singleShot(kInstallNoticeMs, this, [=] { _install(installerPath); });
	});
}

void UpdateChecker::downloadFailed(QWidget *toastHost, const QString &text) {
	_downloading = false;
	delete _progress.data();
	if (toastHost) {
		ShowFeedbackToast(
			toastHost,
			text,
			FeedbackCategory::Update,
			FeedbackSeverity::Warning);
	}
}

} // namespace Window
