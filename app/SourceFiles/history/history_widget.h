// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "history/composer_preview.h"
#include "history/send_files.h"
#include "history/voice_recorder.h"
#include "window/link_preview.h"
#include "ui/rp_widget.h"
#include "ui/abstract_button.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"
#include "base/unique_qptr.h"

#include <QtCore/QBuffer>
#include <QtCore/QElapsedTimer>
#include <QtCore/QTimer>

class QMediaPlayer;
class QAudioOutput;

#include <QtCore/QPointer>
#include <QtGui/QImage>

namespace Ui {
class RoundButton;
class ElasticScroll;
class InputField;
class IconButton;
class InnerDropdown;
class PopupMenu;
} // namespace Ui

namespace Media {
class AudioPlayer;
class PlayerBar;
struct Track;
} // namespace Media

namespace Window {
class LinkPreviewFetcher;
struct LinkPreviewData;
} // namespace Window

namespace History {

struct MessagePeople;

class ChatSearchBar;

class Inner;
class EmojiPanel;
class VoiceRecorder;

// Top bar + message list + compose area for the open chat.
class Widget final : public Ui::RpWidget {
public:
	// The messages' area, in this widget's coordinates (no top bar or
	// compose area): where the seasonal effect drifts.
	[[nodiscard]] QRect messagesGeometry() const;
	[[nodiscard]] rpl::producer<QRect> messagesGeometryValue() const;
	[[nodiscard]] bool preparingAttachments() const { return _preparingAttachments != 0; }
	Widget(QWidget *parent, not_null<Bridge::Core*> core);

	void showChat(const QString &chat, const QString &title, bool group, const QString &messageId = {});
	// No chat is open any more: hides the widget. The draft and the place
	// in the messages are kept for the next time.
	void closeChat();
	// Picks a day on a calendar and goes to its first message.
	void showJumpToDate();
	// A window too narrow for the chat list beside the chat: the header
	// starts with a button back to the list.
	void setBackShown(bool shown);
	// That button, or Esc with nothing else to cancel.
	[[nodiscard]] rpl::producer<> closeRequests() const;
	// SY S3: the open chat was merged into `jid` (a LID resolved to its
	// number). Carries the scroll position and the unsent text over, so
	// reopening it under the new id changes nothing visible.
	void adoptAlias(const QString &alias, const QString &jid);
	[[nodiscard]] QString chat() const;
	// The ids shown as one album with `id` in the open chat, or none.
	[[nodiscard]] std::vector<QString> albumIds(const QString &id) const;

