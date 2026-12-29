// SPDX-License-Identifier: GPL-3.0-or-later
//
// Qt-side wrapper of the Rust core (tz-ffi). Lives on the main thread.
// Events arrive through a coalesced wake from core threads and are re-emitted
// here as rpl streams; reads are synchronous queries on the encrypted archive.
#pragma once

#include <QtCore/QIODevice>
#include <functional>
#include <memory>

#include <QtCore/QObject>
#include <QtCore/QSet>
#include <QtCore/QString>
#include <QtCore/QStringList>
#include <QtGui/QImage>
#include <rpl/event_stream.h>
#include <rpl/producer.h>

#include <memory>
#include <optional>
#include <compare>
#include <vector>

namespace Bridge {

struct ReleaseUpdate {
	QString tag;
	QString setupName;
	QString setupUrl;
	QString checksumsUrl;
	QString notes;
};

[[nodiscard]] std::optional<QString> NewerReleaseTag(const QString &current, const QByteArray &json);
[[nodiscard]] std::optional<ReleaseUpdate> ParseReleaseUpdate(const QString &current, const QByteArray &json);
[[nodiscard]] std::optional<QString> ExpectedAssetSha256(const QByteArray &checksumsJson, const QString &assetName);
// Would opening a file of this name run code (exe, lnk, js, ...)?
[[nodiscard]] bool IsExecutableName(const QString &name);
// Deletes a data folder and its accounts' keys (uninstall); error text.
[[nodiscard]] QString RemoveAllData(const QString &dataDir);
// Marks a file saved from received media as downloaded from the Internet.
void MarkFromInternet(const QString &path);

enum class Link {
	Starting,
	Qr,
	PairCode, // payload: the code to type on the phone
	PairError,
	Connecting,
	Connected,
	Disconnected,
	LoggedOut,
	Failed,
};

struct LinkUpdate {
	Link state = Link::Starting;
	QString payload; // QR code or failure reason
};

// Matches tz_core::content::kind.
enum class Kind : int64_t {
	Text = 0,
	Image = 1,
	Video = 2,
	Voice = 3,
	Audio = 4,
	Document = 5,
	Sticker = 6,
	Location = 7,
	Contact = 8,
	Poll = 9,
	Revoked = 10,
	Unsupported = 11,
	ViewOnce = 12,
	Call = 13, // text: title, a tab, the seconds it lasted
	Recovering = 14,
	Notice = 15, // a centered system note (e.g. a security code changed)
};

// A call kept in a chat: what its text holds.
struct CallEntry {
	QString title; // "Missed voice call"...
	int seconds = 0;
	bool video = false;
	bool missed = false; // missed or declined
};
[[nodiscard]] CallEntry ParseCallEntry(const QString &text);
// "@Ada" back to "@15550000001", the way WhatsApp stores a mention.
[[nodiscard]] QString WithNumbers(
	QString text,
	std::vector<std::pair<QString, QString>> mentions);
// "45 s", "2 min 31 s", "1 h 2 min"; empty for 0. Beside a call's time of
// day, "2:31" would read as another one.
[[nodiscard]] QString CallDuration(int seconds);

// A poll's options and tally.
struct Poll {
	QStringList options;
	std::vector<int64_t> counts;
	std::vector<bool> mine;
	int64_t voters = 0;
	bool multiple = false;
};

// A business message's button, drawn under its text (WhatsApp's).
struct BusinessButton {
	enum class Kind {
		Url = 0, // opens `target`
		Call = 1, // calls `target`, a phone number
		Copy = 2, // copies `target`, a code
		Reply = 3, // sends a reply naming the button
		List = 4, // opens the list of options
		Phone = 5, // only the phone can do it
		Join = 6, // joins the group of an invitation
		Rsvp = 7, // answers an event (target: going / not_going)
	};
	QString label;
	Kind kind = Kind::Url;
	QString target;
};

// One option a business list button offers.
struct ListRow {
	QString section;
	QString title;
	QString description;
};

// The link preview sent along with a text message.
struct WebPage {
	QString url;
	QString title;
	QString description;
	QByteArray thumbnail; // JPEG, may be empty
};

// A location or contact message, drawn as a card.
struct Card {
	QString title;
	QString subtitle;
	double latitude = 0.;
	double longitude = 0.;
	QString phone; // contacts: digits to message
	QByteArray thumbnail; // locations: the small map image
};

// Matches tz_core::store::status.
namespace Status {
constexpr int64_t Failed = -1;
constexpr int64_t None = 0;
constexpr int64_t Pending = 1;
constexpr int64_t Sent = 2;
constexpr int64_t Delivered = 3;
constexpr int64_t Read = 4;
} // namespace Status

struct Chat {
	QString id;
	QString title;
	int64_t kind = 0; // 0 user, 1 group, 2 broadcast, 3 newsletter
	int64_t lastTs = 0;
	int64_t unread = 0;
	bool pinned = false;
	bool muted = false;
	int64_t mutedUntil = 0; // unix seconds; -1 always
	int64_t syncedMutedUntil = 0;
	int64_t localMutedUntil = 0;
	QString lastText;
	int64_t lastKind = -1;
	bool lastFromMe = false;
	int64_t lastStatus = 0;
	QString lastSender;
	QString draft; // unsent text typed in this chat
	int64_t ephemeral = 0; // disappearing messages, seconds (0 = off)
	bool markedUnread = false; // marked unread by the user
	bool localPinned = false; // pinned on this computer only
	bool verified = false; // an official business account
	bool archived = false; // in the archive folder
	// Someone's reaction to a message of ours, newer than the last message.
	QString reactionEmoji; // empty: none
	QString reactionSender;
	int64_t reactionKind = -1; // the message it was given to
	QString reactionText;
};

// Unread totals for badges: messages, or chats with unread messages.
struct UnreadTotals {
	int unmuted = 0;
	int muted = 0;
};

struct Draft {
	QString text;
	QString replyTo;
	QString suppressedPreview;
};

struct Reaction {
	QString emoji;
	int64_t count = 0;
	bool mine = false;
	// The newest reactors' JIDs (at most 3, ours included), for userpics.
	std::vector<QString> senders;
};

// The message a reply quotes (the stored original when available).
struct Quote {
	QString id;
	QString sender;
	QString senderName;
	bool senderSaved = false;
	bool fromMe = false;
	Kind kind = Kind::Text;
	QString text;
};

struct Media {
	Kind kind = Kind::Image;
	int width = 0;
	int height = 0;
	int duration = 0; // seconds
	int64_t size = 0; // bytes
	QString mime;
	QString fileName;
	QByteArray thumbnail; // small embedded JPEG, may be empty
	QByteArray waveform; // voice notes: loudness bars 0..100, may be empty
	bool cached = false; // downloaded; mediaBytes()/openMedia() work
	bool gif = false; // Video with gif_playback=true
	bool unavailable = false; // the phone no longer has it: fetched only on click
	bool thumbWanted = false; // a sharper server thumbnail can be fetched (downloadThumb)
};

struct Anchor {
	int64_t ts = 0;
	int64_t seq = 0;
	auto operator<=>(const Anchor &) const = default;
};

enum class SharedCategory {
	Photos = 0,
	Videos = 1,
	Gifs = 2,
	Files = 3,
	Links = 4,
	Audio = 5,
	Voice = 6,
	Polls = 7,
	Media = 8,
	FilesAndAudio = 9,
	PhotoVideo = 10,
};

struct SharedItem {
	QString id;
	Anchor anchor;
	Kind kind = Kind::Text;
	bool fromMe = false;
	QString sender;
	QString senderName;
	bool senderSaved = false;
	QString text;
	QString linkTitle;
	QString linkUrl;
	QString linkDescription;
	bool canExport = false;
	QString cachedThumbnail;
	std::optional<Media> media;
};

struct SharedPage {
	QStringList ids;
	bool hasMore = false;
	Anchor nextCursor;
};

struct SharedMonth {
	int year = 0;
	int month = 0;
	int64_t count = 0;
	Anchor anchor;
};

struct SearchHit {
	QString chat;
	QString chatTitle;
	QString id;
	int64_t seq = 0;
	int64_t ts = 0;
	bool fromMe = false;
	QString sender;
	QString senderName;
	bool senderSaved = false;
	QString text;
};

// A sticker seen in some chat (sent again from its cached file).
struct Sticker {
	QString chat;
	QString id;
	bool cached = false;
	bool favorite = false; // synced from the phone's favorites
};

struct Message {
	QString chat;
	uint32_t statusBackground = 0;
	uint32_t statusTextColor = 0;
	int statusFont = 0;
	int64_t seq = 0;
	QString id;
	QString sender;
	QString senderName;
	bool senderSaved = false;
	bool fromMe = false;
	int64_t ts = 0;
	int64_t expiresAt = 0;
	bool kept = false; // a disappearing message someone kept in the chat
	Kind kind = Kind::Text;
	QString text;
	int64_t status = 0;
	bool edited = false;
	bool forwarded = false;
	bool forwardedMany = false; // "Forwarded many times"
	QString forwardedFrom; // the channel of a forwarded channel post
	std::optional<Quote> reply;
	std::vector<Reaction> reactions; // most used first
	std::optional<Media> media;
	bool played = true; // false: a voice note not listened to yet
	QString album; // photos and videos sent together share this
	bool starred = false;
	bool deleted = false; // deleted for everyone by its sender, kept here
	QString revokedBy;
	std::optional<WebPage> preview;
	std::vector<BusinessButton> buttons; // business messages
	std::optional<Poll> poll;
	std::optional<Card> card;
	bool sound = false; // a sticker with sound (download it as "id#audio")
	bool soundCached = false;
	bool ownViewOnce = false; // Kind::ViewOnce sent from here: Core::viewable()
};

struct StatusSnapshot {
	std::vector<Message> items;
	QSet<QString> muted;
	QSet<QString> viewed;
	QString audience;
	QString owner;
};

struct MessagesChanged {
	QString chat;
	QStringList ids; // empty: reload the chat
};

struct Typing {
	QString chat;
	QString sender;
	bool active = false;
};

struct MediaProgress {
	QString chat;
	QString id;
	int64_t done = 0; // < 0: ended without the file (cancelled, failed)
	int64_t total = 0;
};

struct Contact {
	QString jid;
	QString name;
};

struct NumberCheck {
	QString query;
	QString jid; // empty: not on WhatsApp
};

struct ChatInfo {
	QString chat;
	QString about; // contact's About, or group description
	std::vector<std::pair<QString, int>> members; // jid, role (0, 1 admin, 2 owner)
	int myRole = -1; // groups: ours, -1 not a member (or unknown)
	int settings = 0; // groups: GroupSetting bits
	QString me; // our JID
};

// Group settings bits (tz_core::account::group_setting).
namespace GroupSetting {
inline constexpr auto Locked = 1; // only admins edit info
inline constexpr auto Announce = 2; // only admins send
inline constexpr auto Approval = 4; // admins approve joins
inline constexpr auto AllAdd = 8; // every member may add
} // namespace GroupSetting

enum class MemberChange {
	Add,
	Remove,
	Promote,
	Demote,
};

// A message waiting to be sent later.
struct ScheduledEntry {
	int64_t sid = 0;
	int64_t at = 0; // unix seconds
	QString text;
	int64_t kind = -1; // the first file's kind, -1 for a text
	int64_t files = 0;
};

struct Profile {
	QString jid;
	QString name;
	QString about;
};

enum class ProfileField { Name, About, Photo };

struct ProfileUpdate {
	ProfileField field;
	QString value;
	QString error;
};

// The call in progress (one at a time).
struct CallState {
	QString id;
	QString peer;
	// incoming, calling, ringing, connecting, active, ended, missed, failed
	QString state;
	bool video = false;
	bool muted = false;
	int64_t since = 0; // unix seconds when it became active
	QString reason; // why it ended
	bool camera = false; // our camera is sent
	bool peerVideo = false; // the peer sends video
	bool videoRequested = false; // the peer asks to switch to video
	QString caller; // who started it (a group call)
	QStringList participants; // the others in a group call
	[[nodiscard]] bool group() const {
		return peer.endsWith(u"@g.us"_q);
	}
};

// BIZ-01: a business's profile rows (label, value).
struct BusinessProfile {
	QString jid;
	std::vector<std::pair<QString, QString>> rows;
};

struct InviteLink {
	QString chat;
	QString link;
};

// A full-size profile photo (empty bytes: none or hidden).
struct FullPicture {
	QString jid;
	QByteArray bytes;
};

// A group's pending requests to join.
struct JoinRequests {
	QString chat;
	std::vector<std::pair<QString, int64_t>> requests; // JID, when asked
};

struct Incoming {
	QString chat;
	QString id;
	// Someone reacted to it (a message of ours) instead of writing.
	QString reactor;
	QString emoji;
};

// A new message in an account connected in the background.
struct BackgroundIncoming {
	int account = 0;
	QString chat;
	QString id;
	QString reactor; // as in Incoming
	QString emoji;
};

// What a notification of a background account shows.
struct BackgroundNotification {
	QString title;
	QString sender; // groups
	QString preview;
	// A reaction: the message it was given to (`preview` is its text).
	int64_t reactionKind = -1;
};

struct OutgoingAck {
	QString chat;
	QString id;
	bool isVoice = false;
};

struct MediaFailed {
	QString chat;
	QString id;
	bool permanent = false;
};

struct SyncStatus {
	QString kind;
	bool active = false;
	bool ok = true;
	QString text;
};

enum class RemoteHistoryState : int64_t {
	Unknown = 0,
	MoreAvailable = 1,
	NoMore = 2,
	NoAccess = 3,
};

struct OlderHistoryFinished {
	QString chat;
	int64_t added = 0;
	RemoteHistoryState remoteState = RemoteHistoryState::Unknown;
	bool timedOut = false;
};

struct Presence {
	QString chat;
	bool online = false;
	int64_t lastSeen = 0; // unix time, 0 = hidden or unknown
};

// Bits of a chat's privacy overrides (store::chat_privacy in the core).
namespace ChatPrivacy {
inline constexpr auto NoReceipts = 1;
inline constexpr auto NoTyping = 2;
} // namespace ChatPrivacy

// Ends the reads that wait for a download (see Core::openArrivingStream);
// nothing happens to other streams.
void StopStream(QIODevice *stream);

class Core final : public QObject {
public:
	Core();
	~Core();

