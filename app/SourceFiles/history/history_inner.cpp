// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/history_inner.h"
#include "ui/system_emoji.h"
#include "window/link_preview.h"
#include "window/settings_box.h"
#include "settings/settings_preferences.h"
#include "window/theme.h"
#include <QtWidgets/QToolTip>

#include <QtGui/QClipboard>
#include <QtGui/QCursor>
#include <QtGui/QGuiApplication>

#include "ui/helpers.h"
#include "ui/thumbnail_blur.h"
#include "ui/text_match.h"
#include "perf/perf_probe.h"
#include "window/background.h"
#include "window/feedback.h"
#include "ui/basic_click_handlers.h"
#include "media/gif_player.h"
#include "media/playback.h"
#include "media/waveform.h"
#include "window/auto_download.h"
#include "ui/painter.h"
#include "ui/sticker_player.h"
#include "styles/style_whatagram.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtGui/QPainterPath>
#include <QtGui/QTextLayout>
#include <QtGui/QtEvents>
#include <QtCore/QFileInfo>
#include <QtCore/QRegularExpression>
#include <QtCore/QThreadPool>
#include <QtCore/QTimer>
#include <QtWidgets/QApplication>

namespace History {
namespace {

// The line over a forwarded message (Telegram's "Forwarded from" place).
// WhatsApp never says who wrote a forward, only how far it travelled
// and, for a channel post, the channel.
struct ForwardHeader {
	QString lead;
	QString name; // semibold after the lead
	bool many = false; // double arrow
};

ForwardHeader ForwardHeaderOf(const Bridge::Message &m) {
	if (!m.forwardedFrom.isEmpty()) {
		return { u"Forwarded from "_q, m.forwardedFrom };
	} else if (m.forwardedMany) {
		return { u"Forwarded many times"_q, QString(), true };
	}
	return { u"Forwarded"_q };
}

// The arrow(s) and the gap to the label: what measuring and painting
// both use.
int ForwardIconWidth(const ForwardHeader &h) {
	return st::msgForwardedIcon
		+ (h.many ? st::msgForwardedManyShift : 0)
		+ st::msgForwardedIconSkip;
}

int ForwardHeaderWidth(const ForwardHeader &h) {
	return ForwardIconWidth(h)
		+ st::msgForwardedFont->width(h.lead)
		+ (h.name.isEmpty() ? 0 : st::msgForwardedNameFont->width(h.name));
}

// The line's height, with its gap to what is under it.
int ForwardHeaderHeight() {
	return st::msgForwardedFont->height + st::msgForwardedSkip;
}

// A curved forward arrow, outlined with rounded ends and joins, in an
// msgForwardedIcon box. Drawn from a 13 unit grid:
// M1.5 11 Q1.5 6 7 6 H12 M7.5 2 L12 6 L7.5 10.
void PaintForwardArrow(QPainter &p, QPointF at, const QColor &color) {
	auto hq = PainterHighQualityEnabler(p);
	const auto u = st::msgForwardedIcon / 13.;
	const auto point = [&](double x, double y) {
		return at + QPointF(x * u, y * u);
	};
	auto path = QPainterPath();
	path.moveTo(point(1.5, 11.));
	path.quadTo(point(1.5, 6.), point(7., 6.));
	path.lineTo(point(12., 6.));
	path.moveTo(point(7.5, 2.));
	path.lineTo(point(12., 6.));
	path.lineTo(point(7.5, 10.));
	p.strokePath(path, QPen(color, 1.5 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
}

void PaintForwardHeader(QPainter &p, int x, int y, int width, const ForwardHeader &h, const QColor &color) {
	const auto font = st::msgForwardedFont;
	// The arrow's strokes span the middle of its box (2..11 of 13), so
	// centering the box on the line centers the arrow on the label.
	const auto iconTop = y + (font->height - st::msgForwardedIcon) / 2.;
	if (h.many) {
		// The arrow behind, fainter, so the two outlines stay apart.
		auto faded = color;
		faded.setAlphaF(color.alphaF() * 0.5);
		PaintForwardArrow(p, QPointF(x, iconTop), faded);
		PaintForwardArrow(p, QPointF(x + st::msgForwardedManyShift, iconTop), color);
	} else {
		PaintForwardArrow(p, QPointF(x, iconTop), color);
	}
	auto left = x + ForwardIconWidth(h);
	auto available = std::max(width - ForwardIconWidth(h), 0);
	p.setPen(color);
	p.setFont(font);
	const auto lead = font->elided(h.lead, available);
	p.drawText(left, y + font->ascent, lead);
	if (!h.name.isEmpty() && lead == h.lead) {
		const auto used = font->width(h.lead);
		left += used;
		available -= used;
		const auto nameFont = st::msgForwardedNameFont;
		p.setFont(nameFont);
		p.drawText(left, y + font->ascent, nameFont->elided(h.name, std::max(available, 0)));
	}
}

// Consecutive messages from one sender within this window share a group
// (smaller gaps, one tail, one name), as in tdesktop.
constexpr auto kAttachWindow = 15 * 60;
constexpr auto kHighlightDuration = 1500;
constexpr auto kAppearDuration = crl::time(220);
// Within this distance of the list's edge a selection drag scrolls it.
constexpr auto kAutoScrollZone = 36;

QPainterPath BubblePath(QRectF r, qreal tl, qreal tr, qreal br, qreal bl) {
	auto path = QPainterPath();
	path.moveTo(r.left() + tl, r.top());
	path.lineTo(r.right() - tr, r.top());
	path.arcTo(r.right() - 2 * tr, r.top(), 2 * tr, 2 * tr, 90, -90);
	path.lineTo(r.right(), r.bottom() - br);
	path.arcTo(r.right() - 2 * br, r.bottom() - 2 * br, 2 * br, 2 * br, 0, -90);
	path.lineTo(r.left() + bl, r.bottom());
	path.arcTo(r.left(), r.bottom() - 2 * bl, 2 * bl, 2 * bl, -90, -90);
	path.lineTo(r.left(), r.top() + tl);
	path.arcTo(r.left(), r.top(), 2 * tl, 2 * tl, 180, -90);
	path.closeSubpath();
	return path;
}

bool SameAuthorGroup(const Bridge::Message &a, const Bridge::Message &b) {
	return (a.fromMe == b.fromMe)
		&& (a.sender == b.sender)
		&& (std::abs(b.ts - a.ts) < kAttachWindow)
		&& (Ui::Whatagram::DayKey(a.ts) == Ui::Whatagram::DayKey(b.ts));
}

// A reply's quoted text wraps (keeping its own line breaks) up to this
// many lines before it is elided, as Telegram shows it, not cut to one.
constexpr auto kQuoteMaxLines = 3;

int QuoteHeight(const Ui::Text::String &text, int width) {
	const auto &padding = st::msgReplyPadding;
	const auto line = st::msgReplyTextFont->height;
	const auto available = std::max(width - padding.left() - padding.right(), 1);
	const auto lines = text.isEmpty()
		? 1
		: std::clamp(text.countHeight(available) / line, 1, kQuoteMaxLines);
	return padding.top()
		+ st::msgReplyNameFont->height
		+ lines * line
		+ padding.bottom();
}

// A long file name loses its middle, not its end: the extension (and a
// few letters before it) stays readable, as in Telegram.
QString ElideFileName(const style::font &font, const QString &name, int width) {
	if (font->width(name) <= width) {
		return name;
	}
	const auto dot = int(name.lastIndexOf(u'.'));
	const auto extension = (dot > 0) ? (int(name.size()) - dot) : 0;
	if (extension > 1 && extension <= 8) {
		const auto tail = name.mid(std::max(dot - 3, 1));
		const auto tailWidth = font->width(tail);
		if (tailWidth * 2 <= width) {
			return font->elided(name.left(name.size() - tail.size()), width - tailWidth) + tail;
		}
	}
	return font->elided(name, width, Qt::ElideMiddle);
}

QString FormatSize(int64_t bytes) {
	if (bytes < 1024) {
		return u"%1 B"_q.arg(bytes);
	} else if (bytes < 1024 * 1024) {
		return u"%1 KB"_q.arg(bytes / 1024);
	}
	return u"%1 MB"_q.arg(double(bytes) / (1024 * 1024), 0, 'f', 1);
}

QString FormatDuration(int seconds) {
	return Media::FormatDuration(qint64(seconds) * 1000);
}

// The cells of an album `total` wide, from its top left corner.
std::vector<QRect> AlbumCells(int count, int total) {
	// Rows of the grid by count (tdesktop-like): one wide on top for
	// three, then pairs and triples.
	static const auto kRows = std::array<std::vector<int>, 11>{ {
		{}, { 1 }, { 2 }, { 1, 2 }, { 2, 2 }, { 2, 3 }, { 3, 3 },
		{ 2, 2, 3 }, { 2, 3, 3 }, { 3, 3, 3 }, { 3, 3, 4 },
	} };
	auto result = std::vector<QRect>();
	const auto gap = st::msgAlbumSkip;
	auto y = 0;
	for (const auto inRow : kRows[std::clamp(count, 0, 10)]) {
		const auto cellWidth = (total - (inRow - 1) * gap) / inRow;
		const auto rowHeight = (inRow == 1) ? (total * 3 / 5) : std::min(cellWidth, total / 2);
		auto x = 0;
		for (auto k = 0; k != inRow; ++k) {
			// The last cell of a row takes what rounding left.
			const auto w = (k + 1 == inRow) ? (total - x) : cellWidth;
			result.push_back(QRect(x, y, w, rowHeight));
			x += w + gap;
		}
		y += rowHeight + gap;
	}
	return result;
}

bool IsVisual(Bridge::Kind kind) {
	return kind == Bridge::Kind::Image
		|| kind == Bridge::Kind::Video
		|| kind == Bridge::Kind::Sticker;
}

// One to three emoji and nothing else (spaces aside), as WhatsApp and
// tdesktop draw large.
std::vector<EmojiPtr> BigEmoji(const QString &text) {
	auto result = std::vector<EmojiPtr>();
	if (text.size() > 64) {
		return result;
	}
	const auto begin = text.constData();
	const auto end = begin + text.size();
	for (auto ch = begin; ch < end;) {
		if (ch->isSpace()) {
			++ch;
			continue;
		}
		auto length = 0;
		const auto emoji = Ui::Emoji::Find(ch, end, &length);
		if (!emoji || length <= 0 || result.size() == 3) {
			return {};
		}
		result.push_back(emoji);
		ch += length;
	}
	return result;
}

// Telegram Desktop's InlineList::countOptimalSize: the emoji, then either
// the reactors' userpics (overlapping) or the count.
int PillUserpicsWidth(int count) {
	const auto single = st::msgReactionUserpicSize;
	return single + (count - 1) * (single - st::msgReactionUserpicShift);
}

int PillWidth(const QString &label, int userpics) {
	const auto &padding = st::msgReactionPadding;
	if (userpics > 0) {
		// tdesktop's widthBaseUserpics: no right padding, the userpics'
		// own padding instead.
		return padding.left()
			+ st::msgReactionSize
			+ st::msgReactionUserpicsPadding.left()
			+ PillUserpicsWidth(userpics)
			+ st::msgReactionUserpicsPadding.right();
	}
	return padding.left()
		+ st::msgReactionSize
		+ st::msgReactionEmojiSkip
		+ st::msgReactionFont->width(label)
		+ padding.right();
}

// tdesktop (Reactions::InlineListDataFromMessage): userpics stand in for
// the counts when every reactor is known: always in a private chat, and in
// a group while there are no more than three reactions in all.
constexpr auto kMaxReactionUserpics = 3;


} // namespace

Inner::Inner(QWidget *parent, bool group)
: RpWidget(parent)
, _group(group) {
	setMouseTracking(true);
	_stickerTimer.setInterval(16);
	connect(&_stickerTimer, &QTimer::timeout, [=] { stickerTick(); });
	_gifTimer.setInterval(300);
	connect(&_gifTimer, &QTimer::timeout, [=] { gifTick(); });
	_allLeft = Window::MessagesOnLeft();
	_messageSpacing = Window::MessageSpacing();
	_stickerSounds = Window::StickerSounds();
	_screenPrivacy = Window::ScreenPrivacy();
	_modern = Window::ModernLook();
	_compactMissing = Window::CompactMissingMedia();
	_groupMedia = Window::GroupMediaSentTogether();
	_senderDisplay = int(Window::GroupSenderNameMode());
	_senderLayout = int(Window::GroupSenderNumberLayout());
	_senderUnknownRight = Window::GroupSenderUnknownRight();
	_unsavedNameStyle = int(Window::GroupUnsavedNameStyle());
	Window::SettingsChanges() | rpl::on_next([=] {
		if (const auto own = Window::OwnReplyName(); own != _ownReplyName) {
			_ownReplyName = own;
			for (auto &item : _items) {
				if (item.message.reply && item.message.reply->fromMe) {
					item.quoteName = own;
				}
			}
			update();
		}
		const auto senderDisplay = int(Window::GroupSenderNameMode());
		const auto senderLayout = int(Window::GroupSenderNumberLayout());
		const auto unknownRight = Window::GroupSenderUnknownRight();
		const auto unsavedStyle = int(Window::GroupUnsavedNameStyle());
		if (senderDisplay != _senderDisplay
			|| senderLayout != _senderLayout
			|| unknownRight != _senderUnknownRight
			|| unsavedStyle != _unsavedNameStyle) {
			_senderDisplay = senderDisplay;
			_senderLayout = senderLayout;
			_senderUnknownRight = unknownRight;
			_unsavedNameStyle = unsavedStyle;
			const auto mode = static_cast<Window::GroupSenderDisplay>(_senderDisplay);
			const auto unsaved = static_cast<Window::UnsavedNameStyle>(_unsavedNameStyle);
			const auto tilde = (unsaved == Window::UnsavedNameStyle::Tilde
				|| unsaved == Window::UnsavedNameStyle::TildeItalic);
			for (auto &item : _items) {
				const auto rawPhone = item.message.sender.endsWith(u"@s.whatsapp.net"_q)
					? Ui::Whatagram::FallbackTitle(item.message.sender)
					: QString();
				const auto phone = Ui::Whatagram::FormatPhoneNumber(rawPhone);
				const auto hasName = !item.message.senderName.isEmpty();
				item.nameSecondary = QString();
				item.namePhone = rawPhone;
				item.nameRect = QRect();
				item.nameSecondaryRect = QRect();
				item.nameUnsaved = false;
				if (mode == Window::GroupSenderDisplay::NumberOnly) {
					item.name = phone.isEmpty()
						? (hasName ? item.message.senderName : Ui::Whatagram::FallbackTitle(item.message.sender))
						: phone;
				} else if (mode == Window::GroupSenderDisplay::NameOnly) {
					if (hasName) {
						item.namePhone = QString();
						item.nameUnsaved = !item.message.senderSaved;
						item.name = (item.nameUnsaved && tilde)
							? (u"~ "_q + item.message.senderName)
							: item.message.senderName;
					} else {
						item.name = phone.isEmpty() ? Ui::Whatagram::FallbackTitle(item.message.sender) : phone;
					}
				} else {
					if (hasName) {
						item.nameUnsaved = !item.message.senderSaved;
						item.name = (item.nameUnsaved && tilde)
							? (u"~ "_q + item.message.senderName)
							: item.message.senderName;
						if (item.nameUnsaved && !phone.isEmpty()) {
							item.nameSecondary = phone;
						} else {
							item.namePhone = QString();
						}
					} else if (_senderUnknownRight && !phone.isEmpty()) {
						item.name = u"Unknown"_q;
						item.nameSecondary = phone;
						item.nameUnsaved = true;
					} else {
						item.name = phone.isEmpty() ? Ui::Whatagram::FallbackTitle(item.message.sender) : phone;
					}
				}
			}
			resizeToWidth(width());
			update();
		}
		if (const auto on = Window::CompactMissingMedia(); on != _compactMissing) {
			_compactMissing = on;
			resizeToWidth(width());
			update();
		}
		if (const auto on = Window::GroupMediaSentTogether(); on != _groupMedia) {
			_groupMedia = on;
			refreshNeighbours();
			resizeToWidth(width());
			update();
		}
		if (const auto on = Window::StickerSounds(); on != _stickerSounds) {
			_stickerSounds = on;
			update();
		}
		if (const auto modern = Window::ModernLook(); modern != _modern) {
			_modern = modern;
			update();
		}
		if (const auto on = Window::ScreenPrivacy(); on != _screenPrivacy) {
			_screenPrivacy = on;
			update();
		}
		if (const auto left = Window::MessagesOnLeft(); left != _allLeft) {
			_allLeft = left;
			resizeToWidth(width());
			update();
		}
		if (const auto spacing = Window::MessageSpacing(); spacing != _messageSpacing) {
			_messageSpacing = spacing;
			resizeToWidth(width());
			update();
		}
	}, lifetime());
	_autoScrollTimer.setInterval(16);
	_highlightTimer.setSingleShot(true);
	connect(&_highlightTimer, &QTimer::timeout, [=] {
		_highlighted.clear();
		update();
	});
	connect(&_autoScrollTimer, &QTimer::timeout, [=] { autoScrollTick(); });
	_appearAnimation.init([=](crl::time now) {
		std::erase_if(_appearing, [&](const auto &pair) {
			return now - pair.second >= kAppearDuration;
		});
		update();
		return !_appearing.empty();
	});
	_hoverPillTimer.setSingleShot(true);
	_hoverPillTimer.setInterval(120);
	connect(&_hoverPillTimer, &QTimer::timeout, [=] {
		if (_pendingHoverId.isEmpty() || selecting()) {
			return;
		}
		_hoverRowId = _pendingHoverId;
		_hoverPillAnim.start([=] { update(); }, 0., 1., 140, anim::easeOutCirc);
	});
}

rpl::producer<ContextRequest> Inner::contextRequests() const {
	return _contextRequests.events();
}

rpl::producer<ReactionClick> Inner::reactionClicks() const {
	return _reactionClicks.events();
}

rpl::producer<QString> Inner::replyRequests() const {
	return _replyRequests.events();
}

rpl::producer<QString> Inner::reactRequests() const {
	return _reactRequests.events();
}

void Inner::toggleSelected(const QString &id) {
	if (!_selected.erase(id)) {
		_selected.insert(id);
	}
	update();
	_selectionChanges.fire({});
}

void Inner::clearSelection() {
	if (selecting()) {
		_selecting = false;
		_selected.clear();
		update();
		_selectionChanges.fire({});
	}
}

void Inner::startSelecting() {
	_selecting = true;
	update();
	_selectionChanges.fire({});
}

const std::set<QString> &Inner::selected() const {
	return _selected;
}

std::vector<Bridge::Message> Inner::selectedMessages() const {
	auto result = std::vector<Bridge::Message>();
	for (const auto &item : _items) {
		if (_selected.contains(item.message.id)) {
			result.push_back(item.message);
		}
	}
	return result;
}

std::vector<std::pair<QString, QString>> Inner::senders() const {
	auto result = std::vector<std::pair<QString, QString>>();
	auto seen = std::set<QString>();
	for (auto i = _items.rbegin(); i != _items.rend(); ++i) {
		const auto &m = i->message;
		if (!m.fromMe && !m.sender.isEmpty() && seen.insert(m.sender).second) {
			result.push_back({ m.sender, i->name });
		}
	}
	return result;
}

rpl::producer<> Inner::selectionChanges() const {
	return _selectionChanges.events();
}

void Inner::setUnreadBar(const QString &id) {
	_unreadBarId = id;
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

void Inner::setProgress(const QString &id, int64_t done, int64_t total) {
	if (done < 0) {
		if (Perf::Enabled() && _progress.contains(id) && _progress.size() == 1 && _ringStarted > 0) {
			// WHATAGRAM_PERF: how often the rings were painted while any
			// download showed one.
			const auto elapsed = std::max<crl::time>(crl::now() - _ringStarted, 1);
			qInfo().noquote() << QString("perf: download ring %1 paints in %2 ms (%3 fps)")
				.arg(_ringPaints).arg(elapsed).arg(_ringPaints * 1000. / elapsed, 0, 'f', 1);
			_ringStarted = 0;
		}
		_progress.erase(id);
		_downloadRadials.erase(id);
		// The transfer stopped without the file (a quiet prefetch failed or
		// was cancelled): a visible bubble may ask again through paint.
		if (_requested.erase(id)) {
			_prefetchStopped.insert(id);
		}
		_priorityRequested.erase(id);
	} else {
		_requested.insert(id);
		_failedMedia.erase(id);
		const auto prg = (total > 0) ? std::clamp(double(done) / total, 0., 1.) : 0.;
		if (_progress.empty()) {
			_ringStarted = crl::now();
			_ringPaints = 0;
		}
		_progress[id] = prg;
		auto &radial = _downloadRadials[id];
		if (!radial) {
			radial = std::make_unique<Ui::RadialAnimation>([=](crl::time now) {
				const auto p = _progress.find(id);
				const auto r = _downloadRadials.find(id);
				if (p == _progress.end() || r == _downloadRadials.end()) {
					return false;
				}
				r->second->update(p->second, false, now);
				updateRing(id);
				return true;
			});
			radial->start(prg);
		} else {
			// The animation repaints the ring; nothing else changed.
			radial->update(prg, false, crl::now());
			updateRing(id);
			return;
		}
	}
	_ringRects.erase(id);
	if (const auto top = bubbleTop(id)) {
		update(0, *top, width(), height() - *top);
	}
}

void Inner::updateRing(const QString &id) {
	// Only the ring: repainting everything below the bubble 60 times a
	// second made the animation stutter in long chats.
	if (const auto i = _ringRects.find(id); i != _ringRects.end()) {
		update(i->second);
	} else if (const auto top = bubbleTop(id)) {
		update(0, *top, width(), height() - *top);
	}
}

void Inner::mediaCached(const QString &id) {
	_requested.erase(id);
	_priorityRequested.erase(id);
	_failedMedia.erase(id);
	_prefetchStopped.erase(id);
	setProgress(id, -1, 0);
}

void Inner::setVisibleRange(int top, int bottom) {
	if (_visibleTop == top && _visibleBottom == bottom) {
		return;
	}
	_visibleTop = top;
	_visibleBottom = bottom;
	if (!_prefetchTimer) {
		_prefetchTimer = new QTimer(this);
		_prefetchTimer->setSingleShot(true);
		_prefetchTimer->setInterval(150);
		connect(_prefetchTimer, &QTimer::timeout, this, [=] { prefetchNow(); });
	}
	_prefetchTimer->start();
}

void Inner::retryFailedMedia() {
	for (auto i = _failedMedia.begin(); i != _failedMedia.end();) {
		if (i->second) {
			++i; // the phone no longer has it
		} else {
			i = _failedMedia.erase(i);
		}
	}
	_prefetchStopped.clear();
	_thumbRequested.clear();
	_priorityRequested.clear();
	for (const auto &item : _items) {
		item.decodeFailures = 0;
	}
	schedulePrefetch();
	update();
}

void Inner::setMediaFailed(const QString &id, bool permanent) {
	_progress.erase(id);
	_ringRects.erase(id);
	_downloadRadials.erase(id);
	_requested.erase(id);
	_priorityRequested.erase(id);
	const auto wasCompact = [&] {
		const auto i = ranges::find(_items, id, [](const Item &item) { return item.message.id; });
		return (i != end(_items)) && compactMissing(*i);
	}();
	_failedMedia[id] = permanent;
	if (permanent && _compactMissing && !wasCompact) {
		resizeToWidth(width()); // the tile becomes a line
		update();
	} else if (const auto top = bubbleTop(id)) {
		update(0, *top, width(), height() - *top);
	}
}

bool Inner::downloading(const QString &id) const {
	return _progress.contains(id);
}

void Inner::paintDownloadControl(QPainter &p, QRect circle, const QString &id, bool overMedia) const {
	auto hq = PainterHighQualityEnabler(p);
	const auto failed = _failedMedia.find(id);
	if (overMedia) {
		p.setPen(Qt::NoPen);
		p.setBrush((failed != _failedMedia.end())
			? QColor(150, 38, 38, 175)
			: QColor(0, 0, 0, 110));
		p.drawEllipse(circle);
	}
	const auto c = QPointF(circle.center()) + QPointF(0.5, 0.5);
	const auto r = circle.width() / 2.;
	auto pen = QPen(Qt::white, 2.);
	pen.setCapStyle(Qt::RoundCap);
	p.setBrush(Qt::NoBrush);
	if (const auto i = _progress.find(id); i != _progress.end()) {
		// Where the ring was drawn, so its animation repaints only that.
		_ringRects[id] = p.transform().mapRect(circle).adjusted(-2, -2, 2, 2);
		++_ringPaints;
		// Rotating radial ring (tdesktop's RadialAnimation) and a cross.
		const auto ring = QRectF(c.x() - r + 4, c.y() - r + 4, 2 * r - 8, 2 * r - 8);
		pen.setWidthF(2.5);
		p.setPen(pen);
		if (const auto rad = _downloadRadials.find(id); rad != _downloadRadials.end() && rad->second) {
			const auto state = rad->second->computeState();
			p.drawArc(ring, state.arcFrom, state.arcLength);
		} else {
			const auto span = std::max(i->second, 0.05) * 360.;
			p.drawArc(ring, 90 * 16, -int(span * 16));
		}
		const auto x = r * 0.28;
		pen.setWidthF(2.);
		p.setPen(pen);
		p.drawLine(c + QPointF(-x, -x), c + QPointF(x, x));
		p.drawLine(c + QPointF(-x, x), c + QPointF(x, -x));
	} else if (failed != _failedMedia.end()) {
		// Subtle alert cue: click to retry.
		const auto h = r * 0.42;
		p.setPen(pen);
		p.drawLine(c + QPointF(0, -h), c + QPointF(0, h * 0.25));
		p.setBrush(Qt::white);
		p.setPen(Qt::NoPen);
		p.drawEllipse(c + QPointF(0, h * 0.72), 1.6, 1.6);
	} else {
		// Arrow down.
		const auto h = r * 0.42;
		p.setPen(pen);
		p.drawLine(c + QPointF(0, -h), c + QPointF(0, h));
		p.drawLine(c + QPointF(-h * 0.7, h * 0.3), c + QPointF(0, h));
		p.drawLine(c + QPointF(h * 0.7, h * 0.3), c + QPointF(0, h));
	}
}

rpl::producer<std::pair<QString, double>> Inner::seekRequests() const {
	return _seekRequests.events();
}

rpl::producer<std::optional<QPoint>> Inner::speedRequests() const {
	return _speedRequests.events();
}

QRect Inner::speedRect(const Item &item) const {
	if (item.message.id != _playingId
		|| !item.message.media
		|| item.message.media->kind != Bridge::Kind::Voice) {
		return QRect();
	}
	// At the waveform's right, while the note plays or is paused.
	const auto h = st::msgFileInfoFont->height + 2 * style::ConvertScale(2);
	const auto w = st::msgFileInfoFont->width(Media::FormatSpeed(1.75)) + h;
	const auto &rect = item.mediaRect;
	const auto top = rect.y()
		+ (rect.height() - st::msgWaveformMax - 4 - st::msgFileInfoFont->height) / 2;
	return QRect(
		rect.right() + 1 - w,
		top + (st::msgWaveformMax - h) / 2,
		w,
		h);
}

QRect Inner::waveformRect(const Item &item) const {
	const auto &rect = item.mediaRect;
	const auto left = rect.x() + st::msgFileIconSize + 10;
	const auto speed = speedRect(item);
	const auto right = speed.isEmpty() ? (rect.right() + 1) : (speed.x() - style::ConvertScale(8));
	const auto available = right - left;
	const auto top = rect.y()
		+ (rect.height() - st::msgWaveformMax - 4 - st::msgFileInfoFont->height) / 2;
	return QRect(left, top, std::max(std::min(available, st::msgWaveformWidth), 0), st::msgWaveformMax);
}

void Inner::paintWaveform(QPainter &p, const Item &item, QRect rect) const {
	const auto &media = *item.message.media;
	const auto out = item.message.fromMe;
	const auto id = item.message.id;
	const auto key = item.message.chat + u'|' + id;
	const auto bars = media.cached
		? Media::Waveform::Get(
			key,
			media.waveform,
			[=] { return _photoStreamLoader ? _photoStreamLoader(id) : nullptr; },
			crl::guard(const_cast<Inner*>(this), [self = const_cast<Inner*>(this)] { self->update(); }))
		: media.waveform;
	const auto step = st::msgWaveformBar + st::msgWaveformSkip;
	const auto count = std::max(rect.width() / step, 1);
	const auto played = (id == _playingId) ? _playProgress : 0.;
	const auto active = out ? st::msgWaveformOutActive : st::msgWaveformInActive;
	const auto inactive = out ? st::msgWaveformOutInactive : st::msgWaveformInInactive;
	auto hq = PainterHighQualityEnabler(p);
	for (auto i = 0; i != count; ++i) {
		// Bars resampled to fit; flat until the bars are known.
		const auto value = bars.isEmpty()
			? 0
			: uchar(bars[std::min(int(i * qint64(bars.size()) / count), int(bars.size()) - 1)]);
		const auto h = std::max(st::msgWaveformMin, int(std::min<int>(value, 100) * st::msgWaveformMax / 100));
		const auto bar = QRect(rect.x() + i * step, rect.bottom() + 1 - h, st::msgWaveformBar, h);
		p.fillRect(bar, (double(i) + 0.5) / count <= played ? active : inactive);
	}
}

rpl::producer<QString> Inner::soundClicks() const {
	return _soundClicks.events();
}

void Inner::setSoundPlaying(const QString &id) {
	if (_soundPlaying != id) {
		_soundPlaying = id;
		update();
	}
}

QRect Inner::soundBadgeRect(const Item &item) const {
	// A round speaker in the sticker's top left corner, clear of the time
	// (bottom right).
	const auto size = st::msgStickerSoundSize;
	return QRect(item.mediaRect.x() + 4, item.mediaRect.y() + 4, size, size);
}

rpl::producer<std::pair<QString, int>> Inner::buttonClicks() const {
	return _buttonClicks.events();
}

rpl::producer<std::pair<QString, int>> Inner::pollClicks() const {
	return _pollClicks.events();
}

rpl::producer<QString> Inner::chatClicks() const {
	return _chatClicks.events();
}

rpl::producer<QString> Inner::avatarClicks() const {
	return _avatarClicks.events();
}

void Inner::setEditHistory(Fn<std::vector<std::pair<int64_t, QString>>(const QString &id)> loader) {
	_editHistory = std::move(loader);
}

bool Inner::covered(const Item &item) const {
	if (item.message.id == _uncovered) {
		return false;
	}
	return item.message.deleted && Window::KeepDeleted() == 2;
}

bool Inner::folded(const Item &item) const {
	return item.message.deleted
		&& Window::KeepDeleted() == 3
		&& !_unfolded.contains(item.message.id);
}

QString Inner::deletedByText(const Item &item, const QString &action) const {
	auto name = item.message.revokedBy;
	if (name.contains(u'@')) {
		const auto resolved = _nameResolver ? _nameResolver(name) : QString();
		name = resolved.isEmpty() ? Ui::Whatagram::FallbackTitle(name) : resolved;
	}
	return name.isEmpty()
		? u"Deleted message \u00B7 "_q + action
		: u"Deleted by %1 \u00B7 "_q.arg(name) + action;
}

QRect Inner::infoRect(const Item &item) const {
	// Where the time (and "edited") sits: the bubble's bottom right.
	const auto rect = bubbleRect(item);
	if (item.bleed && item.mediaAtBottom) {
		return infoOverRect(item, item.mediaRect.translated(rect.topLeft()));
	}
	const auto w = infoWidth(item);
	const auto h = st::msgDateFont->height + 4;
	return QRect(
		rect.right() + 1 - st::msgPadding.right() - w,
		rect.bottom() + 1 - item.buttonsHeight - st::msgPadding.bottom() - h + 2,
		w,
		h);
}

void Inner::setNameResolver(Fn<QString(const QString &jid)> resolver) {
	_nameResolver = std::move(resolver);
	update();
}

bool Inner::hasPhoto(const Item &item) const {
	return _allLeft || (_group && !item.message.fromMe);
}

QRect Inner::avatarRect(const Item &item) const {
	if (!hasPhoto(item) || item.attachedBottom) {
		return QRect();
	}
	const auto bubble = bubbleRect(item);
	const auto size = st::msgPhotoSize;
	return QRect(st::msgMargin.left(), bubble.bottom() + 1 - size, size, size);
}

void Inner::setMentionResolver(Ui::Whatagram::MentionResolver resolver) {
	_mentions = std::move(resolver);
}

rpl::producer<QString> Inner::quoteClicks() const {
	return _quoteClicks.events();
}

rpl::producer<QString> Inner::mediaClicks() const {
	return _mediaClicks.events();
}

rpl::producer<QString> Inner::downloadRequests() const {
	return _downloadRequests.events();
}

rpl::producer<QString> Inner::thumbRequests() const {
	return _thumbRequests.events();
}

rpl::producer<QStringList> Inner::prefetchRequests() const {
	return _prefetchRequests.events();
}

void Inner::setMediaLoader(Fn<QByteArray(const QString &id)> loader) {
	_mediaLoader = std::move(loader);
}

void Inner::setPhotoStreamLoader(Fn<std::unique_ptr<QIODevice>(const QString &id)> loader) {
	_photoStreamLoader = std::move(loader);
}

void Inner::setPlayback(const QString &id, double progress, bool playing, int durationSecs, double speed) {
	const auto changed = (_playingId != id);
	const auto old = _playingId;
	_playingId = id;
	_playProgress = progress;
	_playing = playing;
	_playDuration = durationSecs;
	_playSpeed = speed;
	for (const auto &one : { old, id }) {
		if (const auto top = bubbleTop(one)) {
			update(0, *top, width(), st::msgFileHeight * 3);
		}
	}
	if (changed) {
		update();
	}
}

void Inner::setAudioMeta(const QString &id, const Ui::Whatagram::AudioMetadata &meta) {
	if (id.isEmpty() || meta.empty()) {
		return;
	}
	auto &slot = _audioMeta[id];
	auto updated = false;
	if (slot.title.isEmpty() && !meta.title.isEmpty()) {
		slot.title = meta.title;
		updated = true;
	}
	if (slot.artist.isEmpty() && !meta.artist.isEmpty()) {
		slot.artist = meta.artist;
		updated = true;
	}
	if (slot.album.isEmpty() && !meta.album.isEmpty()) {
		slot.album = meta.album;
		updated = true;
	}
	if (slot.cover.isNull() && !meta.cover.isNull()) {
		slot.cover = meta.cover;
		updated = true;
	}
	if (updated) {
		if (const auto top = bubbleTop(id)) {
			update(0, *top, width(), st::msgFileHeight * 3);
		}
	}
}

[[nodiscard]] QString FormatItemTime(
		int64_t ts,
		bool starred,
		bool deleted,
		bool edited) {
	return (starred ? u"\u2605 "_q : QString())
		+ (deleted ? u"deleted "_q : QString())
		+ (edited ? u"edited "_q : QString())
		+ Ui::Whatagram::MessageTime(ts);
}

namespace {

// Messages with nothing to show: deleted, unsupported, still to arrive.
[[nodiscard]] bool IsStubKind(Bridge::Kind kind) {
	return kind == Bridge::Kind::Revoked
		|| kind == Bridge::Kind::Unsupported
		|| kind == Bridge::Kind::Recovering;
}

// A call's second line, as in Telegram: when it was (unless the time is
// in the bubble's corner instead), then how long it lasted or why it had
// no length. The call-back button already says a tap calls back.
[[nodiscard]] QString CallInfoText(
		const Bridge::CallEntry &entry,
		bool out,
		const QString &time) {
	const auto duration = Bridge::CallDuration(entry.seconds);
	const auto status = !duration.isEmpty()
		? duration
		: out
		? u"No answer"_q
		: (entry.missed && time.isEmpty())
		? u"Tap to call back"_q
		: QString();
	return time.isEmpty()
		? (status.isEmpty() ? u"0:00"_q : status)
		: status.isEmpty()
		? time
		: (time + u", "_q + status);
}

[[nodiscard]] int CallButtonSize() {
	return style::ConvertScale(36);
}

[[nodiscard]] int StubGlyphSkip() {
	return st::normalFont->ascent + 6;
}

} // namespace

Inner::Item Inner::makeItem(Bridge::Message &&message, const Item *old) const {
	auto item = Item();
	item.label = Bridge::KindLabel(message.kind);
	if (message.kind == Bridge::Kind::ViewOnce && message.fromMe) {
		// Ours. What was sent from here opens in the viewer; the chat
		// itself never shows it.
		item.label = Bridge::OwnViewOnceLabel(message.text);
		if (message.ownViewOnce) {
			item.label += u" \u00B7 click to view"_q;
		}
	}
	// WhatsApp formatting (*bold*, _italic_...), links and @mentions.
	item.text = Ui::Text::String(st::msgMinWidth);
	item.text.setMarkedText(
		st::msgTextStyle,
		Ui::Whatagram::WhatsAppMarkup(message.text, _mentions),
		kMarkupTextOptions);
	item.time = FormatItemTime(message.ts, message.starred, message.deleted, message.edited);
	const auto rawPhone = message.sender.endsWith(u"@s.whatsapp.net"_q)
		? Ui::Whatagram::FallbackTitle(message.sender)
		: QString();
	const auto phone = Ui::Whatagram::FormatPhoneNumber(rawPhone);
	const auto hasName = !message.senderName.isEmpty();
	const auto senderMode = Window::GroupSenderNameMode();
	const auto unsavedStyle = Window::GroupUnsavedNameStyle();
	const auto tilde = (unsavedStyle == Window::UnsavedNameStyle::Tilde
		|| unsavedStyle == Window::UnsavedNameStyle::TildeItalic);
	item.namePhone = rawPhone;
	if (senderMode == Window::GroupSenderDisplay::NumberOnly) {
		item.name = phone.isEmpty()
			? (hasName ? message.senderName : Ui::Whatagram::FallbackTitle(message.sender))
			: phone;
	} else if (senderMode == Window::GroupSenderDisplay::NameOnly) {
		if (hasName) {
			item.namePhone = QString();
			item.nameUnsaved = !message.senderSaved;
			item.name = (item.nameUnsaved && tilde)
				? (u"~ "_q + message.senderName)
				: message.senderName;
		} else {
			item.name = phone.isEmpty() ? Ui::Whatagram::FallbackTitle(message.sender) : phone;
		}
	} else {
		if (hasName) {
			item.nameUnsaved = !message.senderSaved;
			item.name = (item.nameUnsaved && tilde)
				? (u"~ "_q + message.senderName)
				: message.senderName;
			if (item.nameUnsaved && !phone.isEmpty()) {
				item.nameSecondary = phone;
			} else {
				item.namePhone = QString();
			}
		} else if (Window::GroupSenderUnknownRight() && !phone.isEmpty()) {
			item.name = u"Unknown"_q;
			item.nameSecondary = phone;
			item.nameUnsaved = true;
		} else {
			item.name = phone.isEmpty() ? Ui::Whatagram::FallbackTitle(message.sender) : phone;
		}
	}
	item.nameColor = Ui::Whatagram::ColorIndex(message.sender);
	if (const auto &quote = message.reply) {
		item.quoteName = quote->fromMe
			? Window::OwnReplyName()
			: !quote->senderName.isEmpty()
			? quote->senderName
			: !quote->sender.isEmpty()
			? Ui::Whatagram::FallbackTitle(quote->sender)
			: u"Message"_q;
		const auto label = Bridge::KindLabel(quote->kind);
		// Through the markup so @mentions show names, as in the bubble.
		const auto quoted = quote->text.isEmpty()
			? QString()
			: Ui::Whatagram::WhatsAppMarkup(quote->text, _mentions).text;
		auto quoteText = quote->text.isEmpty()
			? (label.isEmpty() ? u"Message"_q : label)
			: (quote->kind == Bridge::Kind::Text)
			? quoted
			: (label + u", "_q + quoted);
		// Its own line breaks are kept (they help it read in three lines),
		// but blank lines between paragraphs would only waste them.
		static const auto kBlankLines = QRegularExpression(u"\\n\\s*\\n"_q);
		quoteText = quoteText.trimmed().replace(kBlankLines, u"\n"_q);
		item.quoteText = Ui::Text::String(st::msgMinWidth);
		item.quoteText.setText(st::msgReplyTextStyle, quoteText, kPlainTextOptions);
		item.quoteColor = Ui::Whatagram::ColorIndex(quote->sender);
	}
	// A link someone else sent is fetched only if asked for in Settings:
	// the fetch tells its site our address and that we opened the chat.
	if (!message.fromMe && !message.preview && message.kind == Bridge::Kind::Text
		&& Window::LinkPreviewsEnabled() && Window::ReceivedLinkPreviews()) {
		const auto link = Window::FirstLink(message.text);
		if (!link.isEmpty()) {
			item.autoPreviewUrl = Window::NormalizePreviewUrl(link);
			if (const auto cached = Window::CachedLinkPreview(item.autoPreviewUrl)) {
				message.preview = Bridge::WebPage{
					.url = item.autoPreviewUrl,
					.title = cached->title.isEmpty() ? cached->site : cached->title,
					.description = cached->description,
					.thumbnail = cached->thumbnail,
				};
			}
		}
	}
	if (const auto &page = message.preview; page && !page->thumbnail.isEmpty()) {
		item.webPageThumb.loadFromData(page->thumbnail);
	}
	if (message.poll) {
		// The question stays as the text; the options are drawn below.
		item.poll = true;
		item.label.clear();
	}
	if (message.kind == Bridge::Kind::Call) {
		// tdesktop's call message: title, direction and duration, and a
		// button to call back.
		item.call = true;
		item.label.clear();
		item.text = Ui::Text::String(st::msgMinWidth);
	}
	if (message.kind == Bridge::Kind::ViewOnce) {
		// The label says it all.
		item.text = Ui::Text::String(st::msgMinWidth);
	}
	if (const auto &card = message.card) {
		// Drawn as a card, not as a "Location" label and its text.
		item.card = true;
		item.label.clear();
		item.text = Ui::Text::String(st::msgMinWidth);
		if (!card->thumbnail.isEmpty()) {
			item.thumbnail.loadFromData(card->thumbnail);
		}
	}
	if (const auto &media = message.media) {
		// Drawn as media, not as a "Photo" label.
		item.label.clear();
		item.visual = IsVisual(media->kind);
		item.sticker = (media->kind == Bridge::Kind::Sticker);
		item.file = !item.visual;
		if (item.file && message.text == media->fileName) {
			// The classifier uses the file name as the preview text; the
			// file row already shows it.
			item.text = Ui::Text::String(st::msgMinWidth);
		}
		const auto known = old && old->message.media
			&& !old->thumbnail.isNull()
			&& old->visual == item.visual
			&& old->sticker == item.sticker
			&& old->message.media->thumbnail == media->thumbnail;
		if (known) {
			item.thumbnail = old->thumbnail; // decoded before a reload
		} else if (!media->thumbnail.isEmpty()) {
			item.thumbnail.loadFromData(media->thumbnail);
			// The tiny embedded JPEG reads as blocky when stretched over the
			// bubble: soften it, as WhatsApp and Telegram do until the file
			// is here. (At most 100x100 px: well under a millisecond.)
			if (item.visual && !item.sticker && Ui::Whatagram::ShouldBlurThumbnail(item.thumbnail)) {
				item.thumbnail = Ui::Whatagram::BlurThumbnail(item.thumbnail);
			}
		}
	}
	item.pills = makePills(message);
	item.message = std::move(message);
	return item;
}

void Inner::ResolvePillUserpics(std::vector<Pill> &pills, bool group) {
	auto sum = int64_t(0);
	auto known = true;
	for (const auto &pill : pills) {
		sum += pill.total;
		known = known && (int64_t(pill.senders.size()) == pill.total);
	}
	const auto show = known && (!group || sum <= kMaxReactionUserpics);
	for (auto &pill : pills) {
		pill.userpics = show && !pill.senders.empty();
	}
}

QString Inner::pillLabel(const Pill &pill) const {
	// The count, unless the reactors' userpics show who it is.
	return pill.userpics ? QString() : pill.count;
}

QString Inner::reactorName(const QString &jid) const {
	const auto name = _nameResolver ? _nameResolver(jid) : QString();
	return name.isEmpty() ? Ui::Whatagram::FallbackTitle(jid) : name;
}

std::vector<Inner::Pill> Inner::makePills(const Bridge::Message &message) const {
	auto result = std::vector<Pill>();
	result.reserve(message.reactions.size());
	for (const auto &reaction : message.reactions) {
		auto senders = std::vector<std::pair<QString, QString>>();
		senders.reserve(reaction.senders.size());
		for (const auto &jid : reaction.senders) {
			senders.emplace_back(jid, reactorName(jid));
		}
		result.push_back(Pill{
			.emojiText = reaction.emoji,
			.emoji = Ui::Emoji::Find(reaction.emoji),
			.count = QString::number(reaction.count),
			.mine = reaction.mine,
			.total = reaction.count,
			.senders = std::move(senders),
		});
	}
	ResolvePillUserpics(result, _group);
	return result;
}

QStringList Inner::missingPreviewUrls() const {
	auto urls = QStringList();
	auto seen = std::set<QString>();
	for (const auto &item : _items) {
		if (!item.message.preview
			&& !item.autoPreviewUrl.isEmpty()
			&& !Window::FailedLinkPreviewRecently(item.autoPreviewUrl)
			&& seen.insert(item.autoPreviewUrl).second) {
			urls.push_back(item.autoPreviewUrl);
		}
	}
	return urls;
}

void Inner::hydrateLinkPreview(const QString &url, const Bridge::WebPage &page) {
	const auto norm = Window::NormalizePreviewUrl(url);
	auto changed = false;
	for (auto &item : _items) {
		if (!item.message.preview && !item.autoPreviewUrl.isEmpty() && item.autoPreviewUrl == norm) {
			item.message.preview = page;
			if (!page.thumbnail.isEmpty()) {
				item.webPageThumb.loadFromData(page.thumbnail);
			}
			changed = true;
		} else if (item.message.preview
			&& Window::NormalizePreviewUrl(item.message.preview->url) == norm
			&& item.webPageThumb.isNull()
			&& !page.thumbnail.isEmpty()) {
			item.message.preview->thumbnail = page.thumbnail;
			item.webPageThumb.loadFromData(page.thumbnail);
			changed = true;
		}
	}
	if (changed) {
		resizeToWidth(width());
		update();
	}
}

Inner::HeldTargets Inner::holdTargets() const {
	const auto idOf = [&](const Target &target) {
		return (target.item >= 0 && target.item < int(_items.size()))
			? _items[target.item].message.id
			: QString();
	};
	return { idOf(_overTarget), idOf(_pressed) };
}

void Inner::restoreTargets(const HeldTargets &held) {
	const auto restore = [&](Target &target, const QString &id) {
		if (target.item >= 0) {
			target.item = indexOfId(id);
			if (target.item < 0) {
				target = Target();
			}
		}
	};
	restore(_overTarget, held.over);
	restore(_pressed, held.pressed);
	if (!_pressed) {
		// Nothing left to drag from.
		_textDragging = false;
		_dragMessages = false;
		_autoScrollTimer.stop();
	}
}

void Inner::debugHeldTargets() {
	if (_items.size() < 8) {
		return;
	}
	const auto tell = [&](const char *when) {
		const auto held = holdTargets();
		std::fprintf(stderr, "[held-targets] %s: %d messages, over=%s pressed=%s dragging=%d\n",
			when, int(_items.size()), qPrintable(held.over), qPrintable(held.pressed), int(_dragMessages));
	};
	const auto newest = _items.back().message.id;
	_overTarget = _pressed = Target{ .item = int(_items.size()) - 1, .pill = 0, .quote = true };
	_dragMessages = true;
	tell("at first");
	remove({ _items[0].message.id, _items[1].message.id, _items[2].message.id });
	repaint();
	tell("older ones gone");
	remove({ newest });
	repaint();
	updateDrag(QPoint(width() / 2, height() / 2));
	tell("it is gone");
}

bool Inner::pointedAt(const Item &item) const {
	return (_overTarget.item >= 0)
		&& (_overTarget.item < int(_items.size()))
		&& (_items[_overTarget.item].message.id == item.message.id);
}

void Inner::setMessages(std::vector<Bridge::Message> messages) {
	const auto held = holdTargets();
	// A reload (history sync sends one per chunk) keeps decoded previews,
	// so visible images don't fall back to the blurry thumbnail.
	auto decoded = std::map<QString, Item>();
	for (auto &item : _items) {
		if (!item.full.isNull() || !item.thumbnail.isNull()) {
			decoded.emplace(item.message.id, std::move(item));
		}
	}
	_loaded = true;
	_items.clear();
	_items.reserve(messages.size());
	for (auto &m : messages) {
		if (m.media && m.media->cached) {
			_requested.erase(m.id);
			_failedMedia.erase(m.id);
			_prefetchStopped.erase(m.id);
			_progress.erase(m.id);
			_downloadRadials.erase(m.id);
		}
		const auto old = decoded.find(m.id);
		auto item = makeItem(std::move(m), (old != decoded.end()) ? &old->second : nullptr);
		if (old != decoded.end() && !old->second.full.isNull()) {
			keepDecodedPreview(item, old->second);
		}
		_items.push_back(std::move(item));
	}
	restoreTargets(held);
	refreshNeighbours();
	resizeToWidth(width());
	schedulePrefetch();
	update();
}

void Inner::prepend(std::vector<Bridge::Message> messages) {
	if (messages.empty()) {
		return;
	}
	const auto held = holdTargets();
	auto items = std::vector<Item>();
	items.reserve(messages.size() + _items.size());
	for (auto &m : messages) {
		items.push_back(makeItem(std::move(m)));
	}
	for (auto &item : _items) {
		items.push_back(std::move(item));
	}
	_items = std::move(items);
	restoreTargets(held);
	refreshNeighbours();
	resizeToWidth(width());
	schedulePrefetch();
	update();
}

void Inner::keepDecodedPreview(Item &item, Item &old) const {
	const auto &oldMedia = old.message.media;
	const auto &newMedia = item.message.media;
	if (oldMedia && newMedia && oldMedia->cached && newMedia->cached
		&& oldMedia->kind == newMedia->kind && oldMedia->size == newMedia->size
		&& oldMedia->width == newMedia->width && oldMedia->height == newMedia->height) {
		item.full = std::move(old.full);
		item.previewSize = old.previewSize;
		item.previewDpr = old.previewDpr;
		item.requestedSize = old.requestedSize;
		item.requestedDpr = old.requestedDpr;
	}
}

void Inner::schedulePrefetch() {
	QTimer::singleShot(80, this, [=] { prefetchNow(); });
}

void Inner::prefetchNow() {
	constexpr auto kPrefetch = 8;
	const auto wanted = [&](const Bridge::Message &m) {
		return m.media
			&& !m.media->cached
			&& !m.media->unavailable
			&& !_failedMedia.contains(m.id)
			&& !_requested.contains(m.id)
			&& !_prefetchStopped.contains(m.id)
			&& Window::AutoDownload::Allowed(m.media->kind, m.media->size, _group);
	};
	auto candidates = std::vector<std::pair<int, QString>>(); // (distance, id)
	if (_visibleBottom > _visibleTop) {
		// What is on screen and a screen above and below, nearest first.
		const auto screen = _visibleBottom - _visibleTop;
		const auto from = _visibleTop - screen;
		const auto till = _visibleBottom + screen;
		const auto middle = (_visibleTop + _visibleBottom) / 2;
		for (const auto &item : _items) {
			if (item.top + item.height < from || item.top > till || !wanted(item.message)) {
				continue;
			}
			candidates.emplace_back(std::abs(item.top + item.height / 2 - middle), item.message.id);
		}
		ranges::sort(candidates);
	} else {
		// Not laid out in a scroll area yet: the newest first.
		for (auto it = _items.rbegin(); it != _items.rend(); ++it) {
			if (wanted(it->message)) {
				candidates.emplace_back(int(candidates.size()), it->message.id);
			}
		}
	}
	auto ids = QStringList();
	for (const auto &[distance, id] : candidates) {
		if (ids.size() >= kPrefetch) {
			break;
		}
		_requested.insert(id);
		ids.push_back(id);
	}
	if (!ids.isEmpty()) {
		_prefetchRequests.fire(std::move(ids));
	}
}

void Inner::upsert(std::vector<Bridge::Message> messages, bool animate) {
	const auto held = holdTargets();
	for (auto &m : messages) {
		const auto i = ranges::find(_items, m.id, [](const Item &item) {
			return item.message.id;
		});
		if (i != end(_items)) {
			auto item = makeItem(std::move(m), &*i);
			keepDecodedPreview(item, *i);
			*i = std::move(item);
			continue;
		}
		const auto key = std::make_pair(m.ts, m.seq);
		const auto where = ranges::upper_bound(_items, key, std::less<>(), [](const Item &item) {
			return std::make_pair(item.message.ts, item.message.seq);
		});
		if (animate && !anim::Disabled() && where == end(_items) && !_items.empty()) {
			// A new message at the bottom (not history loading in).
			_appearing[m.id] = crl::now();
			if (!_appearAnimation.animating()) {
				_appearAnimation.start();
			}
		}
		_items.insert(where, makeItem(std::move(m)));
	}
	restoreTargets(held);
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

void Inner::remove(const QStringList &ids) {
	const auto held = holdTargets();
	for (const auto &id : ids) {
		_requested.erase(id);
		_failedMedia.erase(id);
		_progress.erase(id);
		_downloadRadials.erase(id);
	}
	const auto removed = std::remove_if(begin(_items), end(_items), [&](const Item &item) {
		return ids.contains(item.message.id);
	});
	if (removed == end(_items)) {
		return;
	}
	_items.erase(removed, end(_items));
	restoreTargets(held);
	refreshNeighbours();
	resizeToWidth(width());
	update();
}

bool Inner::empty() const {
	return _items.empty();
}

int Inner::itemCount() const {
	return int(_items.size());
}

int Inner::countBefore(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) {
		return item.message.id;
	});
	return (i != end(_items)) ? int(i - begin(_items)) : 0;
}

bool Inner::makeRoom(int limit, bool keepOldest) {
	const auto excess = int(_items.size()) - limit;
	if (excess <= 0) {
		return false;
	}
	const auto held = holdTargets();
	if (keepOldest) {
		_items.erase(end(_items) - excess, end(_items));
	} else {
		_items.erase(begin(_items), begin(_items) + excess);
	}
	restoreTargets(held);
	return true;
}

const Bridge::Message *Inner::find(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) {
		return item.message.id;
	});
	return (i != end(_items)) ? &i->message : nullptr;
}

std::optional<int> Inner::bubbleTop(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) {
		return item.message.id;
	});
	if (i == end(_items)) {
		return std::nullopt;
	}
	const auto &shown = i->albumHidden ? _items[i->albumLeader] : *i;
	return shown.top + shown.bubbleTop;
}

