// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/basic_types.h"
#include "bridge/bridge.h"

#include <rpl/variable.h>

#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>

#include <memory>

class QNetworkAccessManager;
class QWidget;

namespace Window {

class UpdateProgress;

class UpdateChecker final : public QObject {
public:
	// `bottomInset` keeps the progress card above the composer. `install`
	// gets the verified installer: it quits the app and starts it.
	UpdateChecker(
		not_null<QWidget*> host,
		rpl::producer<int> bottomInset,
		Fn<void(QString installer)> install);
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
	void downloadFailed(QWidget *toastHost, const QString &text);

	not_null<QWidget*> _host;
	rpl::variable<int> _bottomInset;
	Fn<void(QString installer)> _install;
	QPointer<UpdateProgress> _progress;
	QNetworkAccessManager *_network = nullptr;
	QTimer _startupTimer;
	QTimer _periodicTimer;
	QString _promptedTag;
	bool _checking = false;
	bool _downloading = false;
};

} // namespace Window
