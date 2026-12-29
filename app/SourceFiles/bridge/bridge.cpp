// SPDX-License-Identifier: GPL-3.0-or-later
#include "bridge/bridge.h"
#include "bridge/event_coalescing.h"
#include "perf/perf_probe.h"

#include "rust/cxx.h"
#include "tz-ffi/src/lib.rs.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <QtCore/QThread>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QDebug>
#include <QtCore/QMutex>
#include <QtCore/QMutexLocker>
#include <QtCore/QSettings>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtGui/QTransform>

namespace Bridge {
namespace {

const auto kStatusChat = u"status@broadcast"_q;

QString StatusSettingsGroup(const QString &owner) {
	return u"status_viewed/"_q + QString::fromLatin1(owner.toUtf8().toHex());
}

QString StatusSettingsKey(const QString &id) {
	return QString::fromLatin1(id.toUtf8().toHex());
}

// Matches tz_ffi::kind.
constexpr uint32_t kEventLink = 1;
constexpr uint32_t kEventChatsChanged = 2;
constexpr uint32_t kEventMessagesChanged = 3;
constexpr uint32_t kEventTyping = 4;
constexpr uint32_t kEventSyncProgress = 5;
constexpr uint32_t kEventError = 6;
constexpr uint32_t kEventPresence = 7;
constexpr uint32_t kEventIncoming = 8;
constexpr uint32_t kEventPicture = 9;
constexpr uint32_t kEventChatInfo = 10;
constexpr uint32_t kEventNumberChecked = 11;
constexpr uint32_t kEventMediaProgress = 12;
constexpr uint32_t kEventOpenChat = 13;
constexpr uint32_t kEventInviteLink = 14;
constexpr uint32_t kEventGroupChanged = 15;
constexpr uint32_t kEventBlockedChanged = 16;
constexpr uint32_t kEventProfile = 17;
constexpr uint32_t kEventPrivacy = 18;
constexpr uint32_t kEventCall = 19;
constexpr uint32_t kEventStickersChanged = 20;
constexpr uint32_t kEventCallVideoFrame = 21;
constexpr uint32_t kEventScheduledChanged = 22;
constexpr uint32_t kEventJoinRequests = 23;
constexpr uint32_t kEventFullPicture = 24;
constexpr uint32_t kEventSendActivity = 25;
constexpr uint32_t kEventOutgoingAck = 26;
constexpr uint32_t kEventMediaFailed = 27;
constexpr uint32_t kEventSyncStatus = 28;
constexpr uint32_t kEventProfileUpdated = 29;
constexpr uint32_t kEventIdentityChanged = 30;
constexpr uint32_t kEventBusinessProfile = 31;
constexpr uint32_t kEventOlderHistoryFinished = 32;
constexpr uint32_t kEventReaction = 33;

// Each mention's text as typed, then its JID.
rust::Vec<rust::String> FlatMentions(const std::vector<std::pair<QString, QString>> &mentions) {
	auto result = rust::Vec<rust::String>();
	for (const auto &[typed, jid] : mentions) {
		result.push_back(typed.toStdString());
		result.push_back(jid.toStdString());
	}
	return result;
}

rust::Vec<rust::String> StringVec(const QStringList &list) {
	auto result = rust::Vec<rust::String>();
	for (const auto &one : list) {
		const auto utf8 = one.toUtf8();
		result.push_back(rust::String(utf8.constData(), size_t(utf8.size())));
	}
	return result;
}

QString Q(const rust::String &s) {
	return QString::fromUtf8(s.data(), qsizetype(s.size()));
}

rust::Str R(const QByteArray &utf8) {
	return rust::Str(utf8.constData(), size_t(utf8.size()));
}

Message Convert(const tz::MessageDto &m) {
	return Message{
		.chat = Q(m.chat),
		.statusBackground = m.status_background,
		.statusTextColor = m.status_text_color,
		.statusFont = m.status_font,
		.seq = m.seq,
		.id = Q(m.id),
		.sender = Q(m.sender),
		.senderName = Q(m.sender_name),
		.senderSaved = m.sender_saved,
		.fromMe = m.from_me,
		.ts = m.ts,
		.expiresAt = m.expires_at,
		.kept = m.kept,
		.kind = Kind(m.kind),
		.text = Q(m.text),
		.status = m.status,
		.edited = m.edited,
		.forwarded = m.forwarded,
		.forwardedMany = m.forwarded_many,
		.forwardedFrom = Q(m.forwarded_from),
		.reply = m.reply_id.empty()
			? std::nullopt
			: std::make_optional(Quote{
				.id = Q(m.reply_id),
				.sender = Q(m.reply_sender),
				.senderName = Q(m.reply_sender_name),
				.fromMe = m.reply_from_me,
				.kind = Kind(m.reply_kind),
				.text = Q(m.reply_text),
			}),
		.reactions = [&] {
			auto result = std::vector<Reaction>();
			result.reserve(m.reactions.size());
			for (const auto &r : m.reactions) {
				auto senders = std::vector<QString>();
				senders.reserve(r.senders.size());
				for (const auto &sender : r.senders) {
					senders.push_back(Q(sender));
				}
				result.push_back({ Q(r.emoji), r.count, r.mine, std::move(senders) });
			}
			return result;
		}(),
		.media = (m.media_kind < 0)
			? std::nullopt
			: std::make_optional(Media{
				.kind = Kind(m.media_kind),
				.width = int(m.media_width),
				.height = int(m.media_height),
				.duration = int(m.media_duration),
				.size = int64_t(m.media_size),
				.mime = Q(m.media_mime),
				.fileName = Q(m.media_file_name),
				.thumbnail = QByteArray(
					reinterpret_cast<const char*>(m.media_thumbnail.data()),
					qsizetype(m.media_thumbnail.size())),
				.waveform = QByteArray(
					reinterpret_cast<const char*>(m.media_waveform.data()),
					qsizetype(m.media_waveform.size())),
				.cached = m.media_cached,
				.gif = m.media_gif,
				.unavailable = m.media_unavailable,
				.thumbWanted = m.media_thumb_wanted,
			}),
		.played = m.played,
		.album = Q(m.album),
		.starred = m.starred,
		.deleted = m.deleted,
		.revokedBy = Q(m.revoked_by),
		.preview = !m.has_preview
			? std::nullopt
			: std::make_optional(WebPage{
				.url = Q(m.preview_url),
				.title = Q(m.preview_title),
				.description = Q(m.preview_description),
				.thumbnail = QByteArray(
					reinterpret_cast<const char*>(m.preview_thumbnail.data()),
					qsizetype(m.preview_thumbnail.size())),
			}),
		.buttons = [&] {
			auto result = std::vector<BusinessButton>();
			const auto count = std::min({ m.button_labels.size(), m.button_kinds.size(), m.button_targets.size() });
			for (auto i = std::size_t(0); i != count; ++i) {
				result.push_back({
					.label = Q(m.button_labels[i]),
					.kind = BusinessButton::Kind(std::clamp(m.button_kinds[i], 0, 7)),
					.target = Q(m.button_targets[i]),
				});
			}
			return result;
		}(),
		.poll = !m.has_poll
			? std::nullopt
			: std::make_optional([&] {
				auto poll = Poll{ .voters = m.poll_voters, .multiple = m.poll_multiple };
				for (const auto &option : m.poll_options) {
					poll.options.push_back(Q(option));
				}
				poll.counts.assign(m.poll_counts.begin(), m.poll_counts.end());
				poll.mine.assign(m.poll_mine.begin(), m.poll_mine.end());
				return poll;
			}()),
		.card = !m.has_card
			? std::nullopt
			: std::make_optional(Card{
				.title = Q(m.card_title),
				.subtitle = Q(m.card_subtitle),
				.latitude = m.card_latitude,
				.longitude = m.card_longitude,
				.phone = Q(m.card_phone),
				.thumbnail = QByteArray(
					reinterpret_cast<const char*>(m.card_thumbnail.data()),
					qsizetype(m.card_thumbnail.size())),
			}),
		.sound = m.sound,
		.soundCached = m.sound_cached,
		.ownViewOnce = m.own_view_once,
	};
}

std::vector<Message> Convert(const rust::Vec<tz::MessageDto> &list) {
	auto result = std::vector<Message>();
	result.reserve(list.size());
	for (const auto &m : list) {
		result.push_back(Convert(m));
	}
	return result;
}

Link ParseLink(const QString &name) {
	if (name == u"qr"_q) return Link::Qr;
	if (name == u"pair_code"_q) return Link::PairCode;
	if (name == u"pair_error"_q) return Link::PairError;
	if (name == u"connecting"_q) return Link::Connecting;
	if (name == u"connected"_q) return Link::Connected;
	if (name == u"disconnected"_q) return Link::Disconnected;
	if (name == u"logged_out"_q) return Link::LoggedOut;
	if (name == u"failed"_q) return Link::Failed;
	return Link::Starting;
}

} // namespace

struct Core::Private {
	std::optional<rust::Box<tz::Core>> core;
	QThreadPool sharedMediaReads;
	QThreadPool sharedMediaStreams;
	QThreadPool pageReads;
	std::atomic<int> pageRequest = 0;
	std::atomic<int> searchRequest = 0;
	QTimer muteExpiry;
	QTimer statusExpiry;
	QString statusSettingsPath;
	StatusSnapshot statuses;
	int account = 1;
};

Core::Core() : _private(std::make_unique<Private>()) {
	_private->sharedMediaReads.setMaxThreadCount(1);
	_private->sharedMediaStreams.setMaxThreadCount(2);
	_private->pageReads.setMaxThreadCount(1);
	_private->core.emplace(tz::core_start(
		reinterpret_cast<size_t>(&Core::Wake),
		reinterpret_cast<size_t>(this)));
	_private->muteExpiry.setSingleShot(true);
	_private->muteExpiry.setTimerType(Qt::PreciseTimer);
	connect(&_private->muteExpiry, &QTimer::timeout, this, [=] {
		scheduleMuteExpiry();
		_chatsChanged.fire({});
	});
	_private->statusExpiry.setSingleShot(true);
	_private->statusExpiry.setTimerType(Qt::PreciseTimer);
	connect(&_private->statusExpiry, &QTimer::timeout, this, [=] {
		refreshStatuses(true);
	});
	Perf::Start(this);
}

Core::~Core() {
	cancelPage();
	++_private->searchRequest;
	_private->pageReads.waitForDone();
	_private->sharedMediaReads.waitForDone();
	_private->sharedMediaStreams.waitForDone();
	if (_private->core) {
		(*_private->core)->shutdown();
	}
}

void Core::runSharedMediaRead(std::function<void()> work) {
	_private->sharedMediaReads.start(std::move(work));
}

void Core::runSharedMediaStreamRead(std::function<void()> work) {
	_private->sharedMediaStreams.start(std::move(work));
}

QByteArray Core::cachedSharedThumbnail(const QString &name) const {
	const auto bytes = name.toUtf8();
	const auto data = (*_private->core)->cached_file(R(bytes));
	return QByteArray(reinterpret_cast<const char*>(data.data()), qsizetype(data.size()));
}

void Core::Wake(void *context) {
	// Called on a core thread. shutdown() in ~Core waits for a running
	// call and blocks new ones, and a queued call is dropped if `this` is
	// destroyed first.
	const auto that = static_cast<Core*>(context);
	QMetaObject::invokeMethod(that, [=] { that->drain(); }, Qt::QueuedConnection);
}

QString Core::open(
		const QString &dataDir,
		const QString &deviceName,
		bool offline,
		int account,
		const QString &accountSettings) {
	try {
		const auto dir = dataDir.toUtf8();
		const auto name = deviceName.toUtf8();
		(*_private->core)->set_twelve_hours(QLocale::system()
			.timeFormat(QLocale::ShortFormat)
			.contains(u'a', Qt::CaseInsensitive));
		(*_private->core)->open_account(R(dir), R(name), offline, uint32_t(account));
		_private->account = account;
		_private->statusSettingsPath = accountSettings.isEmpty()
			? (dataDir + u"/settings.ini"_q)
			: accountSettings;
		scheduleMuteExpiry();
		refreshStatuses(true);
		return QString();
	} catch (const rust::Error &e) {
		return QString::fromUtf8(e.what());
	}
}

void Core::backgroundReply(int account, const QString &chat, const QString &text) {
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	(*_private->core)->background_reply(uint32_t(account), R(c), R(t));
}

int Core::account() const {
	return _private->account;
}

std::vector<int> Core::openBackgroundAccounts(const QString &dataDir, const QString &deviceName, bool offline) {
	auto result = std::vector<int>();
	const auto dir = dataDir.toUtf8();
	const auto name = deviceName.toUtf8();
	for (const auto id : (*_private->core)->open_background_accounts(R(dir), R(name), offline)) {
		result.push_back(int(id));
	}
	return result;
}

rpl::producer<BackgroundIncoming> Core::backgroundIncoming() const {
	return _backgroundIncoming.events();
}

rpl::producer<int> Core::backgroundChanged() const {
	return _backgroundChanged.events();
}

int Core::backgroundUnread(int account) const {
	try {
		const auto totals = (*_private->core)->background_unread(uint32_t(account));
		return totals.empty() ? 0 : int(totals[0]);
	} catch (const rust::Error &) {
		return 0;
	}
}

std::optional<BackgroundNotification> Core::backgroundNotification(
		int account,
		const QString &chat,
		const QString &id,
		const QString &me) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		const auto m = me.toUtf8();
		const auto parts = (*_private->core)->background_notification(uint32_t(account), R(c), R(i), R(m));
		if (parts.size() < 3) {
			return std::nullopt;
		}
		return BackgroundNotification{ Q(parts[0]), Q(parts[1]), Q(parts[2]) };
	} catch (const rust::Error &e) {
		qWarning() << "background_notification:" << e.what();
		return std::nullopt;
	}
}

