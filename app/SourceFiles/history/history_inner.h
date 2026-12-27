// SPDX-License-Identifier: GPL-3.0-or-later
//
// The message list of one chat: bubbles laid out top to bottom, only the
// visible ones painted. Bubble geometry, tail and date placement follow
// tdesktop's HistoryView::Message (history/view/history_view_message.cpp).
#pragma once

#include "ui/wa_markup.h"
#include "ui/click_handler.h"
#include "ui/helpers.h"
#include "ui/image_cache.h"
#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/effects/radial_animation.h"
#include "ui/text/text.h"
#include "ui/emoji_config.h"

#include <QtCore/QTimer>
#include <QtCore/QIODevice>

#include <map>
#include <memory>

namespace Ui::Whatagram {
class StickerPlayer;
} // namespace Ui::Whatagram

namespace Media {
class GifPlayer;
} // namespace Media

namespace History {

struct ContextRequest {
	Bridge::Message message;
	QPoint globalPosition;
	QString link; // the link under the cursor, if any
};

struct ReactionClick {
	QString id;
	QString emoji;
	bool mine = false;
};

class Inner final : public Ui::RpWidget {
public:
	Inner(QWidget *parent, bool group);

	// Right click on a message.
	[[nodiscard]] rpl::producer<ContextRequest> contextRequests() const;
	// Click on a reaction pill (toggles ours).
	[[nodiscard]] rpl::producer<ReactionClick> reactionClicks() const;
	// Floating hover quick-action pill (reply or heart react).
	[[nodiscard]] rpl::producer<QString> replyRequests() const;
	[[nodiscard]] rpl::producer<QString> reactRequests() const;
	// Click on a quote: the quoted message id.
	[[nodiscard]] rpl::producer<QString> quoteClicks() const;
	// Click on a poll option: (message id, option index).
	[[nodiscard]] rpl::producer<std::pair<QString, int>> pollClicks() const;
	// Click on a sticker's sound badge: the message id.
	[[nodiscard]] rpl::producer<QString> soundClicks() const;
	// The sticker whose sound plays (its badge shows it), or empty.
	void setSoundPlaying(const QString &id);
	// Click on a business message's button: (message id, button index).
	[[nodiscard]] rpl::producer<std::pair<QString, int>> buttonClicks() const;
	// Click on an @mention: the mentioned JID.
	[[nodiscard]] rpl::producer<QString> chatClicks() const;
	// Click on a sender's avatar picture (Telegram layout or groups): the sender JID.
	[[nodiscard]] rpl::producer<QString> avatarClicks() const;
	// Click on a phone number in a message: its digits.
	[[nodiscard]] rpl::producer<QString> phoneClicks() const;
	// Missing incoming hyperlink preview URLs for loaded messages.
	[[nodiscard]] QStringList missingPreviewUrls() const;
	void hydrateLinkPreview(const QString &url, const Bridge::WebPage &page);
	// A message double-clicked outside its text (Settings' quick action).
	[[nodiscard]] rpl::producer<QString> quickActions() const;
	// While a selection is dragged near an edge: scroll by this much.
	[[nodiscard]] rpl::producer<int> autoScrollRequests() const;
	// Resolves "@digits" in message text to a name and chat.
	void setMentionResolver(Ui::Whatagram::MentionResolver resolver);
	// A sender's name for their photo (Telegram's layout shows ours too).
	void setNameResolver(Fn<QString(const QString &jid)> resolver);
	// A message's earlier texts (shown when pointing at "edited").
	void setEditHistory(Fn<std::vector<std::pair<int64_t, QString>>(const QString &id)> loader);
	// Click on a photo, video or file: the message id.
	[[nodiscard]] rpl::producer<QString> mediaClicks() const;
	// A photo or sticker came into view and is not cached yet.
	[[nodiscard]] rpl::producer<QString> downloadRequests() const;
	[[nodiscard]] rpl::producer<QString> thumbRequests() const;
	[[nodiscard]] rpl::producer<QStringList> prefetchRequests() const;
	// The scroll area's visible part (in this widget's coordinates):
	// prefetch follows it.
	void setVisibleRange(int top, int bottom);
	// After reconnecting: what failed for a passing reason is asked again.
	void retryFailedMedia();
	// Reads a message's cached media (decrypted bytes).
	void setMediaLoader(Fn<QByteArray(const QString &id)> loader);
	void setPhotoStreamLoader(Fn<std::unique_ptr<QIODevice>(const QString &id)> loader);
	// The voice/audio message being played and how far (0..1).
	void setPlayback(const QString &id, double progress, bool playing, int durationSecs = 0, double speed = 1.);
	void setAudioMeta(const QString &id, const Ui::Whatagram::AudioMetadata &meta);
	// Multi-select (tdesktop's selection mode): clicks toggle messages.
	void toggleSelected(const QString &id);
	void clearSelection();
	// Picking messages with a click, before any is picked.
	void startSelecting();
	[[nodiscard]] bool selecting() const { return _selecting || !_selected.empty(); }
	// Text selected inside one message (drag, or double-click a word).
	[[nodiscard]] bool hasTextSelection() const;
	[[nodiscard]] TextForMimeData selectedText() const;
	void clearTextSelection();
	[[nodiscard]] const QString &textSelectionItem() const { return _textItem; }
	// Debug hook: ring paints since the last call.
	[[nodiscard]] int takeRingPaints() { return std::exchange(_ringPaints, 0); }
	void debugSelectText(const QString &id, int from, int till) {
		_textItem = id;
		_textSelection = TextSelection(uint16(from), uint16(till));
		update();
	}
	[[nodiscard]] const std::set<QString> &selected() const;
	// The selected messages in chat order.
	[[nodiscard]] std::vector<Bridge::Message> selectedMessages() const;
	[[nodiscard]] rpl::producer<> selectionChanges() const;
	// Who wrote the loaded messages (not us): (jid, name), each once.
	[[nodiscard]] std::vector<std::pair<QString, QString>> senders() const;
	// "Unread messages" above this message (empty: none).
	void setUnreadBar(const QString &id);
	// Download progress of a message's media (done < 0: no longer).
	void setProgress(const QString &id, int64_t done, int64_t total);
	void mediaCached(const QString &id);
	void setMediaFailed(const QString &id, bool permanent);
	[[nodiscard]] bool downloading(const QString &id) const;
	// Click on a voice note's waveform: (message id, fraction 0..1).
	[[nodiscard]] rpl::producer<std::pair<QString, double>> seekRequests() const;
	// The speed on the voice note that plays: clicked, or (with a place for
	// the menu) right-clicked.
	[[nodiscard]] rpl::producer<std::optional<QPoint>> speedRequests() const;