const Bridge::Message *Inner::messageAtViewportTop(int y) const {
	auto i = ranges::upper_bound(_items, y, std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	while (i != end(_items) && (i->albumHidden || i->height == 0)) {
		++i;
	}
	return (i != end(_items)) ? &i->message : nullptr;
}

std::optional<int> Inner::nearestBubbleTop(Bridge::Anchor anchor) const {
	if (_items.empty()) {
		return std::nullopt;
	}
	const auto i = ranges::lower_bound(
		_items,
		std::make_pair(anchor.ts, anchor.seq),
		std::less<>(),
		[](const Item &item) { return std::make_pair(item.message.ts, item.message.seq); });
	return bubbleTop((i != end(_items) ? *i : _items.back()).message.id);
}

void Inner::highlight(const QString &id) {
	// tdesktop: the found message glows, then fades back.
	_highlightAnimation.stop();
	_highlightTimer.stop();
	const auto item = ranges::find(_items, id, [](const Item &item) { return item.message.id; });
	if (item == end(_items)) {
		return;
	}
	_highlighted = item->albumHidden ? _items[item->albumLeader].message.id : id;
	if (anim::Disabled()) {
		_highlightTimer.start(kHighlightDuration);
		update();
		return;
	}
	_highlightAnimation.start([=] {
		if (!_highlightAnimation.animating()) {
			_highlighted.clear();
		}
		update();
	}, 0., 1., kHighlightDuration);
}

std::vector<QString> Inner::albumIds(const QString &id) const {
	const auto i = ranges::find(_items, id, [](const Item &item) { return item.message.id; });
	if (i == end(_items)) {
		return {};
	}
	const auto &leader = i->albumHidden ? _items[i->albumLeader] : *i;
	if (leader.album.size() <= 1) {
		return {};
	}
	auto result = std::vector<QString>();
	result.reserve(leader.album.size());
	for (const auto index : leader.album) {
		if (index >= 0 && index < int(_items.size())) {
			result.push_back(_items[index].message.id);
		}
	}
	return result;
}

std::optional<Bridge::Anchor> Inner::firstAnchor() const {
	if (_items.empty()) {
		return std::nullopt;
	}
	return Bridge::Anchor{ _items.front().message.ts, _items.front().message.seq };
}

std::optional<Bridge::Anchor> Inner::lastAnchor() const {
	if (_items.empty()) {
		return std::nullopt;
	}
	return Bridge::Anchor{ _items.back().message.ts, _items.back().message.seq };
}

void Inner::refreshNeighbours() {
	// Albums: consecutive photos / videos from one sender naming the same
	// album form one grid (up to 10, as tdesktop).
	constexpr auto kAlbumMax = 10;
	// Photos sent one by one (older phones, or picked one at a time) name
	// no album; those sent in a row, close together, are grouped too, as
	// long as no caption, reply or forward would be lost in the grid.
	constexpr auto kBatchGap = int64_t(60); // seconds between two of them
	const auto count = int(_items.size());
	for (auto &item : _items) {
		item.album.clear();
		item.albumRects.clear();
		item.albumHidden = false;
		item.albumLeader = -1;
		item.albumQuote = -1;
		if (std::exchange(item.albumPills, false)) {
			item.pills = makePills(item.message);
		}
		item.albumStatus = item.message.status;
		item.albumFailed = (item.message.status == Bridge::Status::Failed);
		item.albumDeleted = item.message.deleted;
		item.time = FormatItemTime(
			item.message.ts,
			item.message.starred,
			item.message.deleted,
			item.message.edited);
		if (std::exchange(item.albumInheritedText, false)) {
			item.text = Ui::Text::String(st::msgMinWidth);
			item.text.setMarkedText(
				st::msgTextStyle,
				Ui::Whatagram::WhatsAppMarkup(item.message.text, _mentions),
				kMarkupTextOptions);
		}
	}
	const auto groupable = [](const Item &item) {
		return item.visual && !item.sticker && !item.message.album.isEmpty();
	};
	const auto batchable = [&](const Item &item) {
		const auto &m = item.message;
		return _groupMedia
			&& item.visual
			&& !item.sticker
			&& m.album.isEmpty()
			&& m.media
			&& !m.media->gif
			&& !(m.media->unavailable && !m.media->cached)
			&& !m.deleted
			&& !m.forwarded
			&& !m.preview
			&& m.status != Bridge::Status::Failed;
	};
	const auto sameBatch = [&](int first, int previous, int next, bool captioned) {
		const auto &a = _items[previous].message;
		const auto &b = _items[next].message;
		return batchable(_items[next])
			&& b.sender == _items[first].message.sender
			&& b.fromMe == _items[first].message.fromMe
			&& b.ts >= a.ts
			&& b.ts - a.ts <= kBatchGap
			&& !b.reply // a reply shows its quote; only the first may
			&& !(captioned && !b.text.isEmpty()) // one caption at most
			&& b.id != _unreadBarId;
	};
	for (auto i = 0; i < count;) {
		auto j = i + 1;
		if (groupable(_items[i])) {
			while (j < count
				&& j - i < kAlbumMax
				&& groupable(_items[j])
				&& _items[j].message.id != _unreadBarId
				&& _items[j].message.album == _items[i].message.album
				&& _items[j].message.sender == _items[i].message.sender) {
				++j;
			}
		} else if (batchable(_items[i])) {
			auto captioned = !_items[i].message.text.isEmpty();
			while (j < count && j - i < kAlbumMax && sameBatch(i, j - 1, j, captioned)) {
				captioned = captioned || !_items[j].message.text.isEmpty();
				++j;
			}
		} else {
			++i;
			continue;
		}
		if (j - i > 1) {
			auto minStatus = _items[i].message.status;
			auto failed = false;
			auto deleted = false;
			auto edited = false;
			auto starred = false;
			auto captionSource = -1;
			auto &leader = _items[i];
			const auto appendReactions = [&](int index) {
				for (const auto &reaction : _items[index].message.reactions) {
					const auto existing = ranges::find(leader.pills, reaction.emoji, &Pill::emojiText);
					auto senders = std::vector<std::pair<QString, QString>>();
					for (const auto &jid : reaction.senders) {
						senders.emplace_back(jid, reactorName(jid));
					}
					if (existing == leader.pills.end()) {
						leader.pills.push_back({
							.emojiText = reaction.emoji, .emoji = Ui::Emoji::Find(reaction.emoji),
							.count = QString::number(reaction.count), .mine = reaction.mine, .member = index,
							.total = reaction.count, .senders = std::move(senders),
						});
					} else {
						existing->total += reaction.count;
						existing->count = QString::number(existing->total);
						// One person reacting to two photos counts twice,
						// as WhatsApp shows it; the userpics show them once.
						for (auto &sender : senders) {
							const auto known = ranges::find(
								existing->senders,
								sender.first,
								&std::pair<QString, QString>::first);
							if (known == existing->senders.end()) {
								existing->senders.push_back(std::move(sender));
							}
						}
						if (reaction.mine && !existing->mine) {
							existing->mine = true;
							existing->member = index;
						}
					}
				}
			};
			leader.pills.clear();
			leader.albumPills = true;
			for (auto k = i; k != j; ++k) {
				_items[i].album.push_back(k);
				if (k != i) {
					_items[k].albumHidden = true;
					_items[k].albumLeader = i;
				}
				const auto &m = _items[k].message;
				appendReactions(k);
				ResolvePillUserpics(leader.pills, _group);
				if (leader.albumQuote < 0 && m.reply) {
					leader.albumQuote = k;
				}
				if (m.status == Bridge::Status::Failed) {
					failed = true;
				} else if (minStatus == Bridge::Status::Failed || m.status < minStatus) {
					minStatus = m.status;
				}
				deleted = deleted || m.deleted;
				edited = edited || m.edited;
				starred = starred || m.starred;
				if (captionSource < 0 && !m.text.isEmpty()) {
					captionSource = k;
				}
			}
			_items[i].albumStatus = minStatus;
			_items[i].albumFailed = failed;
			_items[i].albumDeleted = deleted;
			_items[i].time = FormatItemTime(_items[i].message.ts, starred, deleted, edited);
			if (_items[i].message.text.isEmpty() && captionSource >= 0) {
				_items[i].text = Ui::Text::String(st::msgMinWidth);
				_items[i].text.setMarkedText(
					st::msgTextStyle,
					Ui::Whatagram::WhatsAppMarkup(_items[captionSource].message.text, _mentions),
					kMarkupTextOptions);
				_items[i].albumInheritedText = true;
			}
		}
		i = j;
	}
	const auto visibleBefore = [&](int i) -> const Bridge::Message* {
		while (--i >= 0) {
			if (!_items[i].albumHidden) {
				return &_items[i].message;
			}
		}
		return nullptr;
	};
	const auto visibleAfter = [&](int i) -> const Bridge::Message* {
		while (++i < count) {
			if (!_items[i].albumHidden) {
				return &_items[i].message;
			}
		}
		return nullptr;
	};
	auto prevVisual = false;
	for (auto i = 0; i != count; ++i) {
		auto &item = _items[i];
		item.unreadBar = !_unreadBarId.isEmpty() && item.message.id == _unreadBarId;
		const auto prev = visibleBefore(i);
		const auto next = visibleAfter(i);
		item.showDate = !prev
			|| Ui::Whatagram::DayKey(prev->ts) != Ui::Whatagram::DayKey(item.message.ts);
		item.attachedTop = prev && !item.showDate && SameAuthorGroup(*prev, item.message);
		item.attachedBottom = next && SameAuthorGroup(item.message, *next);
		item.showName = _group && !item.message.fromMe && !item.attachedTop;
		item.mediaGap = item.attachedTop && (item.visual || prevVisual);
		if (!item.albumHidden) {
			prevVisual = item.visual;
		}
	}
}

int Inner::dateHeight() const {
	return st::msgServiceMargin.top()
		+ st::msgServicePadding.top()
		+ st::msgServiceFont->height
		+ st::msgServicePadding.bottom()
		+ st::msgServiceMargin.bottom();
}

QString Inner::fileTitle(const Item &item) const {
	const auto &media = *item.message.media;
	if (const auto it = _audioMeta.find(item.message.id); it != _audioMeta.end()
		&& !it->second.title.isEmpty()) {
		return it->second.title;
	}
	return !media.fileName.isEmpty()
		? media.fileName
		: (media.kind == Bridge::Kind::Audio)
		? u"Audio"_q
		: u"File"_q;
}

int Inner::infoWidth(const Item &item) const {
	auto result = st::msgDateSpace + st::msgDateFont->width(item.time);
	if (item.message.fromMe && !item.call) {
		result += st::historyReceivedIcon.width() + st::msgDateDelta.x();
	}
	return result;
}

void Inner::layoutItem(Item &item, int width) const {
	if (item.albumHidden) {
		item.height = item.bubbleTop = item.bubbleHeight = item.bubbleWidth = 0;
		return;
	}
	if (item.message.kind == Bridge::Kind::Notice || folded(item)) {
		item.bubbleTop = item.showDate ? dateHeight() : 0;
		item.bubbleHeight = item.bubbleWidth = 0;
		item.height = item.bubbleTop + dateHeight();
		return;
	}
	const auto &padding = st::msgPadding;
	const auto photoSkip = hasPhoto(item) ? st::msgPhotoSkip : 0;
	const auto maxBubble = std::min(
		st::msgMaxWidth,
		width - st::msgMargin.left() - st::msgMargin.right() - photoSkip);
	const auto maxContent = std::max(maxBubble - padding.left() - padding.right(), 1);
	const auto info = infoWidth(item);
	const auto unsavedStyle = static_cast<Window::UnsavedNameStyle>(_unsavedNameStyle);
	const auto italicName = item.nameUnsaved && (unsavedStyle == Window::UnsavedNameStyle::Italic
		|| unsavedStyle == Window::UnsavedNameStyle::TildeItalic);
	const auto &nameFont = italicName ? st::msgNameFont->italic() : st::msgNameFont;
	const auto nameWidth = item.showName
		? (nameFont->width(item.name)
			+ (item.nameSecondary.isEmpty()
				? 0
				: ((Window::GroupSenderNumberLayout() == Window::GroupSenderLayout::Split
					? nameFont->spacew * 2
					: st::msgDateFont->width(u" \u00B7 "_q))
					+ st::msgDateFont->width(item.nameSecondary))))
		: 0;
	const auto labelWidth = item.label.isEmpty()
		? 0
		: IsStubKind(item.message.kind)
		? (StubGlyphSkip() + st::normalFont->italic()->width(item.label))
		: st::msgServiceFont->width(item.label);
	const auto forwardedWidth = item.message.forwarded
		? ForwardHeaderWidth(ForwardHeaderOf(item.message))
		: 0;
	const auto &quotedBy = item.albumQuote >= 0 ? _items[item.albumQuote] : item;
	const auto hasQuote = quotedBy.message.reply.has_value();
	const auto quoteWidth = hasQuote
		? (st::msgReplyPadding.left()
			+ std::max(
				st::msgReplyNameFont->width(quotedBy.quoteName),
				quotedBy.quoteText.maxWidth())
			+ st::msgReplyPadding.right())
		: 0;
	auto pillsWidth = 0;
	for (const auto &pill : item.pills) {
		pillsWidth += (pillsWidth ? st::msgReactionSkip : 0)
			+ PillWidth(pillLabel(pill), pill.userpics ? int(pill.senders.size()) : 0);
	}
	const auto hasText = !item.text.isEmpty();
	item.bigEmoji = (hasText && !item.message.media && !item.message.preview && !item.poll)
		? BigEmoji(item.text.toString())
		: std::vector<EmojiPtr>();
	item.bigEmojiSize = item.bigEmoji.empty()
		? 0
		: (item.bigEmoji.size() == 1)
		? st::msgBigEmojiSize1
		: (item.bigEmoji.size() == 2)
		? st::msgBigEmojiSize2
		: st::msgBigEmojiSize3;
	const auto big = !item.bigEmoji.empty();
	const auto textWidth = big
		? int(item.bigEmoji.size()) * item.bigEmojiSize
			+ int(item.bigEmoji.size() - 1) * st::msgBigEmojiSkip
		: hasText ? item.text.maxWidth() : 0;
	const auto lineHeight = big
		? (item.bigEmojiSize + st::msgBigEmojiPadding * 2)
		: st::msgTextStyle.font->height;
	auto mediaSize = QSize();
	if (item.album.size() > 1) {
		const auto total = std::min(st::msgMediaMaxWidth, maxContent);
		item.albumRects = AlbumCells(int(item.album.size()), total);
		mediaSize = QSize(total, item.albumRects.back().bottom() + 1);
	} else if (compactMissing(item)) {
		mediaSize = QSize(std::min(st::msgFileMinWidth, maxContent), st::msgMissingHeight);
	} else if (item.visual) {
		// Fit the original aspect ratio into the box (tdesktop: photo max
		// size), never smaller than the minimum on either side.
		const auto &media = *item.message.media;
		auto original = QSize(media.width, media.height);
		const auto knownSize = !original.isEmpty();
		if (!knownSize) {
			original = item.thumbnail.isNull() ? QSize(260, 200) : item.thumbnail.size();
		}
		const auto maxW = item.sticker
			? st::msgStickerSize
			: std::min(st::msgMediaMaxWidth, maxContent);
		const auto maxH = item.sticker ? st::msgStickerSize : st::msgMediaMaxHeight;
		// Shrink to fit, but never blow a small photo up past its own size
		// (WhatsApp/Telegram): stretched pixels are what looked blurry.
		mediaSize = (item.sticker || !knownSize || original.width() > maxW || original.height() > maxH)
			? original.scaled(maxW, maxH, Qt::KeepAspectRatio)
			: original;
		if (!item.sticker) {
			mediaSize = QSize(
				std::clamp(mediaSize.width(), std::min(st::msgMediaMinSize, maxW), maxW),
				std::clamp(mediaSize.height(), st::msgMediaMinSize, maxH));
		}
	} else if (item.file && item.message.media->kind == Bridge::Kind::Voice) {
		mediaSize = QSize(std::min(st::msgFileMinWidth, maxContent), st::msgFileHeight);
	} else if (item.file) {
		// As wide as its name (and its size with the time, when they share
		// the row), up to the bubble's limit: then the name loses its middle.
		const auto &media = *item.message.media;
		const auto timeInRow = !hasText && item.pills.empty() && !item.message.preview;
		const auto details = (media.size > 0)
			? st::msgFileInfoFont->width(FormatSize(media.size))
			: 0;
		const auto words = std::max(
			st::msgFileNameFont->width(fileTitle(item)),
			details + (timeInRow ? (info + 8) : 0));
		const auto wanted = st::msgFileIconSize + 10 + words;
		mediaSize = QSize(
			std::min(std::max(wanted, st::msgFileMinWidth), maxContent),
			st::msgFileHeight);
	} else if (item.poll) {
		const auto &poll = *item.message.poll;
		const auto w = std::min(st::msgPollWidth, maxContent);
		mediaSize = QSize(w, st::msgFileInfoFont->height + 6 + int(poll.options.size()) * st::msgPollOptionHeight + st::msgFileInfoFont->height + 4);
	} else if (item.call) {
		// As wide as its words and the call-back button, not a fixed slab.
		const auto entry = Bridge::ParseCallEntry(item.message.text);
		const auto timeInCard = !hasText && item.pills.empty() && !item.message.preview;
		const auto info = CallInfoText(entry, item.message.fromMe, timeInCard ? item.time : QString());
		const auto words = std::max(
			st::msgFileNameFont->width(entry.title),
			st::msgCallArrowIn.width() + 4 + st::msgFileInfoFont->width(info));
		const auto wanted = words + 16 + CallButtonSize();
		mediaSize = QSize(
			std::min(std::clamp(wanted, style::ConvertScale(170), st::msgCallWidth), maxContent),
			st::msgCallHeight);
	} else if (item.card) {
		// Location: the map image, then name and address. Contact: photo,
		// name and number, then a "Message" button.
		const auto &card = *item.message.card;
		const auto w = std::min(st::msgCardWidth, maxContent);
		const auto location = (item.message.kind == Bridge::Kind::Location);
		const auto map = (location && !item.thumbnail.isNull()) ? st::msgCardMapHeight : 0;
		const auto button = (!location && !card.phone.isEmpty()) ? st::msgCardButtonHeight : 0;
		mediaSize = QSize(w, map + st::msgCardRowHeight + button);
	}
	// Business buttons: wide enough for their labels (and WhatsApp's
	// minimum), the bubble's whole width.
	auto buttonsWidth = 0;
	if (!item.message.buttons.empty()) {
		buttonsWidth = st::msgBotButtonMinWidth - padding.left() - padding.right();
		for (const auto &button : item.message.buttons) {
			const auto w = st::msgBotButtonIconSkip * 2 + st::msgBotButtonIconSize
				+ st::semiboldFont->width(button.label) - padding.left() - padding.right();
			buttonsWidth = std::max(buttonsWidth, w);
		}
		buttonsWidth = std::min(buttonsWidth, maxContent);
	}
	// Header parts (name, forwarded, quote, label) only widen the bubble.
	const auto aboveWidth = std::max({
		buttonsWidth,
		nameWidth,
		forwardedWidth,
		std::min(quoteWidth, maxContent),
		labelWidth,
		std::min(pillsWidth, maxContent),
	});
	const auto headerWidth = std::max(aboveWidth, mediaSize.width());

	auto content = 0;
	item.infoOwnLine = false;
	const auto hasPills = !item.pills.empty();
	// How far from the left the last line reaches. Written from right to left
	// it stands at the right, where the time goes: that needs its own row.
	const auto lastLineTill = [&](int width) {
		const auto lines = item.text.countLinesGeometry(width);
		return lines.empty() ? 0 : lines.back().rtl ? width : lines.back().width;
	};
	if (!hasText) {
		content = item.visual
			? headerWidth // the time sits over the photo
			: std::max(labelWidth + info, headerWidth);
		item.textHeight = 0;
	} else if (big) {
		// The time under the emoji, like tdesktop's large emoji, unless a
		// wider header (a sender's name) left room beside them on their row.
		content = std::max(std::max(textWidth, info), headerWidth);
		item.textHeight = lineHeight;
		item.infoOwnLine = (textWidth + info > content);
	} else if (textWidth + info <= maxContent && item.text.countHeight(maxContent) <= lineHeight) {
		content = std::max(textWidth + info, headerWidth);
		item.textHeight = lineHeight;
	} else {
		content = std::min(maxContent, std::max(textWidth, headerWidth));
		auto till = lastLineTill(content);
		if (till + info > content && content < maxContent) {
			// tdesktop's skip block: widen the bubble (within its limit) so
			// the time fits on the last line, not alone on a row of its own.
			const auto wider = std::min(maxContent, till + info);
			const auto widened = lastLineTill(wider);
			if (widened + info <= wider) {
				content = wider;
				till = widened;
			}
		}
		item.textHeight = item.text.countHeight(content);
		if (till + info > content) {
			item.infoOwnLine = true;
		}
	}
	if (item.message.preview) {
		// Room for a readable preview.
		content = std::max(content, std::min(st::msgWebPageMinWidth, maxContent));
	}
	// Photos, videos and albums fill the bubble (tdesktop): the bubble is
	// as wide as the media, a caption wraps to that width.
	item.bleed = item.visual && !item.sticker && !item.poll && !mediaSize.isEmpty() && !compactMissing(item);
	if (item.bleed) {
		content = std::max(
			mediaSize.width() - padding.left() - padding.right(),
			std::min(aboveWidth, maxContent));
		content = std::max(content, 1);
		if (item.album.size() > 1) {
			// A long name or quote made the bubble wider: so is the grid.
			const auto total = content + padding.left() + padding.right();
			item.albumRects = AlbumCells(int(item.album.size()), total);
			mediaSize = QSize(total, item.albumRects.back().bottom() + 1);
		}
		if (hasText) {
			item.textHeight = item.text.countHeight(content);
			item.infoOwnLine = (lastLineTill(content) + info > content);
		}
	}
	item.contentWidth = item.bleed ? content : std::min(std::max(content, 1), maxContent);

	// Reaction pills wrap inside the content width; the time goes on the
	// last row when it fits, else on its own line.
	auto pillsBottom = 0;
	item.reactionsHeight = 0;
	if (hasPills) {
		auto x = 0;
		auto y = st::msgReactionTop;
		for (auto &pill : item.pills) {
			const auto w = PillWidth(pillLabel(pill), pill.userpics ? int(pill.senders.size()) : 0);
			if (x > 0 && x + w > item.contentWidth) {
				x = 0;
				y += st::msgReactionHeight + st::msgReactionSkip;
			}
			pill.rect = QRect(x, y, w, st::msgReactionHeight); // offset later
			x += w + st::msgReactionSkip;
		}
		pillsBottom = y + st::msgReactionHeight;
		item.reactionsHeight = pillsBottom;
		item.infoOwnLine = (x - st::msgReactionSkip + info > item.contentWidth);
	}

	item.bubbleWidth = item.contentWidth + padding.left() + padding.right();
	const auto headerless = !item.showName
		&& !item.message.forwarded
		&& !hasQuote
		&& item.label.isEmpty();
	auto y = (item.bleed && headerless) ? 0 : padding.top();
	if (item.showName) {
		y += st::msgNameFont->height;
	}
	if (item.message.forwarded) {
		y += ForwardHeaderHeight();
	}
	if (hasQuote) {
		const auto quoteHeight = QuoteHeight(quotedBy.quoteText, item.contentWidth);
		item.quoteRect = QRect(padding.left(), y + st::msgReplySkip / 2, item.contentWidth, quoteHeight);
		y += quoteHeight + st::msgReplySkip;
	}
	if (!item.label.isEmpty()) {
		y += st::msgServiceFont->height;
	}
	if (item.poll) {
		// A poll: the question (the text) first, then the options.
		y += item.textHeight + st::msgMediaSkip;
		item.mediaRect = QRect(QPoint(padding.left(), y), mediaSize);
		y += mediaSize.height() - item.textHeight;
	} else if (item.bleed) {
		if (!headerless) {
			y += st::msgMediaSkip;
		}
		item.mediaRect = QRect(QPoint(0, y), QSize(item.bubbleWidth, mediaSize.height()));
		for (auto &cell : item.albumRects) {
			cell.translate(item.mediaRect.topLeft());
		}
		item.mediaAtTop = headerless;
		item.mediaAtBottom = !hasText && item.pills.empty() && !item.message.preview;
		y += mediaSize.height() + (item.mediaAtBottom ? 0 : padding.top());
	} else if (!mediaSize.isEmpty()) {
		item.mediaRect = QRect(QPoint(padding.left(), y), mediaSize);
		for (auto &cell : item.albumRects) {
			cell.translate(item.mediaRect.topLeft());
		}
		y += mediaSize.height() + (hasText ? st::msgMediaSkip : 0);
	}
	y += item.textHeight;
	item.webPageRect = QRect();
	if (item.message.preview) {
		const auto h = webPageHeight(item, item.contentWidth);
		item.webPageRect = QRect(padding.left(), y + st::msgWebPageSkip, item.contentWidth, h);
		y += st::msgWebPageSkip + h;
		item.infoOwnLine = true;
	}
	if (hasPills) {
		for (auto &pill : item.pills) {
			pill.rect.translate(padding.left(), y);
		}
		y += item.reactionsHeight;
	}
	// A voice note or file on its own: the time shares the file's last
	// line (as Telegram does) instead of taking a row under it.
	item.infoInFile = item.file && !hasText && !hasPills && !item.message.preview;
	// A call on its own: the time is on the card's second line instead.
	item.infoInCall = item.call && !hasText && !hasPills && !item.message.preview;
	const auto needsInfoLine = hasPills
		? item.infoOwnLine
		: ((item.visual && !hasText) || item.infoInFile || item.infoInCall)
		? false
		: (!hasText || item.infoOwnLine);
	if (needsInfoLine) {
		y += st::msgDateFont->height;
	}
	// Reactions sharing their row with the time: the pills sit low, their
	// middle level with the time's, not a padding above it.
	const auto bottomPadding = (item.bleed && item.mediaAtBottom)
		? 0
		: (hasPills && !needsInfoLine)
		? st::msgReactionBottom
		: padding.bottom();
	item.bubbleHeight = y + bottomPadding;
	item.buttonsHeight = int(item.message.buttons.size()) * st::msgBotButtonHeight;
	item.bubbleHeight += item.buttonsHeight;
	// The user's extra space goes above every message; a run of one
	// sender's messages gets half of it.
	const auto topMargin = (item.attachedTop && !item.unreadBar)
		? (st::msgMarginTopAttached
			+ (item.mediaGap ? st::msgMediaAttachedSkip : 0)
			+ _messageSpacing / 2)
		: (st::msgMargin.top() + _messageSpacing);
	const auto bar = item.unreadBar ? (st::historyUnreadBarHeight + st::historyUnreadBarMargin) : 0;
	item.bubbleTop = (item.showDate ? dateHeight() : 0) + bar + topMargin;
	item.height = item.bubbleTop + item.bubbleHeight + st::msgMargin.bottom();
}

void Inner::setMinHeight(int height) {
	_minHeight = height;
}

void Inner::setWallpaperArea(QRect area) {
	if (_wallpaperArea != area) {
		_wallpaperArea = area;
		update();
	}
}

int Inner::resizeGetHeight(int newWidth) {
	auto top = st::historyPaddingTop;
	for (auto &item : _items) {
		layoutItem(item, newWidth);
		item.top = top;
		top += item.height;
	}
	const auto content = top + st::historyPaddingBottom;
	if (const auto shift = _minHeight - content; shift > 0) {
		for (auto &item : _items) {
			item.top += shift;
		}
	}
	return std::max(content, _minHeight);
}

bool Inner::onRight(const Item &item) const {
	return item.message.fromMe && !_allLeft;
}

QRect Inner::bubbleRect(const Item &item) const {
	// In groups, incoming bubbles leave room for the sender's photo.
	const auto photoSkip = hasPhoto(item) ? st::msgPhotoSkip : 0;
	const auto left = onRight(item)
		? (width() - st::msgMargin.left() - item.bubbleWidth)
		: (st::msgMargin.left() + photoSkip);
	return QRect(left, item.top + item.bubbleTop, item.bubbleWidth, item.bubbleHeight);
}

void Inner::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	const auto clip = e->rect();
	// The wallpaper stays put while the list scrolls: paint the part of it
	// behind the visible area (the scroll repaints us on every move).
	const auto viewport = _wallpaperArea.isEmpty()
		? QRect(QPoint(0, -y()), parentWidget() ? parentWidget()->size() : size())
		: _wallpaperArea.translated(0, -y());
	Window::Background::Paint(p, viewport, clip);
	const auto from = ranges::upper_bound(_items, clip.top(), std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	for (auto i = from; i != end(_items) && i->top < clip.bottom() + 1; ++i) {
		if (i->albumHidden) {
			continue;
		}
		if (i->showDate) {
			paintDate(p, *i);
		}
		const auto selected = [&] {
			if (_selected.empty()) {
				return false;
			} else if (_selected.contains(i->message.id)) {
				return true;
			}
			for (const auto member : i->album) {
				if (_selected.contains(_items[member].message.id)) {
					return true;
				}
			}
			return false;
		}();
		if (selected) {
			// The message's own row (rows touch, so the tint is even).
			const auto from = i->top + (i->showDate ? dateHeight() : 0);
			p.fillRect(QRect(0, from, width(), i->top + i->height - from), st::msgSelectOverlay);
		}
		if (i->unreadBar) {
			const auto top = i->top + (i->showDate ? dateHeight() : 0) + st::historyUnreadBarMargin / 2;
			const auto bar = QRect(0, top, width(), st::historyUnreadBarHeight);
			p.fillRect(bar, st::historyUnreadBarBg);
			p.fillRect(QRect(0, bar.y(), width(), st::lineWidth), st::historyUnreadBarBorder);
			p.fillRect(QRect(0, bar.bottom(), width(), st::lineWidth), st::historyUnreadBarBorder);
			p.setFont(st::historyUnreadBarFont);
			p.setPen(st::historyUnreadBarFg);
			p.drawText(bar, Qt::AlignCenter, u"Unread messages"_q);
		}
		const auto appear = _appearing.empty() ? 1. : appearProgress(i->message.id);
		// However this message is done with, the next is painted as usual.
		const auto appeared = gsl::finally([&] {
			if (appear < 1.) {
				p.restore();
			}
		});
		if (appear < 1.) {
			p.save();
			p.setOpacity(appear);
			const auto bubble = bubbleRect(*i);
			const auto s = 0.97 + 0.03 * appear;
			p.translate(bubble.center().x(), bubble.bottom() + 14. * (1. - appear));
			p.scale(s, s);
			p.translate(-bubble.center().x(), -bubble.bottom());
		}
		if (i->message.kind == Bridge::Kind::Notice) {
			paintNotice(p, *i);
			continue;
		}
		if (folded(*i)) {
			paintPill(p, *i, deletedByText(*i, u"click to show"_q));
			continue;
		}
		paintItem(p, *i);
		// tdesktop: the sender's photo next to the last bubble of a run.
		if (hasPhoto(*i) && !i->attachedBottom) {
			const auto bubble = bubbleRect(*i);
			const auto size = st::msgPhotoSize;
			auto name = _nameResolver ? _nameResolver(i->message.sender) : QString();
			if (name.isEmpty()) {
				name = i->message.fromMe ? u"You"_q : i->name;
			}
			if (_screenPrivacy && Window::ScreenPrivacyHides(Window::PrivacyPart::Avatars) && i->message.id != _uncovered) {
				auto hq = PainterHighQualityEnabler(p);
				auto shape = st::msgInDateFg->c;
				shape.setAlphaF(0.35);
				p.setPen(Qt::NoPen);
				p.setBrush(shape);
				p.drawEllipse(st::msgMargin.left(), bubble.bottom() + 1 - size, size, size);
			} else {
				Ui::Whatagram::PaintInitialsUserpic(
					p,
					st::msgMargin.left(),
					bubble.bottom() + 1 - size,
					size,
					i->message.sender,
					name);
			}
		}
		if (appear >= 1. && !selecting() && !_hoverRowId.isEmpty() && i->message.id == _hoverRowId) {
			const auto shown = _hoverPillAnim.value(1.);
			if (shown > 0.) {
				paintHoverPill(p, *i, shown);
			}
		}
	}
	if (_items.empty() && _loaded) {
		const auto text = u"No messages here yet"_q;
		const auto &font = st::msgServiceFont;
		const auto &padding = st::msgServicePadding;
		const auto w = font->width(text) + padding.left() + padding.right();
		const auto h = font->height + padding.top() + padding.bottom();
		const auto pill = QRect(
			(width() - w) / 2,
			viewport.y() + (viewport.height() - h) / 2,
			w,
			h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgServiceBg);
		p.drawRoundedRect(pill, h / 2., h / 2.);
		p.setFont(font);
		p.setPen(st::msgServiceFg);
		p.drawText(pill, Qt::AlignCenter, text);
	}
}

double Inner::appearProgress(const QString &id) const {
	const auto i = _appearing.find(id);
	if (anim::Disabled() || i == _appearing.end()) {
		return 1.;
	}
	const auto t = std::clamp((crl::now() - i->second) / double(kAppearDuration), 0., 1.);
	return 1. - (1. - t) * (1. - t) * (1. - t); // ease out
}

rpl::producer<QString> Inner::quickActions() const {
	return _quickActions.events();
}

rpl::producer<QString> Inner::phoneClicks() const {
	return _phoneClicks.events();
}

rpl::producer<int> Inner::autoScrollRequests() const {
	return _autoScrollRequests.events();
}

void Inner::updateDrag(QPoint point) {
	if (!_pressed) {
		return;
	}
	const auto index = _pressed.item;
	const auto now = itemIndexAt(point.y());
	const auto moved = (point - _pressPoint).manhattanLength() >= QApplication::startDragDistance();
	if (!_dragMessages && moved && now >= 0 && now != index) {
		// Into another message: select whole messages from here on.
		_dragMessages = true;
		_textDragging = false;
		clearTextSelection();
	}
	if (_dragMessages) {
		if (now >= 0) {
			const auto leaderOf = [&](int idx) {
				return _items[idx].albumHidden ? _items[idx].albumLeader : idx;
			};
			const auto from = leaderOf(index);
			const auto to = leaderOf(now);
			auto selected = std::set<QString>();
			for (auto k = std::min(from, to); k <= std::max(from, to); ++k) {
				if (_items[k].albumHidden) {
					continue;
				} else if (!_items[k].album.empty()) {
					for (const auto member : _items[k].album) {
						if (_items[member].message.kind != Bridge::Kind::Revoked) {
							selected.insert(_items[member].message.id);
						}
					}
				} else if (_items[k].message.kind != Bridge::Kind::Revoked) {
					selected.insert(_items[k].message.id);
				}
			}
			if (selected != _selected) {
				_selected = std::move(selected);
				update();
				_selectionChanges.fire({});
			}
		}
		return;
	}
	if (!_textDragging && moved && !_pressed.link) {
		if (const auto anchor = textSymbolAt(index, _pressPoint)) {
			_textDragging = true;
			_textAnchor = *anchor;
			_textItem = _items[index].message.id;
		}
	}
	if (_textDragging) {
		if (const auto symbol = textSymbolAt(index, point)) {
			_textSelection = TextSelection(std::min(_textAnchor, *symbol), std::max(_textAnchor, *symbol));
			update();
		}
	}
}

void Inner::autoScrollTick() {
	const auto viewport = parentWidget();
	if (!viewport || !(QGuiApplication::mouseButtons() & Qt::LeftButton) || !(_textDragging || _dragMessages)) {
		_autoScrollTimer.stop();
		return;
	}
	const auto y = viewport->mapFromGlobal(QCursor::pos()).y();
	auto delta = 0;
	if (y < kAutoScrollZone) {
		delta = -std::max((kAutoScrollZone - y) / 3, 2);
	} else if (y > viewport->height() - kAutoScrollZone) {
		delta = std::max((y - viewport->height() + kAutoScrollZone) / 3, 2);
	}
	if (delta) {
		_autoScrollRequests.fire_copy(delta);
		updateDrag(mapFromGlobal(QCursor::pos()));
	}
}

QString Inner::dayTitleAt(int y) const {
	const auto i = ranges::upper_bound(_items, y, std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	return (i == end(_items)) ? QString() : Ui::Whatagram::DayTitle(i->message.ts);
}

bool Inner::dateChipWithin(int from, int till) const {
	for (const auto &item : _items) {
		if (item.top > till) {
			break;
		} else if (item.showDate) {
			const auto top = item.top + st::msgServiceMargin.top();
			if (top < till && top + dateHeight() > from) {
				return true;
			}
		}
	}
	return false;
}

void Inner::paintDate(QPainter &p, const Item &item) const {
	const auto text = Ui::Whatagram::DayTitle(item.message.ts);
	const auto font = st::msgServiceFont;
	const auto &padding = st::msgServicePadding;
	const auto w = font->width(text) + padding.left() + padding.right();
	const auto h = font->height + padding.top() + padding.bottom();
	const auto rect = QRect(
		(width() - w) / 2,
		item.top + st::msgServiceMargin.top(),
		w,
		h);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::msgServiceBg);
	p.drawRoundedRect(rect, h / 2., h / 2.);
	p.setFont(font);
	p.setPen(st::msgServiceFg);
	p.drawText(rect, Qt::AlignCenter, text);
}

QString Inner::noticeText(const Item &item) const {
	// Group notes name people as "@number": contacts may be renamed later.
	const auto &text = item.message.text;
	if (!_mentions || !text.contains(u'@')) {
		return text;
	}
	static const auto kPerson = QRegularExpression(u"@(\\d{5,20})"_q);
	auto result = QString();
	auto from = 0;
	auto i = kPerson.globalMatch(text);
	while (i.hasNext()) {
		const auto match = i.next();
		const auto name = _mentions(match.captured(1)).name;
		result += text.mid(from, match.capturedStart() - from);
		result += name.isEmpty() ? (u'+' + match.captured(1)) : name;
		from = match.capturedEnd();
	}
	return result + text.mid(from);
}

void Inner::paintNotice(QPainter &p, const Item &item) const {
	paintPill(p, item, noticeText(item));
}

void Inner::paintPill(QPainter &p, const Item &item, const QString &full) const {
	const auto font = st::msgServiceFont;
	const auto &padding = st::msgServicePadding;
	const auto maxWidth = std::max(width() - 2 * st::msgMargin.left(), 40);
	const auto text = font->elided(full, maxWidth - padding.left() - padding.right());
	const auto w = font->width(text) + padding.left() + padding.right();
	const auto h = font->height + padding.top() + padding.bottom();
	const auto rect = QRect(
		(width() - w) / 2,
		item.top + item.bubbleTop + st::msgServiceMargin.top(),
		w,
		h);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::msgServiceBg);
	p.drawRoundedRect(rect, h / 2., h / 2.);
	p.setFont(font);
	p.setPen(st::msgServiceFg);
	p.drawText(rect, Qt::AlignCenter, text);
}

