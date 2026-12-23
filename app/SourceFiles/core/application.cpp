// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>

#include <cstdio>
#include <memory>
#include <QtCore/QPointer>
#include <QtCore/QStandardPaths>
#include <QtCore/QThread>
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
	// Windows ran out of precise timers: animations then tick on the coarse
	// 15.6 ms clock. Logged once a run, with how many came before.
	static auto downgrades = 0;
	if (message.startsWith(u"QEventDispatcherWin32Private::registerTimer"_q)) {
		if (++downgrades == 1 || downgrades == 100 || downgrades == 10000) {
			if (base::Integration::Exists()) {
				base::Integration::Instance().logMessage(
					u"Qt timers: %1 precise timer(s) downgraded to coarse"_q.arg(downgrades));
			}
		}
	}
	// WHATAGRAM_PERF's "perf:" summaries are info, and wanted in the log.
	const auto perf = (type == QtInfoMsg) && message.startsWith(u"perf:"_q);
	if ((perf || (type != QtDebugMsg && type != QtInfoMsg))
		&& !message.startsWith(u"QEventDispatcherWin32Private::registerTimer"_q)) {
		const auto category = (context.category && *context.category)
			? QString::fromLatin1(context.category)
			: u"default"_q;
		const auto level = (type == QtInfoMsg) ? u"info"_q
			: (type == QtWarningMsg) ? u"warning"_q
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

namespace {

int StartedAccount = 1;

QString AccountDir(int id) {
	return DataDir() + u"/accounts/%1"_q.arg(id);
}

bool AccountLoggedOut(int id) {
	const auto dir = AccountDir(id);
	return QFile::exists(dir + u"/logged-out"_q) || QFile::exists(dir + u".logged-out"_q);
}

bool AccountPresent(int id) {
	return QDir(AccountDir(id)).exists() && !AccountLoggedOut(id);
}

} // namespace

int ChooseStartupAccount(const QStringList &arguments) {
	auto chosen = 0;
	if (const auto i = arguments.indexOf(u"--account"_q); i >= 0 && i + 1 < arguments.size()) {
		chosen = arguments[i + 1].toInt();
	}
	if (chosen < 1 || chosen > kMaxAccounts) {
		const auto settings = QSettings(DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
		chosen = std::clamp(settings.value(u"accounts/active"_q, 1).toInt(), 1, kMaxAccounts);
		// Logged out (or gone) while others remain: open one of those.
		if (!AccountPresent(chosen)) {
			for (auto id = 1; id <= kMaxAccounts; ++id) {
				if (id != chosen && AccountPresent(id)) {
					chosen = id;
					break;
				}
			}
		}
	}
	StartedAccount = chosen;
	RememberActiveAccount(chosen);
	return chosen;
}

int ActiveAccount() {
	return StartedAccount;
}

void RememberActiveAccount(int id) {
	auto settings = QSettings(DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	if (settings.value(u"accounts/active"_q, 1).toInt() != id) {
		settings.setValue(u"accounts/active"_q, id);
	}
}

QString AccountSettingsPath(int id) {
	return (id == 1)
		? (DataDir() + u"/settings.ini"_q)
		: (AccountDir(id) + u"/account.ini"_q);
}

std::vector<AccountEntry> Accounts() {
	auto result = std::vector<AccountEntry>();
	for (auto id = 1; id <= kMaxAccounts; ++id) {
		if (id != StartedAccount && !AccountPresent(id)) {
			continue;
		}
		const auto settings = QSettings(AccountSettingsPath(id), QSettings::IniFormat);
		result.push_back({
			.id = id,
			.jid = settings.value(u"profile/jid"_q).toString(),
			.name = settings.value(u"profile/name"_q).toString(),
		});
	}
	return result;
}

int FreeAccountSlot() {
	for (auto id = 1; id <= kMaxAccounts; ++id) {
		if (id != StartedAccount && !AccountPresent(id)) {
			return id;
		}
	}
	return 0;
}

void DiscardAccount(int id) {
	if (QDir(AccountDir(id)).exists()) {
		auto marker = QFile(AccountDir(id) + u"/logged-out"_q);
		static_cast<void>(marker.open(QIODevice::WriteOnly));
	}
}

namespace {

QString FindDataDir() {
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

} // namespace

QString DataDir() {
	// Found (and created) once: it is asked for all the time.
	static auto Mutex = QMutex();
	static auto Known = QString();
	static auto KnownFor = QString();
	const auto key = qEnvironmentVariable("WHATAGRAM_DATA_DIR")
		+ u'|' + qEnvironmentVariable("TELEZAP_DATA_DIR")
		+ (QStandardPaths::isTestModeEnabled() ? u"|test"_q : QString());
	const auto lock = QMutexLocker(&Mutex);
	if (Known.isEmpty() || KnownFor != key) {
		Known = FindDataDir();
		KnownFor = key;
	}
	return Known;
}

SettingsFile::SettingsFile() = default;

SettingsFile::~SettingsFile() = default;

QSettings &SettingsFile::own() const {
	if (!_own) {
		_own = std::make_unique<QSettings>(DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
	}
	return *_own;
}

// Every QSettings of one file shares its contents within the process, so
// the reader sees what another one wrote, saved or not.
QSettings &SettingsFile::reader() const {
	if (!QCoreApplication::instance() || !QThread::isMainThread()) {
		return own();
	}
	static auto Reader = QPointer<QSettings>();
	static auto ReaderDir = QString();
	const auto dir = DataDir();
	if (!Reader || ReaderDir != dir) {
		delete Reader.data();
		Reader = new QSettings(dir + u"/settings.ini"_q, QSettings::IniFormat, QCoreApplication::instance());
		ReaderDir = dir;
	}
	return *Reader;
}

QVariant SettingsFile::value(const QString &key, const QVariant &fallback) const {
	return reader().value(key, fallback);
}

bool SettingsFile::contains(const QString &key) const {
	return reader().contains(key);
}

void SettingsFile::setValue(const QString &key, const QVariant &value) {
	forWriting().setValue(key, value);
}

void SettingsFile::remove(const QString &key) {
	forWriting().remove(key);
}

const QSettings &SettingsFile::forReading() const {
	return reader();
}

QSettings &SettingsFile::forWriting() {
	static_cast<void>(reader()); // kept open: what is written stays in memory
	return own();
}

void SettingsFile::sync() {
	own().sync();
	reader().sync();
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