	[[nodiscard]] const Bridge::Message *find(const QString &id) const;
	// All member message IDs in album order when `id` belongs to a grouped album.
	[[nodiscard]] std::vector<QString> albumIds(const QString &id) const;
	// Top of the message's bubble, if it is loaded.
	[[nodiscard]] std::optional<int> bubbleTop(const QString &id) const;
	[[nodiscard]] const Bridge::Message *messageAtViewportTop(int y) const;
	[[nodiscard]] std::optional<int> nearestBubbleTop(Bridge::Anchor anchor) const;
	// Briefly tints a message (after jumping to it).
	void highlight(const QString &id);
	// Selects the first match of `query` in a message's text (search).
	void selectMatch(const QString &id, const QString &query);
	// The day of the message at this height ("November 26"), for the
	// floating date while scrolling.
	[[nodiscard]] QString dayTitleAt(int y) const;
	// Whether a day's own date chip is drawn within [from, till).
	[[nodiscard]] bool dateChipWithin(int from, int till) const;

	// Replaces all items.
	void setMessages(std::vector<Bridge::Message> messages);
	// Adds older items above the current ones.
	void prepend(std::vector<Bridge::Message> messages);
	// Updates items with known ids and inserts new ones in order.
	void upsert(std::vector<Bridge::Message> messages, bool animate = true);
	// Drops items (deleted for me).
	void remove(const QStringList &ids);

	[[nodiscard]] bool empty() const;
	[[nodiscard]] std::optional<Bridge::Anchor> firstAnchor() const;
	[[nodiscard]] std::optional<Bridge::Anchor> lastAnchor() const;
	[[nodiscard]] int itemCount() const;
	// Loaded messages older than `id`.
	[[nodiscard]] int countBefore(const QString &id) const;
	// Before adding a page: drops the newest (`keepOldest`) or oldest
	// messages past `limit`. Adding the page lays the rest out.
	bool makeRoom(int limit, bool keepOldest);
	// Short chats sit at the bottom of the visible area, as in tdesktop.
	void setMinHeight(int height);
	// The area the wallpaper covers, from the scroll area's top left: the
	// whole chat, so what is behind the header and the composer goes on here.
	void setWallpaperArea(QRect area);
	// Tests: the message under the mouse, held down, and the list changes.
	void debugHeldTargets();