void Inner::paintQuote(QPainter &p, const Item &item, QRect bubble) const {
	const auto &quotedBy = item.albumQuote >= 0 ? _items[item.albumQuote] : item;
	const auto out = item.message.fromMe;
	const auto rect = item.quoteRect.translated(bubble.topLeft());
	const auto hovered = pointedAt(item) && _overTarget.quote;
	const auto color = out
		? st::msgOutReplyBarColor->c
		: Ui::Whatagram::NameFg(quotedBy.quoteColor);
	{
		// tdesktop: tinted background with a colored left bar.
		auto hq = PainterHighQualityEnabler(p);
		auto bg = color;
		bg.setAlphaF(hovered ? 0.20 : 0.12);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		auto clip = QPainterPath();
		clip.addRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		p.setClipPath(clip);
		p.fillRect(rect.x(), rect.y(), st::msgReplyBarWidth, rect.height(), color);
		p.setClipping(false);
	}
	const auto &padding = st::msgReplyPadding;
	const auto x = rect.x() + padding.left();
	const auto available = rect.width() - padding.left() - padding.right();
	auto y = rect.y() + padding.top();
	p.setFont(st::msgReplyNameFont);
	p.setPen(color);
	p.drawText(x, y + st::msgReplyNameFont->ascent, st::msgReplyNameFont->elided(quotedBy.quoteName, available));
	y += st::msgReplyNameFont->height;
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	quotedBy.quoteText.draw(p, {
		.position = { x, y },
		.outerWidth = width(),
		.availableWidth = available,
		.elisionLines = kQuoteMaxLines,
	});
}

