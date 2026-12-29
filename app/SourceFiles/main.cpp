// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtGui/QtEvents>
#include <QtGui/QKeySequence>
#include <QtGui/QShortcut>
#include <QtMultimedia/QMediaCaptureSession>
#include <QtMultimedia/QMediaFormat>
#include <QtMultimedia/QMediaRecorder>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoFrameInput>
#include <QtGui/QPainter>
#include "core/application.h"
#include "bridge/bridge.h"
#include "ui/widgets/rp_window.h"
#include "window/main_window.h"
#include "window/video_pip.h"
#include "window/media_view.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_item_base.h"
#include <qpa/qwindowsysteminterface.h>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>
#include "ui/main_queue_processor.h"
#include "ui/emoji_config.h"
#include "ui/system_emoji.h"
#include "ui/helpers.h"

namespace Ui {
// lib_ui-input-field-line-height.patch: the selected text background.
extern QColor (*InputFieldSelectionBg)();
} // namespace Ui
#include "window/settings_box.h"
#include "window/tray.h"
#include "window/seasonal.h"
#include "ui/effects/animation_value.h"
#include "window/theme.h"
#include "ui/effects/animations.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"

#include <QtCore/QElapsedTimer>
#include <string_view>
#include <typeinfo>
#include <vector>
#include <QtMultimedia/QMediaFormat>
#include <QtMultimedia/QMediaPlayer>
#include <QtCore/QBuffer>
#include <QtCore/QEventLoop>
#include <QtCore/QFile>
#include <QtCore/QDir>
#include <QtCore/QSettings>
#include <QtCore/QRegularExpression>
#include "history/voice_recorder.h"
#include <QtCore/QLockFile>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDeadlineTimer>
#include <QtCore/QThread>
#include <QtNetwork/QLocalServer>
#include <QtNetwork/QLocalSocket>
#include <QtCore/QSysInfo>
#include <QtCore/QTimer>
#include <QtGui/QAccessibilityHints>
#include <QtGui/QStyleHints>
#include <QtWidgets/QMessageBox>

#include <cstdio>

#ifdef Q_OS_WIN
#include "base/platform/win/base_windows_safe_library.h"
#include <windows.h>
#endif // Q_OS_WIN

namespace {

// Opening Whatagram again while it runs (often hidden in the tray) brings
// the running window to the front instead of an error: the running
// instance listens on a local socket named after its data folder.
constexpr auto kActivateRequest = "activate\n";
constexpr auto kActivatedReply = "ok\n";
constexpr auto kQuittingReply = "quitting\n";

[[nodiscard]] QString InstanceServerName(const QString &dataDir) {
	const auto key = QDir::cleanPath(dataDir).toLower().toUtf8();
	return u"Whatagram-"_q + QString::fromLatin1(
		QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(24));
}

enum class OtherInstance {
	Activated,
	Quitting,
	NoAnswer,
};

// Asks the running instance to show its window. It may still be starting
// (the lock is taken before the window exists), so connecting is retried
// for a few seconds.
[[nodiscard]] OtherInstance ActivateOtherInstance(const QString &dataDir, const QLockFile &lock) {
#ifdef Q_OS_WIN
	// This process was just started by the user, so it may give the
	// foreground away: otherwise Windows only flashes the taskbar button.
	auto pid = qint64();
	auto host = QString();
	auto app = QString();
	if (lock.getLockInfo(&pid, &host, &app) && pid > 0) {
		AllowSetForegroundWindow(DWORD(pid));
	}
#endif // Q_OS_WIN
	const auto name = InstanceServerName(dataDir);
	const auto deadline = QDeadlineTimer(5000);
	while (!deadline.hasExpired()) {
		auto socket = QLocalSocket();
		socket.connectToServer(name);
		if (!socket.waitForConnected(500)) {
			QThread::msleep(200);
			continue;
		}
		socket.write(kActivateRequest);
		if (!socket.waitForBytesWritten(1000)) {
			return OtherInstance::NoAnswer;
		}
		auto reply = QByteArray();
		while (!reply.contains('\n') && socket.waitForReadyRead(3000)) {
			reply += socket.readAll();
		}
		if (reply == kActivatedReply) {
			return OtherInstance::Activated;
		} else if (reply == kQuittingReply) {
			return OtherInstance::Quitting;
		}
		return OtherInstance::NoAnswer;
	}
	return OtherInstance::NoAnswer;
}

void ListenForOtherInstances(
		const QString &dataDir,
		not_null<Window::MainWindow*> window) {
	const auto server = new QLocalServer(window);
	server->setSocketOptions(QLocalServer::UserAccessOption);
	const auto name = InstanceServerName(dataDir);
	// We hold the instance lock, so a server of that name is a leftover.
	QLocalServer::removeServer(name);
	if (!server->listen(name)) {
		qWarning() << "single instance: could not listen:" << server->errorString();
		return;
	}
	QObject::connect(server, &QLocalServer::newConnection, server, [=] {
		while (const auto socket = server->nextPendingConnection()) {
			QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
			QObject::connect(socket, &QLocalSocket::readyRead, socket, [=] {
				if (!socket->canReadLine()) {
					return;
				}
				if (socket->readLine() != kActivateRequest) {
					socket->disconnectFromServer();
					return;
				}
				const auto shown = window->activateFromAnotherLaunch();
				socket->write(shown ? kActivatedReply : kQuittingReply);
				socket->flush();
				socket->disconnectFromServer();
			});
		}
	});
}

void InitDllSearchPath() {
#ifdef Q_OS_WIN
	// lib_base hardens DLL loading to System32 only the first time any
	// SafeLoadLibrary runs (tdesktop links FFmpeg statically). Our FFmpeg
	// DLLs sit next to the exe, so Qt's multimedia/ffmpegmediaplugin.dll
	// then failed to load and Qt fell back to Media Foundation, which
	// cannot decode WhatsApp's Ogg/Opus voice notes ("Unsupported media
	// type"). Keep the hardening (no current directory, no PATH) but allow
	// the application's own folder.
	base::Platform::InitDynamicLibraries();
	SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
#endif // Q_OS_WIN
}

// The automation flags (--screenshot, --open-chat, --type, ...) drive the
// UI for tests; outside a test run (WHATAGRAM_DEBUG_HOOKS=1) only the
// arguments Whatagram passes itself are kept, so nothing else can steer
// the app from its command line.
std::vector<char*> ProductionArguments(int argc, char *argv[]) {
	auto result = std::vector<char*>();
	result.reserve(argc + 1);
	const auto debug = qEnvironmentVariable("WHATAGRAM_DEBUG_HOOKS") == u"1"_q;
	for (auto i = 0; i != argc; ++i) {
		const auto arg = std::string_view(argv[i]);
		if (i == 0 || debug || arg == "--autostart" || arg == "--restarted" || arg == "--remove-data") {
			result.push_back(argv[i]);
		}
	}
	result.push_back(nullptr);
	return result;
}

// After a logout the core removes the account's folder on this start. The
// app's own traces of that account go with it: the logs, which name chats
// and contacts, and its JIDs in settings.ini (profile, viewed statuses).
// When it was the only account, settings and caches go too (a first run).
void WipeLoggedOutAppData(const QString &dataDir) {
	// Other accounts keep their state in their own folder, removed with it.
	const auto account = dataDir + u"/accounts/1"_q;
	if (!QFile::exists(account + u"/logged-out"_q)
		&& !QFile::exists(account + u".logged-out"_q)) {
		return;
	}
	const auto accounts = QDir(dataDir + u"/accounts"_q);
	const auto others = accounts.entryList(QDir::Dirs | QDir::NoDotAndDotDot).filter(
		QRegularExpression(u"^[2-9]$"_q));
	if (others.isEmpty()) {
		// The only account logged out: start over as a first run, as
		// WhatsApp does. The core removes the account folder and its keys
		// when it opens; settings, caches and logs go here. (instance.lock
		// is held by this run and stays.)
		static_cast<void>(QFile::remove(dataDir + u"/settings.ini"_q));
		static_cast<void>(QDir(dataDir + u"/cache"_q).removeRecursively());
		for (const auto &name : accounts.entryList({ u"*.session.lock"_q }, QDir::Files)) {
			static_cast<void>(QFile::remove(accounts.filePath(name)));
		}
	} else {
		auto settings = QSettings(dataDir + u"/settings.ini"_q, QSettings::IniFormat);
		for (const auto &group : { u"profile"_q, u"status_viewed"_q, u"status_seen"_q }) {
			settings.remove(group);
		}
		settings.sync();
	}
	const auto logs = QDir(dataDir + u"/logs"_q);
	for (const auto &name : logs.entryList(QDir::Files)) {
		auto file = QFile(logs.filePath(name));
		if (!file.remove()) {
			static_cast<void>(file.resize(0)); // already open for writing
		}
	}
}

} // namespace

