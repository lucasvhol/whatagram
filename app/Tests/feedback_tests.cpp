#include "window/feedback.h"
#include "core/application.h"
#include "ui/effects/animations.h"
#include "ui/main_queue_processor.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_font.h"
#include "ui/widgets/labels.h"

#include <QtCore/QStandardPaths>
#include <QtTest/QtTest>

using namespace Window;

class FeedbackTests final : public QObject {
	Q_OBJECT

private Q_SLOTS:
	void classifiesAndCategorizesErrors();
	void deduplicatesRoutineToastsWithinCooldown();
	void answersEachActionInTurn();
	void aggregatesUniqueMediaDownloadFailures();
	void aggregatesUniqueMediaDownloadFailures_data();
	void clearsMediaFailuresWhenRetried();
	void quietMediaPolicySkipsGoneAndThrottles();
	void tracksConnectionAndSyncStatesWithoutClobbering();
	void coalescesBatchAttachmentErrors();
};

void FeedbackTests::classifiesAndCategorizesErrors() {
	QCOMPARE(
		FeedbackController::ClassifyError(u"This device was logged out."_q),
		FeedbackSeverity::BlockingError);
	QCOMPARE(
		FeedbackController::ClassifyError(u"Could not save file."_q),
		FeedbackSeverity::Warning);
	QCOMPARE(
		FeedbackController::CategorizeError(u"You are offline. Try again when connected."_q),
		FeedbackCategory::Connection);
	QCOMPARE(
		FeedbackController::CategorizeError(u"Some settings could not be synced."_q),
		FeedbackCategory::Sync);
}

void FeedbackTests::deduplicatesRoutineToastsWithinCooldown() {
	FeedbackController controller;
	std::vector<ToastRequest> emitted;
	controller.setToastSink([&](const ToastRequest &req) {
		emitted.push_back(req);
	});

	QVERIFY(controller.notify(u"Link copied"_q, FeedbackCategory::Clipboard, FeedbackSeverity::RoutineInfo, QString(), 1000));
	QVERIFY(!controller.notify(u"Link copied"_q, FeedbackCategory::Clipboard, FeedbackSeverity::RoutineInfo, QString(), 1500));
	QVERIFY(controller.notify(u"Link copied"_q, FeedbackCategory::Clipboard, FeedbackSeverity::RoutineInfo, QString(), 3000));
	QCOMPARE(int(emitted.size()), 2);
}

void FeedbackTests::answersEachActionInTurn() {
	FeedbackController controller;
	auto shown = QStringList();
	controller.setToastSink([&](const ToastRequest &req) {
		shown.push_back(req.text);
	});
	const auto notify = [&](const QString &text, FeedbackCategory category, int64_t now) {
		return controller.notify(text, category, FeedbackSeverity::RoutineInfo, QString(), now);
	};
	// The last one shown is what was done last.
	QVERIFY(notify(u"Added"_q, FeedbackCategory::Action, 1000));
	QVERIFY(notify(u"Removed"_q, FeedbackCategory::Action, 1200));
	QVERIFY(notify(u"Added"_q, FeedbackCategory::Action, 1400));
	QVERIFY(!notify(u"Added"_q, FeedbackCategory::Action, 1600));
	QCOMPARE(shown, QStringList({ u"Added"_q, u"Removed"_q, u"Added"_q }));
	// What happens by itself doesn't take turns.
	QVERIFY(notify(u"Connected"_q, FeedbackCategory::Connection, 2000));
	QVERIFY(notify(u"Offline"_q, FeedbackCategory::Connection, 2200));
	QVERIFY(!notify(u"Connected"_q, FeedbackCategory::Connection, 2400));
}

void FeedbackTests::aggregatesUniqueMediaDownloadFailures_data() {
	QTest::addColumn<int>("failures");
	QTest::addColumn<QString>("textCount");
	QTest::newRow("small burst") << 15 << u"15 files"_q;
	QTest::newRow("large burst") << 100 << u"100 files"_q;
	QTest::newRow("bounded burst") << 300 << u"256+ files"_q;
}