void Inner::paintReactions(QPainter &p, const Item &item, QRect bubble) const {
	// Telegram Desktop's in-bubble InlineList::paint: a pill in the
	// bubble's file color, faint when not ours and solid when ours, the
	// emoji, then the userpics or the count. No flying or effect
	// animations: hover only deepens the faint fill.
	const auto out = item.message.fromMe;
	const auto overItem = pointedAt(item);
	const auto fill = (out ? st::msgFileOutBg : st::msgFileInBg)->c;
	const auto bubbleBg = (out ? st::msgOutBg : st::msgInBg)->c;
	// tdesktop's kIn/kOutNonChosenOpacity.
	const auto faint = out ? 0.18 : 0.12;
	const auto chosenFg = (out ? st::historyFileOutIconFg : st::historyFileInIconFg)->c;
	const auto otherFg = (out ? st::msgOutServiceFg : st::msgInServiceFg)->c;
	const auto &padding = st::msgReactionPadding;
	const auto box = st::msgReactionSize;
	auto hq = PainterHighQualityEnabler(p);
	for (auto idx = 0; idx != int(item.pills.size()); ++idx) {
		const auto &pill = item.pills[idx];
		const auto rect = pill.rect.translated(bubble.topLeft());
		const auto hovered = overItem && (_overTarget.pill == idx);
		const auto opacity = pill.mine ? 1. : hovered ? std::min(faint * 1.75, 1.) : faint;
		const auto radius = rect.height() / 2.;
		p.setPen(Qt::NoPen);
		p.setOpacity(opacity);
		p.setBrush(fill);
		p.drawRoundedRect(rect, radius, radius);
		p.setOpacity(1.);
		// The emoji centered in its 18px box (the text emoji size, as
		// tdesktop's reaction images).
		const auto boxLeft = rect.x() + padding.left();
		const auto boxTop = rect.y() + padding.top();
		const auto textFg = pill.mine ? chosenFg : otherFg;
		if (pill.emoji) {
			// Rendered at the box's own pixel size: the text-size sprites
			// scaled up looked soft in the pill.
			Ui::Whatagram::DrawEmoji(p, pill.emoji, box, boxLeft, boxTop);
		} else {
			p.setFont(st::msgReactionFont);
			p.setPen(textFg);
			p.drawText(QRect(boxLeft, boxTop, box, box), Qt::AlignCenter, pill.emojiText);
		}
		const auto left = boxLeft + box;
		if (pill.userpics) {
			// GroupCallUserpics: left to right, each later one under the
			// previous, with a stroke-wide gap in the pill's own color.
			const auto single = st::msgReactionUserpicSize;
			const auto stroke = st::msgReactionUserpicStroke;
			const auto step = single - st::msgReactionUserpicShift;
			const auto x0 = left + st::msgReactionUserpicsPadding.left();
			const auto y = rect.y() + st::msgReactionUserpicsPadding.top();
			const auto gap = anim::color(bubbleBg, fill, opacity);
			for (auto k = int(pill.senders.size()) - 1; k >= 0; --k) {
				const auto x = x0 + k * step;
				if (k > 0 || pill.senders.size() > 1) {
					p.setPen(Qt::NoPen);
					p.setBrush(gap);
					p.drawEllipse(QRect(x - stroke, y - stroke, single + 2 * stroke, single + 2 * stroke));
				}
				const auto &[jid, name] = pill.senders[k];
				Ui::Whatagram::PaintInitialsUserpic(p, x, y, single, jid, name);
			}
		} else {
			p.setFont(st::msgReactionFont);
			p.setPen(textFg);
			p.drawText(
				left + st::msgReactionEmojiSkip,
				rect.y() + (rect.height() - st::msgReactionFont->height) / 2 + st::msgReactionFont->ascent,
				pillLabel(pill));
		}
	}
}

