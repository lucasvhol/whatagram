// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/application.h"

#include <QtCore/QDir>
#include <QtCore/QStandardPaths>
#include <QtCore/QDebug>

#include <crl/crl_on_main.h>

namespace Core {
namespace {

Application *Instance_ = nullptr;

} // namespace

Application::Application(int &argc, char **argv) : QApplication(argc, argv) {
	Instance_ = this;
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
	qInfo().noquote() << message;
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

void UiIntegration::touchCounterIncrement() {
	++_touch;
}

int UiIntegration::touchCounterNow() {
	return _touch;
}

QString DataDir() {
	// %LOCALAPPDATA%/Telezap: shared with tz-cli (same account folders).
	// TELEZAP_DATA_DIR overrides it (tests, demo archives).
	const auto custom = qEnvironmentVariable("TELEZAP_DATA_DIR");
	const auto path = !custom.isEmpty()
		? custom
		: (QStandardPaths::writableLocation(
			QStandardPaths::GenericDataLocation) + "/Telezap");
	QDir().mkpath(path);
	return path;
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