	int resizeGetHeight(int newWidth) override;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Pill {
		QString emojiText;
		EmojiPtr emoji = nullptr;
		QString count;
		bool mine = false;
		QRect rect; // relative to the bubble
		int member = -1;
		int64_t total = 0;
		// Newest reactors (JID, name), from the core; shown as userpics in
		// place of the count when everyone is known (tdesktop's rule, see
		// ResolvePillUserpics), else empty.
		std::vector<std::pair<QString, QString>> senders;
		bool userpics = false;
	};
	struct Item {
		// tdesktop: photos and videos fill the bubble to its edges; the
		// media's corners follow the bubble's where it touches them.
		bool bleed = false;
		bool mediaAtTop = false;
		bool mediaAtBottom = false;
		Bridge::Message message;
		Ui::Text::String text;
		QString label; // media kind label, drawn above the text
		QString time;
		QString name;
		QString nameSecondary;
		QString namePhone; // raw +digits for click-to-copy
		mutable QRect nameRect; // relative to the bubble (when name itself is a phone)
		mutable QRect nameSecondaryRect; // relative to the bubble
		int nameColor = 0;
		bool nameUnsaved = false;
		// Quote of a reply.
		QString quoteName;
		Ui::Text::String quoteText; // wraps to kQuoteMaxLines
		int quoteColor = 0;
		QRect quoteRect; // relative to the bubble
		std::vector<Pill> pills;
		int reactionsHeight = 0;
		// Media: a photo/video/sticker box, or a file row.
		bool visual = false;
		bool sticker = false;
		bool file = false;
		bool card = false; // a location or contact card
		bool poll = false; // a poll: question, options and tally
		bool call = false; // a call kept in the chat
		// Business buttons, at the bubble's bottom (WhatsApp's).
		int buttonsHeight = 0;
		// A link preview under the text (tdesktop's web page block).
		QString autoPreviewUrl; // normalized/first URL when message arrived without preview metadata
		QRect webPageRect; // relative to the bubble
		QImage webPageThumb;
		QImage thumbnail;
		QRect mediaRect; // relative to the bubble
		mutable QPixmap full;
		mutable QSize previewSize; // of `full`, set once a decode succeeded
		mutable qreal previewDpr = 0.;
		mutable QSize requestedSize; // the last decode asked for
		mutable qreal requestedDpr = 0.;
		mutable int decodeFailures = 0;
		bool showDate = false;
		bool showName = false;
		bool attachedTop = false;
		bool attachedBottom = false;
		// Attached to a photo, video or sticker run: a wider gap, so
		// pictures don't run into each other.
		bool mediaGap = false;
		int top = 0;
		int height = 0;
		int bubbleTop = 0;
		int bubbleWidth = 0;
		int bubbleHeight = 0;
		int contentWidth = 0;
		int textHeight = 0;
		// A text of one to three emoji only: drawn large (WhatsApp,
		// tdesktop) instead of at the text size.
		std::vector<EmojiPtr> bigEmoji;
		int bigEmojiSize = 0;
		mutable QPoint textPosition; // relative to the bubble, set when painted
		bool infoOwnLine = false;
		bool infoInFile = false; // the time shares a file's last line
		bool infoInCall = false; // the time is on a call card's second line
		// Albums (tdesktop's grouped media): the first item of a run draws
		// the whole grid; the others are hidden inside it.
		std::vector<int> album; // member item indices, the leader first
		std::vector<QRect> albumRects; // relative to the bubble
		bool albumHidden = false;
		bool unreadBar = false; // "Unread messages" above this one
		int albumLeader = -1;
		int albumQuote = -1;
		bool albumPills = false;
		int64_t albumStatus = Bridge::Status::None;
		bool albumFailed = false;
		bool albumDeleted = false;
		bool albumInheritedText = false;
	};