void Inner::paintItem(QPainter &p, const Item &item) {
	const auto out = item.message.fromMe;
	const auto &padding = st::msgPadding;
	const auto rect = bubbleRect(item);
	const auto left = rect.x();
	const auto top = rect.y();

	// Bubble with shadow; the last bubble of a group gets a tail.
	const auto large = qreal(st::msgRadius);
	const auto small = qreal(st::msgRadiusSmall);
	// Media to the bubble's bottom edge: no tail, rounded (tdesktop).
	const auto tail = !item.attachedBottom && !(item.bleed && item.mediaAtBottom);
	const auto tailSide = item.attachedBottom ? small : large;
	// The tail and the joined corners follow the side, the colors whose.
	const auto rightSide = onRight(item);
	const auto tl = (!rightSide && item.attachedTop) ? small : large;
	const auto tr = (rightSide && item.attachedTop) ? small : large;
	const auto bl = !rightSide ? (tail ? 0. : tailSide) : large;
	const auto br = rightSide ? (tail ? 0. : tailSide) : large;
	const auto highlight = [&] {
		if (item.message.id != _highlighted) {
			return 0.;
		}
		if (_highlightTimer.isActive()) {
			return 1.;
		}
		// Up quickly, hold, then down.
		const auto t = _highlightAnimation.value(0.);
		return (t < 0.12) ? (t / 0.12) : (t > 0.55) ? std::max((1. - t) / 0.45, 0.) : 1.;
	}();
	const auto bubbleless = item.sticker
		&& item.text.isEmpty()
		&& !item.message.reply
		&& item.pills.empty();
	if (!bubbleless && _modern) {
		// zapfastX's Modern look: flat and rounder, a hairline edge, no
		// tail; a run's last bubble a little squarer toward its sender.
		const auto r = qreal(st::modernBubbleRadius);
		const auto near = item.attachedBottom ? r * 0.45 : r * 0.3;
		const auto ml = rightSide ? r : (item.attachedTop ? r * 0.45 : r);
		const auto mr = rightSide ? (item.attachedTop ? r * 0.45 : r) : r;
		const auto mbl = rightSide ? r : near;
		const auto mbr = rightSide ? near : r;
		auto hq = PainterHighQualityEnabler(p);
		// The edge in the bubble's own shadow color: shadowFg is white in
		// the dark Forest palettes and drew a light rim around bubbles.
		p.setPen(QPen((out ? st::msgOutShadow : st::msgInShadow)->c, 1.));
		p.setBrush(anim::color(
			out ? st::msgOutBg : st::msgInBg,
			out ? st::msgOutBgSelected : st::msgInBgSelected,
			highlight));
		p.drawPath(BubblePath(QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5), ml, mr, mbr, mbl));
	} else if (!bubbleless) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutShadow : st::msgInShadow);
		p.drawPath(BubblePath(QRectF(rect).translated(0, st::msgShadow), tl, tr, br, bl));
		p.setBrush(anim::color(
			out ? st::msgOutBg : st::msgInBg,
			out ? st::msgOutBgSelected : st::msgInBgSelected,
			highlight));
		p.drawPath(BubblePath(QRectF(rect), tl, tr, br, bl));
	}
	if (tail && !bubbleless && !_modern) {
		if (out && !rightSide) {
			const auto &shadow = st::historyBubbleTailOutLeftShadow;
			const auto &icon = st::historyBubbleTailOutLeft;
			shadow.paint(p, rect.left() - icon.width(), rect.bottom() + 1 + st::msgShadow - icon.height(), width());
			icon.paint(p, rect.left() - icon.width(), rect.bottom() + 1 - icon.height(), width());
		} else if (out) {
			const auto &shadow = st::historyBubbleTailOutRightShadow;
			const auto &icon = st::historyBubbleTailOutRight;
			shadow.paint(p, rect.right() + 1, rect.bottom() + 1 + st::msgShadow - icon.height(), width());
			icon.paint(p, rect.right() + 1, rect.bottom() + 1 - icon.height(), width());
		} else {
			const auto &shadow = st::historyBubbleTailInLeftShadow;
			const auto &icon = st::historyBubbleTailInLeft;
			shadow.paint(p, rect.left() - icon.width(), rect.bottom() + 1 + st::msgShadow - icon.height(), width());
			icon.paint(p, rect.left() - icon.width(), rect.bottom() + 1 - icon.height(), width());
		}
	}

	const auto masked = [&](Window::PrivacyPart part) {
		return _screenPrivacy && item.message.id != _uncovered && Window::ScreenPrivacyHides(part);
	};
	const auto placeholder = [&](QRectF area) {
		auto hq = PainterHighQualityEnabler(p);
		const auto base = (out ? st::msgOutBg : st::msgInBg)->c;
		const auto ink = (out ? st::msgOutDateFg : st::msgInDateFg)->c;
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(base, ink, .28));
		p.drawRoundedRect(area, 4., 4.);
	};
	if (covered(item)) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutBg : st::msgInBg);
		p.drawRoundedRect(rect, st::msgRadius, st::msgRadius);
		const auto text = deletedByText(item, u"point to show"_q);
		p.setFont(st::msgDateFont);
		p.setPen(st::attentionButtonFg);
		p.drawText(rect, Qt::AlignCenter, st::msgDateFont->elided(text, std::max(0, rect.width() - 12)));
		return;
	}
	const auto hideMessage = masked(Window::PrivacyPart::Messages);
	const auto hideMedia = masked(Window::PrivacyPart::Media);
	const auto mediaBounds = item.mediaRect.translated(rect.topLeft());
	auto y = top + padding.top();
	const auto x = left + padding.left();
	if (item.showName) {
		item.nameRect = QRect();
		item.nameSecondaryRect = QRect();
		const auto unsavedStyle = static_cast<Window::UnsavedNameStyle>(_unsavedNameStyle);
		const auto italicName = item.nameUnsaved && (unsavedStyle == Window::UnsavedNameStyle::Italic
			|| unsavedStyle == Window::UnsavedNameStyle::TildeItalic);
		const auto &nameFont = italicName ? st::msgNameFont->italic() : st::msgNameFont;
		p.setFont(nameFont);
		p.setPen(Ui::Whatagram::NameFg(item.nameColor));
		if (masked(Window::PrivacyPart::Names)) {
			placeholder(QRectF(x, y + 3, std::min(item.contentWidth, 90), nameFont->height - 5));
		} else if (item.nameSecondary.isEmpty()) {
			const auto shown = nameFont->elided(item.name, item.contentWidth);
			p.drawText(x, y + nameFont->ascent, shown);
			if (!item.namePhone.isEmpty()) {
				item.nameRect = QRect(x - left, y - top, nameFont->width(shown), nameFont->height);
			}
		} else if (Window::GroupSenderNumberLayout() == Window::GroupSenderLayout::Split) {
			const auto secW = st::msgDateFont->width(item.nameSecondary);
			const auto gap = nameFont->spacew * 2;
			const auto availName = std::max(0, item.contentWidth - secW - gap);
			p.drawText(x, y + nameFont->ascent, nameFont->elided(item.name, availName));
			if (item.contentWidth > secW + gap) {
				const auto secX = x + item.contentWidth - secW;
				p.setFont(st::msgDateFont);
				p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
				p.drawText(secX, y + nameFont->ascent, item.nameSecondary);
				item.nameSecondaryRect = QRect(secX - left, y - top, secW, nameFont->height);
			}
		} else {
			const auto sep = u" \u00B7 "_q;
			const auto secText = sep + item.nameSecondary;
			const auto secW = st::msgDateFont->width(secText);
			const auto numW = st::msgDateFont->width(item.nameSecondary);
			const auto availName = std::max(0, item.contentWidth - secW);
			const auto shownName = nameFont->elided(item.name, availName);
			const auto nameW = nameFont->width(shownName);
			p.drawText(x, y + nameFont->ascent, shownName);
			if (nameW + secW <= item.contentWidth) {
				p.setFont(st::msgDateFont);
				p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
				p.drawText(x + nameW, y + nameFont->ascent, secText);
				item.nameSecondaryRect = QRect(
					x + nameW + (secW - numW) - left,
					y - top,
					numW,
					nameFont->height);
			}
		}
		y += nameFont->height;
	}
	if (item.message.forwarded) {
		// Its own muted color, following the bubble into its selected
		// color (msgIn/OutBgSelected) when the message is highlighted.
		const auto color = anim::color(
			Window::Theme::ForwardedFg(out, false),
			Window::Theme::ForwardedFg(out, true),
			highlight);
		PaintForwardHeader(p, x, y, item.contentWidth, ForwardHeaderOf(item.message), color);
		y += ForwardHeaderHeight();
	}
	if (item.message.reply || item.albumQuote >= 0) {
		if (hideMessage || masked(Window::PrivacyPart::Names)) {
			placeholder(item.quoteRect.translated(rect.topLeft()));
		} else {
			paintQuote(p, item, rect);
		}
		y += item.quoteRect.height() + st::msgReplySkip;
	}
	if (!item.label.isEmpty()) {
		p.setFont(st::msgServiceFont);
		p.setPen(out ? st::msgOutServiceFg : st::msgInServiceFg);
		if (hideMessage) {
			placeholder(QRectF(x, y + 3, std::min(item.contentWidth, 80), st::msgServiceFont->height - 5));
		} else if (IsStubKind(item.message.kind)) {
			// Nothing to read here: a quiet italic line with a small mark,
			// not the accent colour real content gets.
			const auto ink = (out ? st::msgOutDateFg : st::msgInDateFg)->c;
			const auto &font = st::normalFont->italic();
			const auto side = double(font->ascent) * 0.9;
			const auto mark = QRectF(x + 0.75, y + (st::msgServiceFont->height - side) / 2., side, side);
			{
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(mark);
				const auto c = mark.center();
				if (item.message.kind == Bridge::Kind::Revoked) {
					const auto d = side * 0.5 * 0.7071;
					p.drawLine(QPointF(c.x() - d, c.y() - d), QPointF(c.x() + d, c.y() + d));
				} else if (item.message.kind == Bridge::Kind::Unsupported) {
					p.drawLine(QPointF(c.x(), c.y() - side * 0.22), QPointF(c.x(), c.y() + side * 0.04));
					p.drawPoint(QPointF(c.x(), c.y() + side * 0.24));
				} else {
					// Waiting: clock hands.
					p.drawLine(c, QPointF(c.x(), c.y() - side * 0.26));
					p.drawLine(c, QPointF(c.x() + side * 0.2, c.y()));
				}
			}
			p.setFont(font);
			p.setPen(ink);
			p.drawText(x + StubGlyphSkip(), y + (st::msgServiceFont->height - font->height) / 2 + font->ascent, item.label);
		} else {
			p.drawText(x, y + st::msgServiceFont->ascent, item.label);
		}
		y += st::msgServiceFont->height;
	}
	if (item.visual) {
		auto clip = QPainterPath();
		if (item.bleed) {
			// The bubble's own corners where the media meets its edge.
			clip = BubblePath(
				QRectF(item.mediaRect.translated(rect.topLeft())),
				item.mediaAtTop ? tl : 0.,
				item.mediaAtTop ? tr : 0.,
				item.mediaAtBottom ? br : 0.,
				item.mediaAtBottom ? bl : 0.);
		}
		if (hideMedia) placeholder(mediaBounds);
		else paintMedia(p, item, rect, clip);
		if (!hideMedia && item.sticker && item.message.sound && _stickerSounds) {
			const auto badge = soundBadgeRect(item).translated(rect.topLeft());
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 140));
			p.drawEllipse(badge);
			// White on the dark circle in every theme.
			const auto &icon = (_soundPlaying == item.message.id) ? st::msgStickerSoundOn : st::msgStickerSoundOff;
			icon.paint(
				p,
				badge.x() + (badge.width() - icon.width()) / 2,
				badge.y() + (badge.height() - icon.height()) / 2,
				width(),
				QColor(255, 255, 255));
		}
		y = item.bleed
			? (top + item.mediaRect.y() + item.mediaRect.height() + (item.mediaAtBottom ? 0 : padding.top()))
			: (y + item.mediaRect.height() + (item.text.isEmpty() ? 0 : st::msgMediaSkip));
	} else if (item.file) {
		if (hideMedia) placeholder(mediaBounds);
		else paintFile(p, item, rect);
		y += item.mediaRect.height();
	} else if (item.card) {
		if (hideMedia) placeholder(mediaBounds);
		else paintCard(p, item, rect);
		y += item.mediaRect.height();
	} else if (item.call) {
		if (hideMessage) placeholder(mediaBounds);
		else paintCall(p, item, rect);
		y += item.mediaRect.height();
	}
	if (item.poll) {
		if (hideMessage) placeholder(mediaBounds);
		else paintPoll(p, item, rect);
	}
	if (!item.text.isEmpty() && hideMessage) {
		const auto height = std::max(8, st::msgDateFont->height - 2);
		const auto count = std::clamp(item.textHeight / (height + 4), 1, 8);
		for (auto line = 0; line != count; ++line) {
			placeholder(QRectF(x, y + line * (height + 4), item.contentWidth * ((line + 1 == count) ? .58 : .92), height));
		}
	} else if (!item.bigEmoji.empty()) {
		item.textPosition = QPoint(x, y) - rect.topLeft();
		const auto size = item.bigEmojiSize;
		auto left = x;
		for (const auto emoji : item.bigEmoji) {
			Ui::Whatagram::DrawEmoji(p, emoji, size, left, y + st::msgBigEmojiPadding);
			left += size + st::msgBigEmojiSkip;
		}
	} else if (!item.text.isEmpty()) {
		p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
		item.textPosition = QPoint(x, y) - rect.topLeft();
		const auto bar = (out ? st::msgOutReplyBarColor : st::msgInReplyBarColor)->c;
		const auto tint = [&](Ui::Text::QuotePaintCache &cache, const style::QuoteStyle &style, double alpha) {
			auto bg = bar;
			bg.setAlphaF(alpha);
			cache.outlines = { bar, QColor(0, 0, 0, 0), QColor(0, 0, 0, 0) };
			cache.bg = bg;
			cache.header = bar;
			cache.icon = bar;
			Ui::Text::ValidateQuotePaintCache(cache, style);
		};
		auto &quote = out ? _quoteOut : _quoteIn;
		auto &pre = out ? _preOut : _preIn;
		tint(quote, st::msgQuoteStyle, 0.12);
		tint(pre, st::msgPreStyle, 0.08);
		item.text.draw(p, {
			.position = { x, y },
			.outerWidth = width(),
			.availableWidth = item.contentWidth,
			.palette = &Ui::Whatagram::WithTextSelection(
				out ? st::msgOutTextPalette : st::msgInTextPalette),
			.pre = &pre,
			.blockquote = &quote,
			.selection = (item.message.id == _textItem) ? _textSelection : TextSelection(),
		});
	}
	if (!item.webPageRect.isEmpty()) {
		if (hideMedia || hideMessage) placeholder(item.webPageRect.translated(rect.topLeft()));
		else paintWebPage(p, item, rect);
	}
	if (!item.pills.empty()) {
		paintReactions(p, item, rect);
	}
	if (item.buttonsHeight > 0) {
		if (hideMessage) placeholder(QRect(rect.x(), rect.bottom() - item.buttonsHeight, rect.width(), item.buttonsHeight));
		else paintButtons(p, item, rect);
	}

	if (item.visual && item.text.isEmpty() && item.pills.empty()) {
		paintInfoOver(p, item, item.mediaRect.translated(rect.topLeft()));
		return;
	} else if (item.infoInCall) {
		return; // on the call card's second line
	}

	// Time and delivery ticks, bottom right.
	// tdesktop's Message::drawInfo: the info sits past the padding by
	// msgDateDelta, in the bubble's bottom right corner.
	const auto right = rect.right() + 1 - padding.right() + st::msgDateDelta.x();
	const auto infoBaseline = rect.bottom() + 1 - item.buttonsHeight - padding.bottom() + st::msgDateDelta.y()
		- st::msgDateFont->height + st::msgDateFont->ascent
		// On the reactions' row: level with the pills' middle.
		- ((!item.pills.empty() && !item.infoOwnLine) ? st::msgReactionTimeShift : 0);
	auto timeRight = right;
	const auto itemFailed = item.albumFailed || (item.message.status == Bridge::Status::Failed);
	const auto itemStatus = (item.album.size() > 1) ? item.albumStatus : item.message.status;
	const auto itemDeleted = item.albumDeleted || item.message.deleted;
	if (out && itemFailed) {
		const auto size = st::msgDateFont->height;
		const auto iconLeft = right - size;
		Ui::Whatagram::PaintSendFailed(p, iconLeft, infoBaseline - st::msgDateFont->ascent, size);
		timeRight = iconLeft - st::msgDateDelta.x();
	} else if (out && !item.call) {
		// A call has no delivery to show.
		const style::icon &icon = (itemStatus <= Bridge::Status::Pending)
			? st::historySendingIcon
			: (itemStatus == Bridge::Status::Sent)
			? st::historySentIcon
			: (itemStatus == Bridge::Status::Read)
			? st::historyReadIcon
			: st::historyReceivedIcon;
		const auto iconLeft = right - st::historyReceivedIcon.width();
		icon.paint(p, iconLeft, infoBaseline - st::msgDateFont->ascent, width());
		timeRight = iconLeft - st::msgDateDelta.x();
	}
	p.setFont(st::msgDateFont);
	p.setPen(itemDeleted
		? st::attentionButtonFg
		: out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(timeRight - st::msgDateFont->width(item.time), infoBaseline, item.time);

}

