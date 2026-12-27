#pragma once

#include "base/basic_types.h"
#include "base/weak_ptr.h"

#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <crl/crl_time.h>
#include <rpl/producer.h>

#include <cstdint>
#include <functional>
#include <map>

class QWidget;

namespace Ui {
class FlatLabel;
} // namespace Ui

namespace Ui::Toast {
class Instance;
} // namespace Ui::Toast

namespace Window {

enum class FeedbackSeverity {
	RoutineInfo,
	Warning,
	BlockingError,
};

enum class FeedbackCategory {
	Connection,
	Sync,
	MediaDownload,
	MediaUpload,
	Clipboard,
	Storage,
	Action,
	Update,
	General,
};

enum class ConnectionKind {
	Unknown,
	Starting,
	Connecting,
	Connected,
	WaitingNetwork,
	LoggedOut,
	Failed,
};

struct PersistentStatusView {
	bool visible = false;
	QString text;
	QString syncText;
	bool errorTone = false;

	bool operator==(const PersistentStatusView &other) const = default;
};

struct ToastRequest {
	FeedbackCategory category = FeedbackCategory::General;
	FeedbackSeverity severity = FeedbackSeverity::RoutineInfo;
	QString dedupKey;
	QString text;
	int64_t durationMs = 2000;
	bool updateOnly = false;
};

/**
 * Classifies, deduplicates, coalesces, and throttles operational user feedback
 * alongside the persistent connection/sync status model.
 */
// How failed media downloads are announced. The defaults keep the old
// behaviour; the app passes a quieter one (Data and Storage).
struct MediaNoticePolicy {
	bool enabled = true; // false: never a toast for a failed download
	bool quietGone = false; // no toast for files the phone no longer has
	int64_t cooldownMs = 0; // a new toast at most this often (updates still go)
	FeedbackSeverity severity = FeedbackSeverity::Warning;
};

class FeedbackController final {
public:
	using ToastSink = std::function<void(const ToastRequest &)>;
	using StatusSink = std::function<void(const PersistentStatusView &)>;

	FeedbackController();

	void setToastSink(ToastSink sink);
	void setStatusSink(StatusSink sink);

	[[nodiscard]] static FeedbackSeverity ClassifyError(const QString &text);
	[[nodiscard]] static FeedbackCategory CategorizeError(const QString &text);
	[[nodiscard]] static QString CoalesceBatchErrors(const QStringList &errors);

	/** Emits a toast with category cooldown deduplication (returns true if displayed). */
	bool notify(
		const QString &text,
		FeedbackCategory category = FeedbackCategory::Action,
		FeedbackSeverity severity = FeedbackSeverity::RoutineInfo,
		const QString &dedupKey = QString(),
		int64_t nowMs = -1);

	/** Routes an account/core error string through classification & cooldowns. */
	bool reportError(const QString &text, int64_t nowMs = -1);

	/** Coalesces multiple per-item upload/attachment errors into a single warning toast. */
	bool reportBatchErrors(const QStringList &errors, int64_t nowMs = -1);

	/** Schedules one summary update for the current burst of failures. */
	void setMediaNoticePolicy(MediaNoticePolicy policy);
	void reportMediaDownloadFailed(
		const QString &chat,
		const QString &id,
		bool permanent);

	/** Clears failed state once the item is cached. */
	void clearMediaFailure(const QString &chat, const QString &id);
	[[nodiscard]] bool hasMediaFailure(const QString &chat, const QString &id) const;

	void setConnectionState(ConnectionKind kind, const QString &detail = QString());
	void setHistorySyncProgress(int percent);
	void setOlderHistoryPending(bool pending);
	void setPhoneSyncState(bool active, bool ok, const QString &text, int64_t nowMs = -1);

	[[nodiscard]] PersistentStatusView persistentStatus() const;
	[[nodiscard]] int failedMediaCount() const;
	[[nodiscard]] int expiredMediaCount() const;

	static void Install(not_null<QWidget*> window, FeedbackController *controller);
	static void Uninstall(not_null<QWidget*> window);
	[[nodiscard]] static FeedbackController *ForWidget(const QWidget *widget);

private:
	struct MediaKey {
		QString chat;
		QString id;
		auto operator<=>(const MediaKey &) const = default;
	};

	[[nodiscard]] static int64_t ResolveNow(int64_t nowMs);
	void recomputeStatus();
	void scheduleMediaSummary(bool newFailure);
	void flushMediaSummary();

	ToastSink _toastSink;
	StatusSink _statusSink;
	std::map<QString, int64_t> _lastShownMs;
	QString _lastShown;
	std::map<MediaKey, bool> _failedMedia;
	QTimer _mediaFlush;
	QTimer _mediaIdle;
	bool _mediaOverflow = false;
	bool _mediaHasNewFailure = false;
	MediaNoticePolicy _mediaPolicy;
	int64_t _lastMediaToastMs = 0;
	ConnectionKind _connection = ConnectionKind::Unknown;
	QString _connectionDetail;
	int _historySyncPercent = -1;
	bool _olderHistoryPending = false;
	bool _phoneSyncActive = false;
	QString _phoneSyncText;
	PersistentStatusView _status;
};

// Where in-app messages (errors, confirmations) appear in the window, and
// whether they are see-through. Stored in settings.ini (feedback/*).
enum class FeedbackPosition {
	BottomCenter, // the default
	BottomLeft,
	BottomRight,
	TopCenter,
	TopLeft,
	TopRight,
};
[[nodiscard]] FeedbackPosition CurrentFeedbackPosition();
void SetFeedbackPosition(FeedbackPosition position);
[[nodiscard]] bool FeedbackTranslucent();
void SetFeedbackTranslucent(bool translucent);
[[nodiscard]] QString FeedbackPositionName(FeedbackPosition position);

class FeedbackToast final {
public:
	FeedbackToast();
	~FeedbackToast();
	void show(
		not_null<QWidget*> parent,
		const ToastRequest &request,
		rpl::producer<int> bottomInset = {});

private:
	void hide();

	base::weak_ptr<Ui::Toast::Instance> _active;
	QPointer<Ui::FlatLabel> _mediaLabel;
	QPointer<QWidget> _host;
	QTimer _hideTimer;
};

/**
 * Shows a bottom-anchored non-blocking toast routed through the parent window's
 * FeedbackController when installed, or a deduplicated bottom toast fallback otherwise.
 */
void ShowFeedbackToast(
	QWidget *parent,
	const QString &text,
	FeedbackCategory category = FeedbackCategory::Action,
	FeedbackSeverity severity = FeedbackSeverity::RoutineInfo,
	const QString &dedupKey = QString());

} // namespace Window