	[[nodiscard]] std::vector<Pill> makePills(const Bridge::Message &message) const;
	[[nodiscard]] QString reactorName(const QString &jid) const;
	static void ResolvePillUserpics(std::vector<Pill> &pills, bool group);
	[[nodiscard]] QString pillLabel(const Pill &pill) const;
	[[nodiscard]] Item makeItem(Bridge::Message &&message, const Item *old = nullptr) const;
	void refreshNeighbours();
	void layoutItem(Item &item, int width) const;
	void paintItem(QPainter &p, const Item &item);
	void paintDate(QPainter &p, const Item &item) const;
	[[nodiscard]] int infoWidth(const Item &item) const;
	[[nodiscard]] QString fileTitle(const Item &item) const;
	[[nodiscard]] int dateHeight() const;
	[[nodiscard]] QRect bubbleRect(const Item &item) const;
	void paintQuote(QPainter &p, const Item &item, QRect bubble) const;
	void paintReactions(QPainter &p, const Item &item, QRect bubble) const;
	void paintMedia(QPainter &p, const Item &item, QRect bubble, const QPainterPath &clip);
	// One photo / video / sticker into `rect` (absolute).
	// `clip`: the media's outline (null: rounded by msgMediaRadius).
	void paintNotice(QPainter &p, const Item &item) const;
	void paintVisual(QPainter &p, const Item &item, QRect rect, const QPainterPath *clip = nullptr);
	void requestPhotoPreview(const Item &item, QSize target, qreal dpr);
	void paintFile(QPainter &p, const Item &item, QRect bubble) const;
	void paintCard(QPainter &p, const Item &item, QRect bubble) const;
	void paintCall(QPainter &p, const Item &item, QRect bubble) const;
	// The bubble sits on the right (ours, in WhatsApp's layout).
	[[nodiscard]] bool onRight(const Item &item) const;
	// The sender's photo beside the run's last bubble: others' in groups,
	// everyone's in Telegram's layout.
	[[nodiscard]] bool hasPhoto(const Item &item) const;
	// A single photo/video the phone no longer has, drawn as one line.
	[[nodiscard]] bool compactMissing(const Item &item) const;
	void paintMissingLine(QPainter &p, const Item &item, QRect rect) const;
	[[nodiscard]] QRect avatarRect(const Item &item) const;
	Fn<QString(const QString &jid)> _nameResolver;
	Fn<std::vector<std::pair<int64_t, QString>>(const QString &id)> _editHistory;
	// The kept deleted message being pointed at (uncovered).
	QString _uncovered;
	std::set<QString> _unfolded;
	QString _historyShownFor;
	[[nodiscard]] bool covered(const Item &item) const;
	// zapfastX 0023: a kept deletion folded to one line until clicked.
	[[nodiscard]] bool folded(const Item &item) const;
	[[nodiscard]] QString deletedByText(const Item &item, const QString &action) const;
	void paintPill(QPainter &p, const Item &item, const QString &text) const;
	bool _screenPrivacy = false;
	bool _loaded = false; // the messages were asked for and came
	bool _modern = false;
	[[nodiscard]] QRect infoRect(const Item &item) const;
	bool _allLeft = false;
	int _messageSpacing = 0;
	bool _compactMissing = true; // Data and Storage › Missing media
	bool _groupMedia = true; // Chat Settings › Group photos sent together
	int _senderDisplay = 0; // Window::GroupSenderDisplay
	int _senderLayout = 0; // Window::GroupSenderLayout
	bool _senderUnknownRight = false; // Window::GroupSenderUnknownRight
	int _unsavedNameStyle = 1; // Window::UnsavedNameStyle
	void paintPoll(QPainter &p, const Item &item, QRect bubble) const;
	void paintButtons(QPainter &p, const Item &item, QRect bubble) const;
	void paintWebPage(QPainter &p, const Item &item, QRect bubble) const;
	[[nodiscard]] int webPageHeight(const Item &item, int width) const;
	void paintInfoOver(QPainter &p, const Item &item, QRect media) const;
	void schedulePrefetch();
	void prefetchNow();
	void keepDecodedPreview(Item &item, Item &old) const;
	void requestDownload(const Item &item) const;