std::optional<BackgroundNotification> Core::backgroundReaction(
		const BackgroundIncoming &incoming,
		const QString &me) const {
	try {
		const auto c = incoming.chat.toUtf8();
		const auto i = incoming.id.toUtf8();
		const auto r = incoming.reactor.toUtf8();
		const auto m = me.toUtf8();
		const auto parts = (*_private->core)->background_reaction(uint32_t(incoming.account), R(c), R(i), R(r), R(m));
		if (parts.size() < 4) {
			return std::nullopt;
		}
		return BackgroundNotification{ Q(parts[0]), Q(parts[1]), Q(parts[3]), Q(parts[2]).toLongLong() };
	} catch (const rust::Error &e) {
		qWarning() << "background_reaction:" << e.what();
		return std::nullopt;
	}
}

void Core::scheduleMuteExpiry() {
	try {
		const auto expiry = (*_private->core)->next_mute_expiry();
		if (!expiry) {
			_private->muteExpiry.stop();
			return;
		}
		const auto now = QDateTime::currentMSecsSinceEpoch();
		const auto seconds = std::clamp<int64_t>(expiry - now / 1000, 0, 86400);
		_private->muteExpiry.start(std::max(0, int(seconds * 1000 - now % 1000)));
	} catch (const rust::Error &e) {
		qWarning() << "next_mute_expiry:" << e.what();
	}
}

void Core::drain() {
	const auto events = (*_private->core)->poll_events(1024);
	if (Perf::Enabled()) {
		auto byKind = std::map<int, int>();
		for (const auto &e : events) {
			++byKind[int(e.kind)];
		}
		Perf::NoteDrain(int(events.size()), byKind);
	}
	auto statusMetadataChanged = false;
	auto statusItemsChanged = false;
	// ZF7: merge MessagesChanged per chat, ChatsChanged once per drain.
	auto keys = std::vector<Bridge::DrainKey>();
	keys.reserve(events.size());
	for (const auto &e : events) {
		auto key = Bridge::DrainKey{
			.kind = int(e.kind),
			.coalescible = (e.account == 0 || int(e.account) == _private->account),
		};
		if (key.coalescible && e.kind == kEventMessagesChanged) {
			key.chat = Q(e.chat);
			key.ids.reserve(int(e.ids.size()));
			for (const auto &id : e.ids) {
				key.ids.push_back(Q(id));
			}
		}
		keys.push_back(std::move(key));
	}
	auto steps = Bridge::CoalesceDrain(keys, int(kEventMessagesChanged), int(kEventChatsChanged));
	for (auto &step : steps) {
		const auto &e = events[step.index];
		if (e.account != 0 && int(e.account) != _private->account) {
			// Another account, connected in the background.
			if (e.kind == kEventIncoming && !e.ids.empty()) {
				_backgroundIncoming.fire({ int(e.account), Q(e.chat), Q(e.ids[0]) });
			} else if (e.kind == kEventReaction && e.ids.size() >= 3) {
				_backgroundIncoming.fire({ int(e.account), Q(e.chat), Q(e.ids[0]), Q(e.ids[1]), Q(e.ids[2]) });
			} else if (e.kind == kEventChatsChanged || e.kind == kEventLink) {
				_backgroundChanged.fire(int(e.account));
			}
			continue;
		}
		switch (e.kind) {
		case kEventLink:
			statusMetadataChanged = true;
			_link.fire({ ParseLink(Q(e.text)), Q(e.payload) });
			break;
		case kEventChatsChanged:
			statusMetadataChanged = true;
			scheduleMuteExpiry();
			_chatsChanged.fire({});
			break;
		case kEventMessagesChanged: {
			auto &chat = keys[step.index].chat;
			statusItemsChanged |= (chat == kStatusChat);
			_messagesChanged.fire({ std::move(chat), std::move(step.ids) });
		} break;
		case kEventTyping:
			_typing.fire({ Q(e.chat), Q(e.text), e.value != 0 });
			break;
		case kEventMediaProgress: {
			const auto parts = Q(e.payload).split(u'/');
			if (!e.ids.empty() && parts.size() == 2) {
				_mediaProgress.fire({
					.chat = Q(e.chat),
					.id = Q(e.ids[0]),
					.done = parts[0].toLongLong(),
					.total = parts[1].toLongLong(),
				});
			}
		} break;
		case kEventNumberChecked:
			_numberChecked.fire({ .query = Q(e.text), .jid = Q(e.chat) });
			break;
		case kEventChatInfo: {
			auto info = ChatInfo{
				.chat = Q(e.chat),
				.about = Q(e.text),
				.myRole = int(e.value >> 8) - 1,
				.settings = int(e.value & 0xFF),
			};
			const auto payload = Q(e.payload);
			const auto split = payload.indexOf(u';');
			info.me = (split >= 0) ? payload.mid(split + 1) : QString();
			const auto roles = payload.left(split).split(u',', Qt::SkipEmptyParts);
			for (auto i = 0; i != int(e.ids.size()); ++i) {
				info.members.push_back({ Q(e.ids[i]), roles.value(i).toInt() });
			}
			_chatInfo.fire(std::move(info));
		} break;
		case kEventPicture: {
			const auto jid = Q(e.chat);
			_fullPictureCache.erase(jid);
			_pictureChanged.fire_copy(jid);
		} break;
		case kEventOpenChat:
			_openChatRequests.fire(Q(e.chat));
			break;
		case kEventInviteLink:
			_inviteLinks.fire({ Q(e.chat), Q(e.text) });
			break;
		case kEventFullPicture: {
			const auto jid = Q(e.chat);
			auto bytes = QByteArray();
			if (!e.text.empty()) {
				const auto name = Q(e.text).toUtf8();
				const auto file = (*_private->core)->cached_file(R(name));
				bytes = QByteArray(reinterpret_cast<const char*>(file.data()), qsizetype(file.size()));
			}
			if (!bytes.isEmpty()) {
				_fullPictureCache[jid] = bytes;
			}
			_fullPictures.fire({ jid, bytes });
		} break;
		case kEventJoinRequests: {
			auto requests = JoinRequests{ .chat = Q(e.chat) };
			const auto times = Q(e.payload).split(u',');
			for (auto i = 0; i != int(e.ids.size()); ++i) {
				requests.requests.emplace_back(Q(e.ids[i]), times.value(i).toLongLong());
			}
			_joinRequests.fire(std::move(requests));
		} break;
		case kEventGroupChanged:
			_groupChanged.fire(Q(e.chat));
			break;
		case kEventBusinessProfile: {
			auto rows = std::vector<std::pair<QString, QString>>();
			for (const auto &line : e.ids) {
				const auto text = Q(line);
				const auto tab = text.indexOf(u'\t');
				if (tab > 0) {
					rows.emplace_back(text.left(tab), text.mid(tab + 1));
				}
			}
			_businessProfile.fire({ Q(e.chat), std::move(rows) });
		} break;
		case kEventIdentityChanged:
			_identityChanged.fire({ Q(e.chat), Q(e.payload) });
			break;
		case kEventBlockedChanged:
			_blockedChanged.fire({});
			break;
		case kEventStickersChanged:
			_stickersChanged.fire({});
			break;
		case kEventCallVideoFrame:
			_callVideoFrames.fire({});
			break;
		case kEventScheduledChanged:
			_scheduledChanges.fire(Q(e.chat));
			break;
		case kEventCall: {
			const auto muted = (e.value < 0);
			const auto bits = (e.ids.size() > 1) ? Q(e.ids[1]).toInt() : 0;
			auto participants = QStringList();
			for (auto i = size_t(3); i < e.ids.size(); ++i) {
				participants.push_back(Q(e.ids[i]));
			}
			_calls.fire({
				.id = e.ids.empty() ? QString() : Q(e.ids[0]),
				.peer = Q(e.chat),
				.state = Q(e.text),
				.video = e.flag,
				.muted = muted,
				.since = muted ? (-e.value - 1) : e.value,
				.reason = Q(e.payload),
				.camera = (bits & 1) != 0,
				.peerVideo = (bits & 2) != 0,
				.videoRequested = (bits & 4) != 0,
				.caller = (e.ids.size() > 2) ? Q(e.ids[2]) : QString(),
				.participants = std::move(participants),
			});
		} break;
		case kEventProfile: {
			if (e.value != _profileRevision) {
				break;
			}
			const auto jid = Q(e.chat);
			const auto name = Q(e.text);
			if (_cachedProfile.jid != jid) {
				const auto last = cachedProfile();
				_cachedProfile = (last.jid == jid) ? last : Profile{ .jid = jid };
			}
			// Before there is a connection the answer can lack the name: the
			// one we remember stays.
			if (!name.isEmpty()) {
				_cachedProfile.name = name;
			}
			if (e.flag) {
				_cachedProfile.about = Q(e.payload);
			}
			rememberProfile();
			_profile.fire_copy(_cachedProfile);
		} break;
		case kEventProfileUpdated: {
			const auto field = ProfileField(e.value);
			const auto value = Q(e.text);
			if (field != ProfileField::Photo) {
				// A snapshot requested during a write may contain intermediate values.
				++_profileRevision;
				if (e.flag) {
					auto &cached = (field == ProfileField::Name)
						? _cachedProfile.name
						: _cachedProfile.about;
					cached = value;
					rememberProfile();
					_profile.fire_copy(_cachedProfile);
				}
			}
			_profileUpdates.fire({ field, value, Q(e.payload) });
		} break;
		case kEventPrivacy: {
			auto values = std::map<QString, QString>();
			for (const auto &pair : e.ids) {
				const auto text = Q(pair);
				const auto split = text.indexOf(u'=');
				if (split > 0) {
					values[text.left(split)] = text.mid(split + 1);
				}
			}
			_privacy.fire(std::move(values));
		} break;
		case kEventSendActivity:
			_sendActivity.fire_copy(e.flag);
			break;
		case kEventIncoming:
			if (!e.ids.empty()) {
				_incoming.fire({ Q(e.chat), Q(e.ids[0]) });
			}
			break;
		case kEventReaction:
			if (e.ids.size() >= 3) {
				_incoming.fire({ Q(e.chat), Q(e.ids[0]), Q(e.ids[1]), Q(e.ids[2]) });
			}
			break;
		case kEventOutgoingAck:
			if (!e.ids.empty()) {
				_outgoingAcks.fire({ Q(e.chat), Q(e.ids[0]), e.flag });
			}
			break;
		case kEventPresence:
			_presence.fire({ Q(e.chat), e.flag, e.value });
			break;
		case kEventSyncProgress:
			_syncProgress.fire(int(e.value));
			break;
		case kEventMediaFailed:
			if (!e.ids.empty()) {
				_mediaFailed.fire({ Q(e.chat), Q(e.ids[0]), e.flag });
			}
			break;
		case kEventSyncStatus:
			_syncStatus.fire({ Q(e.payload), e.flag, e.value != 0, Q(e.text) });
			break;
		case kEventOlderHistoryFinished:
			_olderHistoryFinished.fire({
				Q(e.chat),
				Q(e.payload).toLongLong(),
				static_cast<RemoteHistoryState>(e.value),
				e.flag,
			});
			break;
		case kEventError:
			_errors.fire(Q(e.text));
			break;
		}
	}
	if (statusItemsChanged || statusMetadataChanged) {
		refreshStatuses(statusItemsChanged);
	}
}

rpl::producer<LinkUpdate> Core::linkUpdates() const {
	return _link.events();
}

rpl::producer<> Core::chatsChanged() const {
	return _chatsChanged.events();
}

rpl::producer<MessagesChanged> Core::messagesChanged() const {
	return _messagesChanged.events();
}

rpl::producer<Typing> Core::typing() const {
	return _typing.events();
}

rpl::producer<QString> Core::pictureChanged() const {
	return _pictureChanged.events();
}

