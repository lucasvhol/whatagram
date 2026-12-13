// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"
#include "bridge/bridge.h"

#include <QtCore/QObject>
#include <QtCore/QTimer>

#include <memory>

class QNetworkAccessManager;
class QWidget;

namespace Window {

class UpdateChecker final : public QObject {
public:
	explicit UpdateChecker(not_null<QWidget*> host);
	~UpdateChecker() override;

	void startAutoCheck();
	void setAutoCheckEnabled(bool enabled);
	void checkNow(QWidget *toastHost = nullptr);

private:
	void check(bool manual, QWidget *toastHost);
	void downloadAndInstall(const Bridge::ReleaseUpdate &info, QWidget *toastHost);
	void downloadInstaller(
		const Bridge::ReleaseUpdate &info,
		const QString &expectedSha256,
		QWidget *toastHost);

	not_null<QWidget*> _host;
	QNetworkAccessManager *_network = nullptr;
	QTimer _startupTimer;
	QTimer _periodicTimer;
	QString _promptedTag;
	bool _checking = false;
	bool _downloading = false;
};

} // namespace Window
