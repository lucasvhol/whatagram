// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>

#include <cstdio>
#include <memory>
#include <QtCore/QStandardPaths>
#include <QtCore/QDebug>
#include <QtCore/QLoggingCategory>
#include <QtCore/QMutex>

#include <crl/crl_on_main.h>

namespace Core {
namespace {

Application *Instance_ = nullptr;
QtMessageHandler PreviousHandler_ = nullptr;

// Qt's own warnings (Qt Multimedia/FFmpeg errors, our qWarning calls) never
// reached app.log, which hid why voice notes failed. Forward warnings and
// worse; Qt's debug/info chatter stays out.
void QtMessageToLog(QtMsgType type, const QMessageLogContext &context, const QString &message) {
	// Windows' timer downgrade notice is harmless and frequent.
	if (type != QtDebugMsg
		&& type != QtInfoMsg
		&& !message.startsWith(u"QEventDispatcherWin32Private::registerTimer"_q)) {
		const auto category = (context.category && *context.category)
			? QString::fromLatin1(context.category)
			: u"default"_q;
		const auto level = (type == QtWarningMsg) ? u"warning"_q
			: (type == QtCriticalMsg) ? u"critical"_q
			: u"fatal"_q;
		if (base::Integration::Exists()) {
			base::Integration::Instance().logMessage(
				u"Qt %1 [%2]: %3"_q.arg(level, category, message));
		}
	}
	if (PreviousHandler_) {
		PreviousHandler_(type, context, message);
	}
}

} // namespace

Application::Application(int &argc, char **argv) : QApplication(argc, argv) {
	Instance_ = this;
	PreviousHandler_ = qInstallMessageHandler(QtMessageToLog);
	QLoggingCategory::setFilterRules(u"qt.multimedia*.warning=true"_q);
}

Application::~Application() {
	Instance_ = nullptr;
}

Application &Application::Instance() {
	return *Instance_;
}

bool Application::notify(QObject *receiver, QEvent *e) {
	// lib_ui drains crl's main queue and advances animations on paint
	// requests (tdesktop: Core::Sandbox::notify).
	if (e->type() == QEvent::UpdateRequest) {
		_widgetUpdateRequests.fire({});
	}
	return QApplication::notify(receiver, e);
}

rpl::producer<> Application::widgetUpdateRequests() const {
	return _widgetUpdateRequests.events();
}

void BaseIntegration::enterFromEventLoop(FnMut<void()> &&method) {
	method();
}

bool BaseIntegration::logSkipDebug() {
	return true;
}

void BaseIntegration::logMessageDebug(const QString &message) {
}

void BaseIntegration::logMessage(const QString &message) {
	// lib_base/lib_ui messages, including assertion failures right before
	// the crash they cause. qInfo() reaches only an attached debugger in a
	// GUI app, so write them to stderr and <data>/logs/app.log.
	// Mask phone numbers and JID user parts (as the core log does), keeping
	// the last two digits and any ":device" suffix.
	static const auto ids = QRegularExpression(
		u"(?<![\\w])(\\+?)\\d[\\d\\-]{4,}(\\d\\d)((?::\\d+)?@)"_q);
	static const auto phones = QRegularExpression(
		u"(?<![\\w])\\+\\d[\\d\\-]{4,}(\\d\\d)(?![\\d@])"_q);
	auto redacted = message;
	redacted.replace(ids, u"\\1…\\2\\3"_q);
	redacted.replace(phones, u"+…\\1"_q);
	const auto line = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
		+ u' ' + redacted + u'\n';
	const auto utf8 = line.toUtf8();
	// Called from any thread (Qt Multimedia warns from its decoder threads).
	static QMutex mutex;
	QMutexLocker lock(&mutex);
	std::fwrite(utf8.constData(), 1, size_t(utf8.size()), stderr);
	std::fflush(stderr);
	static auto file = [] {
		const auto dir = DataDir() + u"/logs"_q;
		QDir().mkpath(dir);
		auto result = std::make_unique<QFile>(dir + u"/app.log"_q);
		// Rotate by size, and drop a log not written for a week.
		const auto modified = QFileInfo(*result).lastModified();
		if (result->size() > 4 * 1024 * 1024
			|| (modified.isValid()
				&& modified.daysTo(QDateTime::currentDateTime()) > 7)) {
			static_cast<void>(result->remove());
		}
		static_cast<void>(result->open(QIODevice::WriteOnly | QIODevice::Append));
		return result;
	}();
	if (file->isOpen()) {
		file->write(utf8);
		file->flush();
	}
}

void UiIntegration::postponeCall(FnMut<void()> &&callable) {
	crl::on_main(std::move(callable));
}

void UiIntegration::registerLeaveSubscription(not_null<QWidget*> widget) {
}

void UiIntegration::unregisterLeaveSubscription(not_null<QWidget*> widget) {
}

QString UiIntegration::emojiCacheFolder() {
	return CacheDir() + "/emoji";
}

QString UiIntegration::fontsCacheFolder() {
	return CacheDir() + "/fonts";
}

QString UiIntegration::openglCheckFilePath() {
	return CacheDir() + "/opengl_check";
}

QString UiIntegration::angleBackendFilePath() {
	return CacheDir() + "/angle_backend";
}

namespace {

Fn<bool(const QString&)> &UrlHandler() {
	static auto handler = Fn<bool(const QString&)>();
	return handler;
}

} // namespace

void SetUrlHandler(Fn<bool(const QString &url)> handler) {
	UrlHandler() = std::move(handler);
}

bool UiIntegration::handleUrlClick(const QString &url, const QVariant &context) {
	return UrlHandler() && UrlHandler()(url);
}

void UiIntegration::touchCounterIncrement() {
	++_touch;
}

int UiIntegration::touchCounterNow() {
	return _touch;
}

QString DataDir() {
	// %LOCALAPPDATA%/Whatagram (migrated from legacy %LOCALAPPDATA%/Telezap).
	// WHATAGRAM_DATA_DIR (or legacy TELEZAP_DATA_DIR) overrides it.
	auto custom = qEnvironmentVariable("WHATAGRAM_DATA_DIR");
	if (custom.isEmpty()) {
		custom = qEnvironmentVariable("TELEZAP_DATA_DIR");
	}
	if (!custom.isEmpty()) {
		QDir().mkpath(custom);
		return custom;
	}
	const auto base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
	const auto target = base + u"/Whatagram"_q;
	const auto legacy = base + u"/Telezap"_q;
	if (!QDir(target).exists() && QDir(legacy).exists()) {
		if (!QDir().rename(legacy, target)) {
			// If rename failed (e.g. file lock), keep using legacy path rather than losing data.
			return legacy;
		}
	}
	QDir().mkpath(target);
	return target;
}

QString CacheDir() {
	const auto path = DataDir() + "/cache";
	QDir().mkpath(path);
	return path;
}

} // namespace Core

namespace crl {

rpl::producer<> on_main_update_requests() {
	return Core::Application::Instance().widgetUpdateRequests();
}

} // namespace crl