void Inner::requestDownload(const Item &item) const {
	const auto &id = item.message.id;
	if (item.message.media && item.message.media->unavailable) {
		return; // the phone no longer has it; a click asks again
	}
	if (!_failedMedia.contains(id) && _priorityRequested.insert(id).second) {
		_requested.insert(id);
		// Not from inside paint: the request may update the list.
		QTimer::singleShot(0, this, [=] { _downloadRequests.fire_copy(id); });
	}
}

void Inner::paintMedia(QPainter &p, const Item &item, QRect bubble, const QPainterPath &clip) {
	if (item.album.size() > 1) {
		// The grid, clipped to one outline; square cells inside.
		const auto outer = item.mediaRect.translated(bubble.topLeft());
		auto path = clip;
		if (path.isEmpty()) {
			path.addRoundedRect(outer, st::msgMediaRadius, st::msgMediaRadius);
		}
		auto square = QPainterPath();
		p.save();
		p.setClipPath(path);
		const auto viewport = QRect(0, -y(), width(), parentWidget()->height());
		for (auto k = 0; k != int(item.albumRects.size()); ++k) {
			const auto cell = item.albumRects[k].translated(bubble.topLeft());
			if (!cell.intersects(viewport)) {
				continue;
			}
			square = QPainterPath();
			square.addRect(cell);
			paintVisual(p, _items[item.album[k]], cell, &square);
			if (!_selected.empty() && _selected.contains(_items[item.album[k]].message.id)) {
				auto hq = PainterHighQualityEnabler(p);
				auto scrim = st::msgSelectOverlay->c;
				p.fillRect(cell, scrim);
				const auto badge = QRect(cell.right() - 24, cell.top() + 6, 18, 18);
				p.setPen(QPen(Qt::white, 1.5));
				p.setBrush(st::historyComposeButtonBg->c);
				p.drawEllipse(badge);
				p.setPen(QPen(Qt::white, 2., Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
				const auto c = QPointF(badge.center()) + QPointF(0.5, 0.5);
				p.drawLine(c + QPointF(-3.5, 0.2), c + QPointF(-1., 2.8));
				p.drawLine(c + QPointF(-1., 2.8), c + QPointF(3.8, -2.5));
			}
		}
		p.restore();
		return;
	}
	if (compactMissing(item)) {
		paintMissingLine(p, item, item.mediaRect.translated(bubble.topLeft()));
		return;
	}
	paintVisual(
		p,
		item,
		item.mediaRect.translated(bubble.topLeft()),
		clip.isEmpty() ? nullptr : &clip);
}

bool Inner::compactMissing(const Item &item) const {
	if (!_compactMissing
		|| !item.visual
		|| item.sticker
		|| item.album.size() > 1
		|| !item.message.media
		|| item.message.media->cached) {
		return false;
	}
	const auto failed = _failedMedia.find(item.message.id);
	return item.message.media->unavailable
		|| (failed != _failedMedia.end() && failed->second);
}

void Inner::paintMissingLine(QPainter &p, const Item &item, QRect rect) const {
	const auto &media = *item.message.media;
	auto fg = (item.message.fromMe ? st::msgOutDateFg : st::msgInDateFg)->c;
	{
		auto hq = PainterHighQualityEnabler(p);
		auto bg = fg;
		bg.setAlpha(24);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(rect, st::msgMediaRadius, st::msgMediaRadius);
	}
	const auto icon = QRect(rect.x(), rect.y(), rect.height(), rect.height());
	Ui::Whatagram::PaintMediaUnavailable(p, icon, QImage(), fg);
	const auto video = (media.kind == Bridge::Kind::Video);
	const auto text = _progress.contains(item.message.id)
		? u"Asking your phone\u2026"_q
		: video
		? u"Video no longer on your phone"_q
		: u"Photo no longer on your phone"_q;
	p.setFont(st::msgFileInfoFont);
	p.setPen(fg);
	const auto left = icon.right() + 1;
	p.drawText(
		QRect(left, rect.y(), std::max(rect.right() - left - 8, 0), rect.height()),
		Qt::AlignVCenter | Qt::AlignLeft,
		st::msgFileInfoFont->elided(text, std::max(rect.right() - left - 8, 0)));
}

bool Inner::paintStickerFrame(QPainter &p, const Item &item, QRect rect) const {
	const auto &id = item.message.id;
	if (!item.sticker || !item.message.media || !item.message.media->cached || !_mediaLoader) {
		return false;
	} else if (_staticStickers.contains(id)) {
		return false;
	}
	auto i = _stickerPlayers.find(id);
	if (i != _stickerPlayers.end() && i->second.rect.size() != rect.size()) {
		_stickerPlayers.erase(i); // resized: render again at the new size
		i = _stickerPlayers.end();
	}
	if (i == _stickerPlayers.end()) {
		requestStickerPlayer(id, rect);
		return false;
	}
	const auto ratio = devicePixelRatioF();
	auto &slot = i->second;
	slot.painted = crl::now();
	slot.rect = rect;
	const auto &frame = slot.player->frame();
	if (frame.isNull()) {
		return false;
	}
	const auto shown = QSizeF(frame.size()) / ratio;
	p.drawImage(
		QRectF(
			rect.x() + (rect.width() - shown.width()) / 2.,
			rect.y() + (rect.height() - shown.height()) / 2.,
			shown.width(),
			shown.height()),
		frame);
	if ((slot.player->animated() || slot.player->lottie()) && !_stickerTimer.isActive()) {
		const_cast<QTimer&>(_stickerTimer).start();
	}
	return true;
}

void Inner::requestStickerPlayer(const QString &id, QRect rect) const {
	if (!_mediaLoader || _stickerPending.contains(id) || _staticStickers.contains(id)) {
		return;
	}
	_stickerPending.insert(id);
	const auto ratio = devicePixelRatioF();
	const auto size = QSize(int(rect.width() * ratio), int(rect.height() * ratio));
	const auto loader = _mediaLoader;
	const auto guard = QPointer<Inner>(const_cast<Inner*>(this));
	QThreadPool::globalInstance()->start([=] {
		auto player = std::make_shared<Ui::Whatagram::StickerPlayer>(loader(id), size);
		// QPointer is not thread-safe: the worker posts to qApp (which outlives
		// the pool) and the guard is tested on the main thread only.
		QMetaObject::invokeMethod(qApp, [guard, id, rect, player = std::move(player)]() mutable {
			if (!guard) {
				return;
			}
			guard->_stickerPending.erase(id);
			if (!player->animated() && !player->lottie()) {
				guard->_staticStickers.insert(id);
				return;
			}
			guard->_stickerPlayers.insert_or_assign(id, StickerSlot{ std::move(player), crl::now(), rect });
			if (!guard->_stickerTimer.isActive()) {
				guard->_stickerTimer.start();
			}
			guard->update(rect);
		}, Qt::QueuedConnection);
	});
}

const Inner::AnimationSwitches &Inner::animationSwitches() const {
	const auto now = crl::now();
	if (!_switches.read || now - _switches.read > 2000) {
		const auto all = Window::EffectiveAnimationsEnabled();
		_switches = {
			.stickers = all && Window::StickerAnimationsEnabled(),
			.gifs = all && Window::GifAnimationsEnabled(),
			.read = now,
		};
	}
	return _switches;
}

bool Inner::rowVisible(const QString &id, int height) const {
	const auto top = bubbleTop(id);
	return top
		&& isVisible()
		&& !window()->isMinimized()
		&& (*top < _visibleBottom)
		&& (*top + height > _visibleTop);
}

bool Inner::paintGifFrame(QPainter &p, const Item &item, QRect rect) {
	// Each GIF decodes on threads of its own: a few at a time.
	constexpr auto kMaxPlaying = 4;
	const auto &id = item.message.id;
	const auto &media = *item.message.media;
	if (!media.gif || !media.cached || !_photoStreamLoader || _brokenGifs.contains(id)) {
		return false;
	}
	auto i = _gifs.find(id);
	if (i == _gifs.end()) {
		if (!animationSwitches().gifs || int(_gifs.size()) >= kMaxPlaying || !rowVisible(id, item.bubbleHeight)) {
			return false;
		}
		auto stream = _photoStreamLoader(id);
		if (!stream) {
			return false;
		}
		i = _gifs.emplace(id, GifSlot()).first;
		i->second.player = std::make_unique<Media::GifPlayer>(std::move(stream), media.mime, [=] {
			if (const auto j = _gifs.find(id); j != _gifs.end()) {
				update(j->second.rect);
			}
		});
		_gifTimer.start();
	}
	i->second.rect = rect;
	const auto &frame = i->second.player->frame(rect.size() * devicePixelRatioF());
	if (frame.isNull()) {
		return false;
	}
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(rect, frame, Ui::Whatagram::CoverSourceRect(frame.size(), rect.size()));
	return true;
}

void Inner::gifTick() {
	const auto allowed = animationSwitches().gifs;
	for (auto i = _gifs.begin(); i != _gifs.end();) {
		auto &[id, slot] = *i;
		if (slot.player->failed()) {
			_brokenGifs.insert(id);
		}
		if (!allowed || _brokenGifs.contains(id) || !rowVisible(id, slot.rect.height())) {
			update(slot.rect);
			i = _gifs.erase(i); // its still picture again
		} else {
			++i;
		}
	}
	if (_gifs.empty()) {
		_gifTimer.stop();
	}
}

void Inner::stickerTick() {
	const auto now = crl::now();
	for (auto i = _stickerPlayers.begin(); i != _stickerPlayers.end();) {
		auto &slot = i->second;
		if (now - slot.painted > 3000) {
			i = _stickerPlayers.erase(i); // long off screen
			continue;
		}
		// Only what was painted lately plays (tdesktop pauses the rest).
		if (now - slot.painted < 250
			&& animationSwitches().stickers
			&& slot.player->advance(now)) {
			update(slot.rect);
		}
		++i;
	}
	if (_stickerPlayers.empty()) {
		_stickerTimer.stop();
	}
}

void Inner::requestAudioMetadata(const QString &id, const QString &mime) const {
	if (!_photoStreamLoader || _audioMetaChecked.contains(id)) {
		return;
	}
	_audioMetaChecked.insert(id);
	const auto loader = _photoStreamLoader;
	const auto guard = QPointer<Inner>(const_cast<Inner*>(this));
	QThreadPool::globalInstance()->start([=] {
		auto parsed = Ui::Whatagram::AudioMetadata();
		if (const auto stream = loader(id)) {
			parsed = Ui::Whatagram::ReadAudioMetadata(*stream, mime);
		}
		if (parsed.empty()) {
			return;
		}
		// QPointer is not thread-safe: the worker posts to qApp (which outlives
		// the pool) and the guard is tested on the main thread only.
		QMetaObject::invokeMethod(qApp, [guard, id, parsed = std::move(parsed)]() mutable {
			if (!guard) {
				return;
			}
			guard->_audioMeta.insert_or_assign(id, std::move(parsed));
			guard->update();
		}, Qt::QueuedConnection);
	});
}

void Inner::requestPhotoPreview(const Item &item, QSize target, qreal dpr) {
	constexpr auto kMaxConcurrentDecodes = 4;
	const auto id = item.message.id;
	if (!_photoStreamLoader
		|| target.isEmpty()
		|| !item.message.media
		|| _decodingPreviews.contains(id)
		|| _decodingPreviews.size() >= kMaxConcurrentDecodes
		|| (item.previewSize == target && item.previewDpr == dpr)) {
		return;
	}
	// A decode that came back empty is tried once more, then left alone
	// (the thumbnail stays) until the size changes or we reconnect.
	constexpr auto kMaxDecodeFailures = 2;
	if (item.requestedSize == target && item.requestedDpr == dpr
		&& item.decodeFailures >= kMaxDecodeFailures) {
		return;
	} else if (item.requestedSize != target || item.requestedDpr != dpr) {
		item.decodeFailures = 0;
	}
	item.requestedSize = target;
	item.requestedDpr = dpr;
	_decodingPreviews.insert(id);
	const auto sticker = item.sticker;
	const auto isVideo = (item.message.media->kind == Bridge::Kind::Video);
	const auto mime = item.message.media->mime;
	QTimer::singleShot(0, this, [=] {
		auto finish = [=](QImage decoded) {
			_decodingPreviews.erase(id);
			const auto i = ranges::find(_items, id, [](const Item &item) { return item.message.id; });
			if (i != end(_items) && i->requestedSize == target && i->requestedDpr == dpr) {
				if (decoded.isNull()) {
					qWarning() << "photo decode failed: target" << target;
					++i->decodeFailures;
				} else {
					const auto cost = decoded.sizeInBytes();
					i->full = QPixmap::fromImage(decoded);
					i->full.setDevicePixelRatio(dpr);
					i->previewSize = target;
					i->previewDpr = dpr;
					i->decodeFailures = 0;
					for (const auto &evicted : _previewLru.insert(id, 0, cost)) {
						const auto j = ranges::find(_items, evicted, [](const Item &item) { return item.message.id; });
						if (j != end(_items)) {
							// Decoded again if it comes back into view.
							j->full = QPixmap();
							j->previewSize = QSize();
							j->previewDpr = 0.;
						}
					}
				}
			}
			update();
		};
		if (isVideo) {
			Ui::Whatagram::ReadVideoPreview(this, _photoStreamLoader(id), mime, target, std::move(finish));
		} else {
			Ui::Whatagram::ReadMediaPreview(this, _photoStreamLoader(id), target, sticker, std::move(finish));
		}
	});
}

void Inner::paintVisual(QPainter &p, const Item &item, QRect rect, const QPainterPath *clip) {
	if (rect.isEmpty()) {
		return;
	}
	const auto &media = *item.message.media;
	if (item.sticker && paintStickerFrame(p, item, rect)) {
		return;
	}
	if (media.cached && (media.kind == Bridge::Kind::Image || media.kind == Bridge::Kind::Video || item.sticker)) {
		const auto dpr = devicePixelRatioF();
		requestPhotoPreview(item, rect.size() * dpr, dpr);
	} else if (!media.cached
			&& !_failedMedia.contains(item.message.id)
			&& Window::AutoDownload::Allowed(media.kind, media.size, _group)) {
		requestDownload(item);
	}
	if (!media.cached && media.thumbWanted && _thumbRequested.insert(item.message.id).second) {
		// Until the file is here (videos and blocked kinds may never be),
		// WhatsApp's sharper thumbnail replaces the tiny embedded one.
		const auto id = item.message.id;
		QTimer::singleShot(0, this, [=] { _thumbRequests.fire_copy(id); });
	}

	auto hq = PainterHighQualityEnabler(p);
	auto path = QPainterPath();
	if (clip) {
		path = *clip;
	} else {
		path.addRoundedRect(rect, st::msgMediaRadius, st::msgMediaRadius);
	}
	if (!item.sticker) {
		p.save();
		p.setClipPath(path, Qt::IntersectClip);
	}
	const auto failed = _failedMedia.find(item.message.id);
	auto playing = false;
	const auto gone = !media.cached
		&& !item.sticker
		&& !_progress.contains(item.message.id)
		&& (media.unavailable || (failed != _failedMedia.end() && failed->second));
	if (gone) {
		// The phone no longer has it: say so instead of a blank or a
		// blurry box that looks like it is still coming.
		Ui::Whatagram::PaintMediaUnavailable(p, rect, item.thumbnail, st::msgInDateFg->c);
	} else if (const auto gif = (media.gif && paintGifFrame(p, item, rect))) {
		playing = gif;
	} else if (!item.full.isNull()) {
		(void)_previewLru.find(item.message.id); // drawn: most recent
		if (item.sticker) {
			const auto size = item.full.deviceIndependentSize().toSize().scaled(rect.size(), Qt::KeepAspectRatio);
			p.drawPixmap(QRect(rect.topLeft() + QPoint((rect.width() - size.width()) / 2,
				(rect.height() - size.height()) / 2), size), item.full, item.full.rect());
		} else {
			p.drawPixmap(rect, item.full, item.full.rect());
		}
	} else if (!item.thumbnail.isNull()) {
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(rect, item.thumbnail, Ui::Whatagram::CoverSourceRect(item.thumbnail.size(), rect.size()));
	} else if (!item.sticker) {
		// No preview came with it (most photos on linked devices): a soft
		// blurred wash instead of a flat box.
		const auto base = (item.message.fromMe ? st::msgOutBgSelected : st::msgInBgSelected)->c;
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(rect, Ui::Whatagram::PlaceholderBlur(item.message.id, base));
	}
	if (!item.sticker) {
		p.restore();
	}
	if ((!media.cached || _progress.contains(item.message.id)) && !item.sticker && !gone) {
		const auto size = st::msgPlaySize;
		const auto circle = QRect(
			rect.x() + (rect.width() - size) / 2,
			rect.y() + (rect.height() - size) / 2,
			size,
			size);
		paintDownloadControl(p, circle, item.message.id, true);
	}
	if (media.kind == Bridge::Kind::Video && media.cached && !playing && !_progress.contains(item.message.id)) {
		// Play button, and the duration in the corner.
		const auto size = st::msgPlaySize;
		const auto circle = QRect(
			rect.x() + (rect.width() - size) / 2,
			rect.y() + (rect.height() - size) / 2,
			size,
			size);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 110));
		p.drawEllipse(circle);
		p.setBrush(Qt::white);
		const auto c = QPointF(circle.center()) + QPointF(2, 0);
		const auto r = size / 5.;
		p.drawPolygon(QPolygonF({
			c + QPointF(-r * 0.7, -r),
			c + QPointF(-r * 0.7, r),
			c + QPointF(r, 0),
		}));
	}
	if (media.kind == Bridge::Kind::Video) {
		if (media.duration > 0 || media.gif || !media.cached) {
			// Duration, or the size while it is not downloaded.
			const auto size = (!media.cached && media.size > 0) ? FormatSize(media.size) : QString();
			const auto length = media.gif
				? u"GIF"_q
				: (media.duration > 0)
				? FormatDuration(media.duration)
				: QString();
			const auto text = (size.isEmpty() || length.isEmpty()) ? (size + length) : (size + u" \u00B7 "_q + length);
			const auto &pad = st::msgDateOverPadding;
			const auto w = st::msgDateFont->width(text) + pad.left() + pad.right();
			const auto h = st::msgDateFont->height + pad.top() + pad.bottom();
			const auto pill = QRect(rect.x() + 6, rect.y() + 6, w, h);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 110));
			p.drawRoundedRect(pill, h / 2., h / 2.);
			p.setFont(st::msgDateFont);
			p.setPen(Qt::white);
			p.drawText(pill, Qt::AlignCenter, text);
		}
	}
}