void Core::cancelTransfer(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->cancel_transfer(R(c), R(i));
}

rpl::producer<MediaProgress> Core::mediaProgress() const {
	return _mediaProgress.events();
}

void Core::setEphemeral(const QString &chat, int secs) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_ephemeral(R(c), uint32_t(std::max(secs, 0)));
}

void Core::setRecording(const QString &chat, bool recording) {
	if (chat.isEmpty()) {
		return; // no chat open
	}
	const auto c = chat.toUtf8();
	(*_private->core)->set_recording(R(c), recording);
}

void Core::markPlayed(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->mark_played(R(c), R(i));
}

void Core::retry(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->retry(R(c), R(i));
}

void Core::setDraft(
		const QString &chat,
		const QString &text,
		const QString &replyTo,
		const QString &suppressedPreview) {
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	const auto r = replyTo.toUtf8();
	const auto s = suppressedPreview.toUtf8();
	(*_private->core)->set_draft(R(c), R(t), R(r), R(s));
}

std::vector<Core::Receipt> Core::messageReceipts(const QString &chat, const QString &id) const {
	auto result = std::vector<Receipt>();
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		const auto flat = (*_private->core)->message_receipts(R(c), R(i));
		for (auto k = 0; k + 3 < int(flat.size()); k += 4) {
			result.push_back({
				Q(flat[k]),
				Q(flat[k + 1]).toLongLong(),
				Q(flat[k + 2]).toLongLong(),
				Q(flat[k + 3]).toLongLong(),
			});
		}
	} catch (const rust::Error &e) {
		qWarning() << "message_receipts:" << e.what();
	}
	return result;
}

Core::ReceiptSummary Core::receiptSummary(const QString &chat, const QString &id) const {
	auto result = ReceiptSummary();
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		const auto flat = (*_private->core)->message_receipt_summary(R(c), R(i));
		if (flat.size() >= 7) {
			result.isGroup = (flat[0] != 0);
			result.membershipKnown = (flat[1] != 0);
			result.applicableRecipients = int(flat[2]);
			result.deliveredCount = int(flat[3]);
			result.readCount = int(flat[4]);
			result.playedCount = int(flat[5]);
			result.aggregateStatus = flat[6];
		}
	} catch (const rust::Error &e) {
		qWarning() << "message_receipt_summary:" << e.what();
	}
	return result;
}

std::vector<QString> Core::searchInChat(const QString &chat, const QString &query, int limit) const {
	auto result = std::vector<QString>();
	try {
		const auto c = chat.toUtf8();
		const auto q = query.toUtf8();
		for (const auto &id : (*_private->core)->search_in_chat(R(c), R(q), limit)) {
			result.push_back(Q(id));
		}
	} catch (const rust::Error &e) {
		qWarning() << "search_in_chat:" << e.what();
	}
	return result;
}

std::vector<Core::Reactor> Core::reactors(const QString &chat, const QStringList &ids) const {
	auto result = std::vector<Reactor>();
	try {
		const auto c = chat.toUtf8();
		auto list = rust::Vec<rust::String>();
		for (const auto &id : ids) {
			const auto i = id.toUtf8();
			list.push_back(rust::String(i.constData(), size_t(i.size())));
		}
		const auto flat = (*_private->core)->reactors(R(c), std::move(list));
		for (auto k = 0; k + 3 < int(flat.size()); k += 4) {
			result.push_back({ Q(flat[k]), Q(flat[k + 1]), Q(flat[k + 2]) == u"1"_q, Q(flat[k + 3]) });
		}
	} catch (const rust::Error &e) {
		qWarning() << "reactors:" << e.what();
	}
	return result;
}

QString Core::bubbleOf(const QString &chat, const QString &id) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		return Q((*_private->core)->bubble_of(R(c), R(i)));
	} catch (const rust::Error &e) {
		qWarning() << "bubble_of:" << e.what();
		return id;
	}
}

Draft Core::draft(const QString &chat) const {
	try {
		const auto c = chat.toUtf8();
		const auto parts = (*_private->core)->draft(R(c));
		if (parts.size() >= 2) {
			return {
				Q(parts[0]),
				Q(parts[1]),
				parts.size() >= 3 ? Q(parts[2]) : QString(),
			};
		}
	} catch (const rust::Error &e) {
		qWarning() << "draft:" << e.what();
	}
	return {};
}

std::vector<Contact> Core::contacts() const {
	auto result = std::vector<Contact>();
	try {
		for (const auto &c : (*_private->core)->contacts()) {
			result.push_back({ Q(c.jid), Q(c.name) });
		}
	} catch (const rust::Error &e) {
		qWarning() << "contacts:" << e.what();
	}
	return result;
}

void Core::checkNumber(const QString &phone) {
	const auto p = phone.toUtf8();
	(*_private->core)->check_number(R(p));
}

rpl::producer<NumberCheck> Core::numberChecked() const {
	return _numberChecked.events();
}

void Core::fetchChatInfo(const QString &chat) {
	if (chat.isEmpty()) {
		return; // no chat open
	}
	const auto c = chat.toUtf8();
	(*_private->core)->fetch_chat_info(R(c));
}

rpl::producer<ChatInfo> Core::chatInfo() const {
	return _chatInfo.events();
}

void Core::createGroup(const QString &name, const QStringList &members) {
	const auto n = name.toUtf8();
	(*_private->core)->create_group(R(n), StringVec(members));
}

void Core::setGroupSubject(const QString &chat, const QString &subject) {
	const auto c = chat.toUtf8();
	const auto s = subject.toUtf8();
	(*_private->core)->set_group_subject(R(c), R(s));
}

void Core::setGroupDescription(const QString &chat, const QString &text) {
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	(*_private->core)->set_group_description(R(c), R(t));
}

void Core::changeGroupMembers(const QString &chat, const QStringList &members, MemberChange change) {
	const auto c = chat.toUtf8();
	(*_private->core)->change_group_members(R(c), StringVec(members), uint32_t(change));
}

void Core::setGroupSetting(const QString &chat, int setting, bool on) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_group_setting(R(c), setting, on);
}

void Core::groupInviteLink(const QString &chat, bool reset) {
	const auto c = chat.toUtf8();
	(*_private->core)->group_invite_link(R(c), reset);
}

void Core::channelOp(const QString &chat, ChannelOp op, const QString &name, const QString &description) {
	const auto c = chat.toUtf8();
	const auto n = name.toUtf8();
	const auto d = description.toUtf8();
	(*_private->core)->channel_op(R(c), uint8_t(op), R(n), R(d));
}

QString Core::channelAbout(const QString &chat) const {
	const auto c = chat.toUtf8();
	return Q((*_private->core)->channel_about(R(c)));
}

int64_t Core::channelFollowers(const QString &chat) const {
	const auto c = chat.toUtf8();
	return (*_private->core)->channel_followers(R(c));
}

int Core::channelRole(const QString &chat) const {
	const auto c = chat.toUtf8();
	return int((*_private->core)->channel_role(R(c)));
}

void Core::leaveGroup(const QString &chat) {
	const auto c = chat.toUtf8();
	(*_private->core)->leave_group(R(c));
}

void Core::joinGroup(const QString &link) {
	const auto l = link.toUtf8();
	(*_private->core)->join_group(R(l));
}

void Core::setGroupPhoto(const QString &chat, const QByteArray &jpeg) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_group_photo(
		R(c),
		rust::Slice<const uint8_t>(reinterpret_cast<const uint8_t*>(jpeg.constData()), size_t(jpeg.size())));
}

rpl::producer<QString> Core::openChatRequests() const {
	return _openChatRequests.events();
}

void Core::setLocalPinned(const QString &chat, bool pinned) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_local_pin(R(c), pinned);
}

void Core::setChatPrivacy(const QString &chat, int flags) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_chat_privacy(R(c), int64_t(flags));
}

int Core::chatPrivacy(const QString &chat) const {
	try {
		const auto c = chat.toUtf8();
		return int((*_private->core)->chat_privacy(R(c)));
	} catch (const rust::Error &e) {
		qWarning() << "chat_privacy:" << e.what();
		return 0;
	}
}

void Core::syncWithPhone() {
	(*_private->core)->sync_with_phone();
}

void Core::requestFullHistory() {
	(*_private->core)->request_full_history();
}

void Core::setDeepHistory(bool on) {
	(*_private->core)->set_deep_history(on);
}

void Core::refreshDeepHistoryStatus() {
	(*_private->core)->deep_history_status();
}

void Core::refreshFullHistoryStatus() {
	(*_private->core)->full_history_status();
}

void Core::fetchFullPicture(const QString &jid) {
	const auto j = jid.toUtf8();
	(*_private->core)->fetch_full_picture(R(j));
}

QByteArray Core::cachedFullPicture(const QString &jid) const {
	if (const auto it = _fullPictureCache.find(jid); it != _fullPictureCache.end()) {
		return it->second;
	}
	return {};
}

// The last name and about seen, so Settings and the main menu show them
// at once after a restart instead of a placeholder until the fetch ends.
void Core::rememberProfile() {
	auto settings = QSettings(_private->statusSettingsPath, QSettings::IniFormat);
	const auto remember = [&](const QString &key, const QString &value) {
		// Asked for often, changed rarely: the file is only written then.
		if (!settings.contains(key) || settings.value(key).toString() != value) {
			settings.setValue(key, value);
		}
	};
	remember(u"profile/jid"_q, _cachedProfile.jid);
	remember(u"profile/name"_q, _cachedProfile.name);
	remember(u"profile/about"_q, _cachedProfile.about);
}

Profile Core::cachedProfile() const {
	auto out = _cachedProfile;
	if (out.jid.isEmpty()) {
		out.jid = myJid();
	}
	if (out.name.isEmpty() && out.about.isEmpty()) {
		const auto settings = QSettings(_private->statusSettingsPath, QSettings::IniFormat);
		if (settings.value(u"profile/jid"_q).toString() == out.jid) {
			out.name = settings.value(u"profile/name"_q).toString();
			out.about = settings.value(u"profile/about"_q).toString();
		}
	}
	return out;
}

rpl::producer<FullPicture> Core::fullPictures() const {
	return _fullPictures.events();
}

rpl::producer<JoinRequests> Core::joinRequests() const {
	return _joinRequests.events();
}

void Core::fetchJoinRequests(const QString &chat) {
	const auto c = chat.toUtf8();
	(*_private->core)->join_requests(R(c));
}

void Core::answerJoinRequests(const QString &chat, const QStringList &members, bool approve) {
	const auto c = chat.toUtf8();
	(*_private->core)->answer_join_requests(R(c), StringVec(members), approve);
}

rpl::producer<InviteLink> Core::inviteLinks() const {
	return _inviteLinks.events();
}

rpl::producer<QString> Core::groupChanged() const {
	return _groupChanged.events();
}

rpl::producer<std::pair<QString, QString>> Core::identityChanged() const {
	return _identityChanged.events();
}

bool Core::fetchProfile() {
	return (*_private->core)->fetch_profile(_profileRevision);
}

bool Core::setProfileName(const QString &name) {
	const auto n = name.toUtf8();
	return (*_private->core)->set_profile_name(R(n));
}

bool Core::setAbout(const QString &text) {
	const auto t = text.toUtf8();
	return (*_private->core)->set_about(R(t));
}

bool Core::setProfilePhoto(const QByteArray &jpeg) {
	return (*_private->core)->set_profile_photo(
		rust::Slice<const uint8_t>(reinterpret_cast<const uint8_t*>(jpeg.constData()), size_t(jpeg.size())));
}

rpl::producer<Profile> Core::profile() const {
	return _profile.events();
}

rpl::producer<ProfileUpdate> Core::profileUpdates() const {
	return _profileUpdates.events();
}

void Core::fetchPrivacy() {
	(*_private->core)->fetch_privacy();
}

void Core::setPrivacy(const QString &category, const QString &value) {
	const auto c = category.toUtf8();
	const auto v = value.toUtf8();
	(*_private->core)->set_privacy(R(c), R(v));
}

void Core::setDefaultTimer(int secs) {
	(*_private->core)->set_default_timer(uint32_t(std::max(secs, 0)));
}

rpl::producer<std::map<QString, QString>> Core::privacy() const {
	return _privacy.events();
}

void Core::logout() {
	(*_private->core)->logout();
}

void Core::startCall(const QString &peer, bool video) {
	const auto p = peer.toUtf8();
	(*_private->core)->start_call(R(p), video);
}

void Core::acceptCall() {
	(*_private->core)->accept_call();
}

void Core::rejectCall() {
	(*_private->core)->reject_call();
}

void Core::endCall() {
	(*_private->core)->end_call();
}

void Core::setCallMuted(bool muted) {
	(*_private->core)->set_call_muted(muted);
}

void Core::setCallVideo(bool on) {
	(*_private->core)->set_call_video(on);
}