	void messagesChanged(const Bridge::MessagesChanged &update);
	void requestOlderFromPhone(bool announce = true);
	[[nodiscard]] int loadedCount() const;
	void debugScroll(int delta);
	void typing(const Bridge::Typing &update);
	void presence(const Bridge::Presence &update);
	// The connection dropped: presence and typing are no longer known.
	void connectionLost();
	void connectionRestored();
	void showEmojiPanel();
	// tdesktop's in-chat search (Ctrl+F).
	void showSearch();
	// "Select messages" in the header's menu.
	void startSelecting();
	void hideSearch();
	void debugSearch(const QString &query);
	// "Forward" chosen in a message menu: (chat, message id).
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> forwardRequests() const;
	// The header was clicked: show the chat's info.
	[[nodiscard]] rpl::producer<QString> infoRequests() const;
	// ZF11: the header's community switcher picked a group, or the overview.
	[[nodiscard]] rpl::producer<QString> communityOpens() const;
	[[nodiscard]] rpl::producer<QString> communityOverviewRequests() const;
	// Test hook: opens the community switcher of the open group.
	void debugCommunitySwitcher() {
		showCommunitySwitcher();
	}
	// The call button in the top bar (private chats).
	// (chat, video)
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const;
	// The top bar's "more" button (the chat's menu at this point).
	[[nodiscard]] rpl::producer<QPoint> moreRequests() const;
	// The info column is open: the profile button shows it (tdesktop).
	void setInfoShown(bool shown);
	[[nodiscard]] rpl::producer<int> feedbackBottomInset() const;
	// A phone number clicked in a message: its digits.
	[[nodiscard]] rpl::producer<QString> phoneRequests() const;
	// An @mention was clicked: open that chat.
	[[nodiscard]] rpl::producer<QString> chatRequests() const;
	// A sender avatar was clicked (Telegram layout or groups): open their profile.
	[[nodiscard]] rpl::producer<QString> profileRequests() const;
	// Forward several messages: (chat, ids in chat order).
	[[nodiscard]] rpl::producer<std::pair<QString, QStringList>> forwardManyRequests() const;
	// Show a message, possibly in another chat: (chat, id).
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> showMessageRequests() const;
	// Plays or toggles a voice/audio message (e.g. from SharedMediaBox).
	void playAudio(const QString &chat, const QString &id);
	[[nodiscard]] rpl::producer<QString> playingAudioValue(const QString &chat) const;
	// A photo or video to show in the media viewer.
	[[nodiscard]] rpl::producer<Bridge::Message> viewRequests() const;
	// Debug: the context menu of the newest message, at its bubble.
	void debugShowMessageMenu(const QString &id = QString());
	void debugReact(const QString &id, const QString &emoji);
	void debugShowReactors(const QString &emoji);
	void debugReplyToLast();
	void debugHeldTargets();
	void debugSelectLast(int count);
	void debugRingTest();
	void debugSelectText(const QString &id);
	void debugType(const QString &text);
	void debugScrollBottom() { scrollToBottom(); }
	void debugPlayVoice(const QString &id) { toggleVoice(id); }
	void debugJumpToMessage(const QString &id) { jumpToMessage(id); }
	// Starts a locked recording; with `preview`, stops into the preview.
	void debugRecord(bool preview);
	void debugSendFiles(const QStringList &paths);
	void showSendFiles(std::vector<PendingFile> files);
	[[nodiscard]] std::vector<QString> mentionNames() const;
	[[nodiscard]] std::vector<std::pair<QString, QString>> mentionsIn(const QString &text) const;
	void setDropActive(bool active);
	void debugShowStickers();

protected:
	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void dragEnterEvent(QDragEnterEvent *e) override;
	void dragLeaveEvent(QDragLeaveEvent *e) override;
	void dropEvent(QDropEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct ReadingPosition {
		QString id;
		Bridge::Anchor anchor;
		int offset = 0;
	};
	[[nodiscard]] std::optional<ReadingPosition> readingPosition() const;
	bool restoreReadingPosition(const ReadingPosition &position);
	[[nodiscard]] bool atLiveBottom() const;
	void updateControlsGeometry();
	void checkLoadOlder();
	void checkLoadNewer();
	// Reads a page off this thread (Bridge::Core::readPage). `apply` runs at
	// once or later, never for a chat left meanwhile; changes that come in
	// between are told again after it.
	void loadPage(Bridge::Core::PageRequest request, int wait, Fn<void(std::vector<Bridge::Message>)> apply);
	// `apply` gets the page and whether the chat goes on after it.
	void loadAround(Bridge::Anchor anchor, int before, int after, int wait, Fn<void(std::vector<Bridge::Message>, bool hasNewer)> apply);
	void cancelPage();
	// Our reaction on a message as its bubble shows it, and which message to
	// change it on: a photo of an album also stands for the album.
	struct OwnReaction {
		QString id;
		QString emoji;
	};
	[[nodiscard]] OwnReaction ownReaction(const Bridge::Message &message) const;
	[[nodiscard]] QStringList bubbleIds(const QString &id) const;
	// The last row of the message menu: who saw the message and who reacted.
	void addPeopleRow(const Bridge::Message &message);
	void fillPeopleList(
		not_null<Ui::PopupMenu*> menu,
		const MessagePeople &people,
		bool own,
		Fn<void()> showInfo);
	void menuShot();
	// `scheduleAt`: unix seconds to send it then (0: now).
	void send(int64_t scheduleAt = 0);
public:
	// Screenshots: the schedule box (0) or the scheduled list (1).
	void debugSchedule(int which);
private:
	void composingChanged();
	void announceRecording(bool recording);
	void markReadIfVisible();
	[[nodiscard]] bool atBottom() const;
	void scrollToBottom();
	// tdesktop's animated scroll (jump to a message, to the bottom).
	// `above`: what stays in view over the message; a third of the chat.
	void animatedScrollTo(int top, const QString &messageId = {}, std::optional<int> above = {});
	void focusField();
	bool handleChatKey(not_null<QKeyEvent*> e);
	void escape();
	Ui::Animations::Simple _scrollAnimation;
	// tdesktop's floating date: the day of the top message, shown while
	// the list scrolls and faded out once it stops.
	object_ptr<Ui::RpWidget> _floatingDate = { nullptr };
	QString _floatingDateText;
	crl::time _chatShownAt = 0;
	Ui::Animations::Simple _floatingDateAnimation;
	bool _floatingDateShown = false;
	QTimer _floatingDateHide;
	void updateFloatingDate();
	// The reply / edit bar slides open and closed.
	Ui::Animations::Simple _replyBarAnimation;
	bool _replyBarShown = false;
	// The link preview bar slides open and closed.
	Ui::Animations::Simple _previewBarAnimation;
	bool _previewBarShown = false;
	QString _previewShownTitle;
	QString _previewShownDesc;
	// The pinned and player bars slide open and closed.
	Ui::Animations::Simple _pinnedBarAnimation;
	bool _pinnedBarShown = false;
	Ui::Animations::Simple _playerBarAnimation;
	bool _playerBarShown = false;
	// Top bar clickable header hover.
	Ui::Animations::Simple _headerHoverAnimation;
	bool _headerOver = false;
	// Modern look floating compose pill.
	bool _modern = false;
	[[nodiscard]] QRect composePillRect() const;
	// The jump-to-bottom and mention buttons fade in and out.
	Ui::Animations::Simple _toDownAnimation;
	bool _toDownShown = false;
	Ui::Animations::Simple _toMentionAnimation;
	bool _toMentionShown = false;
	// tdesktop's typing animation in the top bar.
	Ui::Animations::Basic _typingAnimation;
	void updatePresenceText();
	void repaintTopBar();
	void setupEmojiPanel();
	void updateEmojiPanelGeometry();
	void setupInner();
	void showMessageMenu(const Bridge::Message &message, QPoint globalPosition);
	// A group message's reaction clicked: who reacted with that emoji.
	void showReactorsMenu(const QString &id, const QString &emoji, QPoint globalPosition);
	void startReply(const Bridge::Message &message);
	void startEdit(const Bridge::Message &message);
	// A channel: only text can be posted, and only in one we run.
	[[nodiscard]] bool channel() const;
	void postToChannel(const QString &text);
	void channelPostDone(bool ok, const QString &error);
	// The message field as WhatsApp's markup, and filling it with a stored
	// text (people by name; send() knows who they are).
	[[nodiscard]] QString fieldText() const;
	void setFieldText(const QString &stored);
	void cancelReplyOrEdit();
	void setBar(bool edit, const QString &id, const QString &title, const QString &text);
	void jumpToMessage(const QString &id);
	void openMedia(const QString &id);
	void chooseFiles();
	// Voice notes: hold the mic button (shown while the field is empty).
	void startRecording();
	void finishRecording(bool send);
	void updateSendButton();
	[[nodiscard]] bool recordMode() const;
	int _preparingAttachments = 0;
	void sendFiles(const std::vector<PendingFile> &files, const QString &caption, bool compress, bool viewOnce = false);
	Ui::Animations::Simple _dropAnimation;
	bool _dropActive = false;
	void toggleVoice(const QString &id);
	void stopVoice();
	void updatePlayback();
	[[nodiscard]] int barHeight() const;

	const not_null<Bridge::Core*> _core;
	QString _chat;
	QString _title;
	bool _verified = false;
	QString _typingText;
	QString _presenceText;
	std::optional<Bridge::Presence> _presence;
	QTimer _presenceRefresh;
	QTimer _identityRefresh;
	bool _group = false;
	bool _pageLoading = false;
	std::vector<Bridge::MessagesChanged> _pageUpdates; // came while a page loads
	bool _storeExhausted = false;
	// Showing an older part of the chat: newer messages load on scroll.
	bool _hasNewer = false;
	bool _adjustingHistory = false;
	bool _pinToBottomOnOpen = false;
	std::map<QString, ReadingPosition> _readingPositions;
	bool _askedPhone = false;
	bool _composing = false;
	QTimer _composingTimer;
	QTimer _draftTimer; // saves the draft a moment after typing stops
	void saveDraft();
	void loadDraft();
	QTimer _typingExpire;

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<Inner> _inner;
	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::IconButton> _sendButton;
	object_ptr<Ui::IconButton> _emojiButton;
	// tdesktop's clock beside the emoji button: this chat's scheduled
	// messages (zapfastX).
	object_ptr<Ui::IconButton> _scheduledButton;
	bool _hasScheduled = false;
	void refreshScheduled();
	void showSendMenu();
	void scheduleFiles(const std::vector<PendingFile> &files, const QString &caption, bool compress, int64_t at);
	base::unique_qptr<Ui::PopupMenu> _sendMenu;
	object_ptr<Ui::IconButton> _topBarBack;
	bool _backShown = false;
	rpl::event_stream<> _closeRequests;
	[[nodiscard]] int topBarLeft() const;
	[[nodiscard]] bool narrowTopBar() const;
	void jumpToDay(QDate day);
	object_ptr<Ui::IconButton> _infoButton;
	object_ptr<Ui::IconButton> _searchButton;
	object_ptr<Ui::IconButton> _callButton;
	object_ptr<Ui::IconButton> _videoCallButton;
	object_ptr<Ui::IconButton> _moreButton;
	rpl::event_stream<QPoint> _moreRequests;
	bool _infoShown = false;
	object_ptr<ChatSearchBar> _searchBar;
	// Instead of the composer: "Unblock", or why we can't write here.
	object_ptr<Ui::AbstractButton> _restrictBar;
	QString _restriction;
	bool _restrictionClickable = false;
	object_ptr<Ui::AbstractButton> _toDown;
	int _toDownUnread = 0; // new incoming messages below the view
	// Unread messages that @mention us or reply to us, oldest first.
	object_ptr<Ui::AbstractButton> _toMention;
	std::vector<QString> _unreadMentions;
	QString _searchQuery; // the in-chat search's words
	// Stickers with sound: plays three times, as WhatsApp does.
	void playStickerSound(const QString &id);
	std::unique_ptr<QMediaPlayer> _soundPlayer;
	std::unique_ptr<QAudioOutput> _soundOutput;
	QString _soundPending; // downloading, to play when it arrives
	// Asked the phone for older messages: no answer by then, a hint.
	QTimer _phoneHistoryTimer;
	bool _backendConnected = false;
	void clearOlderPhoneRequest();
	void updateToDown();
	void toDownClicked();
	QString _membersText; // groups: "N members" once known
	// ZF11: the open group's community (read on open and on ChatsChanged).
	QString _communityId;
	QString _communityName;
	QRect _switcherRect;
	void updateCommunity();
	void showCommunitySwitcher();
	QString _reactTarget; // the emoji panel picks a reaction for this message
	// Link preview for the message being typed.
	std::unique_ptr<Window::LinkPreviewFetcher> _previewFetcher;
	ComposerPreviewController _previewController;
	QImage _previewThumbnail;
	QTimer _previewTimer;
	object_ptr<Ui::IconButton> _previewCancel = { nullptr };
	void checkLinkPreview();
	void syncPreviewBar(bool animate);
	// Background preview hydration for incoming hyperlinks without embedded metadata.
	std::unique_ptr<Window::LinkPreviewFetcher> _hydrateFetcher;
	QStringList _hydrateQueue;
	QString _hydratingUrl;
	void enqueueMissingPreviews();
	void pumpHydration();
	// A business message's button (open, call, copy, reply, list).
	void businessButtonClicked(const QString &id, int index);
	// Attach menu: share a contact, or a place by its coordinates.
	void chooseContact();
public:
	// EVT-01: the New Event box (attach menu).
	void showEventBox();
private:
	void saveMedia(const QString &chat, const QString &id, const Bridge::Media &media);
	void saveAlbum(const QString &chat, const std::vector<QString> &ids);
	void chooseLocation();
	[[nodiscard]] int previewBarHeight() const;
	[[nodiscard]] int replyBarHeight() const;
	// @mentions: the group's members (from its metadata), the picker, and
	// what was inserted ("@Name" -> JID) for the message being typed.
	std::vector<std::pair<QString, QString>> _groupMembers; // jid, name
	std::vector<std::pair<QString, QString>> _mentionsTyped; // "@Name", jid
	object_ptr<Ui::RpWidget> _mentionList;
	std::vector<std::pair<QString, QString>> _mentionShown; // jid, name
	int _mentionSelected = 0;
	void updateMentionList();
	void chooseMention(int index);
	bool eventFilter(QObject *o, QEvent *e) override;
	int64_t _ephemeral = 0; // the chat's disappearing-messages timer
	object_ptr<Ui::IconButton> _attachButton;
	object_ptr<Ui::IconButton> _barCancel;
	base::unique_qptr<Ui::PopupMenu> _menu;
	base::unique_qptr<Ui::PopupMenu> _subMenu;
	// Reply or edit bar above the field: the target message id, or empty.
	rpl::event_stream<std::pair<QString, QString>> _forwardRequests;
	rpl::event_stream<Bridge::Message> _viewRequests;
	rpl::event_stream<QString> _infoRequests;
	rpl::event_stream<QString> _communityOpens;
	rpl::event_stream<QString> _communityOverviewRequests;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
	rpl::event_stream<QString> _phoneRequests;
	QString _menuLink; // the link right-clicked for the message menu
	rpl::event_stream<QString> _chatRequests;
	rpl::event_stream<QString> _profileRequests;
	rpl::event_stream<std::pair<QString, QStringList>> _forwardManyRequests;
	// Multi-select: tdesktop's bar over the chat header.
	object_ptr<Ui::RoundButton> _selectForward;
	object_ptr<Ui::RoundButton> _selectCopy;
	object_ptr<Ui::RoundButton> _selectDelete;
	object_ptr<Ui::RoundButton> _selectCancel;
	void updateSelectionBar();
	void copySelected();
	void deleteSelected();
	rpl::event_stream<std::pair<QString, QString>> _showMessageRequests;
	// Voice/audio playback; it outlives switching chats (one per window).
	std::unique_ptr<Media::AudioPlayer> _player;
	object_ptr<Media::PlayerBar> _playerBar;
	// Pinned messages bar (newest pin first; clicking cycles through them).
	object_ptr<Ui::RpWidget> _pinnedBar;
	object_ptr<Ui::IconButton> _pinnedClose;
	std::vector<Bridge::Message> _pins;
	int _pinIndex = 0;
	void refreshPins();
	[[nodiscard]] int pinnedBarHeight() const;
	void paintPinnedBar(QPainter &p);
	QString _continueId; // the next unheard note, playing once downloaded
	void playVoice(const Bridge::Message &message, double startAt = 0., const QString &chatOverride = {});
	void playNextAfter(const Media::Track &track);
	void playAdjacentAudio(int delta);
	[[nodiscard]] int playerBarHeight() const;
	// Recording a voice note into memory (Opus in Ogg).
	std::unique_ptr<VoiceRecorder> _voiceRecorder;
	QElapsedTimer _recordStarted;
	QTimer _recordTick;
	bool _recording = false;
	bool _recordCancelHint = false;
	// Slid up while holding the mic: recording continues hands-free.
	bool _recordLocked = false;
	double _recordDragProgress = 0.;
	QPoint _recordPressPos;
	QString _recordChat;
	qint64 _recordStateSent = 0; // when "recording audio..." was last sent
	bool _recordAnnounced = false;
	Ui::Animations::Basic _recordPulse;
	object_ptr<Ui::RpWidget> _recordLockBubble = { nullptr };
	void updateRecordLockGeometry();
	// Stopped while locked: listen before sending or deleting it.
	std::optional<VoiceRecorder::Result> _recorded;
	std::unique_ptr<Media::AudioPlayer> _previewPlayer;
	object_ptr<Ui::IconButton> _recordDelete;
	object_ptr<Ui::AbstractButton> _recordStop; // stop while locked, play in preview
	void lockRecording();
	void sendRecorded(const VoiceRecorder::Result &result);
	void stopRecordingToPreview();
	void discardRecording();
	void toggleRecordedPreview();
	void restoreCompose();
	void updateRestriction();
	bool editLastMessage();
	bool replyStep(bool older);
	void updateRecordControls();
	// Media clicked before it was downloaded: opened once it arrives.
	std::set<QString> _openWhenReady;
	QString _replyTo;
	// Replying privately: the group the quoted message is in.
	QString _replyChat;
	// "Reply Privately" chosen: the sender's chat opens with this quote.
	std::optional<std::pair<QString, Bridge::Message>> _privateReply;
	QString _editing;
	QString _editingText; // the field before anything was changed
	std::pair<QString, QString> _posting; // channel, text: until it is there
	QString _barTitle;
	QString _barText;
	object_ptr<Ui::InnerDropdown> _emojiDropdown = { nullptr };
	QPointer<EmojiPanel> _emojiPanel;
	QPointer<QObject> _draftEnd; // keeps a draft just loaded at its end
	QTimer _emojiHideCheck;
	int _composeHeight = 0;
	rpl::variable<int> _feedbackBottomInset = 0;
};

} // namespace History