void Inner::paintFile(QPainter &p, const Item &item, QRect bubble) const {
	const auto rect = item.mediaRect.translated(bubble.topLeft());
	const auto &media = *item.message.media;
	const auto out = item.message.fromMe;
	const auto size = st::msgFileIconSize;
	const auto icon = QRect(rect.x(), rect.y() + (rect.height() - size) / 2, size, size);
	const auto accent = out ? st::msgOutReplyBarColor->c : st::msgInReplyBarColor->c;
	const auto audio = Ui::Whatagram::IsAudioMedia(media);
	const auto music = (media.kind != Bridge::Kind::Voice) && audio;
	auto meta = Ui::Whatagram::AudioMetadata();
	if (music) {
		if (media.cached && !_audioMetaChecked.contains(item.message.id) && _photoStreamLoader) {
			requestAudioMetadata(item.message.id, media.mime);
		}
		if (const auto it = _audioMeta.find(item.message.id); it != _audioMeta.end()) {
			meta = it->second;
		}
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(accent);
		p.drawEllipse(icon);
		if (music && !meta.cover.isNull()) {
			auto path = QPainterPath();
			path.addEllipse(icon);
			p.save();
			p.setClipPath(path);
			p.setRenderHint(QPainter::SmoothPixmapTransform);
			p.drawImage(icon, meta.cover, Ui::Whatagram::CoverSourceRect(meta.cover.size(), icon.size()));
			p.fillRect(icon, QColor(0, 0, 0, 90));
			p.restore();
		}
		const auto playing = audio && _playing && (item.message.id == _playingId);
		if (!media.cached || _progress.contains(item.message.id)) {
			if (!media.cached
				&& !_failedMedia.contains(item.message.id)
				&& Window::AutoDownload::Allowed(media.kind, media.size, _group)) {
				requestDownload(item);
			}
			paintDownloadControl(p, icon, item.message.id, false);
		} else if (playing) {
			// Pause bars.
			p.setBrush(Qt::white);
			const auto c = icon.center();
			const auto h = size / 3;
			const auto w = size / 10;
			p.drawRect(QRect(c.x() - w - w / 2, c.y() - h / 2, w, h));
			p.drawRect(QRect(c.x() + w / 2, c.y() - h / 2, w, h));
		} else if (audio) {
			p.setBrush(Qt::white);
			const auto c = QPointF(icon.center()) + QPointF(2, 0);
			const auto r = size / 5.;
			p.drawPolygon(QPolygonF({
				c + QPointF(-r * 0.7, -r),
				c + QPointF(-r * 0.7, r),
				c + QPointF(r, 0),
			}));
		} else if (!item.thumbnail.isNull()) {
			auto path = QPainterPath();
			path.addRoundedRect(icon, 8, 8);
			p.save();
			p.setClipPath(path);
			p.setRenderHint(QPainter::SmoothPixmapTransform);
			p.drawImage(icon, item.thumbnail, Ui::Whatagram::CoverSourceRect(item.thumbnail.size(), icon.size()));
			p.restore();
		} else {
			auto ext = QFileInfo(media.fileName).suffix().toUpper().left(4);
			if (ext.isEmpty()) {
				ext = u"FILE"_q;
			}
			p.setFont(st::msgFileIconFont);
			p.setPen(Qt::white);
			p.drawText(icon, Qt::AlignCenter, ext);
		}
	}
	const auto left = icon.right() + 1 + 10;
	const auto available = rect.right() + 1 - left;
	// The second line stops short of the time when they share the row.
	const auto infoAvailable = std::max(available - (item.infoInFile ? (infoWidth(item) + 8) : 0), 0);
	const auto current = (item.message.id == _playingId);
	const auto totalSecs = (media.duration > 0) ? media.duration : (current ? _playDuration : 0);
	if (media.kind == Bridge::Kind::Voice) {
		const auto wave = waveformRect(item).translated(bubble.topLeft());
		paintWaveform(p, item, wave);
		if (const auto speed = speedRect(item).translated(bubble.topLeft()); current) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(out ? st::msgOutBgSelected : st::msgInBgSelected);
			p.drawRoundedRect(speed, speed.height() / 2., speed.height() / 2.);
			p.setFont(st::msgFileInfoFont);
			p.setPen(accent);
			p.drawText(speed, Qt::AlignCenter, Media::FormatSpeed(_playSpeed));
		}
		auto info = FormatDuration(current ? int(_playProgress * totalSecs) : totalSecs);
		if (!media.cached) {
			info += u" \u00B7 "_q + FormatSize(media.size);
		}
		p.setFont(st::msgFileInfoFont);
		p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
		const auto infoTop = wave.bottom() + 1 + 4;
		p.drawText(left, infoTop + st::msgFileInfoFont->ascent, st::msgFileInfoFont->elided(info, infoAvailable));
		if (!out && !item.message.played
			&& st::msgFileInfoFont->width(info) + 6 + st::msgUnheardSize <= infoAvailable) {
			// tdesktop: a dot after the duration until the note is heard.
			const auto dotSize = st::msgUnheardSize;
			const auto x = left + st::msgFileInfoFont->width(info) + 6;
			const auto y = infoTop + (st::msgFileInfoFont->height - dotSize) / 2;
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::msgFileInBg);
			p.drawEllipse(x, y, dotSize, dotSize);
		}
		return;
	}
	const auto title = fileTitle(item);
	auto info = QString();
	if (totalSecs > 0) {
		info = FormatDuration(totalSecs);
	}
	if (media.size > 0) {
		info += (info.isEmpty() ? QString() : u", "_q) + FormatSize(media.size);
	}
	if (current && totalSecs > 0) {
		info = FormatDuration(int(_playProgress * totalSecs)) + u" / "_q + FormatDuration(totalSecs);
	} else if (!media.cached) {
		const auto i = _progress.find(item.message.id);
		if (i != _progress.end() && media.size > 0) {
			info = FormatSize(int64_t(i->second * media.size)) + u" / "_q + FormatSize(media.size);
		}
	}
	if (!meta.artist.isEmpty() || !meta.album.isEmpty()) {
		const auto tag = !meta.artist.isEmpty() ? meta.artist : meta.album;
		info = info.isEmpty() ? tag : (tag + u" \u00B7 "_q + info);
	}
	p.setFont(st::msgFileNameFont);
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	const auto nameTop = rect.y() + (rect.height() - st::msgFileNameFont->height - st::msgFileInfoFont->height) / 2;
	p.drawText(left, nameTop + st::msgFileNameFont->ascent, ElideFileName(st::msgFileNameFont, title, available));
	p.setFont(st::msgFileInfoFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(
		left,
		nameTop + st::msgFileNameFont->height + st::msgFileInfoFont->ascent,
		st::msgFileInfoFont->elided(info, infoAvailable));
	if (audio && media.cached && infoAvailable > 0) {
		// Scrubbable playback progress under audio tracks.
		const auto line = QRect(left, rect.bottom() - 3, infoAvailable, 3);
		p.fillRect(line, out ? st::msgOutBgSelected : st::msgInBgSelected);
		if (current) {
			p.fillRect(QRect(line.x(), line.y(), int(line.width() * _playProgress), line.height()), accent);
		}
	}
}

void Inner::paintButtons(QPainter &p, const Item &item, QRect bubble) const {
	// WhatsApp's: each button a row across the bubble under a hairline,
	// its icon and label centered in the accent color.
	const auto out = item.message.fromMe;
	const auto &line = out ? st::msgOutBgSelected : st::msgInBgSelected;
	const auto accent = out ? st::msgOutReplyBarColor : st::msgInReplyBarColor;
	auto top = bubble.y() + item.bubbleHeight - item.buttonsHeight;
	for (auto i = 0; i != int(item.message.buttons.size()); ++i) {
		const auto &button = item.message.buttons[i];
		const auto row = QRect(bubble.x(), top, bubble.width(), st::msgBotButtonHeight);
		const auto key = std::make_pair(item.message.id, i);
		const auto hover = _buttonHover.value(key);
		if (hover > 0.) {
			auto hq = PainterHighQualityEnabler(p);
			auto clip = QPainterPath();
			clip.addRoundedRect(QRectF(bubble), st::msgRadius, st::msgRadius);
			p.save();
			p.setClipPath(clip);
			auto fill = line->c;
			fill.setAlphaF(fill.alphaF() * hover);
			p.fillRect(row, fill);
			p.restore();
		}
		{
			auto clip = QPainterPath();
			clip.addRoundedRect(QRectF(bubble), st::msgRadius, st::msgRadius);
			p.save();
			p.setClipPath(clip);
			_buttonRipple.paint(p, key, row.x(), row.y(), width());
			p.restore();
		}
		p.fillRect(QRect(row.x(), row.y(), row.width(), st::lineWidth), line);
		const auto icon = [&]() -> const style::icon* {
			using Kind = Bridge::BusinessButton::Kind;
			switch (button.kind) {
			case Kind::Url: return out ? &st::msgBotButtonUrlOut : &st::msgBotButtonUrlIn;
			case Kind::Call: return out ? &st::msgBotButtonCallOut : &st::msgBotButtonCallIn;
			case Kind::Copy: return out ? &st::msgBotButtonCopyOut : &st::msgBotButtonCopyIn;
			case Kind::Reply: return out ? &st::msgBotButtonReplyOut : &st::msgBotButtonReplyIn;
			case Kind::List: return out ? &st::msgBotButtonListOut : &st::msgBotButtonListIn;
			case Kind::Join: return out ? &st::msgBotButtonJoinOut : &st::msgBotButtonJoinIn;
			case Kind::Phone:
			case Kind::Rsvp: return nullptr;
			}
			return nullptr;
		}();
		const auto iconWidth = icon ? (icon->width() + st::msgBotButtonIconSkip) : 0;
		const auto available = row.width() - 2 * st::msgBotButtonIconSkip - iconWidth;
		const auto label = st::semiboldFont->elided(button.label, std::max(available, 0));
		const auto labelWidth = st::semiboldFont->width(label);
		const auto left = row.x() + (row.width() - iconWidth - labelWidth) / 2;
		if (icon) {
			icon->paint(p, left, row.y() + (row.height() - icon->height()) / 2, width());
		}
		p.setFont(st::semiboldFont);
		p.setPen(accent);
		p.drawText(
			left + iconWidth,
			row.y() + (row.height() - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			label);
		top += st::msgBotButtonHeight;
	}
}

void Inner::paintPoll(QPainter &p, const Item &item, QRect bubble) const {
	const auto rect = item.mediaRect.translated(bubble.topLeft());
	const auto &poll = *item.message.poll;
	const auto out = item.message.fromMe;
	const auto accent = out ? st::msgOutReplyBarColor : st::msgInReplyBarColor;
	const auto voted = ranges::any_of(poll.mine, [](bool v) { return v; });
	const auto total = std::max<int64_t>(poll.voters, 1);
	auto y = rect.y();
	p.setFont(st::msgFileInfoFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(rect.x(), y + st::msgFileInfoFont->ascent, poll.multiple ? u"Select one or more"_q : u"Select one"_q);
	y += st::msgFileInfoFont->height + 6;
	auto hq = PainterHighQualityEnabler(p);
	for (auto i = 0; i != int(poll.options.size()); ++i) {
		const auto row = QRect(rect.x(), y, rect.width(), st::msgPollOptionHeight);
		const auto count = (i < int(poll.counts.size())) ? poll.counts[i] : 0;
		const auto mine = (i < int(poll.mine.size())) && poll.mine[i];
		// Check (round for one, square for several), filled when ours.
		const auto size = st::msgPollCheck;
		const auto check = QRect(row.x(), row.y() + 4, size, size);
		p.setPen(QPen(mine ? accent->c : (out ? st::msgOutDateFg->c : st::msgInDateFg->c), 1.5));
		p.setBrush(mine ? accent->c : QColor(Qt::transparent));
		if (poll.multiple) {
			p.drawRoundedRect(check, 4, 4);
		} else {
			p.drawEllipse(check);
		}
		if (mine) {
			p.setPen(QPen(Qt::white, 2.));
			const auto c = QPointF(check.center()) + QPointF(0.5, 0.5);
			p.drawLine(c + QPointF(-4, 0), c + QPointF(-1, 3));
			p.drawLine(c + QPointF(-1, 3), c + QPointF(4, -3));
		}
		const auto left = check.right() + 10;
		const auto percent = voted || out ? int(std::lround(100. * count / total)) : -1;
		const auto percentText = (percent >= 0) ? u"%1%"_q.arg(percent) : QString();
		p.setFont(st::semiboldFont);
		p.setPen(accent);
		const auto percentWidth = st::semiboldFont->width(u"100%"_q);
		if (!percentText.isEmpty()) {
			p.drawText(QRect(rect.right() + 1 - percentWidth, check.y(), percentWidth, size), Qt::AlignRight | Qt::AlignVCenter, percentText);
		}
		p.setFont(st::normalFont);
		p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
		p.drawText(
			left,
			check.y() + (size - st::normalFont->height) / 2 + st::normalFont->ascent,
			st::normalFont->elided(poll.options[i], rect.right() + 1 - percentWidth - 8 - left));
		// The bar under the option.
		const auto bar = QRect(left, check.bottom() + 7, rect.right() + 1 - left, 4);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutBgSelected : st::msgInBgSelected);
		p.drawRoundedRect(bar, 2, 2);
		if (count > 0 && percent >= 0) {
			p.setBrush(accent);
			p.drawRoundedRect(QRect(bar.x(), bar.y(), std::max(bar.width() * percent / 100, 4), bar.height()), 2, 2);
		}
		y += st::msgPollOptionHeight;
	}
	p.setFont(st::msgFileInfoFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	const auto votes = (poll.voters == 1) ? u"1 vote"_q : (poll.voters == 0) ? u"No votes yet"_q : u"%1 votes"_q.arg(poll.voters);
	p.drawText(rect.x(), y + st::msgFileInfoFont->ascent, votes);
}

void Inner::paintCall(QPainter &p, const Item &item, QRect bubble) const {
	const auto rect = item.mediaRect.translated(bubble.topLeft());
	const auto out = item.message.fromMe;
	const auto entry = Bridge::ParseCallEntry(item.message.text);
	// The call-back button on the right.
	const auto &phone = entry.video
		? (out ? st::msgCallVideoOut : st::msgCallVideoIn)
		: (out ? st::msgCallPhoneOut : st::msgCallPhoneIn);
	const auto side = CallButtonSize();
	const auto button = QRect(rect.right() + 1 - side, rect.y() + (rect.height() - side) / 2, side, side);
	{
		// A soft disc says the icon can be pressed.
		auto hq = PainterHighQualityEnabler(p);
		auto bg = (out ? st::msgOutReplyBarColor : st::msgInReplyBarColor)->c;
		bg.setAlphaF(0.14);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawEllipse(button);
	}
	phone.paint(p, button.x() + (side - phone.width()) / 2, button.y() + (side - phone.height()) / 2, width());
	const auto available = rect.width() - side - 12;
	p.setFont(st::msgFileNameFont);
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	const auto top = rect.y() + (rect.height() - st::msgFileNameFont->height - st::msgFileInfoFont->height) / 2;
	p.drawText(rect.x(), top + st::msgFileNameFont->ascent, st::msgFileNameFont->elided(entry.title, available));
	// An arrow for the direction (red when missed), then the time.
	const auto &arrow = out
		? st::msgCallArrowOut
		: entry.missed
		? st::msgCallArrowMissed
		: st::msgCallArrowIn;
	const auto infoTop = top + st::msgFileNameFont->height;
	arrow.paint(p, rect.x(), infoTop + (st::msgFileInfoFont->height - arrow.height()) / 2, width());
	const auto info = CallInfoText(entry, out, item.infoInCall ? item.time : QString());
	p.setFont(st::msgFileInfoFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(
		rect.x() + arrow.width() + 4,
		infoTop + st::msgFileInfoFont->ascent,
		st::msgFileInfoFont->elided(info, available - arrow.width() - 4));
}

void Inner::paintCard(QPainter &p, const Item &item, QRect bubble) const {
	const auto rect = item.mediaRect.translated(bubble.topLeft());
	const auto &card = *item.message.card;
	const auto out = item.message.fromMe;
	const auto location = (item.message.kind == Bridge::Kind::Location);
	auto y = rect.y();
	auto hq = PainterHighQualityEnabler(p);
	if (location && !item.thumbnail.isNull()) {
		const auto map = QRect(rect.x(), y, rect.width(), st::msgCardMapHeight);
		auto path = QPainterPath();
		path.addRoundedRect(map, st::msgMediaRadius, st::msgMediaRadius);
		p.save();
		p.setClipPath(path);
		p.drawImage(map, item.thumbnail.scaled(map.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
		p.restore();
		// A pin in the middle.
		p.setPen(Qt::NoPen);
		p.setBrush(st::attentionButtonFg);
		const auto c = map.center();
		p.drawEllipse(QPoint(c.x(), c.y() - 6), 7, 7);
		p.drawPolygon(QPolygon({ QPoint(c.x() - 5, c.y() - 3), QPoint(c.x() + 5, c.y() - 3), QPoint(c.x(), c.y() + 8) }));
		p.setBrush(Qt::white);
		p.drawEllipse(QPoint(c.x(), c.y() - 6), 3, 3);
		y += st::msgCardMapHeight;
	}
	const auto row = QRect(rect.x(), y, rect.width(), st::msgCardRowHeight);
	auto textLeft = row.x();
	if (!location) {
		const auto size = st::msgCardPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(
			p,
			row.x(),
			row.y() + (row.height() - size) / 2,
			size,
			card.phone.isEmpty() ? card.title : (card.phone + u"@s.whatsapp.net"_q),
			card.title);
		textLeft += size + 10;
	}
	const auto available = row.right() + 1 - textLeft;
	const auto nameTop = row.y() + (row.height() - st::msgFileNameFont->height - st::msgFileInfoFont->height) / 2;
	p.setFont(st::msgFileNameFont);
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	p.drawText(textLeft, nameTop + st::msgFileNameFont->ascent, st::msgFileNameFont->elided(card.title, available));
	auto subtitle = card.subtitle;
	if (location && subtitle.isEmpty()) {
		subtitle = u"%1, %2"_q.arg(card.latitude, 0, 'f', 5).arg(card.longitude, 0, 'f', 5);
	} else if (!location) {
		subtitle = Ui::Whatagram::FormatPhoneNumber(subtitle);
	}
	p.setFont(st::msgFileInfoFont);
	p.setPen(out ? st::msgOutDateFg : st::msgInDateFg);
	p.drawText(
		textLeft,
		nameTop + st::msgFileNameFont->height + st::msgFileInfoFont->ascent,
		st::msgFileInfoFont->elided(subtitle, available));
	if (!location && !card.phone.isEmpty()) {
		// tdesktop's contact card button.
		const auto button = QRect(rect.x(), row.bottom() + 1, rect.width(), st::msgCardButtonHeight);
		p.fillRect(QRect(button.x(), button.y(), button.width(), st::lineWidth), out ? st::msgOutBgSelected : st::msgInBgSelected);
		p.setFont(st::semiboldFont);
		p.setPen(out ? st::msgOutReplyBarColor : st::msgInReplyBarColor);
		p.drawText(button, Qt::AlignCenter, u"Message"_q);
	}
}

int Inner::webPageHeight(const Item &item, int width) const {
	const auto &page = *item.message.preview;
	const auto thumbSpace = item.webPageThumb.isNull() ? 0 : (st::msgWebPageThumb + 10);
	const auto textWidth = std::max(width - st::msgWebPageLeft - 6 - thumbSpace, 40);
	const auto url = page.url.isEmpty() ? item.autoPreviewUrl : page.url;
	const auto host = QUrl::fromUserInput(url).host();
	const auto hasSite = !host.isEmpty();
	auto h = 8; // top + bottom inner card padding
	if (hasSite) {
		h += st::semiboldFont->height;
	}
	if (!page.title.isEmpty()) {
		h += st::semiboldFont->height;
	}
	if (!page.description.isEmpty()) {
		auto layout = QTextLayout(page.description, st::normalFont->f);
		layout.setTextOption(QTextOption(Qt::AlignLeft));
		{
			// A word longer than the card breaks instead of running out of it.
			auto option = layout.textOption();
			option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
			layout.setTextOption(option);
		}
		layout.beginLayout();
		auto lines = 0;
		while (lines < 3) {
			auto line = layout.createLine();
			if (!line.isValid()) {
				break;
			}
			line.setLineWidth(textWidth);
			++lines;
		}
		layout.endLayout();
		h += std::max(lines, 1) * st::normalFont->height;
	}
	return std::max(h, item.webPageThumb.isNull() ? 0 : (st::msgWebPageThumb + 8));
}

void Inner::paintWebPage(QPainter &p, const Item &item, QRect bubble) const {
	const auto rect = item.webPageRect.translated(bubble.topLeft());
	const auto &page = *item.message.preview;
	const auto out = item.message.fromMe;
	const auto accent = (out ? st::msgOutReplyBarColor : st::msgInReplyBarColor)->c;
	const auto url = page.url.isEmpty() ? item.autoPreviewUrl : page.url;
	const auto targetUrl = url.isEmpty() ? QString() : QUrl::fromUserInput(url).toString();
	const auto hovered = pointedAt(item)
		&& _overTarget.link
		&& !targetUrl.isEmpty()
		&& (_overTarget.link->url() == targetUrl);
	{
		auto hq = PainterHighQualityEnabler(p);
		auto bg = accent;
		bg.setAlphaF(hovered ? 0.16 : 0.09);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		auto clip = QPainterPath();
		clip.addRoundedRect(rect, st::msgReplyRadius, st::msgReplyRadius);
		p.save();
		p.setClipPath(clip);
		p.fillRect(rect.x(), rect.y(), st::msgReplyBarWidth, rect.height(), accent);
		p.restore();
	}
	auto right = rect.right() + 1 - 6;
	if (!item.webPageThumb.isNull()) {
		const auto size = st::msgWebPageThumb;
		const auto thumb = QRect(right - size, rect.y() + 4, size, size);
		auto path = QPainterPath();
		path.addRoundedRect(thumb, 6, 6);
		p.save();
		auto hq = PainterHighQualityEnabler(p);
		p.setClipPath(path);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(thumb, item.webPageThumb, Ui::Whatagram::CoverSourceRect(item.webPageThumb.size(), thumb.size()));
		p.restore();
		right = thumb.x() - 8;
	}
	const auto left = rect.x() + st::msgWebPageLeft;
	const auto width = std::max(right - left, 1);
	auto y = rect.y() + 4;
	const auto host = QUrl::fromUserInput(url).host();
	if (!host.isEmpty()) {
		p.setFont(st::semiboldFont);
		p.setPen(accent);
		p.drawText(left, y + st::semiboldFont->ascent, st::semiboldFont->elided(host.startsWith(u"www."_q) ? host.mid(4) : host, width));
		y += st::semiboldFont->height;
	}
	p.setPen(out ? st::historyTextOutFg : st::historyTextInFg);
	if (!page.title.isEmpty()) {
		p.setFont(st::semiboldFont);
		p.drawText(left, y + st::semiboldFont->ascent, st::semiboldFont->elided(page.title, width));
		y += st::semiboldFont->height;
	}
	if (!page.description.isEmpty()) {
		p.setFont(st::normalFont);
		const auto bottom = rect.bottom() - 3;
		const auto availH = std::max(bottom - y, 0);
		auto layout = QTextLayout(page.description, st::normalFont->f);
		{
			auto option = layout.textOption();
			option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
			layout.setTextOption(option);
		}
		layout.beginLayout();
		auto lineY = y;
		for (auto lineIdx = 0; lineIdx < 3; ++lineIdx) {
			auto line = layout.createLine();
			if (!line.isValid() || lineY + st::normalFont->height > y + availH + 2) {
				break;
			}
			line.setLineWidth(width);
			auto textSlice = page.description.mid(line.textStart(), line.textLength());
			if (lineIdx == 2 && line.textStart() + line.textLength() < page.description.size()) {
				textSlice = st::normalFont->elided(page.description.mid(line.textStart()), width);
			}
			p.drawText(left, lineY + st::normalFont->ascent, textSlice);
			lineY += st::normalFont->height;
		}
		layout.endLayout();
	}
}

QRect Inner::infoOverRect(const Item &item, QRect media) const {
	const auto &pad = st::msgDateOverPadding;
	const auto iconWidth = item.message.fromMe
		? (st::historyReceivedIcon.width() + st::msgDateDelta.x())
		: 0;
	const auto w = st::msgDateFont->width(item.time) + iconWidth + pad.left() + pad.right();
	const auto h = st::msgDateFont->height + pad.top() + pad.bottom();
	const auto skip = style::ConvertScale(6);
	return QRect(media.right() + 1 - skip - w, media.bottom() + 1 - skip - h, w, h);
}

void Inner::paintInfoOver(QPainter &p, const Item &item, QRect media) const {
	// tdesktop: the time (and ticks) in a dark pill over a photo's corner.
	const auto out = item.message.fromMe;
	const auto &pad = st::msgDateOverPadding;
	const auto pill = infoOverRect(item, media);
	const auto h = pill.height();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 110));
		p.drawRoundedRect(pill, h / 2., h / 2.);
	}
	p.setFont(st::msgDateFont);
	p.setPen(Qt::white);
	p.drawText(pill.x() + pad.left(), pill.y() + pad.top() + st::msgDateFont->ascent, item.time);
	const auto itemFailed = item.albumFailed || (item.message.status == Bridge::Status::Failed);
	const auto itemStatus = (item.album.size() > 1) ? item.albumStatus : item.message.status;
	if (out && itemFailed) {
		const auto size = st::msgDateFont->height;
		Ui::Whatagram::PaintSendFailed(p, pill.right() + 1 - pad.right() - size, pill.y() + pad.top(), size);
	} else if (out) {
		// Over media every tick is white; "read" gets a light blue tint so
		// it stays distinguishable from "delivered".
		const style::icon &icon = (itemStatus <= Bridge::Status::Pending)
			? st::historySendingIcon
			: (itemStatus == Bridge::Status::Sent)
			? st::historySentIcon
			: st::historyReceivedIcon;
		// WhatsApp's: white, and its blue once read, in every theme.
		const auto color = (itemStatus == Bridge::Status::Read)
			? QColor(0x53, 0xbd, 0xeb)
			: QColor(0xff, 0xff, 0xff);
		icon.paint(p, pill.right() + 1 - pad.right() - st::historyReceivedIcon.width(), pill.y() + pad.top(), width(), color);
	}
}

int Inner::itemIndexAt(int y) const {
	const auto i = ranges::upper_bound(_items, y, std::less<>(), [](const Item &item) {
		return item.top + item.height;
	});
	return (i != end(_items) && i->top <= y) ? int(i - begin(_items)) : -1;
}

QRect Inner::hoverPillRect(const Item &item) const {
	if (item.message.kind == Bridge::Kind::Revoked || item.message.status <= Bridge::Status::Pending) {
		return QRect();
	}
	const auto bubble = bubbleRect(item);
	const auto kW = style::ConvertScale(52);
	const auto kH = style::ConvertScale(26);
	const auto x = onRight(item)
		? std::max(bubble.x() - 4 - kW, 4)
		: std::min(bubble.right() + 5, width() - kW - 4);
	const auto y = std::max(bubble.bottom() + 1 - kH, item.top + 2);
	return QRect(x, y, kW, kH);
}

void Inner::paintHoverPill(QPainter &p, const Item &item, double shown) const {
	const auto pill = hoverPillRect(item);
	if (pill.isEmpty() || shown <= 0.) {
		return;
	}
	p.save();
	p.setOpacity(shown);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0, 0, 0, 32));
	p.drawRoundedRect(QRectF(pill).translated(0, 1.5), pill.height() / 2., pill.height() / 2.);
	p.setPen(QPen(st::shadowFg, 1.));
	p.setBrush(st::msgServiceBg);
	p.drawRoundedRect(QRectF(pill).adjusted(0.5, 0.5, -0.5, -0.5), pill.height() / 2., pill.height() / 2.);
	const auto half = pill.width() / 2;
	for (auto btn = 0; btn != 2; ++btn) {
		const auto cell = QRect(pill.x() + btn * half, pill.y(), half, pill.height());
		const auto over = (_hoverPillButton == btn);
		if (over) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(cell.adjusted(2, 2, -2, -2));
		}
		const auto &icon = (btn == 0)
			? (over ? st::historyHoverReplyIconOver : st::historyHoverReplyIcon)
			: (over ? st::historyHoverReactIconOver : st::historyHoverReactIcon);
		const auto scale = 0.62;
		p.save();
		p.translate(cell.center().x() + 0.5, cell.center().y() + 0.5);
		p.scale(scale, scale);
		if (over) {
			icon.paint(p, -icon.width() / 2, -icon.height() / 2, width());
		} else {
			// On the service color, as a date is.
			icon.paint(p, -icon.width() / 2, -icon.height() / 2, width(), st::msgServiceFg->c);
		}
		p.restore();
	}
	p.restore();
}

