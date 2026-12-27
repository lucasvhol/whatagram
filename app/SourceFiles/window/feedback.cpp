#include "window/feedback.h"

#include <QtCore/QDateTime>

#include "core/application.h"

#include "ui/fade.h"
#include "ui/toast/toast.h"
#include "ui/widgets/labels.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QSettings>
#include <QtWidgets/QGraphicsOpacityEffect>
#include <QtWidgets/QWidget>

#include <algorithm>
#include <map>

namespace Window {
namespace {

constexpr int64_t kRoutineCooldownMs = 1500;
constexpr int64_t kErrorCooldownMs = 3000;
constexpr int kMediaFlushMs = 150;
constexpr int kMediaIdleMs = 12000;
constexpr size_t kMaxMediaFailures = 256;
constexpr size_t kMaxCooldowns = 128;
const auto kMediaSummary = u"media_summary"_q;

std::map<const QWidget*, FeedbackController*> &WindowRegistry() {
	static auto map = std::map<const QWidget*, FeedbackController*>();
	return map;
}

struct FallbackEntry {
	FeedbackToast toast;
	QString lastKey;
	int64_t lastShownMs = 0;
};

std::map<const QWidget*, FallbackEntry> &FallbackRegistry() {
	static auto map = std::map<const QWidget*, FallbackEntry>();
	return map;
}

int64_t DefaultDuration(FeedbackSeverity severity) {
	switch (severity) {
	case FeedbackSeverity::RoutineInfo: return 1600;
	case FeedbackSeverity::Warning: return 3000;
	case FeedbackSeverity::BlockingError: return 5000;
	}
	return 1600;
}

} // namespace

FeedbackController::FeedbackController() {
	_mediaFlush.setSingleShot(true);
	_mediaFlush.setInterval(kMediaFlushMs);
	QObject::connect(&_mediaFlush, &QTimer::timeout, &_mediaFlush, [this] {
		flushMediaSummary();
	});
	_mediaIdle.setSingleShot(true);
	_mediaIdle.setInterval(kMediaIdleMs);
	QObject::connect(&_mediaIdle, &QTimer::timeout, &_mediaIdle, [this] {
		_mediaFlush.stop();
		_failedMedia.clear();
		_mediaOverflow = _mediaHasNewFailure = false;
		flushMediaSummary();
	});
}

void FeedbackController::setToastSink(ToastSink sink) {
	_toastSink = std::move(sink);
}

void FeedbackController::setStatusSink(StatusSink sink) {
	_statusSink = std::move(sink);
}

FeedbackSeverity FeedbackController::ClassifyError(const QString &text) {
	const auto lower = text.toLower();
	if (lower.contains(u"logged out"_q)
		|| lower.contains(u"could not open"_q)
		|| lower.contains(u"failed to initialize"_q)
		|| lower.contains(u"corrupt"_q)) {
		return FeedbackSeverity::BlockingError;
	}
	return FeedbackSeverity::Warning;
}

FeedbackCategory FeedbackController::CategorizeError(const QString &text) {
	const auto lower = text.toLower();
	if (lower.contains(u"download"_q) || lower.contains(u"no longer has"_q) || lower.contains(u"no longer available"_q)) {
		return FeedbackCategory::MediaDownload;
	}
	if (lower.contains(u"offline"_q) || lower.contains(u"connected"_q) || lower.contains(u"network"_q) || lower.contains(u"logged out"_q)) {
		return FeedbackCategory::Connection;
	}
	if (lower.contains(u"sync"_q)) {
		return FeedbackCategory::Sync;
	}
	if (lower.contains(u"upload"_q) || lower.contains(u"too large"_q) || lower.contains(u"read "_q)) {
		return FeedbackCategory::MediaUpload;
	}
	return FeedbackCategory::General;
}

QString FeedbackController::CoalesceBatchErrors(const QStringList &errors) {
	QStringList unique;
	for (const auto &err : errors) {
		const auto trimmed = err.trimmed();
		if (!trimmed.isEmpty() && !unique.contains(trimmed)) {
			unique.push_back(trimmed);
		}
	}
	if (unique.isEmpty()) {
		return QString();
	}
	if (unique.size() == 1) {
		return unique.front();
	}
	return u"%1 attachments could not be prepared: %2"_q
		.arg(unique.size())
		.arg(unique.front());
}

int64_t FeedbackController::ResolveNow(int64_t nowMs) {
	return (nowMs >= 0) ? nowMs : crl::now();
}

bool FeedbackController::notify(
		const QString &text,
		FeedbackCategory category,
		FeedbackSeverity severity,
		const QString &dedupKey,
		int64_t nowMs) {
	const auto trimmed = text.trimmed();
	if (trimmed.isEmpty()) {
		return false;
	}
	const auto now = ResolveNow(nowMs);
	const auto key = QString::number(int(category))
		+ u':'
		+ (dedupKey.isEmpty() ? trimmed : dedupKey);
	const auto cooldown = (severity == FeedbackSeverity::RoutineInfo)
		? kRoutineCooldownMs
		: kErrorCooldownMs;
	// "Added", "Removed", "Added": what the user does is answered each time,
	// or the last answer would be the opposite of what was done.
	const auto answers = (category == FeedbackCategory::Action) && (key != _lastShown);
	if (const auto it = _lastShownMs.find(key); it != _lastShownMs.end()
			&& !answers
			&& (now - it->second) < cooldown) {
		return false;
	}
	std::erase_if(_lastShownMs, [=](const auto &entry) {
		return now - entry.second >= kErrorCooldownMs;
	});
	if (_lastShownMs.size() >= kMaxCooldowns) {
		const auto oldest = std::min_element(
			_lastShownMs.begin(), _lastShownMs.end(), [](const auto &a, const auto &b) {
				return a.second < b.second;
			});
		_lastShownMs.erase(oldest);
	}
	_lastShownMs[key] = now;
	_lastShown = key;
	if (_toastSink) {
		_toastSink({
			.category = category,
			.severity = severity,
			.dedupKey = key,
			.text = trimmed,
			.durationMs = DefaultDuration(severity),
		});
	}
	return true;
}

bool FeedbackController::reportError(const QString &text, int64_t nowMs) {
	return notify(
		text,
		CategorizeError(text),
		ClassifyError(text),
		QString(),
		nowMs);
}

bool FeedbackController::reportBatchErrors(const QStringList &errors, int64_t nowMs) {
	const auto summary = CoalesceBatchErrors(errors);
	if (summary.isEmpty()) {
		return false;
	}
	return notify(
		summary,
		FeedbackCategory::MediaUpload,
		FeedbackSeverity::Warning,
		u"batch_prepare:"_q + summary,
		nowMs);
}

void FeedbackController::setMediaNoticePolicy(MediaNoticePolicy policy) {
	_mediaPolicy = policy;
}

void FeedbackController::reportMediaDownloadFailed(
		const QString &chat,
		const QString &id,
		bool permanent) {
	const auto key = MediaKey{ chat, id };
	if (!_mediaPolicy.enabled) {
		return;
	} else if (permanent && _mediaPolicy.quietGone) {
		// The chat already says "no longer on your phone": no toast.
		clearMediaFailure(chat, id);
		return;
	}
	const auto it = _failedMedia.find(key);
	if (it != _failedMedia.end()) {
		if (permanent && !it->second) {
			it->second = true;
			scheduleMediaSummary(false);
		}
		return;
	}
	if (_failedMedia.size() == kMaxMediaFailures) {
		if (!_mediaOverflow) {
			_mediaOverflow = true;
			scheduleMediaSummary(true);
		}
		return;
	}
	_failedMedia.emplace(key, permanent);
	scheduleMediaSummary(true);
}

void FeedbackController::clearMediaFailure(const QString &chat, const QString &id) {
	if (_failedMedia.erase(MediaKey{ chat, id })) {
		if (_failedMedia.empty()) {
			_mediaOverflow = false;
		}
		scheduleMediaSummary(false);
	}
}

bool FeedbackController::hasMediaFailure(const QString &chat, const QString &id) const {
	return _failedMedia.contains(MediaKey{ chat, id });
}

void FeedbackController::scheduleMediaSummary(bool newFailure) {
	if (newFailure) {
		_mediaIdle.start();
		_mediaHasNewFailure = true;
	}
	if (!_mediaFlush.isActive()) {
		_mediaFlush.start();
	}
}

void FeedbackController::flushMediaSummary() {
	auto updateOnly = !std::exchange(_mediaHasNewFailure, false);
	if (!_toastSink) {
		return;
	}
	if (!updateOnly && _mediaPolicy.cooldownMs > 0) {
		// Shown recently: refresh a visible one, never pop a new one.
		const auto now = QDateTime::currentMSecsSinceEpoch();
		if (_lastMediaToastMs && now - _lastMediaToastMs < _mediaPolicy.cooldownMs) {
			updateOnly = true;
		} else {
			_lastMediaToastMs = now;
		}
	}
	const auto total = failedMediaCount();
	const auto expired = expiredMediaCount();
	auto text = QString();
	if (_mediaOverflow) {
		text = u"Could not download %1+ files. Click an item to retry."_q.arg(total);
	} else if (total == 1) {
		text = (expired == 1)
			? u"This file is no longer available on WhatsApp or on your phone."_q
			: u"Could not download the file. Click the item to retry."_q;
	} else if (total > 0 && expired == total) {
		text = u"%1 files are no longer available on WhatsApp or on your phone."_q.arg(total);
	} else if (expired > 0) {
		text = u"Could not download %1 files (%2 expired on phone)."_q.arg(total).arg(expired);
	} else if (total > 0) {
		text = u"Could not download %1 files. Click an item to retry."_q.arg(total);
	}
	_toastSink({
		.category = FeedbackCategory::MediaDownload,
		.severity = _mediaPolicy.severity,
		.dedupKey = kMediaSummary,
		.text = std::move(text),
		.durationMs = DefaultDuration(_mediaPolicy.severity),
		.updateOnly = updateOnly,
	});
}

void FeedbackController::setConnectionState(ConnectionKind kind, const QString &detail) {
	if (_connection == kind && _connectionDetail == detail) {
		return;
	}
	_connection = kind;
	_connectionDetail = detail.trimmed();
	if (kind == ConnectionKind::WaitingNetwork
		|| kind == ConnectionKind::LoggedOut
		|| kind == ConnectionKind::Failed) {
		_phoneSyncActive = false;
	}
	recomputeStatus();
}

void FeedbackController::setHistorySyncProgress(int percent) {
	if (percent < 0) {
		return;
	}
	const auto normalized = (percent >= 100) ? -1 : percent;
	if (_historySyncPercent == normalized) {
		return;
	}
	_historySyncPercent = normalized;
	recomputeStatus();
}

void FeedbackController::setOlderHistoryPending(bool pending) {
	if (_olderHistoryPending != pending) {
		_olderHistoryPending = pending;
		recomputeStatus();
	}
}

void FeedbackController::setPhoneSyncState(bool active, bool ok, const QString &text, int64_t nowMs) {
	_phoneSyncActive = active;
	_phoneSyncText = active ? text.trimmed() : QString();
	recomputeStatus();
	if (!active && !text.trimmed().isEmpty()) {
		notify(
			text,
			FeedbackCategory::Sync,
			ok ? FeedbackSeverity::RoutineInfo : FeedbackSeverity::Warning,
			ok ? u"phone_sync_success"_q : u"phone_sync_failure"_q,
			nowMs);
	}
}

void FeedbackController::recomputeStatus() {
	auto next = PersistentStatusView();
	QStringList sync;
	if (_historySyncPercent >= 0) {
		sync.push_back(u"Syncing chats… %1%"_q.arg(_historySyncPercent));
	}
	if (_phoneSyncActive) {
		sync.push_back(_phoneSyncText.isEmpty()
			? u"Syncing phone settings…"_q
			: _phoneSyncText);
	}
	if (_olderHistoryPending) {
		sync.push_back(u"Requesting older messages…"_q);
	}
	next.syncText = sync.join(u" · "_q);

	switch (_connection) {
	case ConnectionKind::LoggedOut:
		next.errorTone = true;
		next.text = u"Logged out — restart Whatagram to link again"_q;
		next.syncText.clear();
		break;
	case ConnectionKind::Failed:
		next.errorTone = true;
		next.text = _connectionDetail.isEmpty()
			? u"Connection error"_q
			: (u"Error: "_q + _connectionDetail);
		break;
	case ConnectionKind::WaitingNetwork:
		next.text = u"Waiting for network…"_q;
		break;
	case ConnectionKind::Starting:
		next.text = u"Starting…"_q;
		break;
	case ConnectionKind::Connecting:
		next.text = u"Connecting…"_q;
		break;
	case ConnectionKind::Connected:
	case ConnectionKind::Unknown:
		break;
	}
	next.visible = !next.text.isEmpty() || !next.syncText.isEmpty();
	if (next != _status) {
		_status = next;
		if (_statusSink) {
			_statusSink(_status);
		}
	}
}

PersistentStatusView FeedbackController::persistentStatus() const {
	return _status;
}

int FeedbackController::failedMediaCount() const {
	return int(_failedMedia.size());
}

int FeedbackController::expiredMediaCount() const {
	return int(std::count_if(_failedMedia.begin(), _failedMedia.end(), [](const auto &entry) {
		return entry.second;
	}));
}

void FeedbackController::Install(not_null<QWidget*> window, FeedbackController *controller) {
	WindowRegistry()[window] = controller;
}

void FeedbackController::Uninstall(not_null<QWidget*> window) {
	WindowRegistry().erase(window);
}

FeedbackController *FeedbackController::ForWidget(const QWidget *widget) {
	if (!widget) {
		return nullptr;
	}
	const auto top = widget->window();
	const auto &reg = WindowRegistry();
	if (const auto it = reg.find(top); it != reg.end()) {
		return it->second;
	}
	return nullptr;
}

namespace {

[[nodiscard]] Core::SettingsFile FeedbackSettings() {
	return Core::SettingsFile();
}

// See-through, but still easy to read.
constexpr auto kTranslucentOpacity = 0.92;

// Bottom messages ("Copied", "Downloading..."): a compact pill, built from
// lib_ui's toast so this file needs no app style sheet (the tests have none).
[[nodiscard]] const style::Toast &CompactToastStyle() {
	static const auto result = [] {
		auto toast = st::defaultToast;
		toast.style.font = style::font(style::ConvertScale(12), 0, 0);
		toast.padding = style::margins(
			style::ConvertScale(13),
			style::ConvertScale(6),
			style::ConvertScale(13),
			style::ConvertScale(7));
		toast.margin = style::margins(
			style::ConvertScale(10),
			style::ConvertScale(8),
			style::ConvertScale(10),
			style::ConvertScale(8));
		toast.minWidth = 0;
		toast.maxWidth = style::ConvertScale(320);
		toast.radius = style::ConvertScale(10);
		toast.durationFadeIn = 120;
		toast.durationFadeOut = 220;
		toast.durationSlide = 130;
		return toast;
	}();
	return result;
}
// Away from the window's edge in a corner.
constexpr auto kCornerMargin = 16;
// Clear the top bar / "Archive chat" row when anchored at the top.
constexpr auto kTopClearance = 56;

} // namespace

FeedbackPosition CurrentFeedbackPosition() {
	const auto value = FeedbackSettings().value(u"feedback/position"_q, 0).toInt();
	return FeedbackPosition(std::clamp(value, 0, int(FeedbackPosition::TopRight)));
}

void SetFeedbackPosition(FeedbackPosition position) {
	FeedbackSettings().setValue(u"feedback/position"_q, int(position));
}

bool FeedbackTranslucent() {
	return FeedbackSettings().value(u"feedback/translucent"_q, true).toBool();
}

void SetFeedbackTranslucent(bool translucent) {
	FeedbackSettings().setValue(u"feedback/translucent"_q, translucent);
}

QString FeedbackPositionName(FeedbackPosition position) {
	switch (position) {
	case FeedbackPosition::BottomCenter: return u"Bottom center"_q;
	case FeedbackPosition::BottomLeft: return u"Bottom left"_q;
	case FeedbackPosition::BottomRight: return u"Bottom right"_q;
	case FeedbackPosition::TopCenter: return u"Top center"_q;
	case FeedbackPosition::TopLeft: return u"Top left"_q;
	case FeedbackPosition::TopRight: return u"Top right"_q;
	}
	return QString();
}

FeedbackToast::FeedbackToast() {
	_hideTimer.setSingleShot(true);
	QObject::connect(&_hideTimer, &QTimer::timeout, &_hideTimer, [this] { hide(); });
}

FeedbackToast::~FeedbackToast() {
	hide();
}

void FeedbackToast::hide() {
	_hideTimer.stop();
	if (const auto active = _active.get()) {
		active->hide();
	}
	_active = {};
	_mediaLabel = nullptr;
	_host = nullptr;
}

void FeedbackToast::show(
		not_null<QWidget*> parent,
		const ToastRequest &request,
		rpl::producer<int> bottomInset) {
	const auto media = request.dedupKey == kMediaSummary;
	if (media && _mediaLabel && _active.get()) {
		if (request.text.isEmpty()) {
			hide();
			return;
		}
		if (_host == parent.get()) {
			_mediaLabel->setText(request.text);
			if (!request.updateOnly) {
				_hideTimer.start(int(request.durationMs));
			}
			return;
		}
	}
	if (request.updateOnly || request.text.isEmpty()) {
		return;
	}
	hide();
	const auto position = CurrentFeedbackPosition();
	const auto top = (position == FeedbackPosition::TopCenter)
		|| (position == FeedbackPosition::TopLeft)
		|| (position == FeedbackPosition::TopRight);
	const auto left = (position == FeedbackPosition::BottomLeft)
		|| (position == FeedbackPosition::TopLeft);
	const auto right = (position == FeedbackPosition::BottomRight)
		|| (position == FeedbackPosition::TopRight);
	auto config = Ui::Toast::Config{
		.text = TextWithEntities{ request.text },
		// A small pill: routine messages should be glanced at, not read around.
		.st = &CompactToastStyle(),
		// lib_ui slides a toast in from the side it is attached to.
		.attach = top ? RectPart::Top : RectPart::Bottom,
		.addToAttachSide = top ? rpl::single(kTopClearance) : std::move(bottomInset),
		.adaptive = true,
		.infinite = true,
	};
	if (media) {
		auto lifetime = rpl::lifetime();
		const auto style = lifetime.make_state<style::FlatLabel>(st::defaultFlatLabel);
		style->style = config.st->style;
		style->textFg = st::toastFg;
		style->palette = config.st->palette;
		auto label = object_ptr<Ui::FlatLabel>(parent.get(), request.text, *style);
		label->lifetime().add(std::move(lifetime));
		_mediaLabel = label.data();
		config.content = std::move(label);
	}
	_host = parent.get();
	_active = Ui::Toast::Show(parent, std::move(config));
	if (const auto active = _active.get()) {
		const auto widget = active->widget();
		widget->setProperty(Ui::Whatagram::kOverlayProperty, true);
		// Messages never take clicks: the interface under them still works.
		widget->setAttribute(Qt::WA_TransparentForMouseEvents);
		for (const auto child : widget->findChildren<QWidget*>()) {
			child->setAttribute(Qt::WA_TransparentForMouseEvents);
		}
		if (FeedbackTranslucent()) {
			const auto effect = new QGraphicsOpacityEffect(widget);
			effect->setOpacity(kTranslucentOpacity);
			widget->setGraphicsEffect(effect);
		}
		if (left || right) {
			// lib_ui centers a toast along its side; a corner moves it
			// sideways each time lib_ui places it (slide, resize).
			const auto host = parent.get();
			widget->geometryValue() | rpl::on_next([=](QRect r) {
				const auto x = left
					? kCornerMargin
					: (host->width() - r.width() - kCornerMargin);
				if (r.x() != x) {
					widget->move(x, r.y());
				}
			}, widget->lifetime());
		}
	}
	_hideTimer.start(int(request.durationMs));
}

void ShowFeedbackToast(
		QWidget *parent,
		const QString &text,
		FeedbackCategory category,
		FeedbackSeverity severity,
		const QString &dedupKey) {
	if (!parent || text.trimmed().isEmpty()) {
		return;
	}
	if (const auto controller = FeedbackController::ForWidget(parent)) {
		controller->notify(text, category, severity, dedupKey);
		return;
	}
	const auto top = parent->window() ? parent->window() : parent;
	auto &reg = FallbackRegistry();
	auto &entry = reg[top];
	if (entry.lastKey.isEmpty()) {
		QObject::connect(top, &QObject::destroyed, top, [top] {
			FallbackRegistry().erase(top);
		});
	}
	const auto now = crl::now();
	const auto key = QString::number(int(category)) + u':' + (dedupKey.isEmpty() ? text.trimmed() : dedupKey);
	if (entry.lastKey == key && (now - entry.lastShownMs) < kRoutineCooldownMs) {
		return;
	}
	entry.lastKey = key;
	entry.lastShownMs = now;
	entry.toast.show(top, ToastRequest{
		.category = category,
		.severity = severity,
		.dedupKey = key,
		.text = text.trimmed(),
		.durationMs = DefaultDuration(severity),
	});
}

} // namespace Window