void FeedbackTests::aggregatesUniqueMediaDownloadFailures() {
	QFETCH(int, failures);
	QFETCH(QString, textCount);
	FeedbackController controller;
	QWidget host;
	host.resize(800, 600);
	host.show();
	FeedbackToast toast;
	rpl::variable<int> bottomInset = 100;
	std::vector<ToastRequest> emitted;
	controller.setToastSink([&](const ToastRequest &req) {
		emitted.push_back(req);
		toast.show(&host, req, bottomInset.value());
	});

	for (auto i = 0; i < failures; ++i) {
		controller.reportMediaDownloadFailed(u"c1"_q, QString::number(i), false);
	}
	QVERIFY(emitted.empty());
	QTRY_COMPARE(int(emitted.size()), 1);
	QVERIFY(emitted.back().text.contains(textCount));
	QCOMPARE(controller.failedMediaCount(), std::min(failures, 256));

	const auto visibleLabels = [&] {
		QList<Ui::FlatLabel*> labels;
		for (const auto child : host.findChildren<QWidget*>()) {
			if (const auto label = dynamic_cast<Ui::FlatLabel*>(child); label && label->isVisible()) {
				labels.push_back(label);
			}
		}
		return labels;
	};
	QCOMPARE(visibleLabels().size(), 1);
	const auto label = visibleLabels().front();
	QTRY_VERIFY(label->mapTo(&host, QPoint(0, label->height())).y() <= host.height() - 100);
	const auto initialY = label->mapTo(&host, QPoint()).y();
	bottomInset = 140;
	QTRY_VERIFY(label->mapTo(&host, QPoint()).y() <= initialY - 40);

	controller.reportMediaDownloadFailed(u"c1"_q, u"0"_q, false);
	QTest::qWait(200);
	QCOMPARE(int(emitted.size()), 1);

	controller.reportMediaDownloadFailed(u"c1"_q, u"0"_q, true);
	QTRY_COMPARE(int(emitted.size()), 2);
	QCOMPARE(controller.expiredMediaCount(), 1);
	QCOMPARE(visibleLabels(), QList<Ui::FlatLabel*>({ label }));
	QCOMPARE(label->accessibilityName(), emitted.back().text);

	for (auto i = 0; i < failures; ++i) {
		controller.clearMediaFailure(u"c1"_q, QString::number(i));
	}
	QTRY_VERIFY(visibleLabels().empty());
}

void FeedbackTests::quietMediaPolicySkipsGoneAndThrottles() {
	FeedbackController controller;
	std::vector<ToastRequest> emitted;
	controller.setToastSink([&](const ToastRequest &req) { emitted.push_back(req); });
	controller.setMediaNoticePolicy({
		.enabled = true,
		.quietGone = true,
		.cooldownMs = 120 * 1000,
		.severity = FeedbackSeverity::RoutineInfo,
	});
	// Gone from the phone: never a toast.
	controller.reportMediaDownloadFailed(u"c1"_q, u"gone"_q, true);
	QTest::qWait(250);
	QVERIFY(emitted.empty());
	QCOMPARE(controller.failedMediaCount(), 0);
	// A timeout: one small notice.
	controller.reportMediaDownloadFailed(u"c1"_q, u"t1"_q, false);
	QTRY_COMPARE(int(emitted.size()), 1);
	QVERIFY(!emitted.back().updateOnly);
	QCOMPARE(emitted.back().severity, FeedbackSeverity::RoutineInfo);
	// Another within the cooldown only updates the one shown.
	controller.reportMediaDownloadFailed(u"c1"_q, u"t2"_q, false);
	QTRY_COMPARE(int(emitted.size()), 2);
	QVERIFY(emitted.back().updateOnly);
	// Turned off: nothing at all.
	controller.setMediaNoticePolicy({ .enabled = false });
	controller.reportMediaDownloadFailed(u"c1"_q, u"t3"_q, false);
	QTest::qWait(250);
	QCOMPARE(int(emitted.size()), 2);
}