int main(int argc, char *argv[]) {
	QElapsedTimer clock;
	clock.start();
	InitDllSearchPath();

	auto arguments = ProductionArguments(argc, argv);
	argc = int(arguments.size()) - 1;
	argv = arguments.data();

	Core::BaseIntegration baseIntegration(argc, argv);
	base::Integration::Set(&baseIntegration);

	QCoreApplication::setApplicationName(u"Whatagram"_q);
	QCoreApplication::setApplicationVersion(QString::fromLatin1(WHATAGRAM_VERSION));
	Core::Application app(argc, argv);
	app.setWindowIcon(Window::AppIcon());

	// Diagnostics: can this build record voice notes (Opus in Ogg)?
	if (app.arguments().contains(u"--check-media"_q)) {
		auto format = QMediaFormat(QMediaFormat::Ogg);
		format.setAudioCodec(QMediaFormat::AudioCodec::Opus);
		std::fprintf(stderr, "[media] ogg/opus encode: %s\n",
			format.isSupported(QMediaFormat::Encode) ? "yes" : "no");
		std::fprintf(stderr, "[media] encode containers:");
		for (const auto f : QMediaFormat().supportedFileFormats(QMediaFormat::Encode)) {
			std::fprintf(stderr, " %s", QMediaFormat::fileFormatName(f).toUtf8().constData());
		}
		std::fprintf(stderr, "\n");
		return 0;
	}

	// Diagnostics: record 2 s, write the Ogg Opus file, decode it back.
	// Debug: encode a few seconds of generated frames to an MP4 (demo media
	// for testing video playback; there is no ffmpeg on the build machine).
	if (const auto i = app.arguments().indexOf(u"--make-test-video"_q); i > 0 && i + 1 < app.arguments().size()) {
		auto session = QMediaCaptureSession();
		auto input = QVideoFrameInput();
		auto recorder = QMediaRecorder();
		session.setVideoFrameInput(&input);
		session.setRecorder(&recorder);
		auto format = QMediaFormat(QMediaFormat::MPEG4);
		format.setVideoCodec(QMediaFormat::VideoCodec::H264);
		recorder.setMediaFormat(format);
		recorder.setVideoResolution(QSize(640, 360));
		recorder.setVideoFrameRate(25);
		recorder.setOutputLocation(QUrl::fromLocalFile(app.arguments()[i + 1]));
		auto frame = 0;
		const auto frames = 25 * 6;
		const auto push = [&] {
			while (frame < frames) {
				auto image = QImage(640, 360, QImage::Format_RGB32);
				image.fill(QColor::fromHsv((frame * 3) % 360, 160, 220));
				auto p = QPainter(&image);
				p.setPen(Qt::white);
				auto font = p.font();
				font.setPixelSize(64);
				p.setFont(font);
				p.drawText(image.rect(), Qt::AlignCenter, u"%1.%2 s"_q.arg(frame / 25).arg((frame % 25) * 4, 2, 10, QChar('0')));
				p.end();
				auto video = QVideoFrame(image);
				video.setStartTime(qint64(frame) * 40000);
				video.setEndTime(qint64(frame + 1) * 40000);
				if (!input.sendVideoFrame(video)) {
					return; // readyToSendVideoFrame will call again
				}
				++frame;
			}
			recorder.stop();
		};
		QObject::connect(&input, &QVideoFrameInput::readyToSendVideoFrame, push);
		auto loop = QEventLoop();
		QObject::connect(&recorder, &QMediaRecorder::recorderStateChanged, [&](QMediaRecorder::RecorderState state) {
			if (state == QMediaRecorder::StoppedState) {
				loop.quit();
			}
		});
		QObject::connect(&recorder, &QMediaRecorder::errorOccurred, [&](QMediaRecorder::Error, const QString &text) {
			std::fprintf(stderr, "[video] %s\n", text.toUtf8().constData());
			loop.quit();
		});
		recorder.record();
		push();
		QTimer::singleShot(30000, &loop, [&] { loop.quit(); });
		loop.exec();
		std::fprintf(stderr, "[video] wrote %d frames\n", frame);
		return 0;
	}
	if (const auto i = app.arguments().indexOf(u"--record-test"_q); i > 0 && i + 1 < app.arguments().size()) {
		const auto path = app.arguments()[i + 1];
		auto recorder = History::VoiceRecorder();
		auto error = QString();
		if (!recorder.start(&error)) {
			std::fprintf(stderr, "[record] start failed: %s\n", error.toUtf8().constData());
			return 1;
		}
		auto loop = QEventLoop();
		QTimer::singleShot(2000, &loop, [&] { loop.quit(); });
		loop.exec();
		const auto result = recorder.finish();
		auto file = QFile(path);
		static_cast<void>(file.open(QIODevice::WriteOnly));
		file.write(result.ogg);
		file.close();
		std::fprintf(stderr, "[record] %lld bytes, %d ms\n", qlonglong(result.ogg.size()), result.durationMs);
		auto buffer = QBuffer();
		buffer.setData(result.ogg);
		buffer.open(QIODevice::ReadOnly);
		auto player = QMediaPlayer();
		auto status = QString();
		QObject::connect(&player, &QMediaPlayer::mediaStatusChanged, &loop, [&](QMediaPlayer::MediaStatus s) {
			if (s == QMediaPlayer::LoadedMedia || s == QMediaPlayer::InvalidMedia) {
				status = (s == QMediaPlayer::LoadedMedia) ? u"loaded"_q : u"invalid"_q;
				loop.quit();
			}
		});
		QTimer::singleShot(4000, &loop, [&] { loop.quit(); });
		player.setSourceDevice(&buffer, QUrl(u"whatagram:voice.ogg"_q));
		loop.exec();
		std::fprintf(stderr, "[record] decode: %s, duration %lld ms\n", status.toUtf8().constData(), qlonglong(player.duration()));
		return 0;
	}

	// One running instance per data folder: two clients with the same device
	// keys disconnect each other (this includes tz-cli).
	if (const auto i = app.arguments().indexOf(u"--write-icon"_q); i >= 0 && i + 1 < app.arguments().size()) {
		Window::Tray::WriteIconPngs(app.arguments()[i + 1]);
		return 0;
	}
	// The uninstaller's "remove my data": keys, then the data folder.
	if (app.arguments().contains(u"--remove-data"_q)) {
		const auto dir = Core::DataDir();
		{
			QLockFile running(dir + u"/instance.lock"_q);
			if (!running.tryLock(3000)) {
				std::fprintf(stderr, "Whatagram is running; close it first.\n");
				return 2;
			}
		}
		const auto error = Bridge::RemoveAllData(dir);
		if (!error.isEmpty()) {
			std::fprintf(stderr, "Could not remove the data: %s\n", error.toUtf8().constData());
			return 1;
		}
		return 0;
	}
	QLockFile lock(Core::DataDir() + u"/instance.lock"_q);
	// After "Restart now" the previous process may still be exiting.
	if (!lock.tryLock(app.arguments().contains(u"--restarted"_q) ? 5000 : 100)) {
		// Started at sign-in while already open: nothing to show.
		if (app.arguments().contains(u"--autostart"_q)) {
			return 0;
		}
		// "Restart now" (or an update) waited for the old process above:
		// asking that one to show itself would end the restart here.
		if (app.arguments().contains(u"--restarted"_q)) {
			QMessageBox::warning(nullptr, u"Whatagram"_q, u"Whatagram is already running."_q);
			return 1;
		}
		switch (ActivateOtherInstance(Core::DataDir(), lock)) {
		case OtherInstance::Activated:
			return 0;
		case OtherInstance::Quitting:
			// "Quit" was chosen and it is still finishing (sending what's
			// pending): start once it's gone.
			if (lock.tryLock(65000)) {
				break;
			}
			[[fallthrough]];
		case OtherInstance::NoAnswer:
			// Extreme cases only: it's hung, or an older version without
			// the activation socket is running.
			QMessageBox::warning(
				nullptr,
				u"Whatagram"_q,
				u"Whatagram is already running but isn't responding.\n\nClose it from its tray icon (or with Task Manager) and open it again."_q);
			return 1;
		}
	}
	WipeLoggedOutAppData(Core::DataDir());

	Ui::MainQueueProcessor processor;
	Core::UiIntegration uiIntegration;
	Ui::Integration::Set(&uiIntegration);
	style::internal::StartFonts();
	{
		const auto saved = Window::SavedScale();
		const auto scale = saved ? saved : style::kScaleDefault;
		// The manager scales the .style values only; icons and
		// ConvertScale() ask for the scale here.
		style::SetScale(scale);
		style::StartManager(scale);
	}
	Window::Theme::ApplyFirstRunDefaults();
	Window::Theme::ApplySaved();
	Ui::Whatagram::InitEmoji(uiIntegration.emojiCacheFolder());
	Ui::InputFieldSelectionBg = &Ui::Whatagram::TextSelectionBg;
	Ui::Animations::Manager animations;
	const auto updateMotionPreference = [] { anim::SetDisabled(!Window::EffectiveAnimationsEnabled()); };
	updateMotionPreference();
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
	QObject::connect(
		QGuiApplication::styleHints()->accessibility(),
		&QAccessibilityHints::motionPreferenceChanged,
		&app,
		updateMotionPreference);
#endif

	Bridge::Core core;
	const auto device = u"Whatagram (%1)"_q.arg(QSysInfo::machineHostName());
	const auto accountId = Core::ChooseStartupAccount(app.arguments());
	if (const auto error = core.open(
			Core::DataDir(),
			device,
			(qEnvironmentVariableIsSet("WHATAGRAM_OFFLINE") || qEnvironmentVariableIsSet("TELEZAP_OFFLINE")),
			accountId,
			Core::AccountSettingsPath(accountId)); !error.isEmpty()) {
		QMessageBox::critical(nullptr, u"Whatagram"_q, u"Could not open your data:\n"_q + error);
		return 1;
	}

	Window::MainWindow window(&core);
	ListenForOtherInstances(Core::DataDir(), &window);
	Window::StartSeasonalWatcher(); // midnight and wake-up re-checks
	Window::Theme::StartSeasonalTheme();
	const auto args0 = app.arguments();
	// Launched at Windows startup: stay in the tray until opened.
	const auto minimized = (args0.contains(u"--autostart"_q) || Window::StartMinimized())
		&& !args0.contains(u"--screenshot"_q);
	if (!(minimized && window.hasTray())) {
		window.shell()->show();
	}
	std::fprintf(stderr, "[startup] window shown after %.1f ms\n", clock.nsecsElapsed() / 1e6);
	// Other linked accounts: connected a little later, for notifications.
	QTimer::singleShot(3000, &window, [&window] { window.startBackgroundAccounts(); });
	// A notification of another account opened this one: its chat.
	{
		auto settings = QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
		if (const auto chat = settings.value(u"accounts/open_chat"_q).toString(); !chat.isEmpty()) {
			settings.remove(u"accounts/open_chat"_q);
			QTimer::singleShot(800, &window, [&window, chat] { window.openChat(chat); });
		}
	}
	if (Window::Tray::Available()) {
		QTimer::singleShot(1500, &window, [] {
			Window::Tray::RefreshAutostart();
		});
	}

	// Debug aid: --screenshot FILE [MS] grabs the window after MS (default
	// 4000) milliseconds and quits.
	const auto args = app.arguments();
	if (const auto i = args.indexOf(u"--report-box"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(1500, &window, [&window, chat = args[i + 1]] { window.debugReportBox(chat); });
	}
	// --background-notify N JID ID FILE: background account N's
	// notification, saved to FILE.
	if (const auto i = args.indexOf(u"--background-notify"_q); i > 0 && i + 4 < args.size()) {
		QTimer::singleShot(4500, &window, [&window, account = args[i + 1].toInt(), chat = args[i + 2], id = args[i + 3], path = args[i + 4]] {
			window.debugBackgroundNotify(account, chat, id, path);
		});
	}
	// --reaction-notify JID ID WHO EMOJI FILE: the notification of WHO's
	// reaction to our message ID, saved to FILE.
	if (const auto i = args.indexOf(u"--reaction-notify"_q); i > 0 && i + 5 < args.size()) {
		QTimer::singleShot(1500, &window, [&window, reaction = Bridge::Incoming{ args[i + 1], args[i + 2], args[i + 3], args[i + 4] }, path = args[i + 5]] {
			window.debugReactionNotify(reaction, path);
		});
	}
	// --held-targets: messages go from under the mouse in the open chat.
	if (args.contains(u"--held-targets"_q)) {
		QTimer::singleShot(2000, &window, [&window] { window.debugHeldTargets(); });
	}
	// --reactors-menu EMOJI: who gave the open chat's last message it.
	if (const auto i = args.indexOf(u"--reactors-menu"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(1500, &window, [&window, emoji = args[i + 1]] { window.debugShowReactors(emoji); });
	}
	// --event-box: the New Event box in the open chat.
	if (args.contains(u"--event-box"_q)) {
		QTimer::singleShot(2000, &window, [&window] { window.debugEventBox(); });
	}
	// --new-channel: the New Channel box.
	if (args.contains(u"--new-channel"_q)) {
		QTimer::singleShot(1500, &window, [&window] { window.showNewChannel(); });
	}
	// --communities: the Communities box.
	if (args.contains(u"--communities"_q)) {
		QTimer::singleShot(1500, &window, [&window] { window.showCommunities(); });
	}
	// --community-overview JID: that community's overview (ZF11).
	if (const auto i = args.indexOf(u"--community-overview"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(1800, &window, [&window, community = args[i + 1]] { window.showCommunityOverview(community); });
	}
	// --community-preview GROUP: with --community-overview, the preview
	// of a group you can join.
	if (const auto i = args.indexOf(u"--community-preview"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(2600, &window, [&window, group = args[i + 1]] { window.debugCommunityPreview(group); });
	}
	// --community-switcher: with --open-chat of a community group, its
	// header's switcher (ZF15 captures).
	if (args.contains(u"--community-switcher"_q)) {
		QTimer::singleShot(2800, &window, [&window] { window.debugCommunitySwitcher(); });
	}
	// --main-menu: opens the side menu.
	if (args.contains(u"--main-menu"_q)) {
		QTimer::singleShot(1500, &window, [&window] { window.debugMainMenu(); });
	}
	// --lock-chat JID: locks it (offline: applied locally at once).
	if (const auto i = args.indexOf(u"--lock-chat"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(300, &window, [&window, chat = args[i + 1]] { window.debugLockChat(chat); });
	}
	// --open-locked [JID]: the locked folder without Windows Hello (tests
	// only), then that chat. Never combine with --open-chat of a locked
	// chat: that asks for Windows Hello.
	if (const auto i = args.indexOf(u"--open-locked"_q); i > 0) {
		const auto chat = (i + 1 < args.size() && !args[i + 1].startsWith(u"--"_q)) ? args[i + 1] : QString();
		QTimer::singleShot(900, &window, [&window, chat] { window.debugOpenLocked(chat); });
	}
	// --open-chat A[,B,…]: opens each in turn, 400 ms apart (switching).
	if (const auto i = args.indexOf(u"--open-chat"_q); i > 0 && i + 1 < args.size()) {
		const auto chats = args[i + 1].split(u',', Qt::SkipEmptyParts);
		for (auto k = 0; k != chats.size(); ++k) {
			QTimer::singleShot(k * 400, &window, [&window, chat = chats[k]] {
				window.openChat(chat);
			});
		}
	}
	// --stalls [MS]: reports each time the window didn't respond for
	// longer than MS (default 50): the interface thread was busy.
	if (const auto i = args.indexOf(u"--stalls"_q); i > 0) {
		const auto limit = std::max(args.value(i + 1).toInt(), 0) ? args.value(i + 1).toInt() : 50;
		const auto timer = new QTimer(&window);
		timer->setTimerType(Qt::PreciseTimer);
		const auto last = std::make_shared<double>(clock.nsecsElapsed() / 1e6);
		QObject::connect(timer, &QTimer::timeout, &window, [=, &clock] {
			const auto now = clock.nsecsElapsed() / 1e6;
			const auto gap = now - std::exchange(*last, now);
			if (gap > limit) {
				std::fprintf(stderr, "[stall] %.0f ms, ended at %.0f ms\n", gap, now);
			}
		});
		timer->start(4);
	}
	if (const auto i = args.indexOf(u"--view-media"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(1000, &window, [&window, id = args[i + 1]] { window.debugViewMedia(id); });
	}
	// --viewer-keys "Right;Shift+Right;P": pressed in the viewer that
	// --view-media opened. --view-arriving: plays its video while another
	// process still writes the file, and reports the position.
	const auto viewer = [&window]() -> Window::MediaView* {
		for (const auto child : window.children()) {
			if (const auto view = dynamic_cast<Window::MediaView*>(child)) {
				return view;
			}
		}
		return nullptr;
	};
	if (const auto i = args.indexOf(u"--viewer-keys"_q); i >= 0 && i + 1 < args.size()) {
		auto delay = 2500;
		for (const auto &name : args[i + 1].split(u';')) {
			const auto combination = QKeySequence::fromString(name)[0];
			QTimer::singleShot(delay, &window, [viewer, combination] {
				if (const auto view = viewer()) {
					auto press = QKeyEvent(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
					QApplication::sendEvent(view, &press);
				}
			});
			delay += 250;
		}
	}
	if (args.contains(u"--view-arriving"_q)) {
		const auto timer = new QTimer(&window);
		QObject::connect(timer, &QTimer::timeout, &window, [viewer] {
			if (const auto view = viewer()) {
				view->debugArriving();
			}
		});
		timer->start(250);
	}
	// --viewer-menu: right-clicks the viewer that --view-media opened.
	if (args.contains(u"--viewer-menu"_q)) {
		QTimer::singleShot(2500, &window, [&window] {
			for (const auto child : window.children()) {
				if (const auto view = dynamic_cast<Window::MediaView*>(child)) {
					view->showContextMenu(view->mapToGlobal(view->rect().center()));
				}
			}
		});
	}
	if (const auto i = args.indexOf(u"--send-files"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(1000, &window, [&window, paths = args[i + 1].split(u';')] {
			window.debugSendFiles(paths);
		});
	}
	if (const auto i = args.indexOf(u"--test-notify"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(500, &window, [&window, path = args[i + 1]] { window.debugNotify(path); });
	}
	if (const auto i = args.indexOf(u"--search"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(800, &window, [&window, q = args[i + 1]] { window.debugSearch(q); });
	}
	// --jump-message ID: scrolls the open chat to a message (after --open-chat).
	if (const auto i = args.indexOf(u"--jump-message"_q); i >= 0 && i + 1 < args.size()) {
		QTimer::singleShot(1200, &window, [&window, id = args[i + 1]] { window.debugJumpToMessage(id); });
	}
	if (const auto i = args.indexOf(u"--play-voice"_q); i >= 0 && i + 1 < args.size()) {
		const auto id = args[i + 1];
		QTimer::singleShot(1000, &window, [&window, id] { window.debugPlayVoice(id); });
	}
	if (args.contains(u"--record-lock"_q) || args.contains(u"--record-preview"_q)) {
		const auto preview = args.contains(u"--record-preview"_q);
		QTimer::singleShot(1000, &window, [&window, preview] { window.debugRecord(preview); });
	}
	if (args.contains(u"--info"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugInfo(); });
	}
	if (const auto i = args.indexOf(u"--new-chat"_q); i >= 0) {
		const auto query = args.value(i + 1).startsWith(u"--"_q) ? QString() : args.value(i + 1);
		QTimer::singleShot(1000, &window, [&window, query] { window.debugNewChat(query); });
	}
	if (args.contains(u"--settings"_q)) {
		QTimer::singleShot(800, &window, [&window] { window.debugSettings(); });
	}
	if (args.contains(u"--sticker-panel"_q)) {
		QTimer::singleShot(1200, &window, [&window] { window.debugShowStickers(); });
	}
	if (args.contains(u"--archive"_q)) {
		QTimer::singleShot(800, &window, [&window] { window.debugShowArchive(); });
	}
	if (args.contains(u"--forward-last"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugForwardLast(); });
	}
	if (args.contains(u"--reply-last"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugReplyToLast(); });
	}
	if (const auto i = args.indexOf(u"--select-text"_q); i >= 0 && i + 1 < args.size()) {
		const auto id = args[i + 1];
		QTimer::singleShot(1100, &window, [&window, id] { window.debugSelectText(id); });
	}
	if (const auto i = args.indexOf(u"--select-last"_q); i >= 0 && i + 1 < args.size()) {
		const auto count = args[i + 1].toInt();
		QTimer::singleShot(1000, &window, [&window, count] { window.debugSelectLast(count); });
	}
	if (args.contains(u"--ring-test"_q)) {
		QTimer::singleShot(1500, &window, [&window] { window.debugRingTest(); });
	}
	if (const auto i = args.indexOf(u"--type"_q); i >= 0 && i + 1 < args.size()) {
		const auto text = args[i + 1];
		QTimer::singleShot(1200, &window, [&window, text] { window.debugType(text); });
	}
	if (const auto i = args.indexOf(u"--info-action"_q); i >= 0 && i + 1 < args.size()) {
		const auto name = args[i + 1];
		QTimer::singleShot(1700, &window, [&window, name] { window.debugInfoAction(name); });
	}
	if (const auto i = args.indexOf(u"--show-status"_q); i >= 0 && i + 1 < args.size()) {
		const auto sender = args[i + 1];
		QTimer::singleShot(1600, &window, [&window, sender] { window.debugStatus(sender); });
	}
	if (const auto i = args.indexOf(u"--settings-page"_q); i >= 0 && i + 1 < args.size()) {
		const auto page = args[i + 1].toInt();
		QTimer::singleShot(1600, &window, [&window, page] { window.debugSettingsPage(page); });
	}
	if (const auto i = args.indexOf(u"--settings-entry"_q); i >= 0 && i + 1 < args.size()) {
		const auto id = args[i + 1];
		QTimer::singleShot(1600, &window, [&window, id] { window.debugSettingsEntry(id); });
	}
	if (const auto i = args.indexOf(u"--onboarding-step"_q); i >= 0 && i + 1 < args.size()) {
		const auto step = args[i + 1].toInt();
		const auto withQr = args.contains(u"--onboarding-qr"_q);
		QTimer::singleShot(1200, &window, [&window, step, withQr] { window.debugOnboardingStep(step, withQr); });
	}
	if (const auto i = args.indexOf(u"--call-demo"_q); i >= 0 && i + 1 < args.size()) {
		const auto state = args[i + 1];
		QTimer::singleShot(1000, &window, [&window, state] { window.debugCall(state); });
	}
	if (const auto i = args.indexOf(u"--call-shot"_q); i >= 0 && i + 1 < args.size()) {
		const auto path = args[i + 1];
		QTimer::singleShot(2200, &window, [&window, path] { window.debugCallShot(path); });
	}
	if (const auto i = args.indexOf(u"--window-size"_q); i >= 0 && i + 1 < args.size()) {
		const auto parts = args[i + 1].split(u'x');
		if (parts.size() == 2) {
			window.shell()->resize(parts[0].toInt(), parts[1].toInt());
		}
	}
	if (args.contains(u"--info-column"_q)) {
		QTimer::singleShot(1300, &window, [&window] { window.debugInfoColumn(); });
	}
	if (args.contains(u"--night"_q)) {
		Window::Theme::SetNightMode(true);
	}
	// --toast TEXT [MS]: shows a bottom message after MS (default 1500).
	if (const auto i = args.indexOf(u"--toast"_q); i >= 0 && i + 1 < args.size()) {
		const auto delay = (i + 2 < args.size() && args[i + 2].toInt() > 0) ? args[i + 2].toInt() : 1500;
		QTimer::singleShot(delay, &window, [&window, text = args[i + 1]] {
			Window::ShowFeedbackToast(
				window.shell(),
				text,
				Window::FeedbackCategory::Update,
				Window::FeedbackSeverity::RoutineInfo,
				QString());
		});
	}
	// --update-progress PERCENT: the update card (over 100: installing).
	if (const auto i = args.indexOf(u"--update-progress"_q); i >= 0 && i + 1 < args.size()) {
		QTimer::singleShot(2500, &window, [&window, percent = args[i + 1].toInt()] {
			window.debugUpdateProgress(percent);
		});
	}
	// --keys "Down;Return;night": key names go one by one to an open menu
	// or whatever has the focus, anything else is typed; a number waits
	// that many ms, "@X,Y" clicks there and "#X,Y" opens the menu there. The
	// window's shortcuts work, and what has the focus after each one is
	// logged.
	if (const auto i = args.indexOf(u"--keys"_q); i >= 0 && i + 1 < args.size()) {
		auto delay = 2400;
		for (const auto &name : args[i + 1].split(u';')) {
			auto number = false;
			if (const auto wait = name.toInt(&number); number) {
				delay += wait;
				continue;
			}
			QTimer::singleShot(delay, &window, [&window, name] {
				const auto send = [&](int key, Qt::KeyboardModifiers modifiers, const QString &text) {
					const auto menu = QApplication::activePopupWidget();
					// The frame's: some boxes are not inside the window's body.
					const auto focused = menu ? menu : window.window()->focusWidget();
					const auto to = focused ? focused : &window;
					auto override = QKeyEvent(QEvent::ShortcutOverride, key, modifiers, text);
					override.ignore();
					QApplication::sendEvent(to, &override);
					if (!menu && key && !override.isAccepted()) {
						// Not those of a hidden page, as in Qt.
						for (const auto shortcut : window.findChildren<QShortcut*>()) {
							const auto owner = qobject_cast<QWidget*>(shortcut->parent());
							if (shortcut->key() == QKeySequence(QKeyCombination(modifiers, Qt::Key(key)))
								&& shortcut->isEnabled()
								&& (!owner || owner->isVisible())) {
								Q_EMIT shortcut->activated();
								return;
							}
						}
					}
					auto press = QKeyEvent(QEvent::KeyPress, key, modifiers, text);
					QApplication::sendEvent(to, &press);
				};
				QTimer::singleShot(190, &window, [&window, name] {
					const auto focused = window.window()->focusWidget();
					auto field = static_cast<Ui::InputField*>(nullptr);
					for (auto w = focused; w && !field; w = w->parentWidget()) {
						field = dynamic_cast<Ui::InputField*>(w);
					}
					const auto at = focused ? focused->mapTo(&window, QPoint()) : QPoint();
					qWarning("[keys] %s: %s at %d,%d%s '%s'",
						name.toUtf8().constData(),
						focused ? typeid(*focused).name() : "no focus",
						at.x(),
						at.y(),
						(focused && focused->hasFocus()) ? "" : " (inactive window)",
						field ? field->getLastText().toUtf8().constData() : "");
				});
				if (const auto at = name.mid(1).split(u','); (name.startsWith(u'@') || name.startsWith(u'#')) && at.size() == 2) {
					const auto point = QPoint(at[0].toInt(), at[1].toInt());
					const auto to = QPointer<QWidget>(window.childAt(point));
					if (to && name.startsWith(u'#')) {
						auto event = QContextMenuEvent(
							QContextMenuEvent::Mouse,
							to->mapFrom(&window, point),
							window.mapToGlobal(point));
						QApplication::sendEvent(to, &event);
						return;
					}
					for (const auto type : { QEvent::MouseMove, QEvent::MouseButtonPress, QEvent::MouseButtonRelease }) {
						if (to) {
							const auto button = (type == QEvent::MouseMove) ? Qt::NoButton : Qt::LeftButton;
							auto event = QMouseEvent(
								type,
								to->mapFrom(&window, point),
								window.mapToGlobal(point),
								button,
								(type == QEvent::MouseButtonRelease) ? Qt::NoButton : button,
								Qt::NoModifier);
							// As Qt does: the first one up that takes clicks.
							for (auto w = to.data(); w && type == QEvent::MouseButtonPress; w = w->parentWidget()) {
								if (w->focusPolicy() & Qt::ClickFocus) {
									w->setFocus(Qt::MouseFocusReason);
									break;
								}
							}
							QApplication::sendEvent(to, &event);
						}
					}
					return;
				}
				const auto combination = QKeySequence::fromString(name)[0];
				if (combination.key() != Qt::Key_unknown && name != name.toLower()) {
					send(combination.key(), combination.keyboardModifiers(), QString());
					return;
				}
				for (const auto ch : name) {
					send(0, Qt::NoModifier, QString(ch));
				}
			});
			delay += 200;
		}
	}
	// --resize-to WxH MS: the window's size changes while it is open.
	if (const auto i = args.indexOf(u"--resize-to"_q); i >= 0 && i + 2 < args.size()) {
		const auto size = args[i + 1].split(u'x');
		if (size.size() == 2) {
			QTimer::singleShot(args[i + 2].toInt(), &window, [&window, w = size[0].toInt(), h = size[1].toInt()] {
				window.resize(w, h);
			});
		}
	}
	// --history-scroll COUNT DELTA: scrolls the open chat, one step per frame.
	if (const auto i = args.indexOf(u"--history-scroll"_q); i >= 0 && i + 2 < args.size()) {
		for (auto step = 0; step < args[i + 1].toInt(); ++step) {
			QTimer::singleShot(2500 + step * 16, &window, [&window, delta = args[i + 2].toInt()] {
				window.debugHistoryScroll(delta);
			});
		}
	}
	// --history-pages COUNT: pages of older messages arrive for the open chat.
	if (const auto i = args.indexOf(u"--history-pages"_q); i >= 0 && i + 1 < args.size()) {
		for (auto page = 0; page < args[i + 1].toInt(); ++page) {
			QTimer::singleShot(2500 + page * 20, &window, [&window] { window.debugHistoryPage(); });
		}
	}
	if (const auto i = args.indexOf(u"--settings-click"_q); i >= 0 && i + 1 < args.size()) {
		const auto y = args[i + 1].toInt();
		QTimer::singleShot(2300, &window, [&window, y] { window.debugSettingsClick(y); });
	}
	// --field-menu WORD [N]: right-clicks WORD in the lowest visible field,
	// then clicks the menu's item number N; logs the text before and after.
	if (const auto i = args.indexOf(u"--field-menu"_q); i >= 0 && i + 1 < args.size()) {
		const auto word = args[i + 1];
		const auto pick = (i + 2 < args.size()) ? args[i + 2].toInt() : 0;
		QTimer::singleShot(2200, &window, [&window, word, pick] {
			Ui::InputField *field = nullptr;
			for (const auto w : window.findChildren<QWidget*>()) {
				const auto f = dynamic_cast<Ui::InputField*>(w);
				if (f && f->isVisible() && f->getLastText().contains(word)) {
					field = f;
				}
			}
			if (!field) {
				qWarning("[field-menu] no field with the word");
				return;
			}
			const auto edit = field->rawTextEdit();
			auto cursor = QTextCursor(edit->document());
			cursor.setPosition(int(edit->document()->toPlainText().indexOf(word)) + 1);
			const auto local = edit->cursorRect(cursor).center();
			qWarning("[field-menu] before: '%s'", field->getLastText().toUtf8().constData());
			auto event = QContextMenuEvent(QContextMenuEvent::Mouse, local, edit->viewport()->mapToGlobal(local));
			QCoreApplication::sendEvent(edit->viewport(), &event);
			if (pick <= 0) {
				return;
			}
			QTimer::singleShot(700, field, [=] {
				auto left = pick;
				for (const auto top : QApplication::topLevelWidgets()) {
					if (!dynamic_cast<Ui::PopupMenu*>(top)) {
						continue;
					}
					for (const auto w : top->findChildren<QWidget*>()) {
						const auto item = dynamic_cast<Ui::Menu::ItemBase*>(w);
						if (item && !--left) {
							item->action()->trigger();
						}
					}
				}
				qWarning("[field-menu] after: '%s'", field->getLastText().toUtf8().constData());
			});
		});
	}
	// --format-menu-test: types into the composer, selects it, opens its
	// context menu and clicks Formatting > Bold with window-system mouse
	// events; logs the field's tags (app.log) before and after.
	if (args.contains(u"--format-menu-test"_q)) {
		QTimer::singleShot(2500, &window, [&window] {
			Ui::InputField *field = nullptr;
			for (const auto w : window.findChildren<QWidget*>()) {
				const auto f = dynamic_cast<Ui::InputField*>(w);
				if (!f) continue;
				if (f->isVisible() && (!field
						|| f->mapTo(&window, QPoint()).y() > field->mapTo(&window, QPoint()).y())) {
					field = f;
				}
			}
			if (!field) {
				qWarning("[fmt-test] no field");
				return;
			}
			field->setText(u"hello world"_q);
			auto cursor = field->rawTextEdit()->textCursor();
			cursor.select(QTextCursor::Document);
			field->rawTextEdit()->setTextCursor(cursor);
			field->setFocus();
			const auto edit = field->rawTextEdit();
			const auto local = QPoint(10, edit->height() / 2);
			if (qEnvironmentVariable("FMT_TEST_KEY") == u"2"_q) {
				// No OS popups: build the menu, trigger Formatting > Bold.
				auto event = QContextMenuEvent(QContextMenuEvent::Mouse, local, edit->mapToGlobal(local));
				QCoreApplication::sendEvent(edit, &event);
				for (const auto top : QApplication::topLevelWidgets()) {
					for (const auto w : top->findChildren<QWidget*>()) {
						const auto item = dynamic_cast<Ui::Menu::ItemBase*>(w);
						if (item && item->action()->text().startsWith(u"Bold"_q)) {
							item->action()->trigger();
						}
					}
				}
				qWarning("[fmt-test] direct text after: '%s'", field->getTextWithTags().text.toUtf8().constData());
				return;
			}
			auto timer = QElapsedTimer();
			timer.start();
			{
				const auto global = edit->viewport()->mapToGlobal(local);
				const auto handle = edit->window()->windowHandle();
				const auto at = QPointF(handle->mapFromGlobal(global));
				using W = QWindowSystemInterface;
				W::handleMouseEvent<W::SynchronousDelivery>(handle, at, QPointF(global),
					Qt::MouseButtons(Qt::RightButton), Qt::RightButton, QEvent::MouseButtonPress);
				W::handleMouseEvent<W::SynchronousDelivery>(handle, at, QPointF(global),
					Qt::MouseButtons(), Qt::RightButton, QEvent::MouseButtonRelease);
				W::handleContextMenuEvent<W::SynchronousDelivery>(handle, true, at.toPoint(), global, {});
				qWarning("[fmt-test] selection after right click: %d",
					int(edit->textCursor().hasSelection()));
			}
			qWarning("[fmt-test] context menu shown in %lld ms", qint64(timer.elapsed()));
			const auto click = [](QWidget *widget, bool press) {
				const auto global = widget->mapToGlobal(widget->rect().center());
				// Like the OS: to the topmost popup window under the cursor.
				auto target = QApplication::widgetAt(global);
				const auto window = (target ? target->window() : widget->window())->windowHandle();
				const auto localPos = window->mapFromGlobal(global);
				QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
					window, QPointF(localPos), QPointF(global),
					press ? Qt::MouseButtons(Qt::LeftButton) : Qt::MouseButtons(),
					Qt::LeftButton,
					press ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease);
			};
			const auto move = [](QWidget *widget) {
				const auto global = widget->mapToGlobal(widget->rect().center());
				auto target = QApplication::widgetAt(global);
				const auto window = (target ? target->window() : widget->window())->windowHandle();
				QWindowSystemInterface::handleMouseEvent<QWindowSystemInterface::SynchronousDelivery>(
					window, QPointF(window->mapFromGlobal(global)), QPointF(global),
					Qt::MouseButtons(), Qt::NoButton, QEvent::MouseMove);
			};
			const auto find = [](const QString &prefix) -> Ui::Menu::ItemBase* {
				for (const auto top : QApplication::topLevelWidgets()) {
					if (!top->isVisible()) {
						continue;
					}
					for (const auto w : top->findChildren<QWidget*>()) {
						const auto item = dynamic_cast<Ui::Menu::ItemBase*>(w);
						if (item && item->isVisible() && item->action()->text().startsWith(prefix)) {
							return item;
						}
					}
				}
				return nullptr;
			};
			if (qEnvironmentVariable("FMT_TEST_KEY") == u"1"_q) {
				QTimer::singleShot(600, field, [=] {
					if (const auto popup = QApplication::activePopupWidget()) {
						popup->hide();
					}
					auto press = QKeyEvent(QEvent::KeyPress, Qt::Key_B, Qt::ControlModifier);
					QCoreApplication::sendEvent(field->rawTextEdit(), &press);
					qWarning("[fmt-test] key tags: %d", int(field->getTextWithTags().tags.size()));
				});
				return;
			}
			QTimer::singleShot(600, field, [=] {
				const auto formatting = find(u"Formatting"_q);
				qWarning("[fmt-test] formatting item %s", formatting ? "found" : "missing");
				if (!formatting) {
					return;
				}
				move(formatting);
				if (qEnvironmentVariable("FMT_TEST_CLICK") == u"1"_q) {
					click(formatting, true);
					click(formatting, false);
				}
				QTimer::singleShot(900, field, [=] {
					const auto bold = find(u"Bold"_q);
					qWarning("[fmt-test] bold item %s", bold ? "found" : "missing");
					if (!bold) {
						return;
					}
					move(bold);
					QTimer::singleShot(200, field, [=] {
						click(bold, true);
						click(bold, false);
						QTimer::singleShot(500, field, [=] {
							const auto result = field->getTextWithTags();
							qWarning("[fmt-test] text after: '%s'", field->getTextWithTags().text.toUtf8().constData());
							qWarning("[fmt-test] tags after: %d first=%s",
								int(result.tags.size()),
								result.tags.isEmpty() ? "" : result.tags.front().id.toUtf8().constData());
						});
					});
				});
			});
		});
	}
	if (args.contains(u"--tray-menu"_q)) {
		QTimer::singleShot(1500, &window, [&window] { window.debugTrayMenu(); });
	}
	if (const auto i = args.indexOf(u"--online"_q); i >= 0 && i + 1 < args.size()) {
		const auto chat = args[i + 1];
		QTimer::singleShot(1200, &window, [&window, chat] { window.debugOnline(chat); });
	}
	if (const auto i = args.indexOf(u"--schedule"_q); i >= 0 && i + 1 < args.size()) {
		const auto which = args[i + 1].toInt();
		QTimer::singleShot(1700, &window, [&window, which] { window.debugSchedule(which); });
	}
	if (args.contains(u"--main-menu"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showMainMenu(); });
	}
	// --main-menu-at MS: the main menu later (after background accounts).
	if (const auto i = args.indexOf(u"--main-menu-at"_q); i > 0 && i + 1 < args.size()) {
		QTimer::singleShot(args[i + 1].toInt(), &window, [&window] { window.showMainMenu(); });
	}
	if (args.contains(u"--shortcuts"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showShortcuts(); });
	}
	if (args.contains(u"--profile"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showProfile(); });
	}
	if (args.contains(u"--privacy"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showPrivacy(); });
	}
	if (args.contains(u"--blocked"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showBlocked(); });
	}
	if (args.contains(u"--new-group"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.showNewGroup(); });
	}
	if (args.contains(u"--scroll-bottom"_q)) {
		QTimer::singleShot(1100, &window, [&window] { window.debugScrollBottom(); });
	}
	if (const auto i = args.indexOf(u"--message-info"_q); i >= 0 && i + 1 < args.size()) {
		const auto id = args[i + 1];
		QTimer::singleShot(1000, &window, [&window, id] { window.debugMessageInfo(id); });
	}
	if (const auto i = args.indexOf(u"--chat-menu"_q); i >= 0 && i + 1 < args.size()) {
		const auto chat = args[i + 1];
		// --chat-menu CHAT [ACTION]: opens the menu, or runs an action in it
		// ("_" for spaces).
		auto action = (i + 2 < args.size() && !args[i + 2].startsWith(u"--"_q)) ? args[i + 2] : QString();
		action.replace(u'_', u' ');
		QTimer::singleShot(1000, &window, [&window, chat, action] { window.debugChatMenu(chat, action); });
	}
	if (const auto i = args.indexOf(u"--confirm-delete"_q); i >= 0 && i + 1 < args.size()) {
		const auto chat = args[i + 1];
		QTimer::singleShot(1000, &window, [&window, chat] { window.confirmDeleteChat(chat, u"Dorothy Vaughan"_q); });
	}
	if (const auto i = args.indexOf(u"--filter"_q); i >= 0 && i + 1 < args.size()) {
		const auto filter = args[i + 1].toInt();
		QTimer::singleShot(900, &window, [&window, filter] { window.debugFilter(filter); });
	}
	if (const auto i = args.indexOf(u"--chat-search"_q); i >= 0 && i + 1 < args.size()) {
		const auto query = args[i + 1];
		QTimer::singleShot(1200, &window, [&window, query] { window.debugChatSearch(query); });
	}
	if (args.contains(u"--poll-box"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugPollBox(); });
	}
	// --select-chats N [mute]: selects the first N, then clicks that button.
	if (const auto i = args.indexOf(u"--select-chats"_q); i >= 0 && i + 1 < args.size()) {
		const auto count = args[i + 1].toInt();
		const auto action = args.value(i + 2);
		QTimer::singleShot(1000, &window, [&window, count, action] { window.debugSelectChats(count, action); });
	}
	if (args.contains(u"--calls"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugCalls(); });
	}
	if (args.contains(u"--jump-to-date"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugJumpToDate(); });
	}
	if (args.contains(u"--starred"_q)) {
		QTimer::singleShot(1000, &window, [&window] { window.debugStarred(); });
	}
	// --message-menu [ID]: the menu of a message, the newest one without an id.
	if (const auto i = args.indexOf(u"--message-menu"_q); i >= 0) {
		const auto id = args.value(i + 1).startsWith(u"--"_q) ? QString() : args.value(i + 1);
		QTimer::singleShot(1200, &window, [&window, id] { window.debugShowMessageMenu(id); });
	}
	// --export-chat JID FILE: "Export chat" without the file dialog.
	if (const auto i = args.indexOf(u"--export-chat"_q); i >= 0 && i + 2 < args.size()) {
		QTimer::singleShot(1200, &window, [&window, chat = args[i + 1], path = args[i + 2]] {
			window.debugExportChat(chat, path);
		});
	}
	// --react ID EMOJI MS: we react to a message of the open chat, e.g. while
	// its menu is open ("" takes the reaction back).
	if (const auto i = args.indexOf(u"--react"_q); i >= 0 && i + 3 < args.size()) {
		QTimer::singleShot(args[i + 3].toInt(), &window, [&window, id = args[i + 1], emoji = args[i + 2]] {
			window.debugReact(id, emoji);
		});
	}
	if (args.contains(u"--emoji-panel"_q)) {
		QTimer::singleShot(1200, &window, [&window] { window.debugShowEmojiPanel(); });
	}
	if (const auto i = args.indexOf(u"--screenshot"_q); i > 0 && i + 1 < args.size()) {
		const auto path = args[i + 1];
		const auto delay = (i + 2 < args.size()) ? args[i + 2].toInt() : 4000;
		QTimer::singleShot(delay, &window, [&window, path] {
			// The window only: a screen grab could capture other apps.
			// Our own popups (menus) are windows of their own: drawn over it.
			const auto shell = window.shell();
			auto image = shell->grab().toImage();
			{
				auto p = QPainter(&image);
				const auto origin = shell->mapToGlobal(QPoint());
				const auto ratio = image.devicePixelRatio();
				for (const auto top : QApplication::topLevelWidgets()) {
					if (top != shell && top->isVisible() && dynamic_cast<Ui::PopupMenu*>(top)) {
						const auto shot = top->grab();
						p.drawPixmap(QRectF(QPointF(top->mapToGlobal(QPoint()) - origin), QSizeF(shot.size()) / shot.devicePixelRatio()), shot, QRectF(shot.rect()));
					}
				}
				Q_UNUSED(ratio);
			}
			image.save(path);
			for (const auto top : QApplication::topLevelWidgets()) {
				if (top->isVisible() && dynamic_cast<Window::VideoPip*>(top)) {
					top->grab().save(path + u".pip.png"_q);
				}
			}
			window.quit();
		});
	}

	const auto result = app.exec();
	Ui::Emoji::Clear();
	style::StopManager();
	return result;
}