void Core::pushCameraFrame(const QImage &image) {
	const auto rgba = (image.format() == QImage::Format_RGBA8888)
		? image
		: image.convertToFormat(QImage::Format_RGBA8888);
	if (rgba.isNull()) {
		return;
	}
	const auto w = rgba.width();
	const auto h = rgba.height();
	if (rgba.bytesPerLine() == w * 4) {
		(*_private->core)->push_camera_frame(
			uint32_t(w),
			uint32_t(h),
			rust::Slice<const uint8_t>(rgba.constBits(), size_t(w) * h * 4));
		return;
	}
	auto packed = QByteArray();
	packed.reserve(w * h * 4);
	for (auto y = 0; y != h; ++y) {
		packed.append(reinterpret_cast<const char*>(rgba.constScanLine(y)), w * 4);
	}
	(*_private->core)->push_camera_frame(
		uint32_t(w),
		uint32_t(h),
		rust::Slice<const uint8_t>(reinterpret_cast<const uint8_t*>(packed.constData()), size_t(packed.size())));
}

std::vector<std::pair<QString, QImage>> Core::takeCallVideoFrames() {
	auto result = std::vector<std::pair<QString, QImage>>();
	for (const auto &frame : (*_private->core)->take_call_video_frames()) {
		const auto w = int(frame.width);
		const auto h = int(frame.height);
		if (!w || !h || frame.rgba.size() < size_t(w) * h * 4) {
			continue;
		}
		auto image = QImage(w, h, QImage::Format_RGBA8888);
		for (auto y = 0; y != h; ++y) {
			memcpy(image.scanLine(y), frame.rgba.data() + size_t(y) * w * 4, size_t(w) * 4);
		}
		if (frame.orientation & 3) {
			image = image.transformed(QTransform().rotate(90. * (frame.orientation & 3)));
		}
		result.emplace_back(Q(frame.sender), std::move(image));
	}
	return result;
}

std::vector<std::pair<int64_t, QString>> Core::editHistory(const QString &chat, const QString &id) const {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	auto result = std::vector<std::pair<int64_t, QString>>();
	for (const auto &line : (*_private->core)->edit_history(R(c), R(i))) {
		const auto text = Q(line);
		const auto tab = text.indexOf(u'\t');
		if (tab > 0) {
			result.emplace_back(text.left(tab).toLongLong(), text.mid(tab + 1));
		}
	}
	return result;
}

QString RemoveAllData(const QString &dataDir) {
	try {
		tz::remove_all_data(R(QDir::toNativeSeparators(dataDir).toUtf8()));
		return QString();
	} catch (const rust::Error &e) {
		return QString::fromUtf8(e.what());
	}
}

bool IsExecutableName(const QString &name) {
	return tz::is_executable_name(R(name.toUtf8()));
}

void MarkFromInternet(const QString &path) {
	tz::mark_from_internet(R(QDir::toNativeSeparators(path).toUtf8()));
}

std::optional<QString> NewerReleaseTag(const QString &current, const QByteArray &json) {
	try {
		return Q(tz::newer_release_tag(R(current.toUtf8()), rust::Slice<const uint8_t>(
			reinterpret_cast<const uint8_t*>(json.constData()), size_t(json.size()))));
	} catch (const rust::Error &) {
		return std::nullopt;
	}
}

std::optional<ReleaseUpdate> ParseReleaseUpdate(const QString &current, const QByteArray &json) {
	try {
		const auto dto = tz::release_update_info(R(current.toUtf8()), rust::Slice<const uint8_t>(
			reinterpret_cast<const uint8_t*>(json.constData()), size_t(json.size())));
		return ReleaseUpdate{
			.tag = Q(dto.tag),
			.setupName = Q(dto.setup_name),
			.setupUrl = Q(dto.setup_url),
			.checksumsUrl = Q(dto.checksums_url),
			.notes = Q(dto.notes),
		};
	} catch (const rust::Error &) {
		return std::nullopt;
	}
}

std::optional<QString> ExpectedAssetSha256(const QByteArray &checksumsJson, const QString &assetName) {
	try {
		return Q(tz::expected_asset_sha256(
			rust::Slice<const uint8_t>(
				reinterpret_cast<const uint8_t*>(checksumsJson.constData()),
				size_t(checksumsJson.size())),
			R(assetName.toUtf8())));
	} catch (const rust::Error &) {
		return std::nullopt;
	}
}

void Core::setSyncGroupReads(bool on) {
	(*_private->core)->set_sync_group_reads(on);
}

void Core::setArrivalDownloads(uint32_t mask) {
	(*_private->core)->set_arrival_downloads(mask);
}

void Core::cleanOldMedia() {
	(*_private->core)->clean_old_media();
}

void Core::querySendActivity() {
	(*_private->core)->query_send_activity();
}

void Core::cancelFailed(const QString &chat, const QString &id) {
	(*_private->core)->cancel_failed(R(chat.toUtf8()), R(id.toUtf8()));
}

rpl::producer<bool> Core::sendActivity() const {
	return _sendActivity.events();
}

void Core::setPrivateGroupReads(bool on) {
	(*_private->core)->set_private_group_reads(on);
}

void Core::setKeepDeleted(int mode) {
	(*_private->core)->set_keep_deleted(uint8_t(std::clamp(mode, 0, 3)));
}

void Core::setKeepDeletedStatus(bool on) {
	(*_private->core)->set_keep_deleted_status(on);
}

bool Core::mentionsMe(const QString &chat, const QString &id) const {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	return (*_private->core)->mentions_me(R(c), R(i));
}

void Core::fetchBusinessProfile(const QString &jid) {
	const auto j = jid.toUtf8();
	(*_private->core)->fetch_business_profile(R(j));
}

rpl::producer<BusinessProfile> Core::businessProfile() const {
	return _businessProfile.events();
}

rpl::producer<> Core::callVideoFrames() const {
	return _callVideoFrames.events();
}

rpl::producer<CallState> Core::calls() const {
	return _calls.events();
}

void Core::setBlocked(const QString &jid, bool blocked) {
	const auto j = jid.toUtf8();
	(*_private->core)->set_blocked(R(j), blocked);
}

QStringList Core::blocklist() const {
	auto result = QStringList();
	try {
		for (const auto &jid : (*_private->core)->blocklist()) {
			result.push_back(Q(jid));
		}
	} catch (const rust::Error &e) {
		qWarning() << "blocklist:" << e.what();
	}
	return result;
}

std::array<int, 4> Core::sharedCounts(const QString &chat) const {
	auto result = std::array<int, 4>{};
	try {
		const auto c = chat.toUtf8();
		const auto counts = (*_private->core)->shared_counts(R(c));
		for (auto i = 0; i != 4 && i < int(counts.size()); ++i) {
			result[i] = int(counts[i]);
		}
	} catch (const rust::Error &e) {
		qWarning() << "shared_counts:" << e.what();
	}
	return result;
}

std::array<int, 8> Core::sharedCategoryCounts(const QString &chat) const {
	auto result = std::array<int, 8>{};
	try {
		const auto c = chat.toUtf8();
		const auto counts = (*_private->core)->shared_category_counts(R(c));
		for (auto i = 0; i != 8 && i < int(counts.size()); ++i) {
			result[i] = int(counts[i]);
		}
	} catch (const rust::Error &e) {
		qWarning() << "shared_category_counts:" << e.what();
	}
	return result;
}

SharedPage Core::sharedMediaPage(
		const QString &chat,
		SharedCategory category,
		std::optional<Anchor> cursor,
		int limit,
		bool newestFirst,
		const QString &query) const {
	auto out = SharedPage();
	try {
		const auto c = chat.toUtf8();
		const auto q = query.toUtf8();
		const auto page = (*_private->core)->shared_media_page(
			R(c),
			int64_t(category),
			cursor.has_value(),
			cursor ? cursor->ts : 0,
			cursor ? cursor->seq : 0,
			limit,
			newestFirst,
			R(q));
		for (const auto &id : page.ids) {
			out.ids.push_back(Q(id));
		}
		out.hasMore = page.has_more;
		out.nextCursor = Anchor{ page.next_ts, page.next_seq };
	} catch (const rust::Error &e) {
		qWarning() << "shared_media_page:" << e.what();
	}
	return out;
}

QList<bool> Core::sharedMediaDays(
		const QString &chat,
		SharedCategory category,
		const std::vector<int64_t> &bounds,
		const QString &query) const {
	auto result = QList<bool>();
	try {
		const auto c = chat.toUtf8();
		const auto q = query.toUtf8();
		auto range = rust::Vec<int64_t>();
		range.reserve(bounds.size());
		for (const auto value : bounds) {
			range.push_back(value);
		}
		for (const auto flag : (*_private->core)->shared_media_days(
				R(c), int64_t(category), std::move(range), R(q))) {
			result.push_back(flag != 0);
		}
	} catch (const rust::Error &e) {
		qWarning() << "shared_media_days:" << e.what();
	}
	return result;
}

std::vector<SharedMonth> Core::sharedMediaMonths(
		const QString &chat,
		SharedCategory category) const {
	auto out = std::vector<SharedMonth>();
	try {
		const auto c = chat.toUtf8();
		for (const auto &m : (*_private->core)->shared_media_months(R(c), int64_t(category))) {
			out.push_back(SharedMonth{
				.year = m.year,
				.month = int(m.month),
				.count = m.count,
				.anchor = Anchor{ m.anchor_ts, m.anchor_seq },
			});
		}
	} catch (const rust::Error &e) {
		qWarning() << "shared_media_months:" << e.what();
	}
	return out;
}

std::vector<SharedItem> Core::sharedMediaItems(
		const QString &chat,
		SharedCategory category,
		const QStringList &ids) const {
	try {
		const auto c = chat.toUtf8();
		auto list = rust::Vec<rust::String>();
		for (const auto &id : ids) {
			const auto bytes = id.toUtf8();
			list.push_back(rust::String(bytes.constData(), size_t(bytes.size())));
		}
		const auto rows = (*_private->core)->shared_media_items(R(c), int64_t(category), std::move(list));
		auto result = std::vector<SharedItem>();
		result.reserve(rows.size());
		for (const auto &row : rows) {
			result.push_back({
				.id = Q(row.id),
				.anchor = { row.ts, row.seq },
				.kind = Kind(row.kind),
				.fromMe = row.from_me,
				.sender = Q(row.sender),
				.senderName = Q(row.sender_name),
				.text = Q(row.text),
				.linkTitle = Q(row.link_title),
				.linkUrl = Q(row.link_url),
				.linkDescription = Q(row.link_description),
				.canExport = row.can_export,
				.cachedThumbnail = Q(row.cached_thumbnail),
				.media = (row.media_kind < 0) ? std::nullopt : std::make_optional(Media{
					.kind = Kind(row.media_kind),
					.duration = int(row.media_duration),
					.size = int64_t(row.media_size),
					.mime = Q(row.media_mime),
					.fileName = Q(row.media_file_name),
					.thumbnail = QByteArray(
						reinterpret_cast<const char*>(row.media_thumbnail.data()),
						qsizetype(row.media_thumbnail.size())),
					.cached = row.media_cached,
					.gif = row.media_gif,
					.unavailable = row.media_unavailable,
					.thumbWanted = row.media_thumb_wanted,
				}),
			});
		}
		return result;
	} catch (const rust::Error &e) {
		qWarning() << "shared_media_items:" << e.what();
		return {};
	}
}

QStringList Core::chatMediaWindow(
		const QString &chat,
		uint32_t categoryMask,
		std::optional<Anchor> center,
		int before,
		int after) const {
	auto result = QStringList();
	try {
		const auto c = chat.toUtf8();
		for (const auto &id : (*_private->core)->chat_media_window(
				R(c),
				categoryMask,
				center.has_value(),
				center ? center->ts : 0,
				center ? center->seq : 0,
				before,
				after)) {
			result.push_back(Q(id));
		}
	} catch (const rust::Error &e) {
		qWarning() << "chat_media_window:" << e.what();
	}
	return result;
}

std::vector<Core::CommunityGroup> Core::communityGroups() const {
	auto result = std::vector<CommunityGroup>();
	try {
		for (const auto &row : (*_private->core)->communities()) {
			const auto f = Q(row).split(QChar(0x1f));
			if (f.size() < 7) {
				continue;
			}
			const auto flags = f[4].toLongLong();
			result.push_back({
				.community = f[0],
				.communityName = f[1],
				.group = f[2],
				.subject = f[3],
				.announcements = (flags & 1) != 0,
				.general = (flags & 2) != 0,
				.members = f[5].toLongLong(),
				.joined = (f[6] == u"1"_q),
				.subgroupsKnown = (f.size() < 8) || (f[7] == u"1"_q),
				.communityDescription = (f.size() > 8) ? f[8] : QString(),
				.communityMembers = (f.size() > 9) ? f[9].toLongLong() : -1,
			});
		}
	} catch (const rust::Error &e) {
		qWarning() << "communities:" << e.what();
	}
	return result;
}