	// Returns an error message, or empty on success.
	// `account`: 1..3; `accountSettings`: where its own state is kept.
	QString open(
		const QString &dataDir,
		const QString &deviceName,
		bool offline,
		int account = 1,
		const QString &accountSettings = QString());

	[[nodiscard]] rpl::producer<LinkUpdate> linkUpdates() const;
	[[nodiscard]] rpl::producer<> chatsChanged() const;
	[[nodiscard]] rpl::producer<MessagesChanged> messagesChanged() const;
	[[nodiscard]] rpl::producer<Typing> typing() const;
	[[nodiscard]] rpl::producer<Presence> presence() const;
	// New messages worth a notification (not muted, not a backlog).
	[[nodiscard]] rpl::producer<Incoming> incoming() const;
	// The other linked accounts, kept connected (after open()).
	std::vector<int> openBackgroundAccounts(const QString &dataDir, const QString &deviceName, bool offline);
	[[nodiscard]] rpl::producer<BackgroundIncoming> backgroundIncoming() const;
	// A background account's unread chats changed (its id).
	[[nodiscard]] rpl::producer<int> backgroundChanged() const;
	// Unread chats, not muted, of a background account.
	[[nodiscard]] int backgroundUnread(int account) const;
	// Nothing to show (muted, locked, ours): std::nullopt.
	// `me`: our name in that account, for messages that mention us.
	[[nodiscard]] std::optional<BackgroundNotification> backgroundReaction(
		const BackgroundIncoming &incoming,
		const QString &me) const;
	[[nodiscard]] std::optional<BackgroundNotification> backgroundNotification(
		int account,
		const QString &chat,
		const QString &id,
		const QString &me) const;
	[[nodiscard]] int account() const;
	void backgroundReply(int account, const QString &chat, const QString &text);
	// Locally sent message acknowledged by the server (once per message).
	[[nodiscard]] rpl::producer<OutgoingAck> outgoingAcks() const;
	// A contact's or group's picture is now cached (jid).
	[[nodiscard]] rpl::producer<QString> pictureChanged() const;
	void fetchPicture(const QString &jid);
	void fetchChatInfo(const QString &chat);
	// Groups (online only; failures come as errors()).
	void createGroup(const QString &name, const QStringList &members);
	void setGroupSubject(const QString &chat, const QString &subject);
	void setGroupDescription(const QString &chat, const QString &text);
	void changeGroupMembers(const QString &chat, const QStringList &members, MemberChange change);
	void setGroupSetting(const QString &chat, int setting, bool on);
	void groupInviteLink(const QString &chat, bool reset);
	void fetchJoinRequests(const QString &chat);
	void fetchFullPicture(const QString &jid);
	[[nodiscard]] QByteArray cachedFullPicture(const QString &jid) const;
	void syncWithPhone();
	// Ask the phone for older history (answers on syncStatus(), kind
	// "full_history": active = waiting, ok = may ask now, text = state).
	void requestFullHistory();
	// Download every chat's older messages, page by page, or stop (answers
	// on syncStatus(), kind "deep_history": active = running, text = state).
	void setDeepHistory(bool on);
	void refreshDeepHistoryStatus();
	void refreshFullHistoryStatus();
	void setLocalPinned(const QString &chat, bool pinned);
	// Per-chat privacy overrides (ChatPrivacy bits).
	void setChatPrivacy(const QString &chat, int flags);
	[[nodiscard]] int chatPrivacy(const QString &chat) const;
	[[nodiscard]] rpl::producer<FullPicture> fullPictures() const;
	void answerJoinRequests(const QString &chat, const QStringList &members, bool approve);
	[[nodiscard]] rpl::producer<JoinRequests> joinRequests() const;
	void leaveGroup(const QString &chat);
	// CH-02: channels.
	enum class ChannelOp { Create = 0, Edit = 1, Unfollow = 2, Delete = 3 };
	void channelOp(const QString &chat, ChannelOp op, const QString &name = QString(), const QString &description = QString());
	// 2 owner, 1 admin, 0 follower, -1 unknown (as last fetched).
	[[nodiscard]] int channelRole(const QString &chat) const;
	[[nodiscard]] QString channelAbout(const QString &chat) const;
	[[nodiscard]] int64_t channelFollowers(const QString &chat) const;
	void joinGroup(const QString &link);
	// A square JPEG; empty removes the photo.
	void setGroupPhoto(const QString &chat, const QByteArray &jpeg);
	// A group we created or joined: open it.
	[[nodiscard]] rpl::producer<QString> openChatRequests() const;
	[[nodiscard]] rpl::producer<InviteLink> inviteLinks() const;
	// A group's details changed (refetch them).
	[[nodiscard]] rpl::producer<QString> groupChanged() const;
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> identityChanged() const;
	// Our profile and privacy (changes online only).
	bool fetchProfile();
	[[nodiscard]] bool setProfileName(const QString &name);
	[[nodiscard]] bool setAbout(const QString &text);
	[[nodiscard]] bool setProfilePhoto(const QByteArray &jpeg); // empty removes it
	[[nodiscard]] Profile cachedProfile() const;
	void rememberProfile();
	[[nodiscard]] rpl::producer<Profile> profile() const;
	[[nodiscard]] rpl::producer<ProfileUpdate> profileUpdates() const;
	void fetchPrivacy();
	// Wire names: category "last", value "contacts".
	void setPrivacy(const QString &category, const QString &value);
	void setDefaultTimer(int secs);
	[[nodiscard]] rpl::producer<std::map<QString, QString>> privacy() const;
	// Unlinks this device; its data is wiped on the next start.
	void logout();
	// Calls (online only).
	void startCall(const QString &peer, bool video);
	void acceptCall();
	void rejectCall();
	void endCall();
	void setCallMuted(bool muted);
	// Our camera on or off (on also accepts the peer's video request).
	void setCallVideo(bool on);
	// A camera picture to send (while our camera is on).
	void pushCameraFrame(const QImage &image);
	// The newest picture of the peer's video, upright (null: none new).
	// The newest picture of each sender (sender empty on a 1:1 call).
	[[nodiscard]] std::vector<std::pair<QString, QImage>> takeCallVideoFrames();
	// The message @mentions us or replies to one of ours.
	[[nodiscard]] bool mentionsMe(const QString &chat, const QString &id) const;
	// A message's earlier texts, oldest first: (when replaced, text).
	[[nodiscard]] std::vector<std::pair<int64_t, QString>> editHistory(const QString &chat, const QString &id) const;
	// Messages others delete for everyone (zapfastX): 0 removed, 1 kept,
	// 2 kept but covered.
	void setKeepDeleted(int mode);
	void setKeepDeletedStatus(bool on);
	// Read groups here without sending them read receipts (zapfastX).
	void setPrivateGroupReads(bool on);
	void setSyncGroupReads(bool on);
	void setArrivalDownloads(uint32_t mask);
	void cleanOldMedia();
	void querySendActivity();
	void cancelFailed(const QString &chat, const QString &id);
	[[nodiscard]] rpl::producer<bool> sendActivity() const;
	// A picture of the peer's video waits.
	[[nodiscard]] rpl::producer<> callVideoFrames() const;
	void fetchBusinessProfile(const QString &jid);
	[[nodiscard]] rpl::producer<BusinessProfile> businessProfile() const;
	[[nodiscard]] rpl::producer<CallState> calls() const;
	// Favorite stickers (from the phone), and when they or recents change.
	[[nodiscard]] std::vector<Sticker> favoriteStickers() const;
	// Add to or remove from favorites (synced to the phone).
	void setFavoriteSticker(const QString &chat, const QString &id, bool favorite);
	[[nodiscard]] bool stickerIsFavorite(const QString &chat, const QString &id) const;
	// A downloaded sticker sound as a file to play (empty: not downloaded).
	[[nodiscard]] QString stickerSoundPath(const QString &chat, const QString &id) const;
	[[nodiscard]] rpl::producer<> stickersChanged() const;
	// Blocking (online only).
	void setBlocked(const QString &jid, bool blocked);
	[[nodiscard]] QStringList blocklist() const;
	// Shared media: [photos and videos, files, links, voice] counts, and
	// one category's message ids, newest first.
	[[nodiscard]] std::array<int, 4> sharedCounts(const QString &chat) const;
	[[nodiscard]] std::array<int, 8> sharedCategoryCounts(const QString &chat) const;
	[[nodiscard]] QList<bool> sharedMediaDays(
		const QString &chat,
		SharedCategory category,
		const std::vector<int64_t> &bounds,
		const QString &query) const;
	// Runs read-only gallery work. The worker is drained before the Rust
	// handle closes. Callbacks must marshal UI access back to the main thread.
	void runSharedMediaRead(std::function<void()> work);
	void runSharedMediaStreamRead(std::function<void()> work);
	[[nodiscard]] QByteArray cachedSharedThumbnail(const QString &name) const;
	[[nodiscard]] SharedPage sharedMediaPage(
		const QString &chat,
		SharedCategory category,
		std::optional<Anchor> cursor,
		int limit,
		bool newestFirst = true,
		const QString &query = QString()) const;
	[[nodiscard]] std::vector<SharedMonth> sharedMediaMonths(
		const QString &chat,
		SharedCategory category) const;
	[[nodiscard]] std::vector<SharedItem> sharedMediaItems(
		const QString &chat,
		SharedCategory category,
		const QStringList &ids) const;
	[[nodiscard]] QStringList chatMediaWindow(
		const QString &chat,
		uint32_t categoryMask,
		std::optional<Anchor> center,
		int before,
		int after) const;
	[[nodiscard]] QStringList commonGroups(const QString &jid) const;
	struct CommunityGroup {
		QString community;
		QString communityName;
		QString group;
		QString subject;
		bool announcements = false;
		bool general = false;
		int64_t members = -1;
		bool joined = false;
		// SY S7: an empty `group` is a community without a visible group;
		// false until its list was fetched ("Loading…").
		bool subgroupsKnown = true;
		// ZF10: the community's own description and member count (-1 unknown).
		QString communityDescription;
		int64_t communityMembers = -1;
	};
	[[nodiscard]] std::vector<CommunityGroup> communityGroups() const;
	// SY S7: 0 never listed, 1 listed, 2 the last list failed.
	[[nodiscard]] int communitiesStatus() const;
	// Refreshes when stale; after a failure, retries now.
	void refreshCommunities();
	// ZF10: one community at a glance; nullopt when unknown.
	struct CommunitySummary {
		QString name;
		QString description;
		int64_t members = -1;
		int groupsJoined = 0;
		int groupsTotal = 0;
		QString announcements; // the announcements group, if any
	};
	[[nodiscard]] std::optional<CommunitySummary> communitySummary(const QString &jid) const;
	// ZF10: every linked group's community, for chat list badges.
	struct CommunityBadge {
		QString communityName;
		bool announcements = false;
	};
	[[nodiscard]] std::map<QString, CommunityBadge> communityBadges() const;
	struct Label {
		QString id;
		QString name;
		int color = 0; // WhatsApp's label color index
		int chats = 0;
		// The phone's list type (LabelEditAction.ListType). The predefined
		// lists carry no members: they map onto built-in categories.
		enum Kind {
			KindNone = 0, KindUnread = 1, KindGroups = 2, KindFavorites = 3,
			KindPredefined = 4, KindCustom = 5, KindCommunity = 6,
			KindServerAssigned = 7, KindChannels = 10,
		};
		int kind = 0;
		[[nodiscard]] bool custom() const {
			return kind == KindNone || kind == KindCustom || kind == KindServerAssigned;
		}
	};
	[[nodiscard]] std::vector<Label> labels() const;
	// The phone's "disable link previews" privacy setting (PRIV-02).
	[[nodiscard]] bool phoneDisabledLinkPreviews() const;
	[[nodiscard]] QStringList labelChats(const QString &label) const;
	// WhatsApp's Favorites list from the phone, in its order.
	[[nodiscard]] QStringList favoriteChats() const;
	// Puts a chat in the Favorites list or takes it out, on the phone too.
	void setFavoriteChat(const QString &chat, bool favorite);
	void setChatLabel(const QString &chat, const QString &label, bool on);
	void createCommunity(const QString &name);
	void setEchoSuppression(bool on);
	// Calls' microphone and speaker: Qt audio device ids, empty = default.
	void setCallDevices(const QByteArray &input, const QByteArray &output);
	void linkCommunityGroup(const QString &community, const QString &group, bool link);
	// GRP-02: a new group inside a community.
	void createCommunityGroup(const QString &community, const QString &name);
	// {community, name} of a linked group; empty if it is in none.
	[[nodiscard]] std::pair<QString, QString> communityOf(const QString &group) const;
	void joinCommunityGroup(const QString &community, const QString &group);
	// Answered by a syncStatus "community_preview".
	void previewCommunityGroup(const QString &community, const QString &group);
	[[nodiscard]] bool isBlocked(const QString &jid) const;
	[[nodiscard]] rpl::producer<> blockedChanged() const;
	struct GroupState {
		int settings = 0;
		int myRole = -1;
	};
	// As last fetched; nullopt when never fetched.
	[[nodiscard]] std::optional<GroupState> groupState(const QString &chat) const;
	[[nodiscard]] std::vector<Contact> contacts() const;
	void setDraft(
		const QString &chat,
		const QString &text,
		const QString &replyTo,
		const QString &suppressedPreview = {});
	void retry(const QString &chat, const QString &id);
	void markPlayed(const QString &chat, const QString &id);
	void setRecording(const QString &chat, bool recording);
	// Disappearing messages: seconds (0 = off; WhatsApp: 1, 7 or 90 days).
	void setEphemeral(const QString &chat, int secs);
	// Stops a download, or an upload (removing the unsent message).
	void cancelTransfer(const QString &chat, const QString &id);
	[[nodiscard]] rpl::producer<MediaProgress> mediaProgress() const;
	[[nodiscard]] Draft draft(const QString &chat) const;
	void star(const QString &chat, const QString &id, bool starred);
	// Vote (no options: retract), or create a poll (online only).
	void pollVote(const QString &chat, const QString &id, const QStringList &options);
	// A business message's reply button (row < 0), or option `row` of
	// its list button `index`.
	void buttonReply(const QString &chat, const QString &id, int index, int row = -1);
	void sendContact(const QString &chat, const QString &jid, const QString &name);
	void pairWithCode(const QString &phone);
	void cancelPairCode();
	void sendLocation(const QString &chat, double latitude, double longitude, const QString &name, const QString &address);
	[[nodiscard]] std::vector<ListRow> listRows(const QString &chat, const QString &id, int index) const;
	void createPoll(const QString &chat, const QString &question, const QStringList &options, bool multiple);
	// EVT-01: `start` in Unix seconds (0: none).
	void createEvent(const QString &chat, const QString &name, const QString &description, const QString &location, int64_t start);
	// Pin for `secs` (24 h, 7 or 30 days); 0 unpins.
	void pinMessage(const QString &chat, const QString &id, int secs);
	[[nodiscard]] std::vector<Message> pinnedMessages(const QString &chat) const;
	[[nodiscard]] std::vector<SearchHit> starredMessages(int limit = 500) const;
	// Every chat's calls, newest first; the text is for ParseCallEntry().
	[[nodiscard]] std::vector<SearchHit> callMessages(bool missed, int limit) const;
	struct Receipt {
		QString participant;
		int64_t delivered = 0; // unix seconds, 0 = not yet
		int64_t read = 0;
		int64_t played = 0;
	};
	[[nodiscard]] std::vector<Receipt> messageReceipts(const QString &chat, const QString &id) const;
	struct ReceiptSummary {
		bool isGroup = false;
		bool membershipKnown = false;
		int applicableRecipients = 0;
		int deliveredCount = 0;
		int readCount = 0;
		int playedCount = 0;
		int64_t aggregateStatus = Status::None;
	};
	[[nodiscard]] ReceiptSummary receiptSummary(const QString &chat, const QString &id) const;
	struct Reactor {
		QString sender;
		QString emoji;
		bool me = false;
		QString message; // the one of `ids` it is on
	};
	// Newest first; `ids`: one message, or all of an album's.
	[[nodiscard]] std::vector<Reactor> reactors(const QString &chat, const QStringList &ids) const;
	// The message whose bubble stands for `id`: itself, or an album's first
	// photo when it names the album as a whole.
	[[nodiscard]] QString bubbleOf(const QString &chat, const QString &id) const;
	// The chat's photos and videos, oldest first.
	void checkNumber(const QString &phone);
	[[nodiscard]] rpl::producer<NumberCheck> numberChecked() const;
	[[nodiscard]] rpl::producer<ChatInfo> chatInfo() const;
	[[nodiscard]] QByteArray pictureBytes(const QString &jid) const;
	// ZF7: the stored picture only (no in-memory full picture): safe to
	// call from a pool thread, the core reads with its own connection.
	[[nodiscard]] QByteArray storedPictureBytes(const QString &jid) const;
	[[nodiscard]] rpl::producer<int> syncProgress() const;
	[[nodiscard]] rpl::producer<MediaFailed> mediaFailed() const;
	[[nodiscard]] rpl::producer<SyncStatus> syncStatus() const;
	[[nodiscard]] rpl::producer<OlderHistoryFinished> olderHistoryFinished() const;
	[[nodiscard]] rpl::producer<QString> errors() const;

