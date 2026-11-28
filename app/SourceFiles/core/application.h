// SPDX-License-Identifier: GPL-3.0-or-later
//
// Process shell: the QApplication subclass and the integration objects that
// desktop-app's lib_base/lib_ui require (tdesktop: Core::Sandbox,
// Core::BaseIntegration, Core::UiIntegration).
#pragma once

#include "base/integration.h"
#include "ui/integration.h"

#include <QtWidgets/QApplication>
#include <rpl/event_stream.h>

namespace Core {

class Application final : public QApplication {
public:
	Application(int &argc, char **argv);
	~Application();

	bool notify(QObject *receiver, QEvent *e) override;
	[[nodiscard]] rpl::producer<> widgetUpdateRequests() const;

	[[nodiscard]] static Application &Instance();

private:
	rpl::event_stream<> _widgetUpdateRequests;
};

class BaseIntegration final : public base::Integration {
public:
	using base::Integration::Integration;
	void enterFromEventLoop(FnMut<void()> &&method) override;
	bool logSkipDebug() override;
	void logMessageDebug(const QString &message) override;
	void logMessage(const QString &message) override;
};

class UiIntegration final : public Ui::Integration {
public:
	void postponeCall(FnMut<void()> &&callable) override;
	void registerLeaveSubscription(not_null<QWidget*> widget) override;
	void unregisterLeaveSubscription(not_null<QWidget*> widget) override;
	QString emojiCacheFolder() override;
	QString fontsCacheFolder() override;
	QString openglCheckFilePath() override;
	QString angleBackendFilePath() override;
	void touchCounterIncrement() override;
	int touchCounterNow() override;
	bool handleUrlClick(const QString &url, const QVariant &context) override;

private:
	int _touch = 0;
};

// Links the app handles itself (group invites); returns whether it did.
void SetUrlHandler(Fn<bool(const QString &url)> handler);

[[nodiscard]] QString DataDir();
[[nodiscard]] QString CacheDir();

} // namespace Core