std::vector<Core::Label> Core::labels() const {
	auto result = std::vector<Label>();
	try {
		for (const auto &row : (*_private->core)->labels()) {
			const auto f = Q(row).split(QChar(0x1f));
			if (f.size() >= 4) {
				result.push_back({
					f[0],
					f[1],
					f[2].toInt(),
					f[3].toInt(),
					(f.size() >= 5) ? f[4].toInt() : 0,
				});
			}
		}
	} catch (const rust::Error &e) {
		qWarning() << "labels:" << e.what();
	}
	return result;
}

bool Core::phoneDisabledLinkPreviews() const {
	return (*_private->core)->link_previews_disabled();
}

QStringList Core::favoriteChats() const {
	auto result = QStringList();
	try {
		for (const auto &chat : (*_private->core)->favorite_chats()) {
			result.push_back(Q(chat));
		}
	} catch (const rust::Error &e) {
		qWarning() << "favorite_chats:" << e.what();
	}
	return result;
}

QStringList Core::labelChats(const QString &label) const {
	auto result = QStringList();
	try {
		const auto l = label.toUtf8();
		for (const auto &chat : (*_private->core)->label_chats(R(l))) {
			result.push_back(Q(chat));
		}
	} catch (const rust::Error &e) {
		qWarning() << "label_chats:" << e.what();
	}
	return result;
}

std::pair<QString, QString> Core::communityOf(const QString &group) const {
	try {
		const auto g = group.toUtf8();
		const auto row = (*_private->core)->community_of(R(g));
		if (row.size() >= 2) {
			return { Q(row[0]), Q(row[1]) };
		}
	} catch (const rust::Error &e) {
		qWarning() << "community_of:" << e.what();
	}
	return {};
}

void Core::setEchoSuppression(bool on) {
	(*_private->core)->set_echo_suppression(on);
}

void Core::setCallDevices(const QByteArray &input, const QByteArray &output) {
	(*_private->core)->set_call_devices(R(input), R(output));
}

void Core::createCommunity(const QString &name) {
	const auto n = name.toUtf8();
	(*_private->core)->create_community(R(n));
}

void Core::createCommunityGroup(const QString &community, const QString &name) {
	const auto c = community.toUtf8();
	const auto n = name.toUtf8();
	(*_private->core)->create_community_group(R(c), R(n));
}

void Core::linkCommunityGroup(const QString &community, const QString &group, bool link) {
	const auto c = community.toUtf8();
	const auto g = group.toUtf8();
	(*_private->core)->link_community_group(R(c), R(g), link);
}

void Core::setFavoriteChat(const QString &chat, bool favorite) {
	const auto id = chat.toUtf8();
	(*_private->core)->set_favorite_chat(R(id), favorite);
}

void Core::setChatLabel(const QString &chat, const QString &label, bool on) {
	const auto c = chat.toUtf8();
	const auto l = label.toUtf8();
	(*_private->core)->set_chat_label(R(c), R(l), on);
}

int Core::communitiesStatus() const {
	return (*_private->core)->communities_status();
}

void Core::refreshCommunities() {
	(*_private->core)->refresh_communities();
}

std::optional<Core::CommunitySummary> Core::communitySummary(const QString &jid) const {
	try {
		const auto j = jid.toUtf8();
		const auto f = (*_private->core)->community_summary(R(j));
		if (f.size() < 6) {
			return std::nullopt;
		}
		return CommunitySummary{
			.name = Q(f[0]),
			.description = Q(f[1]),
			.members = Q(f[2]).toLongLong(),
			.groupsJoined = Q(f[3]).toInt(),
			.groupsTotal = Q(f[4]).toInt(),
			.announcements = Q(f[5]),
		};
	} catch (const rust::Error &e) {
		qWarning() << "community_summary:" << e.what();
	}
	return std::nullopt;
}

std::map<QString, Core::CommunityBadge> Core::communityBadges() const {
	auto result = std::map<QString, CommunityBadge>();
	try {
		for (const auto &row : (*_private->core)->community_badges()) {
			const auto f = Q(row).split(QChar(0x1f));
			if (f.size() >= 3) {
				result[f[0]] = { .communityName = f[1], .announcements = (f[2] == u"1"_q) };
			}
		}
	} catch (const rust::Error &e) {
		qWarning() << "community_badges:" << e.what();
	}
	return result;
}

void Core::joinCommunityGroup(const QString &community, const QString &group) {
	const auto c = community.toUtf8();
	const auto g = group.toUtf8();
	(*_private->core)->join_community_group(R(c), R(g));
}

void Core::previewCommunityGroup(const QString &community, const QString &group) {
	const auto c = community.toUtf8();
	const auto g = group.toUtf8();
	(*_private->core)->preview_community_group(R(c), R(g));
}

QStringList Core::commonGroups(const QString &jid) const {
	auto result = QStringList();
	try {
		const auto j = jid.toUtf8();
		for (const auto &id : (*_private->core)->common_groups(R(j))) {
			result.push_back(Q(id));
		}
	} catch (const rust::Error &e) {
		qWarning() << "common_groups:" << e.what();
	}
	return result;
}

bool Core::isBlocked(const QString &jid) const {
	return blocklist().contains(jid);
}

rpl::producer<> Core::blockedChanged() const {
	return _blockedChanged.events();
}

std::optional<Core::GroupState> Core::groupState(const QString &chat) const {
	try {
		const auto c = chat.toUtf8();
		const auto state = (*_private->core)->group_state(R(c));
		if (state.size() == 2) {
			return GroupState{ int(state[0]), int(state[1]) };
		}
	} catch (const rust::Error &e) {
		qWarning() << "group_state:" << e.what();
	}
	return std::nullopt;
}

void Core::fetchPicture(const QString &jid) {
	const auto j = jid.toUtf8();
	(*_private->core)->fetch_picture(R(j));
}

QByteArray Core::pictureBytes(const QString &jid) const {
	if (auto full = cachedFullPicture(jid); !full.isEmpty()) {
		return full;
	}
	return storedPictureBytes(jid);
}

QByteArray Core::storedPictureBytes(const QString &jid) const {
	const auto j = jid.toUtf8();
	const auto bytes = (*_private->core)->picture_bytes(R(j));
	return QByteArray(reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size()));
}

rpl::producer<Incoming> Core::incoming() const {
	return _incoming.events();
}

rpl::producer<OutgoingAck> Core::outgoingAcks() const {
	return _outgoingAcks.events();
}

rpl::producer<Presence> Core::presence() const {
	return _presence.events();
}

rpl::producer<int> Core::syncProgress() const {
	return _syncProgress.events();
}

rpl::producer<MediaFailed> Core::mediaFailed() const {
	return _mediaFailed.events();
}

rpl::producer<SyncStatus> Core::syncStatus() const {
	return _syncStatus.events();
}

rpl::producer<OlderHistoryFinished> Core::olderHistoryFinished() const {
	return _olderHistoryFinished.events();
}

rpl::producer<QString> Core::errors() const {
	return _errors.events();
}

[[nodiscard]] static Chat ToChat(const tz::ChatDto &c) {
	return Chat{
		.id = Q(c.id),
		.title = Q(c.title),
		.kind = c.kind,
		.lastTs = c.last_ts,
		.unread = c.unread,
		.pinned = c.pinned,
		.muted = c.muted,
		.mutedUntil = c.muted_until,
		.syncedMutedUntil = c.synced_muted_until,
		.localMutedUntil = c.local_muted_until,
		.lastText = Q(c.last_text),
		.lastKind = c.last_kind,
		.lastFromMe = c.last_from_me,
		.lastStatus = c.last_status,
		.lastSender = Q(c.last_sender),
		.draft = Q(c.draft),
		.ephemeral = c.ephemeral,
		.markedUnread = c.marked_unread,
		.localPinned = c.local_pinned,
		.verified = c.verified,
		.archived = c.archived,
		.reactionEmoji = Q(c.reaction_emoji),
		.reactionSender = Q(c.reaction_sender),
		.reactionKind = c.reaction_kind,
		.reactionText = Q(c.reaction_text),
	};
}

std::vector<Chat> Core::chats(bool archived, int offset, int limit) const {
	auto result = std::vector<Chat>();
	try {
		const auto list = (*_private->core)->chat_list(archived, offset, limit);
		result.reserve(list.size());
		for (const auto &c : list) {
			result.push_back(withNames(ToChat(c)));
		}
	} catch (const rust::Error &e) {
		qWarning() << "chat_list:" << e.what();
	}
	return result;
}

Core::ArchiveSummary Core::archiveSummary() const {
	try {
		const auto v = (*_private->core)->archive_summary();
		return { int(v[0]), int(v[1]) };
	} catch (const rust::Error &e) {
		qWarning() << "archive_summary:" << e.what();
		return {};
	}
}

std::optional<Chat> Core::chat(const QString &id) const {
	try {
		const auto bytes = id.toUtf8();
		auto list = (*_private->core)->chat_by_id(R(bytes));
		if (list.empty() && _lockedVisible) {
			list = (*_private->core)->locked_chat_by_id(R(bytes));
		}
		if (!list.empty()) {
			return withNames(ToChat(list.front()));
		}
	} catch (const rust::Error &e) {
		qWarning() << "chat_by_id:" << e.what();
	}
	return std::nullopt;
}

Core::ArchiveSummary Core::lockedSummary() const {
	try {
		const auto v = (*_private->core)->locked_summary();
		return { int(v[0]), int(v[1]) };
	} catch (const rust::Error &e) {
		qWarning() << "locked_summary:" << e.what();
		return {};
	}
}

std::vector<Chat> Core::lockedChats() const {
	auto result = std::vector<Chat>();
	if (!_lockedVisible) {
		return result;
	}
	try {
		const auto list = (*_private->core)->locked_chat_list(0, 10000);
		result.reserve(list.size());
		for (const auto &c : list) {
			result.push_back(withNames(ToChat(c)));
		}
	} catch (const rust::Error &e) {
		qWarning() << "locked_chat_list:" << e.what();
	}
	return result;
}

void Core::setLockedVisible(bool visible) {
	_lockedVisible = visible;
}

bool Core::lockedVisible() const {
	return _lockedVisible;
}

bool Core::chatLocked(const QString &chat) const {
	if (chat.isEmpty()) {
		return false;
	}
	try {
		return !(*_private->core)->locked_chat_by_id(R(chat.toUtf8())).empty();
	} catch (const rust::Error &e) {
		qWarning() << "locked_chat_by_id:" << e.what();
		return false;
	}
}

void Core::report(const QString &chat, const QString &message) {
	(*_private->core)->report(R(chat.toUtf8()), R(message.toUtf8()));
}

void Core::setLocked(const QString &chat, bool locked) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_locked(R(c), locked);
}

UnreadTotals Core::unreadTotals(bool messages) const {
	try {
		const auto v = (*_private->core)->unread_totals(messages);
		return { int(v[0]), int(v[1]) };
	} catch (const rust::Error &e) {
		qWarning() << "unread_totals:" << e.what();
		return {};
	}
}

bool Core::chatMuted(const QString &id) const {
	try {
		const auto chat = id.toUtf8();
		return (*_private->core)->chat_muted(R(chat));
	} catch (const rust::Error &e) {
		qWarning() << "chat_muted:" << e.what();
		return false;
	}
}

void Core::forward(const QString &chat, const QString &id, const QStringList &to) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->forward(R(c), R(i), StringVec(to));
}

void Core::forwardAlbum(const QString &chat, const QStringList &ids, const QStringList &to) {
	const auto c = chat.toUtf8();
	(*_private->core)->forward_album(R(c), StringVec(ids), StringVec(to));
}

void Core::sendMedia(const QString &chat, const OutgoingMedia &media, const QString &replyTo) {
	const auto c = chat.toUtf8();
	const auto name = media.fileName.toUtf8();
	const auto mime = media.mime.toUtf8();
	const auto caption = media.caption.toUtf8();
	const auto reply = replyTo.toUtf8();
	const auto slice = [](const QByteArray &data) {
		return rust::Slice<const uint8_t>(
			reinterpret_cast<const uint8_t*>(data.constData()),
			size_t(data.size()));
	};
	(*_private->core)->send_media(
		R(c),
		int64_t(media.kind),
		slice(media.bytes),
		R(name),
		R(mime),
		uint32_t(media.width),
		uint32_t(media.height),
		slice(media.thumbnail),
		uint32_t(media.duration),
		slice(media.waveform),
		R(caption),
		FlatMentions(media.mentions),
		R(reply),
		media.viewOnce);
}