	// The main list, or the archive folder's.
	[[nodiscard]] std::vector<Chat> chats(bool archived, int offset, int limit) const;
	struct ArchiveSummary {
		int count = 0;
		int unread = 0; // chats with unread messages
	};
	[[nodiscard]] ArchiveSummary archiveSummary() const;
	// Chats locked on the phone. They are listed (and found by chat())
	// only while the user has unlocked the folder this session.
	[[nodiscard]] ArchiveSummary lockedSummary() const;
	[[nodiscard]] std::vector<Chat> lockedChats() const;
	void setLockedVisible(bool visible);
	[[nodiscard]] bool lockedVisible() const;
	// Whether a chat is locked on the phone (whatever the folder state).
	[[nodiscard]] bool chatLocked(const QString &chat) const;
	// Lock or unlock a chat (synced with the phone).
	void setLocked(const QString &chat, bool locked);
	// Report a chat (its last five incoming messages) or one message.
	void report(const QString &chat, const QString &message = QString());
	// A chat in either list, if it exists.
	// One chat by id (a keyed query, not the list).
	[[nodiscard]] std::optional<Chat> chat(const QString &id) const;
	[[nodiscard]] UnreadTotals unreadTotals(bool messages) const;
	[[nodiscard]] bool chatMuted(const QString &id) const;
	[[nodiscard]] QString chatTitle(const QString &chat) const;
	// Who "@digits" in a message is, by phone number or privacy id: jid and
	// name, ours too; both empty for someone we have no name for.
	[[nodiscard]] Profile mentioned(const QString &digits) const;
	// A message's text with "@Ada" for its "@digits": for everything that
	// shows it as plain text (a chat's lastText and reactionText have them).
	// `notice`: a group's note, "Ada added Grace".
	[[nodiscard]] QString withNames(const QString &text, bool notice = false) const;
	// The same for the message field: who each name is comes along, as
	// sendText wants it.
	struct EditableText {
		QString text;
		std::vector<std::pair<QString, QString>> mentions;
	};
	[[nodiscard]] EditableText forEditing(const QString &text) const;
	// A message in words, for the clipboard and a text file.
	[[nodiscard]] QString plainText(const Message &message) const;
	// A saved contact: a name of its own, not only a WhatsApp profile name.
	[[nodiscard]] bool contactSaved(const QString &jid) const;
	// The saved full and first name; empty when not saved.
	[[nodiscard]] std::pair<QString, QString> contactSavedNames(const QString &jid) const;
	// Saves or renames a contact on every device, and in the phone's address
	// book if `onPhone`; an empty name removes it (online only).
	void saveContact(const QString &jid, const QString &fullName, const QString &firstName, bool onPhone);
	// Keeps a disappearing message for everyone, or undoes it (online only).
	void keepMessage(const QString &chat, const QString &id, bool keep);
	// A page of a chat: up to `before` messages older than the anchor (with
	// it, if `inclusive`) or the newest without one, then up to `after` newer.
	struct PageRequest {
		QString chat;
		std::optional<Anchor> anchor;
		bool inclusive = false;
		int before = 0;
		int after = 0;
	};
	// Reads it on a worker, so a slow disk never holds the window. Ready
	// within `wait` ms, as nearly always, `done` runs before this returns and
	// nothing shows half loaded; otherwise it runs later on this thread. A
	// newer request, or cancelPage, drops one still under way.
	void readPage(PageRequest request, int wait, std::function<void(std::vector<Message>)> done);
	void cancelPage();
	[[nodiscard]] std::vector<Message> messagesBefore(
		const QString &chat,
		std::optional<Anchor> anchor,
		int limit) const;
	[[nodiscard]] std::vector<Message> messagesAfter(
		const QString &chat,
		Anchor anchor,
		int limit) const;
	[[nodiscard]] std::vector<Message> messagesById(
		const QString &chat,
		const QStringList &ids) const;
	// A message as the media viewer shows it: a view-once photo or video
	// we sent comes with its media too (messagesById leaves that out).
	[[nodiscard]] std::optional<Message> viewable(
		const QString &chat,
		const QString &id) const;