Inner::Target Inner::targetAt(QPoint point) const {
	const auto index = itemIndexAt(point.y());
	if (index < 0) {
		return {};
	}
	const auto &item = _items[index];
	if (folded(item)) {
		return Target{ .item = index, .fold = true };
	}
	if (!selecting() && !item.albumHidden && _hoverRowId == item.message.id) {
		const auto pill = hoverPillRect(item);
		if (!pill.isEmpty() && pill.contains(point)) {
			const auto action = (point.x() < pill.x() + pill.width() / 2) ? 0 : 1;
			return Target{ .item = index, .hoverAction = action };
		}
	}
	if (const auto av = avatarRect(item); !av.isEmpty() && av.contains(point)) {
		return Target{ .item = index, .avatar = true };
	}
	const auto bubble = bubbleRect(item);
	if (!bubble.contains(point)) {
		return {};
	}
	const auto local = point - bubble.topLeft();
	auto result = Target{ .item = index };
	if (item.showName && !item.nameRect.isEmpty()
		&& item.nameRect.marginsAdded({ 4, 3, 4, 3 }).contains(local)) {
		result.namePhone = true;
		return result;
	}
	if (item.showName && !item.nameSecondaryRect.isEmpty()
		&& item.nameSecondaryRect.marginsAdded({ 4, 3, 4, 3 }).contains(local)) {
		result.nameSecondary = true;
		return result;
	}
	if ((item.message.reply || item.albumQuote >= 0) && item.quoteRect.contains(local)) {
		result.quote = true;
	}
	for (auto i = 0; i != int(item.pills.size()); ++i) {
		if (item.pills[i].rect.contains(local)) {
			result.pill = i;
		}
	}
	if (item.album.size() > 1 && item.mediaRect.contains(local)) {
		for (auto k = 0; k != int(item.albumRects.size()); ++k) {
			if (item.albumRects[k].contains(local)) {
				result.item = item.album[k];
				result.media = true;
			}
		}
		return result;
	}
	if (item.sticker && item.message.sound && _stickerSounds && soundBadgeRect(item).marginsAdded({ 6, 6, 6, 6 }).contains(local)) {
		result.sound = true;
		return result;
	}
	if (item.buttonsHeight > 0 && local.y() >= item.bubbleHeight - item.buttonsHeight) {
		const auto index = (local.y() - (item.bubbleHeight - item.buttonsHeight)) / st::msgBotButtonHeight;
		if (index >= 0 && index < int(item.message.buttons.size())) {
			result.button = index;
		}
		return result;
	}
	if (item.poll && item.mediaRect.contains(local)) {
		const auto top = item.mediaRect.y() + st::msgFileInfoFont->height + 6;
		const auto index = (local.y() - top) / st::msgPollOptionHeight;
		if (local.y() >= top && index < int(item.message.poll->options.size())) {
			result.pollOption = index;
		}
		return result;
	}
	if (const auto speed = speedRect(item); !speed.isEmpty()
		&& speed.marginsAdded({ 4, 6, 4, 6 }).contains(local)) {
		result.speed = true;
		return result;
	}
	if ((item.visual || item.file || item.card || item.call) && item.mediaRect.contains(local)) {
		result.media = true;
		if (item.message.media && item.message.media->cached) {
			if (item.message.media->kind == Bridge::Kind::Voice) {
				const auto wave = waveformRect(item);
				if (QRect(wave.x(), item.mediaRect.y(), wave.width(), item.mediaRect.height()).contains(local)) {
					result.seek = std::clamp(double(local.x() - wave.x()) / std::max(wave.width(), 1), 0., 1.);
				}
			} else if (Ui::Whatagram::IsAudioMedia(*item.message.media)
				&& item.message.media->kind != Bridge::Kind::Voice
				&& item.message.id == _playingId) {
				const auto trackLeft = item.mediaRect.x() + st::msgFileIconSize + 10;
				const auto trackWidth = item.mediaRect.right() + 1 - trackLeft;
				if (trackWidth > 0 && local.x() >= trackLeft && local.y() >= item.mediaRect.bottom() - 14) {
					result.seek = std::clamp(double(local.x() - trackLeft) / trackWidth, 0., 1.);
				}
			}
		}
	}
	if (item.message.ownViewOnce) {
		result.media = true;
	}
	if (!item.text.isEmpty()) {
		auto request = Ui::Text::StateRequest();
		request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
		const auto state = item.text.getState(local - item.textPosition, item.contentWidth, request);
		result.link = state.link;
		result.text = state.uponSymbol;
	}
	if (item.webPageRect.contains(local) && item.message.preview) {
		const auto previewUrl = item.message.preview->url.isEmpty()
			? item.autoPreviewUrl
			: item.message.preview->url;
		if (!previewUrl.isEmpty()) {
			result.link = std::make_shared<UrlClickHandler>(QUrl::fromUserInput(previewUrl).toString(), false);
		}
	}
	return result;
}

bool Inner::hasTextSelection() const {
	return !_textItem.isEmpty() && !_textSelection.empty();
}

TextForMimeData Inner::selectedText() const {
	const auto index = indexOfId(_textItem);
	return (index >= 0 && !_textSelection.empty())
		? _items[index].text.toTextForMimeData(_textSelection)
		: TextForMimeData();
}

void Inner::selectMatch(const QString &id, const QString &query) {
	const auto index = indexOfId(id);
	const auto words = query.trimmed();
	if (index < 0 || words.isEmpty()) {
		return;
	}
	const auto &item = _items[index];
	const auto text = item.text.toString();
	// The whole query, else its first word found.
	auto found = Ui::Whatagram::FindForSearch(text, words);
	if (!found) {
		for (const auto &word : words.split(u' ', Qt::SkipEmptyParts)) {
			found = Ui::Whatagram::FindForSearch(text, word);
			if (found) {
				break;
			}
		}
	}
	if (!found) {
		return;
	}
	_textItem = id;
	_textSelection = TextSelection(
		uint16(found.position),
		uint16(found.position + found.length));
	update();
}

void Inner::clearTextSelection() {
	if (!_textItem.isEmpty()) {
		_textItem.clear();
		_textSelection = TextSelection();
		update();
	}
}

int Inner::indexOfId(const QString &id) const {
	if (id.isEmpty()) {
		return -1;
	}
	for (auto i = 0; i != int(_items.size()); ++i) {
		if (_items[i].message.id == id) {
			return i;
		}
	}
	return -1;
}

std::optional<uint16> Inner::textSymbolAt(int index, QPoint point) const {
	if (index < 0 || index >= int(_items.size()) || _items[index].text.isEmpty()) {
		return std::nullopt;
	}
	const auto &item = _items[index];
	auto request = Ui::Text::StateRequest();
	request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
	const auto local = point - bubbleRect(item).topLeft() - item.textPosition;
	// Outside the text vertically: snap to its start or end.
	if (local.y() < 0) {
		return uint16(0);
	} else if (local.y() >= item.textHeight) {
		return uint16(item.text.length());
	}
	const auto state = item.text.getState(local, item.contentWidth, request);
	return uint16(state.symbol + (state.afterSymbol ? 1 : 0));
}

double Inner::seekFractionAt(int itemIndex, int x) const {
	if (itemIndex < 0 || itemIndex >= int(_items.size())) {
		return 0.;
	}
	const auto &item = _items[itemIndex];
	const auto bubble = bubbleRect(item);
	if (item.message.media && item.message.media->kind == Bridge::Kind::Voice) {
		const auto wave = waveformRect(item).translated(bubble.topLeft());
		return std::clamp(double(x - wave.x()) / std::max(wave.width(), 1), 0., 1.);
	}
	const auto rect = item.mediaRect.translated(bubble.topLeft());
	const auto trackLeft = rect.x() + st::msgFileIconSize + 10;
	// As painted: the line stops short of a time that shares its row.
	const auto trackWidth = rect.right() + 1 - trackLeft
		- (item.infoInFile ? (infoWidth(item) + 8) : 0);
	return std::clamp(double(x - trackLeft) / std::max(trackWidth, 1), 0., 1.);
}

void Inner::mouseMoveEvent(QMouseEvent *e) {
	if ((e->buttons() & Qt::LeftButton) && _pressed && _pressed.seek >= 0.) {
		const auto &item = _items[_pressed.item];
		if (item.message.id == _playingId) {
			_seekRequests.fire({ item.message.id, seekFractionAt(_pressed.item, e->pos().x()) });
		}
		setCursor(style::cur_pointer);
		return;
	}
	if ((e->buttons() & Qt::LeftButton) && _pressed && (!selecting() || _dragMessages)) {
		updateDrag(e->pos());
		if (_textDragging || _dragMessages) {
			if (!_autoScrollTimer.isActive()) {
				_autoScrollTimer.start();
			}
			setCursor(_textDragging ? style::cur_text : style::cur_default);
			return;
		}
	}
	const auto target = targetAt(e->pos());
	const auto rowIdx = itemIndexAt(e->pos().y());
	const auto rowId = (rowIdx >= 0 && !_items[rowIdx].albumHidden && !selecting()
		&& _items[rowIdx].message.kind != Bridge::Kind::Revoked
		&& _items[rowIdx].message.status > Bridge::Status::Pending)
		? _items[rowIdx].message.id
		: QString();
	if (rowId != _pendingHoverId) {
		_pendingHoverId = rowId;
		if (rowId.isEmpty()) {
			_hoverPillTimer.stop();
			if (!_hoverRowId.isEmpty()) {
				_hoverRowId.clear();
				_hoverPillButton = -1;
				_hoverPillAnim.stop();
				update();
			}
		} else {
			_hoverPillTimer.start();
		}
	}
	const auto pillBtn = (target.hoverAction >= 0) ? target.hoverAction : -1;
	if (_hoverPillButton != pillBtn) {
		_hoverPillButton = pillBtn;
		update();
	}
	if (_overTarget.item != target.item || _overTarget.pill != target.pill || _overTarget.quote != target.quote || _overTarget.avatar != target.avatar) {
		_overTarget = target;
		update();
	}
	setCursor((target.fold || target.hoverAction >= 0 || target.avatar || target.namePhone || target.nameSecondary || target.quote || target.media || target.pill >= 0 || target.link || target.pollOption >= 0 || target.button >= 0 || target.sound)
		? style::cur_pointer
		: (target.text && !selecting())
		? style::cur_text
		: style::cur_default);
	const auto overButton = (target.button >= 0)
		? std::make_pair(_items[target.item].message.id, target.button)
		: std::make_pair(QString(), -1);
	if (overButton != _overButton) {
		_overButton = overButton;
		_buttonHover.setOver(
			(overButton.second >= 0) ? std::optional{ overButton } : std::nullopt,
			[=] { update(); });
		update();
	}
	// A kept deleted message shows while pointed at.
	const auto pointed = [&] {
		if (target.item < 0) return QString();
		const auto &hovered = _items[target.item];
		const auto &visible = hovered.albumHidden ? _items[hovered.albumLeader] : hovered;
		return (visible.message.deleted || _screenPrivacy) ? visible.message.id : QString();
	}();
	if (pointed != _uncovered) {
		_uncovered = pointed;
		update();
	}
	// Pointing at "edited" shows the earlier texts (zapfastX).
	auto historyFor = QString();
	if (target.item >= 0 && _editHistory) {
		const auto &item = _items[target.item];
		if (item.message.edited && infoRect(item).contains(e->pos())) {
			historyFor = item.message.id;
			if (historyFor != _historyShownFor) {
				auto lines = QStringList();
				for (const auto &[ts, text] : _editHistory(item.message.id)) {
					lines.push_back(u"%1 \u2014 %2"_q.arg(Ui::Whatagram::MessageTime(ts), Ui::Whatagram::WhatsAppPlain(text)));
				}
				if (!lines.isEmpty()) {
					QToolTip::showText(
						e->globalPosition().toPoint(),
						u"Before the edit:\n"_q + lines.join(u'\n'),
						this);
				}
			}
		}
	}
	if (historyFor.isEmpty() && !_historyShownFor.isEmpty()) {
		QToolTip::hideText();
	}
	_historyShownFor = historyFor;
}

void Inner::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressed = targetAt(e->pos());
	_pressPoint = e->pos();
	_textDragging = false;
	_dragMessages = false;
	if (_pressed && _pressed.button >= 0) {
		const auto &item = _items[_pressed.item];
		const auto bubble = bubbleRect(item);
		const auto top = bubble.y() + item.bubbleHeight - item.buttonsHeight + _pressed.button * st::msgBotButtonHeight;
		_buttonRipple.start(
			std::make_pair(item.message.id, _pressed.button),
			QSize(bubble.width(), st::msgBotButtonHeight),
			e->pos() - QPoint(bubble.x(), top),
			[=] { update(); });
	}
	// tdesktop: a third click selects the whole paragraph.
	if (_pressed
		&& crl::now() - _doubleClickAt < QApplication::doubleClickInterval()
		&& (e->pos() - _doubleClickPoint).manhattanLength() < QApplication::startDragDistance()) {
		const auto &item = _items[_pressed.item];
		if (const auto symbol = textSymbolAt(_pressed.item, e->pos())) {
			_textItem = item.message.id;
			_textSelection = item.text.adjustSelection(
				TextSelection(*symbol, *symbol),
				TextSelectType::Paragraphs);
			_doubleClickAt = 0;
			_pressed = Target();
			update();
			return;
		}
	}
	clearTextSelection();
}

void Inner::mouseReleaseEvent(QMouseEvent *e) {
	_buttonRipple.stop();
	const auto pressed = std::exchange(_pressed, Target());
	_autoScrollTimer.stop();
	if (std::exchange(_dragMessages, false)) {
		return; // messages selected by dragging
	}
	if (std::exchange(_textDragging, false)) {
		return; // a text selection, not a click
	}
	if (e->button() == Qt::LeftButton && pressed && pressed.seek >= 0.) {
		const auto frac = seekFractionAt(pressed.item, e->pos().x());
		_seekRequests.fire({ _items[pressed.item].message.id, frac });
		return;
	}
	auto released = targetAt(e->pos());
	if (released.seek >= 0. && pressed.seek >= 0.) {
		released.seek = pressed.seek;
	}
	if (e->button() != Qt::LeftButton || !pressed || !(released == pressed)) {
		return;
	}
	if ((e->modifiers() & Qt::ControlModifier) || selecting()) {
		toggleSelected(_items[pressed.item].message.id);
		return;
	}
	const auto &item = _items[pressed.item];
	if (pressed.fold) {
		_unfolded.insert(item.message.id);
		resizeToWidth(width());
		update();
		return;
	}
	if (item.message.fromMe && (item.albumFailed || item.message.status == Bridge::Status::Failed)
		&& infoRect(item).marginsAdded({ 4, 4, 4, 4 }).contains(e->pos())) {
		_contextRequests.fire({ item.message, e->globalPos(), QString() });
		return;
	}
	if (pressed.hoverAction == 0) {
		_replyRequests.fire_copy(item.message.id);
	} else if (pressed.avatar) {
		const auto jid = item.message.sender.isEmpty() ? item.message.chat : item.message.sender;
		if (!jid.isEmpty()) {
			_avatarClicks.fire_copy(jid);
		}
	} else if (pressed.hoverAction == 1) {
		_reactRequests.fire_copy(item.message.id);
	} else if (pressed.sound) {
		_soundClicks.fire_copy(item.message.id);
	} else if (pressed.speed) {
		_speedRequests.fire(std::nullopt);
	} else if (pressed.button >= 0) {
		_buttonClicks.fire({ item.message.id, pressed.button });
	} else if (pressed.pollOption >= 0) {
		_pollClicks.fire({ item.message.id, pressed.pollOption });
	} else if (pressed.seek >= 0.) {
		// Use where the button was released (a drag along the waveform).
		const auto released = targetAt(e->pos());
		_seekRequests.fire({ item.message.id, released.seek >= 0. ? released.seek : pressed.seek });
	} else if (pressed.link) {
		const auto url = pressed.link->url();
		if (url.startsWith(Ui::Whatagram::kMentionScheme)) {
			_chatClicks.fire(url.mid(Ui::Whatagram::kMentionScheme.size()));
		} else if (url.startsWith(Ui::Whatagram::kPhoneScheme)) {
			_phoneClicks.fire(url.mid(Ui::Whatagram::kPhoneScheme.size()));
		} else {
			ActivateClickHandler(this, pressed.link, Qt::LeftButton);
		}
	} else if (pressed.pill >= 0) {
		const auto &pill = item.pills[pressed.pill];
		const auto &target = pill.member >= 0 ? _items[pill.member] : item;
		_reactionClicks.fire({ target.message.id, pill.emojiText, pill.mine });
	} else if (pressed.namePhone || pressed.nameSecondary) {
		const auto copyText = item.namePhone.isEmpty() ? item.nameSecondary : item.namePhone;
		if (!copyText.isEmpty()) {
			QGuiApplication::clipboard()->setText(copyText);
			Window::ShowFeedbackToast(window(), u"Phone number copied."_q, Window::FeedbackCategory::Clipboard);
		}
	} else if (pressed.quote) {
		const auto &target = item.albumQuote >= 0 ? _items[item.albumQuote] : item;
		_quoteClicks.fire_copy(target.message.reply->id);
	} else if (pressed.media) {
		_mediaClicks.fire_copy(item.message.id);
	}
}

void Inner::mouseDoubleClickEvent(QMouseEvent *e) {
	// tdesktop: a double-click selects the word under the cursor.
	const auto target = targetAt(e->pos());
	if (e->button() != Qt::LeftButton || !target || selecting() || target.media) {
		return;
	}
	const auto symbol = textSymbolAt(target.item, e->pos());
	const auto &item = _items[target.item];
	if (!symbol || *symbol >= item.text.length()) {
		// Not on the text: tdesktop's quick action (reply or react).
		_quickActions.fire_copy(item.message.id);
		return;
	}
	_textItem = item.message.id;
	_textSelection = item.text.adjustSelection(TextSelection(*symbol, *symbol + 1), TextSelectType::Words);
	_pressed = Target();
	_doubleClickAt = crl::now();
	_doubleClickPoint = e->pos();
	update();
}

void Inner::contextMenuEvent(QContextMenuEvent *e) {
	if (const auto target = targetAt(e->pos()); target.speed) {
		_speedRequests.fire(e->globalPos());
	} else if (target) {
		_contextRequests.fire({
			_items[target.item].message,
			e->globalPos(),
			target.link ? target.link->url() : QString(),
		});
	}
}

void Inner::leaveEventHook(QEvent *e) {
	_hoverPillTimer.stop();
	_pendingHoverId.clear();
	_hoverRowId.clear();
	_hoverPillButton = -1;
	_overTarget = Target();
	_buttonHover.clear([=] { update(); });
	if (_overButton.second >= 0) {
		_overButton = { QString(), -1 };
	}
	if (!_uncovered.isEmpty()) {
		_uncovered = QString();
	}
	setCursor(style::cur_default);
	update();
}

} // namespace History