namespace {

// QIODevice over the core's chunked, encrypted cache file.
//
// Unbuffered, with its own read position: Qt Multimedia's FFmpeg backend
// reads and seeks from its demuxer thread, and a buffered QIODevice reading
// at pos() inside readData() hands back bytes from the wrong offset once
// QIODevice has read ahead, so ogg/opus voice notes failed as invalid data.
class MediaStreamDevice final : public QIODevice {
public:
	explicit MediaStreamDevice(rust::Box<tz::MediaStream> stream, bool arriving = false)
	: _stream(std::move(stream))
	, _cachedSize(qint64(_stream->size()))
	, _arriving(arriving) {
		open(QIODevice::ReadOnly | QIODevice::Unbuffered);
	}

	// Thread-safe: a waiting read returns an error at once.
	void stop() {
		_stopped = true;
	}

	bool isSequential() const override {
		return false;
	}

	qint64 size() const override {
		return _cachedSize;
	}

	qint64 pos() const override {
		QMutexLocker lock(&_mutex);
		return _pos;
	}

	bool seek(qint64 position) override {
		if (position < 0 || position > _cachedSize) {
			return false;
		}
		QIODevice::seek(position);
		QMutexLocker lock(&_mutex);
		_pos = position;
		return true;
	}

	bool atEnd() const override {
		QMutexLocker lock(&_mutex);
		return _pos >= _cachedSize;
	}

	qint64 bytesAvailable() const override {
		QMutexLocker lock(&_mutex);
		return std::max<qint64>(_cachedSize - _pos, 0);
	}

protected:
	qint64 readData(char *data, qint64 maxSize) override {
		if (maxSize <= 0) {
			return 0;
		}
		QMutexLocker lock(&_mutex);
		const auto left = _cachedSize - _pos;
		if (left <= 0) {
			return 0;
		}
		try {
			// A download reports its own end or failure; this is for one
			// that hangs.
			constexpr auto kGiveUpMs = 120000;
			constexpr auto kPollMs = 40;
			for (auto waited = 0; _arriving && !_stream->ready(uint64_t(_pos)); waited += kPollMs) {
				if (_stopped || waited >= kGiveUpMs) {
					return -1;
				}
				lock.unlock();
				QThread::msleep(kPollMs);
				lock.relock();
			}
			const auto chunk = _stream->read_at(uint64_t(_pos), size_t(std::min(maxSize, left)));
			std::memcpy(data, chunk.data(), chunk.size());
			_pos += qint64(chunk.size());
			return qint64(chunk.size());
		} catch (const rust::Error &e) {
			qWarning() << "media stream:" << e.what();
			return -1;
		}
	}

	qint64 writeData(const char *, qint64) override {
		return -1;
	}

private:
	mutable QMutex _mutex;
	rust::Box<tz::MediaStream> _stream;
	qint64 _cachedSize = 0;
	qint64 _pos = 0;
	const bool _arriving = false;
	std::atomic<bool> _stopped = false;
};

} // namespace

void StopStream(QIODevice *stream) {
	if (const auto device = dynamic_cast<MediaStreamDevice*>(stream)) {
		device->stop();
	}
}

std::unique_ptr<QIODevice> Core::openArrivingStream(const QString &chat, const QString &id) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		return std::make_unique<MediaStreamDevice>((*_private->core)->open_arriving_stream(R(c), R(i)), true);
	} catch (const rust::Error &) {
		return nullptr; // it plays once it is downloaded
	}
}

std::unique_ptr<QIODevice> Core::openMediaStream(
		const QString &chat,
		const QString &id,
		bool forExport) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		return std::make_unique<MediaStreamDevice>((*_private->core)->open_media_stream(R(c), R(i), forExport));
	} catch (const rust::Error &e) {
		qWarning() << "open_media_stream:" << e.what();
		return nullptr;
	}
}

void Core::scheduleMessage(
		const QString &chat,
		int64_t at,
		const QString &text,
		const QString &replyTo,
		const std::vector<std::pair<QString, QString>> &mentions,
		const std::vector<OutgoingMedia> &files) {
	const auto bytes = [](const QByteArray &data) {
		auto result = rust::Vec<uint8_t>();
		result.reserve(size_t(data.size()));
		for (const auto byte : data) {
			result.push_back(uint8_t(byte));
		}
		return result;
	};
	auto list = rust::Vec<tz::OutgoingMediaDto>();
	for (const auto &media : files) {
		list.push_back(tz::OutgoingMediaDto{
			.kind = int64_t(media.kind),
			.bytes = bytes(media.bytes),
			.file_name = rust::String(media.fileName.toStdString()),
			.mime = rust::String(media.mime.toStdString()),
			.width = uint32_t(media.width),
			.height = uint32_t(media.height),
			.thumbnail = bytes(media.thumbnail),
			.duration_secs = uint32_t(media.duration),
			.caption = rust::String(media.caption.toStdString()),
			.mentions = FlatMentions(media.mentions),
		});
	}
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	const auto r = replyTo.toUtf8();
	(*_private->core)->schedule_message(R(c), at, R(t), R(r), FlatMentions(mentions), std::move(list));
}

std::vector<ScheduledEntry> Core::scheduled(const QString &chat) const {
	auto result = std::vector<ScheduledEntry>();
	const auto c = chat.toUtf8();
	try {
		for (const auto &entry : (*_private->core)->scheduled(R(c))) {
			result.push_back({
				.sid = entry.sid,
				.at = entry.at,
				.text = Q(entry.text),
				.kind = entry.kind,
				.files = entry.files,
			});
		}
	} catch (const std::exception &e) {
		qWarning("scheduled: %s", e.what());
	}
	return result;
}

std::pair<int64_t, int64_t> Core::mediaUsage() const {
	const auto v = (*_private->core)->media_usage();
	return (v.size() == 2) ? std::make_pair(v[0], v[1]) : std::make_pair(int64_t(0), int64_t(0));
}

std::vector<Core::StorageCategoryUsage> Core::mediaBreakdown() const {
	const auto raw = (*_private->core)->media_breakdown();
	auto result = std::vector<StorageCategoryUsage>();
	result.reserve(raw.size());
	for (const auto &entry : raw) {
		result.push_back({
			.category = entry.category,
			.files = entry.files,
			.bytes = entry.bytes,
			.clearableFiles = entry.clearable_files,
			.clearableBytes = entry.clearable_bytes,
		});
	}
	return result;
}

std::pair<int64_t, int64_t> Core::cleanMedia(int days) {
	const auto v = (*_private->core)->clean_media(uint32_t(std::max(days, 0)));
	return (v.size() == 2) ? std::make_pair(v[0], v[1]) : std::make_pair(int64_t(0), int64_t(0));
}

std::pair<int64_t, int64_t> Core::cleanMediaCategories(int days, uint32_t categoryMask) {
	const auto v = (*_private->core)->clean_media_categories(
		uint32_t(std::max(days, 0)),
		categoryMask);
	return (v.size() == 2) ? std::make_pair(v[0], v[1]) : std::make_pair(int64_t(0), int64_t(0));
}

void Core::cancelScheduled(int64_t sid) {
	(*_private->core)->cancel_scheduled(sid);
}

void Core::sendScheduledNow(int64_t sid) {
	(*_private->core)->send_scheduled_now(sid);
}

rpl::producer<QString> Core::scheduledChanges() const {
	return _scheduledChanges.events();
}

void Core::sendAlbum(const QString &chat, const std::vector<OutgoingMedia> &items, const QString &replyTo) {
	const auto bytes = [](const QByteArray &data) {
		auto result = rust::Vec<uint8_t>();
		result.reserve(size_t(data.size()));
		for (const auto byte : data) {
			result.push_back(uint8_t(byte));
		}
		return result;
	};
	auto list = rust::Vec<tz::OutgoingMediaDto>();
	list.reserve(items.size());
	for (const auto &media : items) {
		list.push_back(tz::OutgoingMediaDto{
			.kind = int64_t(media.kind),
			.bytes = bytes(media.bytes),
			.file_name = rust::String(media.fileName.toStdString()),
			.mime = rust::String(media.mime.toStdString()),
			.width = uint32_t(media.width),
			.height = uint32_t(media.height),
			.thumbnail = bytes(media.thumbnail),
			.duration_secs = uint32_t(media.duration),
			.caption = rust::String(media.caption.toStdString()),
			.mentions = FlatMentions(media.mentions),
		});
	}
	const auto c = chat.toUtf8();
	const auto r = replyTo.toUtf8();
	(*_private->core)->send_album(R(c), std::move(list), R(r));
}

namespace {

std::vector<SearchHit> ConvertHits(const rust::Vec<tz::SearchHitDto> &hits) {
	auto result = std::vector<SearchHit>();
	for (const auto &h : hits) {
		result.push_back({
			.chat = Q(h.chat),
			.chatTitle = Q(h.chat_title),
			.id = Q(h.id),
			.seq = h.seq,
			.ts = h.ts,
			.fromMe = h.from_me,
			.sender = Q(h.sender),
			.senderName = Q(h.sender_name),
			.text = Q(h.text),
		});
	}
	return result;
}

} // namespace

void Core::pinMessage(const QString &chat, const QString &id, int secs) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->pin_message(R(c), R(i), uint32_t(std::max(secs, 0)));
}

std::vector<Message> Core::pinnedMessages(const QString &chat) const {
	try {
		const auto c = chat.toUtf8();
		return Convert((*_private->core)->pinned_messages(R(c)));
	} catch (const rust::Error &e) {
		qWarning() << "pinned_messages:" << e.what();
		return {};
	}
}

void Core::pairWithCode(const QString &phone) {
	const auto p = phone.toUtf8();
	(*_private->core)->pair_with_code(R(p));
}

void Core::cancelPairCode() {
	(*_private->core)->cancel_pair_code();
}

void Core::sendContact(const QString &chat, const QString &jid, const QString &name) {
	const auto c = chat.toUtf8();
	const auto j = jid.toUtf8();
	const auto n = name.toUtf8();
	(*_private->core)->send_contact(R(c), R(j), R(n));
}

void Core::sendLocation(const QString &chat, double latitude, double longitude, const QString &name, const QString &address) {
	const auto c = chat.toUtf8();
	const auto n = name.toUtf8();
	const auto a = address.toUtf8();
	(*_private->core)->send_location(R(c), latitude, longitude, R(n), R(a));
}

void Core::buttonReply(const QString &chat, const QString &id, int index, int row) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->button_reply(R(c), R(i), uint32_t(std::max(index, 0)), row);
}

std::vector<ListRow> Core::listRows(const QString &chat, const QString &id, int index) const {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	auto result = std::vector<ListRow>();
	for (const auto &line : (*_private->core)->list_rows(R(c), R(i), uint32_t(std::max(index, 0)))) {
		const auto parts = Q(line).split(u'\t');
		if (parts.size() >= 3) {
			result.push_back({ .section = parts[0], .title = parts[1], .description = parts[2] });
		}
	}
	return result;
}

void Core::pollVote(const QString &chat, const QString &id, const QStringList &options) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	auto list = rust::Vec<rust::String>();
	for (const auto &option : options) {
		list.push_back(rust::String(option.toStdString()));
	}
	(*_private->core)->poll_vote(R(c), R(i), std::move(list));
}

void Core::createPoll(const QString &chat, const QString &question, const QStringList &options, bool multiple) {
	const auto c = chat.toUtf8();
	const auto q = question.toUtf8();
	auto list = rust::Vec<rust::String>();
	for (const auto &option : options) {
		list.push_back(rust::String(option.toStdString()));
	}
	(*_private->core)->create_poll(R(c), R(q), std::move(list), multiple);
}

void Core::createEvent(const QString &chat, const QString &name, const QString &description, const QString &location, int64_t start) {
	const auto c = chat.toUtf8();
	const auto n = name.toUtf8();
	const auto d = description.toUtf8();
	const auto l = location.toUtf8();
	(*_private->core)->create_event(R(c), R(n), R(d), R(l), start);
}

void Core::markUnread(const QString &chat, bool unread) {
	const auto c = chat.toUtf8();
	(*_private->core)->mark_unread(R(c), unread);
}

void Core::clearChat(const QString &chat) {
	const auto c = chat.toUtf8();
	(*_private->core)->clear_chat(R(c));
}

void Core::deleteChat(const QString &chat) {
	const auto c = chat.toUtf8();
	(*_private->core)->delete_chat(R(c));
}

void Core::star(const QString &chat, const QString &id, bool starred) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->star(R(c), R(i), starred);
}

std::vector<SearchHit> Core::starredMessages(int limit) const {
	try {
		return ConvertHits((*_private->core)->starred_messages(limit));
	} catch (const rust::Error &e) {
		qWarning() << "starred_messages:" << e.what();
		return {};
	}
}

std::vector<SearchHit> Core::callMessages(bool missed, int limit) const {
	try {
		return ConvertHits((*_private->core)->call_messages(missed, limit));
	} catch (const rust::Error &e) {
		qWarning() << "call_messages:" << e.what();
		return {};
	}
}