	// `replyTo`: id of the quoted message, or empty.
	// `mentions`: (text as typed, e.g. "@Ada", JID) for each @mention.
	void sendText(
		const QString &chat,
		const QString &text,
		const QString &replyTo = QString(),
		const std::vector<std::pair<QString, QString>> &mentions = {},
		const std::optional<WebPage> &preview = std::nullopt);
	void editMessage(
		const QString &chat,
		const QString &id,
		const QString &text,
		const std::vector<std::pair<QString, QString>> &mentions = {});
	// A text post in a channel we run; a syncStatus "channel_post" says
	// whether it is there (a post is not kept anywhere before that).
	void postToChannel(const QString &chat, const QString &text);
	void revokeMessage(const QString &chat, const QString &id);
	void deleteForMe(const QString &chat, const QString &id);
	// Empty emoji removes our reaction.
	void react(const QString &chat, const QString &id, const QString &emoji);
	void forward(const QString &chat, const QString &id, const QStringList &to);
	void forwardAlbum(const QString &chat, const QStringList &ids, const QStringList &to);
	// Media: fetch into the encrypted cache (messagesChanged follows), read
	// it decrypted, or get a plaintext copy's path for the system app.
	void downloadMedia(const QString &chat, const QString &id);
	// WhatsApp's sharper thumbnail for a photo or video not downloaded;
	// messagesChanged follows and Media::thumbnail then carries it.
	void downloadThumb(const QString &chat, const QString &id);
	void prefetchMedia(const QString &chat, const QStringList &ids);
	[[nodiscard]] std::vector<Sticker> recentStickers() const;
	// Reads in the background; `done` comes later, on the UI thread. A newer
	// search drops the ones before it.
	void searchMessages(
		const QString &query,
		int limit,
		std::function<void(std::vector<SearchHit>)> done);
	[[nodiscard]] std::vector<QString> searchInChat(const QString &chat, const QString &query, int limit) const;
	void sendSticker(const QString &chat, const Sticker &sticker, const QString &replyTo = QString());
	struct OutgoingMedia {
		Kind kind = Kind::Image; // Image (compressed JPEG) or Document
		QByteArray bytes;
		QString fileName;
		QString mime;
		int width = 0;
		int height = 0;
		QByteArray thumbnail; // small JPEG
		int duration = 0; // seconds (video, voice)
		QByteArray waveform; // voice: loudness bars 0..100
		QString caption;
		std::vector<std::pair<QString, QString>> mentions; // the caption's
		bool viewOnce = false; // a single photo or video, opened once
	};
	[[nodiscard]] const StatusSnapshot &statuses() const;
	[[nodiscard]] QString myJid() const;
	void publishStatus(const QString &text, uint32_t color, int font, const OutgoingMedia *media = nullptr);
	void revokeStatus(const QString &id);
	void muteStatus(const QString &sender, bool muted);
	void markStatusViewed(const QString &id, bool sendReceipt);
	void reactStatus(const QString &id, const QString &emoji);
	void replyStatus(const QString &id, const QString &text);
	[[nodiscard]] rpl::producer<> statusesChanged() const;
	void sendMedia(const QString &chat, const OutgoingMedia &media, const QString &replyTo = QString());
	// Photos / videos sent together as one album.
	void sendAlbum(const QString &chat, const std::vector<OutgoingMedia> &items, const QString &replyTo = QString());
	// Scheduled messages (zapfastX): the text alone, or files with their
	// captions; sent at `at` while connected, or once connected again.
	void scheduleMessage(
		const QString &chat,
		int64_t at,
		const QString &text,
		const QString &replyTo,
		const std::vector<std::pair<QString, QString>> &mentions,
		const std::vector<OutgoingMedia> &files);
	[[nodiscard]] std::vector<ScheduledEntry> scheduled(const QString &chat) const;
	void cancelScheduled(int64_t sid);
	// The media cache: (files, bytes); a cleanup of what is older than
	// `days` (0: everything but kept deletions and favorite stickers).
	struct StorageCategoryUsage {
		int category = 0;
		int64_t files = 0;
		int64_t bytes = 0;
		int64_t clearableFiles = 0;
		int64_t clearableBytes = 0;
	};
	[[nodiscard]] std::pair<int64_t, int64_t> mediaUsage() const;
	[[nodiscard]] std::vector<StorageCategoryUsage> mediaBreakdown() const;
	std::pair<int64_t, int64_t> cleanMedia(int days);
	std::pair<int64_t, int64_t> cleanMediaCategories(int days, uint32_t categoryMask);
	void sendScheduledNow(int64_t sid);
	// A chat whose scheduled messages changed.
	[[nodiscard]] rpl::producer<QString> scheduledChanges() const;
	[[nodiscard]] QByteArray mediaBytes(const QString &chat, const QString &id) const;
	// A seekable device over the cached media, decrypted as it is read (for
	// playing large videos without loading them); null if not cached.
	// A video still downloading, to play what has arrived: reads wait for
	// their bytes, so only a player's own thread may read it, and
	// StopStream() comes before the player is stopped. Null when nothing has
	// arrived yet or its pieces can't be checked.
	[[nodiscard]] std::unique_ptr<QIODevice> openArrivingStream(
		const QString &chat,
		const QString &id) const;
	[[nodiscard]] std::unique_ptr<QIODevice> openMediaStream(
		const QString &chat,
		const QString &id,
		bool forExport = false) const;
	[[nodiscard]] QString openMedia(const QString &chat, const QString &id) const;
	void setPinned(const QString &chat, bool pinned);
	// `until`: unix seconds, -1 = always, 0 = unmute.
	void setMuted(const QString &chat, int64_t until);
	void setLocalMuted(const QString &chat, int64_t until);
	void setArchived(const QString &chat, bool archived);
	void markRead(const QString &chat);
	// Synced chat management.
	void markUnread(const QString &chat, bool unread);
	void clearChat(const QString &chat);
	void deleteChat(const QString &chat);
	void setComposing(const QString &chat, bool composing);
	void loadOlder(const QString &chat);
	void reloadHistory(const QString &chat, const QString &id, bool fromMe, int64_t ts);
	void setBackgroundHistorySync(bool enabled);
	[[nodiscard]] RemoteHistoryState chatHistoryState(const QString &chat) const;
	void setActive(bool active);
	void watchPresence(const QString &chat);

private:
	struct Private;
	static void Wake(void *context);
	void drain();
	void scheduleMuteExpiry();
	void refreshStatuses(bool reloadItems);
	[[nodiscard]] std::vector<SearchHit> readSearch(const QString &query, int limit) const;
	[[nodiscard]] Chat withNames(Chat chat) const;

