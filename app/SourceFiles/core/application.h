// SPDX-License-Identifier: GPL-3.0-or-later
//
// Process shell: the QApplication subclass and the integration objects that
// desktop-app's lib_base/lib_ui require (tdesktop: Core::Sandbox,
// Core::BaseIntegration, Core::UiIntegration).
#pragma once

#include "base/integration.h"
#include "ui/integration.h"

#include <QtWidgets/QApplication>
#include <QtCore/QVariant>
#include <rpl/event_stream.h>

#include <memory>

class QSettings;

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

// settings.ini. On the main thread reads come from memory: a QSettings of
// its own for each of them checks the file on disk, and settings are read
// for every message and repaint. Writes are saved when this object goes.
class SettingsFile final {
public:
	SettingsFile();
	SettingsFile(const SettingsFile &) = delete;
	SettingsFile &operator=(const SettingsFile &) = delete;
	~SettingsFile();

	[[nodiscard]] QVariant value(const QString &key, const QVariant &fallback = QVariant()) const;
	[[nodiscard]] bool contains(const QString &key) const;
	void setValue(const QString &key, const QVariant &value);
	void remove(const QString &key);
	// Saves now, and reads what something else wrote to the file.
	void sync();

	// For code that takes a QSettings.
	[[nodiscard]] const QSettings &forReading() const;
	[[nodiscard]] QSettings &forWriting();

private:
	[[nodiscard]] QSettings &own() const;
	[[nodiscard]] QSettings &reader() const;

	mutable std::unique_ptr<QSettings> _own;

};

// Accounts: up to kMaxAccounts in one data folder (accounts/N), one open
// per run; switching restarts into another.
inline constexpr auto kMaxAccounts = 3;

struct AccountEntry {
	int id = 0;
	QString jid; // empty until it has logged in
	QString name;
};

// Picks the account to open (--account N, else the last one used, else
// 1), skipping one that was logged out while another is still there.
[[nodiscard]] int ChooseStartupAccount(const QStringList &arguments);
// The account this run opened.
[[nodiscard]] int ActiveAccount();
// The next launch opens `id`.
void RememberActiveAccount(int id);
// Where an account's own state lives (profile, status views): account 1
// keeps settings.ini, as before accounts; others a file in their folder.
[[nodiscard]] QString AccountSettingsPath(int id);
// Accounts present and not logged out, by id.
[[nodiscard]] std::vector<AccountEntry> Accounts();
// The lowest free account id, 0 when all are used.
[[nodiscard]] int FreeAccountSlot();
// Marks an account that never finished logging in for removal at the
// next start (as a logout does).
void DiscardAccount(int id);

} // namespace Core