void Core::searchMessages(
		const QString &query,
		int limit,
		std::function<void(std::vector<SearchHit>)> done) {
	const auto id = ++_private->searchRequest;
	runSharedMediaRead([=, this] {
		if (_private->searchRequest.load() != id) {
			return;
		}
		auto hits = std::make_shared<std::vector<SearchHit>>(readSearch(query, limit));
		QMetaObject::invokeMethod(this, [=, this] {
			if (_private->searchRequest.load() == id) {
				done(std::move(*hits));
			}
		}, Qt::QueuedConnection);
	});
}

std::vector<SearchHit> Core::readSearch(const QString &query, int limit) const {
	auto result = std::vector<SearchHit>();
	try {
		const auto q = query.toUtf8();
		for (const auto &h : (*_private->core)->search_messages(R(q), limit)) {
			result.push_back({
				.chat = Q(h.chat),
				.chatTitle = Q(h.chat_title),
				.id = Q(h.id),
				.seq = h.seq,
				.ts = h.ts,
				.fromMe = h.from_me,
				.sender = Q(h.sender),
				.senderName = Q(h.sender_name),
				.text = Q(h.text),
			});
		}
	} catch (const rust::Error &e) {
		qWarning() << "search_messages:" << e.what();
	}
	return result;
}

std::vector<Sticker> Core::recentStickers() const {
	auto result = std::vector<Sticker>();
	try {
		for (const auto &s : (*_private->core)->recent_stickers()) {
			result.push_back({ Q(s.chat), Q(s.id), s.cached, s.favorite });
		}
	} catch (const rust::Error &e) {
		qWarning() << "recent_stickers:" << e.what();
	}
	return result;
}

void Core::setFavoriteSticker(const QString &chat, const QString &id, bool favorite) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->set_favorite_sticker(R(c), R(i), favorite);
}

QString Core::stickerSoundPath(const QString &chat, const QString &id) const {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	return Q((*_private->core)->sticker_sound_path(R(c), R(i)));
}

bool Core::stickerIsFavorite(const QString &chat, const QString &id) const {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	return (*_private->core)->sticker_is_favorite(R(c), R(i));
}

std::vector<Sticker> Core::favoriteStickers() const {
	auto result = std::vector<Sticker>();
	try {
		for (const auto &s : (*_private->core)->favorite_stickers()) {
			result.push_back({ Q(s.chat), Q(s.id), s.cached, true });
		}
	} catch (const rust::Error &e) {
		qWarning() << "favorite_stickers:" << e.what();
	}
	return result;
}

rpl::producer<> Core::stickersChanged() const {
	return _stickersChanged.events();
}

void Core::sendSticker(const QString &chat, const Sticker &sticker, const QString &replyTo) {
	const auto c = chat.toUtf8();
	const auto fc = sticker.chat.toUtf8();
	const auto fi = sticker.id.toUtf8();
	const auto r = replyTo.toUtf8();
	(*_private->core)->send_sticker(R(c), R(fc), R(fi), R(r));
}

void Core::downloadThumb(const QString &chat, const QString &id) {
	if (chat.isEmpty() || id.isEmpty()) {
		return;
	}
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->download_thumb(R(c), R(i));
}

void Core::downloadMedia(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->download_media(R(c), R(i));
}

void Core::prefetchMedia(const QString &chat, const QStringList &ids) {
	if (ids.isEmpty()) {
		return;
	}
	const auto c = chat.toUtf8();
	auto list = rust::Vec<rust::String>();
	list.reserve(size_t(ids.size()));
	for (const auto &id : ids) {
		const auto bytes = id.toUtf8();
		list.push_back(rust::String(bytes.constData(), size_t(bytes.size())));
	}
	(*_private->core)->prefetch_media(R(c), std::move(list));
}

QByteArray Core::mediaBytes(const QString &chat, const QString &id) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		const auto bytes = (*_private->core)->media_bytes(R(c), R(i));
		return QByteArray(reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size()));
	} catch (const rust::Error &e) {
		qWarning() << "media_bytes:" << e.what();
		return {};
	}
}

QString Core::openMedia(const QString &chat, const QString &id) const {
	try {
		const auto c = chat.toUtf8();
		const auto i = id.toUtf8();
		return Q((*_private->core)->open_media(R(c), R(i)));
	} catch (const rust::Error &e) {
		qWarning() << "open_media:" << e.what();
		return {};
	}
}

void Core::setPinned(const QString &chat, bool pinned) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_pinned(R(c), pinned);
}

void Core::setMuted(const QString &chat, int64_t until) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_muted(R(c), until);
}

void Core::setLocalMuted(const QString &chat, int64_t until) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_local_muted(R(c), until);
}

void Core::setArchived(const QString &chat, bool archived) {
	const auto c = chat.toUtf8();
	(*_private->core)->set_archived(R(c), archived);
}

bool Core::contactSaved(const QString &jid) const {
	try {
		const auto id = jid.toUtf8();
		return (*_private->core)->contact_saved(R(id));
	} catch (const rust::Error &) {
		return false;
	}
}

std::pair<QString, QString> Core::contactSavedNames(const QString &jid) const {
	try {
		const auto id = jid.toUtf8();
		const auto names = (*_private->core)->contact_saved_names(R(id));
		return (names.size() == 2) ? std::pair{ Q(names[0]), Q(names[1]) } : std::pair<QString, QString>();
	} catch (const rust::Error &) {
		return {};
	}
}

void Core::saveContact(const QString &jid, const QString &fullName, const QString &firstName, bool onPhone) {
	const auto id = jid.toUtf8();
	const auto full = fullName.toUtf8();
	const auto first = firstName.toUtf8();
	(*_private->core)->save_contact(R(id), R(full), R(first), onPhone);
}

void Core::keepMessage(const QString &chat, const QString &id, bool keep) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->keep_message(R(c), R(i), keep);
}

QString Core::chatTitle(const QString &chat) const {
	try {
		const auto id = chat.toUtf8();
		return Q((*_private->core)->chat_title(R(id)));
	} catch (const rust::Error &) {
		return QString();
	}
}

Profile Core::mentioned(const QString &digits) const {
	for (const auto &server : { u"@s.whatsapp.net"_q, u"@lid"_q }) {
		const auto jid = digits + server;
		if (const auto name = chatTitle(jid); !name.isEmpty()) {
			return { .jid = jid, .name = name };
		}
	}
	try {
		const auto user = digits.toUtf8();
		if ((*_private->core)->is_me(R(user))) {
			const auto me = cachedProfile();
			return { .jid = me.jid, .name = me.name.isEmpty() ? u"You"_q : me.name };
		}
	} catch (const rust::Error &) {
	}
	return {};
}

QString Core::withNames(const QString &text, bool notice) const {
	if (!text.contains(u'@')) {
		return text;
	}
	try {
		const auto raw = text.toUtf8();
		const auto me = cachedProfile().name.toUtf8();
		return Q((*_private->core)->with_names(R(raw), R(me), notice));
	} catch (const rust::Error &e) {
		qWarning() << "with_names:" << e.what();
		return text;
	}
}

Core::EditableText Core::forEditing(const QString &text) const {
	auto result = EditableText{ .text = text };
	if (!text.contains(u'@')) {
		return result;
	}
	try {
		const auto raw = text.toUtf8();
		const auto me = cachedProfile().name.toUtf8();
		const auto parts = (*_private->core)->for_editing(R(raw), R(me));
		if (!parts.empty()) {
			result.text = Q(parts[0]);
		}
		for (auto i = size_t(1); i + 1 < parts.size(); i += 2) {
			result.mentions.push_back({ Q(parts[i]), Q(parts[i + 1]) });
		}
	} catch (const rust::Error &e) {
		qWarning() << "for_editing:" << e.what();
	}
	return result;
}

QString Core::plainText(const Message &message) const {
	if (message.kind == Kind::Call) {
		const auto call = ParseCallEntry(message.text);
		const auto duration = CallDuration(call.seconds);
		return duration.isEmpty() ? call.title : (call.title + u" ("_q + duration + u')');
	}
	const auto text = withNames(message.text, message.kind == Kind::Notice);
	return text.isEmpty() ? KindLabel(message.kind) : text;
}

Chat Core::withNames(Chat chat) const {
	chat.draft = withNames(chat.draft);
	chat.lastText = withNames(chat.lastText, Kind(chat.lastKind) == Kind::Notice);
	chat.reactionText = withNames(chat.reactionText);
	return chat;
}

const StatusSnapshot &Core::statuses() const {
	return _private->statuses;
}

void Core::refreshStatuses(bool reloadItems) {
	auto &snapshot = _private->statuses;
	const auto now = QDateTime::currentMSecsSinceEpoch();
	try {
		const auto owner = Q((*_private->core)->my_jid());
		if (owner != snapshot.owner) {
			snapshot.viewed.clear();
			snapshot.owner = owner;
			reloadItems = true;
		}
		if (reloadItems) {
			snapshot.items = Convert((*_private->core)->active_statuses());
		}
		// Like Telegram's stories and WhatsApp's statuses: contacts' new
		// photos and videos download in the background, so a status opens
		// sharp instead of on its blurry thumbnail. On every refresh (the
		// first one comes before the connection, when it can't download);
		// the core skips what is downloaded or already downloading.
		auto pending = QStringList();
		for (const auto &item : snapshot.items) {
			if (!item.fromMe && item.media && !item.media->cached
				&& (item.kind == Kind::Image || item.kind == Kind::Video)) {
				pending.push_back(item.id);
			}
		}
		for (auto i = 0; i < pending.size(); i += 8) {
			prefetchMedia(kStatusChat, pending.mid(i, 8));
		}
		auto muted = QSet<QString>();
		for (const auto &jid : (*_private->core)->status_muted()) {
			muted.insert(Q(jid));
		}
		snapshot.muted = std::move(muted);
		snapshot.audience = Q((*_private->core)->status_privacy());
	} catch (const rust::Error &e) {
		qWarning() << "refresh statuses:" << e.what();
	}

	auto nextExpiry = int64_t(0);
	if (reloadItems) {
		auto settings = QSettings(_private->statusSettingsPath, QSettings::IniFormat);
		auto viewed = QSet<QString>();
		const auto prefix = StatusSettingsGroup(snapshot.owner) + u'/';
		std::erase_if(snapshot.items, [&](const Message &item) {
			return item.expiresAt <= now / 1000;
		});
		for (const auto &item : snapshot.items) {
			if (!nextExpiry || item.expiresAt < nextExpiry) {
				nextExpiry = item.expiresAt;
			}
			if (item.fromMe) {
				continue;
			}
			const auto key = prefix + StatusSettingsKey(item.id);
			const auto legacy = u"status_seen/"_q + item.id;
			const auto legacyExpiry = settings.value(legacy).toLongLong();
			const auto legacyViewed = legacyExpiry == 1 || legacyExpiry > now / 1000;
			if (snapshot.viewed.contains(item.id)
				|| (!snapshot.owner.isEmpty()
					&& (settings.value(key).toLongLong() > now / 1000
						|| legacyViewed))) {
				viewed.insert(item.id);
				if (!snapshot.owner.isEmpty() && legacyViewed) {
					settings.setValue(key, item.expiresAt);
					settings.remove(legacy);
				}
			}
		}
		snapshot.viewed = std::move(viewed);
		if (nextExpiry) {
			_private->statusExpiry.start(int(std::clamp<int64_t>(
				nextExpiry * 1000 - now, 1, 86400000)));
		} else {
			_private->statusExpiry.stop();
		}
	}
	_statusesChanged.fire({});
}

QString Core::myJid() const {
	try {
		return Q((*_private->core)->my_jid());
	} catch (const rust::Error &) {
		return {};
	}
}

void Core::publishStatus(const QString &text, uint32_t color, int font, const OutgoingMedia *media) {
	auto items = rust::Vec<tz::OutgoingMediaDto>();
	if (media) {
		const auto bytes = [](const QByteArray &data) {
			auto result = rust::Vec<uint8_t>();
			result.reserve(size_t(data.size()));
			for (const auto byte : data) {
				result.push_back(uint8_t(byte));
			}
			return result;
		};
		items.push_back({
			.kind = int64_t(media->kind),
			.bytes = bytes(media->bytes),
			.file_name = rust::String(media->fileName.toStdString()),
			.mime = rust::String(media->mime.toStdString()),
			.width = uint32_t(media->width),
			.height = uint32_t(media->height),
			.thumbnail = bytes(media->thumbnail),
			.duration_secs = uint32_t(media->duration),
		});
	}
	(*_private->core)->publish_status(R(text.toUtf8()), color, font, std::move(items));
}

void Core::revokeStatus(const QString &id) {
	(*_private->core)->revoke_status(R(id.toUtf8()));
}

void Core::muteStatus(const QString &sender, bool muted) {
	(*_private->core)->mute_status(R(sender.toUtf8()), muted);
}