	// What is under the mouse.
	struct Target {
		int item = -1;
		int pill = -1; // reaction pill index
		int hoverAction = -1; // floating hover pill: 0 reply, 1 react
		bool avatar = false;
		bool quote = false;
		bool media = false;
		bool text = false;
		ClickHandlerPtr link; // a link or mention in the text
		double seek = -1.; // >= 0: a click on a voice note's waveform
		int pollOption = -1; // a click on a poll's option
		int button = -1; // a business message's button
		bool sound = false; // a sticker's sound badge
		bool speed = false; // the speed on the voice note that plays
		bool fold = false; // a folded deletion's line
		bool namePhone = false; // clickable phone number when name itself is the number
		bool nameSecondary = false; // clickable phone number in sender header
		explicit operator bool() const { return item >= 0; }
		friend bool operator==(const Target &, const Target &) = default;
	};
	[[nodiscard]] Target targetAt(QPoint point) const;
	[[nodiscard]] QRect speedRect(const Item &item) const; // in the bubble
	[[nodiscard]] QRect infoOverRect(const Item &item, QRect media) const;
	[[nodiscard]] QString noticeText(const Item &item) const;
	[[nodiscard]] double seekFractionAt(int itemIndex, int x) const;
	[[nodiscard]] QRect hoverPillRect(const Item &item) const;
	void paintHoverPill(QPainter &p, const Item &item, double shown) const;
	[[nodiscard]] int itemIndexAt(int y) const;