void FeedbackTests::clearsMediaFailuresWhenRetried() {
	FeedbackController controller;
	std::vector<ToastRequest> emitted;
	controller.setToastSink([&](const ToastRequest &req) { emitted.push_back(req); });
	controller.reportMediaDownloadFailed(u"c1"_q, u"m1"_q, false);
	controller.reportMediaDownloadFailed(u"c2"_q, u"m1"_q, false);
	QTRY_COMPARE(int(emitted.size()), 1);
	QCOMPARE(controller.failedMediaCount(), 2);
	controller.clearMediaFailure(u"c1"_q, u"m1"_q);
	QTRY_COMPARE(int(emitted.size()), 2);
	QVERIFY(emitted.back().updateOnly);
	QVERIFY(emitted.back().text.contains(u"the file"_q));
	QCOMPARE(controller.failedMediaCount(), 1);
}

void FeedbackTests::tracksConnectionAndSyncStatesWithoutClobbering() {
	FeedbackController controller;
	std::vector<ToastRequest> toasts;
	controller.setToastSink([&](const ToastRequest &req) {
		toasts.push_back(req);
	});

	controller.setConnectionState(ConnectionKind::Connecting);
	QVERIFY(controller.persistentStatus().visible);
	QCOMPARE(controller.persistentStatus().text, u"Connecting…"_q);

	// Concurrent history sync updates show percentage cleanly.
	controller.setHistorySyncProgress(42);
	QCOMPARE(controller.persistentStatus().text, u"Connecting…"_q);
	QVERIFY(controller.persistentStatus().syncText.contains(u"42%"_q));
	controller.setOlderHistoryPending(true);
	QVERIFY(controller.persistentStatus().syncText.contains(u"older messages"_q));

	// Dropping offline keeps WaitingNetwork visible instead of losing network state to sync progress.
	controller.setConnectionState(ConnectionKind::WaitingNetwork);
	QVERIFY(controller.persistentStatus().text.contains(u"Waiting for network"_q));
	QVERIFY(controller.persistentStatus().syncText.contains(u"42%"_q));

	// Negative / stale progress values are ignored cleanly.
	controller.setHistorySyncProgress(-1);
	QVERIFY(controller.persistentStatus().syncText.contains(u"42%"_q));

	// Finishing sync + reconnecting clears the persistent bar automatically.
	controller.setHistorySyncProgress(100);
	controller.setConnectionState(ConnectionKind::Connected);
	QVERIFY(controller.persistentStatus().visible);
	controller.setOlderHistoryPending(false);
	QVERIFY(!controller.persistentStatus().visible);

	// Phone sync completion emits a routine feedback toast rather than a blocking error.
	controller.setPhoneSyncState(true, true, u"Syncing with phone…"_q, 1000);
	QVERIFY(controller.persistentStatus().visible);
	controller.setPhoneSyncState(false, true, u"Synced with your phone."_q, 2000);
	QVERIFY(!controller.persistentStatus().visible);
	QCOMPARE(int(toasts.size()), 1);
	QCOMPARE(toasts.front().severity, FeedbackSeverity::RoutineInfo);
	QCOMPARE(toasts.front().text, u"Synced with your phone."_q);
}

void FeedbackTests::coalescesBatchAttachmentErrors() {
	FeedbackController controller;
	std::vector<ToastRequest> toasts;
	controller.setToastSink([&](const ToastRequest &req) {
		toasts.push_back(req);
	});
	const auto msg = QStringList{
		u"a.bin is larger than 100 MB."_q,
		u"b.bin is larger than 100 MB."_q,
		u"a.bin is larger than 100 MB."_q,
	};
	QVERIFY(controller.reportBatchErrors(msg, 1000));
	QCOMPARE(int(toasts.size()), 1);
	QVERIFY(toasts.front().text.contains(u"2 attachments"_q));
}

int main(int argc, char **argv) {
	Core::BaseIntegration baseIntegration(argc, argv);
	base::Integration::Set(&baseIntegration);
	Core::Application application(argc, argv);
	QStandardPaths::setTestModeEnabled(true);
	Ui::MainQueueProcessor processor;
	Core::UiIntegration uiIntegration;
	Ui::Integration::Set(&uiIntegration);
	style::internal::StartFonts();
	style::StartManager(style::kScaleDefault);
	Ui::Animations::Manager animations;
	FeedbackTests tests;
	const auto result = QTest::qExec(&tests, argc, argv);
	style::StopManager();
	return result;
}
#include "feedback_tests.moc"