	std::unique_ptr<Private> _private;
	bool _lockedVisible = false;
	mutable Profile _cachedProfile;
	int64_t _profileRevision = 0;
	mutable std::map<QString, QByteArray> _fullPictureCache;
	rpl::event_stream<LinkUpdate> _link;
	rpl::event_stream<> _chatsChanged;
	rpl::event_stream<MessagesChanged> _messagesChanged;
	rpl::event_stream<Typing> _typing;
	rpl::event_stream<Presence> _presence;
	rpl::event_stream<Incoming> _incoming;
	rpl::event_stream<BackgroundIncoming> _backgroundIncoming;
	rpl::event_stream<int> _backgroundChanged;
	rpl::event_stream<OutgoingAck> _outgoingAcks;
	rpl::event_stream<bool> _sendActivity;
	rpl::event_stream<> _statusesChanged;
	rpl::event_stream<QString> _pictureChanged;
	rpl::event_stream<ChatInfo> _chatInfo;
	rpl::event_stream<QString> _openChatRequests;
	rpl::event_stream<InviteLink> _inviteLinks;
	rpl::event_stream<JoinRequests> _joinRequests;
	rpl::event_stream<FullPicture> _fullPictures;
	rpl::event_stream<QString> _groupChanged;
	rpl::event_stream<> _blockedChanged;
	rpl::event_stream<Profile> _profile;
	rpl::event_stream<ProfileUpdate> _profileUpdates;
	rpl::event_stream<CallState> _calls;
	rpl::event_stream<> _stickersChanged;
	rpl::event_stream<> _callVideoFrames;
	rpl::event_stream<BusinessProfile> _businessProfile;
	rpl::event_stream<QString> _scheduledChanges;
	rpl::event_stream<std::map<QString, QString>> _privacy;
	rpl::event_stream<NumberCheck> _numberChecked;
	rpl::event_stream<MediaProgress> _mediaProgress;
	rpl::event_stream<int> _syncProgress;
	rpl::event_stream<MediaFailed> _mediaFailed;
	rpl::event_stream<SyncStatus> _syncStatus;
	rpl::event_stream<OlderHistoryFinished> _olderHistoryFinished;
	rpl::event_stream<std::pair<QString, QString>> _identityChanged;
	rpl::event_stream<QString> _errors;
};

[[nodiscard]] QString KindLabel(Kind kind);
// "Reacted <emoji> to your photo", or to its text in quotes.
[[nodiscard]] QString ReactionText(const QString &emoji, Kind kind, const QString &text);

// Kind::ViewOnce sent by us; `text` is the stored one ("Photo", "Video").
[[nodiscard]] QString OwnViewOnceLabel(const QString &text);

} // namespace Bridge