	const bool _group;
	int _minHeight = 0;
	QRect _wallpaperArea;
	std::vector<Item> _items;
	Target _pressed;
	Target _overTarget;
	// Those two know their message by its place in _items: every change of
	// the list goes between these, which find it again or let it go.
	struct HeldTargets {
		QString over;
		QString pressed;
	};
	[[nodiscard]] HeldTargets holdTargets() const;
	void restoreTargets(const HeldTargets &held);
	[[nodiscard]] bool pointedAt(const Item &item) const;
	QString _highlighted;
	Ui::Animations::Simple _highlightAnimation;
	QTimer _highlightTimer;
	rpl::event_stream<ContextRequest> _contextRequests;
	rpl::event_stream<ReactionClick> _reactionClicks;
	rpl::event_stream<QString> _replyRequests;
	rpl::event_stream<QString> _reactRequests;
	rpl::event_stream<QString> _quoteClicks;
	rpl::event_stream<QString> _chatClicks;
	rpl::event_stream<QString> _avatarClicks;
	rpl::event_stream<std::pair<QString, int>> _pollClicks;
	rpl::event_stream<std::pair<QString, int>> _buttonClicks;
	rpl::event_stream<QString> _soundClicks;
	QString _soundPlaying;
	bool _stickerSounds = true; // Settings: play stickers' sounds
	[[nodiscard]] QRect soundBadgeRect(const Item &item) const; // relative to the bubble
	// The business button under the mouse: (message id, index).
	std::pair<QString, int> _overButton = { QString(), -1 };
	Ui::Whatagram::HoverAnimator<std::pair<QString, int>> _buttonHover;
	mutable Ui::Whatagram::RowRipple<std::pair<QString, int>> _buttonRipple;
	// Floating hover quick-action pill beside the hovered bubble.
	QString _hoverRowId;
	QString _pendingHoverId;
	QTimer _hoverPillTimer;
	Ui::Animations::Simple _hoverPillAnim;
	int _hoverPillButton = -1;
	rpl::event_stream<std::pair<QString, double>> _seekRequests;
	rpl::event_stream<std::optional<QPoint>> _speedRequests;
	// Where a voice note's waveform is drawn, relative to the bubble.
	[[nodiscard]] QRect waveformRect(const Item &item) const;
	void paintWaveform(QPainter &p, const Item &item, QRect rect) const;
	Ui::Whatagram::MentionResolver _mentions;
	rpl::event_stream<QString> _mediaClicks;
	mutable rpl::event_stream<QString> _downloadRequests;
	mutable rpl::event_stream<QStringList> _prefetchRequests;
	mutable std::set<QString> _requested;
	mutable std::map<QString, bool> _failedMedia;
	// Background prefetches that stopped (failed or cancelled): not prefetched
	// again until reconnect; a visible item still asks through paint.
	mutable std::set<QString> _prefetchStopped;
	// Asked for by a painted (visible) bubble: sent once even when a
	// background prefetch already queued it, so the core moves it first.
	mutable std::set<QString> _priorityRequested;
	mutable rpl::event_stream<QString> _thumbRequests;
	mutable std::set<QString> _thumbRequested;
	int _visibleTop = 0;
	int _visibleBottom = 0;
	QTimer *_prefetchTimer = nullptr;
	QString _unreadBarId;
	std::set<QString> _selected;
	bool _selecting = false;
	// The symbol under a point in an item's text (nullopt: not on text).
	[[nodiscard]] std::optional<uint16> textSymbolAt(int index, QPoint point) const;
	[[nodiscard]] int indexOfId(const QString &id) const;
	QString _textItem; // the message whose text is selected
	TextSelection _textSelection;
	uint16 _textAnchor = 0;
	bool _textDragging = false;
	QPoint _pressPoint;
	rpl::event_stream<> _selectionChanges;
	// Dragging from one message to another selects whole messages
	// (tdesktop); near the edges the list scrolls along.
	void updateDrag(QPoint point);
	void autoScrollTick();
	bool _dragMessages = false;
	QTimer _autoScrollTimer;
	// Animated stickers on screen (WebP and Lottie), by message id; ones
	// not painted for a while stop and are dropped.
	struct StickerSlot {
		std::shared_ptr<Ui::Whatagram::StickerPlayer> player;
		int64_t painted = 0;
		QRect rect;
	};
	mutable std::map<QString, StickerSlot> _stickerPlayers;
	mutable std::set<QString> _staticStickers; // tried: one frame only
	mutable std::set<QString> _stickerPending;
	QTimer _stickerTimer;
	void stickerTick();
	// GIFs on screen play in a loop, a few at a time.
	struct GifSlot {
		std::unique_ptr<Media::GifPlayer> player;
		QRect rect;
	};
	std::map<QString, GifSlot> _gifs;
	std::set<QString> _brokenGifs;
	QTimer _gifTimer;
	void gifTick();
	bool paintGifFrame(QPainter &p, const Item &item, QRect rect);
	[[nodiscard]] bool rowVisible(const QString &id, int height) const;
	// The switches in Settings, read again every other second.
	struct AnimationSwitches {
		bool stickers = true;
		bool gifs = true;
		crl::time read = 0;
	};
	mutable AnimationSwitches _switches;
	[[nodiscard]] const AnimationSwitches &animationSwitches() const;
	void requestStickerPlayer(const QString &id, QRect rect) const;
	// Paints a sticker's animation frame into `rect`; false if it has none.
	bool paintStickerFrame(QPainter &p, const Item &item, QRect rect) const;
	rpl::event_stream<int> _autoScrollRequests;
	// A third click after a double click selects the paragraph.
	crl::time _doubleClickAt = 0;
	QPoint _doubleClickPoint;
	rpl::event_stream<QString> _phoneClicks;
	rpl::event_stream<QString> _quickActions;
	// Quotes and code blocks in text, tinted for in / out bubbles.
	mutable Ui::Text::QuotePaintCache _quoteIn;
	mutable Ui::Text::QuotePaintCache _quoteOut;
	mutable Ui::Text::QuotePaintCache _preIn;
	mutable Ui::Text::QuotePaintCache _preOut;
	// Messages that just arrived fade and slide in.
	std::map<QString, crl::time> _appearing;
	Ui::Animations::Basic _appearAnimation;
	[[nodiscard]] double appearProgress(const QString &id) const;
	// Running downloads: message id -> fraction 0..1 (0 until known).
	std::map<QString, double> _progress;
	mutable int _ringPaints = 0;
	crl::time _ringStarted = 0;
	mutable std::map<QString, QRect> _ringRects; // widget coordinates, last paint
	mutable std::map<QString, std::unique_ptr<Ui::RadialAnimation>> _downloadRadials;
	// tdesktop's round download control over media: an arrow to start,
	// a progress ring with a cross to cancel.
	void updateRing(const QString &id);
	void paintDownloadControl(QPainter &p, QRect circle, const QString &id, bool overMedia) const;
	Fn<QByteArray(const QString &id)> _mediaLoader;
	Fn<std::unique_ptr<QIODevice>(const QString &id)> _photoStreamLoader;
	mutable std::set<QString> _decodingPreviews;
	// ZF7: decoded previews (`Item::full`) by message id, within
	// kPreviewCacheBytes; the least recently drawn are dropped first.
	mutable Ui::Whatagram::ByteLru<QString, char> _previewLru{ Ui::Whatagram::kPreviewCacheBytes };
	QString _ownReplyName = u"You"_q; // as last applied to the quotes
	mutable std::map<QString, Ui::Whatagram::AudioMetadata> _audioMeta;
	mutable std::set<QString> _audioMetaChecked;
	void requestAudioMetadata(const QString &id, const QString &mime) const;
	QString _playingId;
	double _playProgress = 0.;
	double _playSpeed = 1.;
	bool _playing = false;
	int _playDuration = 0;
};

} // namespace History