void Core::markStatusViewed(const QString &id, bool sendReceipt) {
	auto &snapshot = _private->statuses;
	const auto item = ranges::find(snapshot.items, id, &Message::id);
	if (item == snapshot.items.end() || item->fromMe || snapshot.viewed.contains(id)
		|| item->expiresAt <= QDateTime::currentSecsSinceEpoch()) {
		return;
	}
	snapshot.viewed.insert(id);
	if (!snapshot.owner.isEmpty()) {
		auto settings = QSettings(_private->statusSettingsPath, QSettings::IniFormat);
		settings.beginGroup(StatusSettingsGroup(snapshot.owner));
		for (const auto &key : settings.childKeys()) {
			if (settings.value(key).toLongLong() <= QDateTime::currentSecsSinceEpoch()) {
				settings.remove(key);
			}
		}
		settings.setValue(StatusSettingsKey(id), item->expiresAt);
	}
	if (sendReceipt) {
		(*_private->core)->read_status(R(id.toUtf8()));
	}
	_statusesChanged.fire({});
}

void Core::reactStatus(const QString &id, const QString &emoji) {
	(*_private->core)->react_status(R(id.toUtf8()), R(emoji.toUtf8()));
}

void Core::replyStatus(const QString &id, const QString &text) {
	(*_private->core)->reply_status(R(id.toUtf8()), R(text.toUtf8()));
}

rpl::producer<> Core::statusesChanged() const {
	return _statusesChanged.events();
}

void Core::cancelPage() {
	++_private->pageRequest;
}

void Core::readPage(PageRequest request, int wait, std::function<void(std::vector<Message>)> done) {
	struct State {
		std::mutex mutex;
		std::condition_variable ready;
		std::optional<std::vector<Message>> rows;
		bool late = false;
	};
	const auto state = std::make_shared<State>();
	const auto id = ++_private->pageRequest;
	const auto current = [=, this] { return _private->pageRequest.load() == id; };
	_private->pageReads.start([=, this] {
		if (!current()) {
			return;
		}
		// Tests: a slow disk.
		static const auto delay = (qEnvironmentVariable("WHATAGRAM_DEBUG_HOOKS") == u"1"_q)
			? qEnvironmentVariableIntValue("WHATAGRAM_PAGE_DELAY")
			: 0;
		if (delay > 0) {
			QThread::msleep(delay);
		}
		auto rows = std::vector<Message>();
		try {
			const auto chat = request.chat.toUtf8();
			rows = Convert((*_private->core)->message_page(
				R(chat),
				request.anchor.has_value(),
				request.anchor ? request.anchor->ts : 0,
				request.anchor ? request.anchor->seq : 0,
				request.inclusive,
				request.before,
				request.after));
		} catch (const rust::Error &e) {
			qWarning() << "message_page:" << e.what();
		}
		auto lock = std::unique_lock(state->mutex);
		state->rows = std::move(rows);
		if (!state->late) {
			state->ready.notify_one();
			return;
		}
		lock.unlock();
		QMetaObject::invokeMethod(this, [=] {
			if (current()) {
				done(std::move(*state->rows));
			}
		}, Qt::QueuedConnection);
	});
	auto lock = std::unique_lock(state->mutex);
	if (!state->ready.wait_for(lock, std::chrono::milliseconds(wait), [&] { return state->rows.has_value(); })) {
		state->late = true;
		return;
	}
	auto rows = std::move(*state->rows);
	lock.unlock();
	done(std::move(rows));
}

std::vector<Message> Core::messagesBefore(
		const QString &chat,
		std::optional<Anchor> anchor,
		int limit) const {
	try {
		const auto id = chat.toUtf8();
		return Convert((*_private->core)->messages_before(
			R(id),
			anchor.has_value(),
			anchor ? anchor->ts : 0,
			anchor ? anchor->seq : 0,
			limit));
	} catch (const rust::Error &e) {
		qWarning() << "messages_before:" << e.what();
		return {};
	}
}

std::vector<Message> Core::messagesAfter(
		const QString &chat,
		Anchor anchor,
		int limit) const {
	try {
		const auto id = chat.toUtf8();
		return Convert((*_private->core)->messages_after(
			R(id),
			anchor.ts,
			anchor.seq,
			limit));
	} catch (const rust::Error &e) {
		qWarning() << "messages_after:" << e.what();
		return {};
	}
}

std::vector<Message> Core::messagesById(
		const QString &chat,
		const QStringList &ids) const {
	try {
		const auto id = chat.toUtf8();
		auto list = rust::Vec<rust::String>();
		for (const auto &one : ids) {
			const auto utf8 = one.toUtf8();
			list.push_back(rust::String(utf8.constData(), size_t(utf8.size())));
		}
		return Convert((*_private->core)->messages_by_id(R(id), std::move(list)));
	} catch (const rust::Error &e) {
		qWarning() << "messages_by_id:" << e.what();
		return {};
	}
}

std::optional<Message> Core::viewable(const QString &chat, const QString &id) const {
	auto rows = messagesById(chat, { id });
	if (!rows.empty() && rows.front().ownViewOnce) {
		try {
			const auto c = chat.toUtf8();
			const auto i = id.toUtf8();
			rows = Convert((*_private->core)->own_view_once(R(c), R(i)));
		} catch (const rust::Error &e) {
			qWarning() << "own_view_once:" << e.what();
			return std::nullopt;
		}
	}
	return rows.empty() ? std::nullopt : std::make_optional(std::move(rows.front()));
}

void Core::sendText(
		const QString &chat,
		const QString &text,
		const QString &replyTo,
		const std::vector<std::pair<QString, QString>> &mentions,
		const std::optional<WebPage> &preview) {
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	const auto r = replyTo.toUtf8();
	const auto pu = preview ? preview->url.toUtf8() : QByteArray();
	const auto pt = preview ? preview->title.toUtf8() : QByteArray();
	const auto pd = preview ? preview->description.toUtf8() : QByteArray();
	const auto thumb = preview ? preview->thumbnail : QByteArray();
	(*_private->core)->send_text(
		R(c),
		R(t),
		R(r),
		FlatMentions(mentions),
		R(pu),
		R(pt),
		R(pd),
		rust::Slice<const uint8_t>(reinterpret_cast<const uint8_t*>(thumb.constData()), size_t(thumb.size())));
}

void Core::editMessage(
		const QString &chat,
		const QString &id,
		const QString &text,
		const std::vector<std::pair<QString, QString>> &mentions) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	const auto t = text.toUtf8();
	(*_private->core)->edit_message(R(c), R(i), R(t), FlatMentions(mentions));
}

void Core::postToChannel(const QString &chat, const QString &text) {
	const auto c = chat.toUtf8();
	const auto t = text.toUtf8();
	(*_private->core)->post_to_channel(R(c), R(t));
}

void Core::revokeMessage(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->revoke_message(R(c), R(i));
}

void Core::deleteForMe(const QString &chat, const QString &id) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	(*_private->core)->delete_for_me(R(c), R(i));
}

void Core::react(const QString &chat, const QString &id, const QString &emoji) {
	const auto c = chat.toUtf8();
	const auto i = id.toUtf8();
	const auto e = emoji.toUtf8();
	(*_private->core)->react(R(c), R(i), R(e));
}

void Core::markRead(const QString &chat) {
	const auto c = chat.toUtf8();
	(*_private->core)->mark_read(R(c));
}

void Core::setComposing(const QString &chat, bool composing) {
	if (chat.isEmpty()) {
		return; // no chat open
	}
	const auto c = chat.toUtf8();
	(*_private->core)->set_composing(R(c), composing);
}

void Core::loadOlder(const QString &chat) {
	// Debugging: a phone that always has another page.
	if (static const auto fake = qEnvironmentVariableIsSet("WHATAGRAM_DEBUG_HOOKS")
			&& qEnvironmentVariableIsSet("WHATAGRAM_FAKE_PHONE"); fake) {
		static auto Asked = 0;
		std::fprintf(stderr, "[fake-phone] request %d\n", ++Asked);
		QTimer::singleShot(150, this, [=] {
			_olderHistoryFinished.fire({ chat, 50, RemoteHistoryState::MoreAvailable, false });
			_chatsChanged.fire({});
			_messagesChanged.fire({ chat, {} });
		});
		return;
	}
	const auto c = chat.toUtf8();
	(*_private->core)->load_older(R(c));
}

void Core::reloadHistory(const QString &chat, const QString &id, bool fromMe, int64_t ts) {
	const auto c = chat.toUtf8();
	const auto m = id.toUtf8();
	(*_private->core)->reload_history(R(c), R(m), fromMe, ts);
}

void Core::setBackgroundHistorySync(bool enabled) {
	(*_private->core)->set_background_history_sync(enabled);
}

RemoteHistoryState Core::chatHistoryState(const QString &chat) const {
	try {
		const auto c = chat.toUtf8();
		return static_cast<RemoteHistoryState>((*_private->core)->chat_history_state(R(c)));
	} catch (...) {
		return RemoteHistoryState::Unknown;
	}
}

void Core::setActive(bool active) {
	(*_private->core)->set_active(active);
}

void Core::watchPresence(const QString &chat) {
	if (chat.isEmpty()) {
		return; // no chat open
	}
	const auto c = chat.toUtf8();
	(*_private->core)->watch_presence(R(c));
}

QString OwnViewOnceLabel(const QString &text) {
	return (text == u"Video"_q) ? u"View once video"_q : u"View once photo"_q;
}

QString KindLabel(Kind kind) {
	switch (kind) {
	case Kind::Text: return QString();
	case Kind::Image: return u"Photo"_q;
	case Kind::Video: return u"Video"_q;
	case Kind::Voice: return u"Voice message"_q;
	case Kind::Audio: return u"Audio"_q;
	case Kind::Document: return u"File"_q;
	case Kind::Sticker: return u"Sticker"_q;
	case Kind::Location: return u"Location"_q;
	case Kind::Contact: return u"Contact"_q;
	case Kind::Poll: return u"Poll"_q;
	case Kind::Revoked: return u"This message was deleted"_q;
	case Kind::Unsupported: return u"Unsupported message"_q;
	case Kind::ViewOnce: return u"View once media \u00B7 open it on your phone"_q;
	case Kind::Recovering: return u"Waiting for this message"_q;
	case Kind::Call: return QString(); // the text says it
	case Kind::Notice: return QString(); // the text says it
	}
	return QString();
}

QString ReactionText(const QString &emoji, Kind kind, const QString &text) {
	const auto plain = text.simplified();
	const auto what = (kind != Kind::Call && !plain.isEmpty())
		? (QChar(0x201C) + plain + QChar(0x201D))
		: [&] {
			switch (kind) {
			case Kind::Image: return u"your photo"_q;
			case Kind::Video: return u"your video"_q;
			case Kind::Voice: return u"your voice message"_q;
			case Kind::Audio: return u"your audio"_q;
			case Kind::Document: return u"your file"_q;
			case Kind::Sticker: return u"your sticker"_q;
			case Kind::Location: return u"your location"_q;
			case Kind::Contact: return u"your contact"_q;
			case Kind::Poll: return u"your poll"_q;
			default: return u"your message"_q;
			}
		}();
	return u"Reacted "_q + emoji + u" to "_q + what;
}

CallEntry ParseCallEntry(const QString &text) {
	auto result = CallEntry();
	const auto tab = text.indexOf(u'\t');
	result.title = (tab < 0) ? text : text.left(tab);
	result.seconds = (tab < 0) ? 0 : text.mid(tab + 1).toInt();
	result.video = result.title.contains(u"video"_q);
	result.missed = result.title.startsWith(u"Missed"_q) || result.title.startsWith(u"Declined"_q);
	return result;
}

QString WithNumbers(QString text, std::vector<std::pair<QString, QString>> mentions) {
	// Longer names first: "@Ada" is also the start of "@Ada Lovelace".
	ranges::stable_sort(mentions, std::greater<>(), [](const auto &mention) {
		return mention.first.size();
	});
	for (const auto &[typed, jid] : mentions) {
		const auto at = typed.isEmpty() ? -1 : text.indexOf(typed);
		if (at >= 0) {
			text.replace(at, typed.size(), u'@' + jid.section(u'@', 0, 0).section(u':', 0, 0));
		}
	}
	return text;
}

QString CallDuration(int seconds) {
	if (seconds <= 0) {
		return QString();
	}
	const auto hours = seconds / 3600;
	const auto minutes = (seconds / 60) % 60;
	const auto rest = seconds % 60;
	auto parts = QStringList();
	if (hours) {
		parts.push_back(u"%1 h"_q.arg(hours));
	}
	if (minutes) {
		parts.push_back(u"%1 min"_q.arg(minutes));
	}
	if (rest && !hours) {
		parts.push_back(u"%1 s"_q.arg(rest));
	}
	return parts.join(u' ');
}

} // namespace Bridge
