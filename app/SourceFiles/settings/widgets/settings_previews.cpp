// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/settings_previews.h"

#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/system_emoji.h"
#include "ui/emoji_config.h"
#include "window/status_box.h"
#include "window/tray.h"

#include <QtCore/QDateTime>
#include <QtCore/QTimer>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

namespace Window {
namespace {

// Every preview sits in the same rounded panel, as wide as the settings'
// other previews.
constexpr auto kWidth = 396;

[[nodiscard]] int S(int px) {
	return style::ConvertScale(px);
}

[[nodiscard]] QRect Canvas(const QWidget *widget) {
	return QRect(0, S(4), widget->width(), widget->height() - S(8));
}

void PaintCanvas(QPainter &p, QRect canvas) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgOver);
	p.drawRoundedRect(canvas, S(10), S(10));
}

[[nodiscard]] QString Now() {
	return Ui::Whatagram::MessageTime(QDateTime::currentSecsSinceEpoch());
}

[[nodiscard]] int BubbleHeight() {
	return st::msgPadding.top() + st::normalFont->height + st::msgPadding.bottom();
}

// One line of text and the time after it, as a chat draws a short message.
// `time` drawn in `timeFg` (a deleted message's is red).
QRect PaintBubble(
		QPainter &p,
		int x,
		int y,
		int maxWidth,
		bool out,
		const QString &text,
		const QString &time,
		const style::font &textFont = st::normalFont,
		std::optional<QColor> textFg = std::nullopt,
		std::optional<QColor> timeFg = std::nullopt,
		int textIndent = 0) {
	const auto &padding = st::msgPadding;
	const auto timeWidth = st::msgDateFont->width(time);
	const auto inner = textIndent + textFont->width(text) + st::msgDateSpace + timeWidth;
	const auto width = std::min(padding.left() + inner + padding.right(), maxWidth);
	const auto rect = QRect(out ? (x + maxWidth - width) : x, y, width, BubbleHeight());
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(out ? st::msgOutBg : st::msgInBg);
		p.drawRoundedRect(rect, st::msgRadius, st::msgRadius);
	}
	const auto baseline = rect.y() + padding.top() + st::normalFont->ascent;
	const auto room = width - padding.left() - padding.right() - st::msgDateSpace - timeWidth - textIndent;
	p.setFont(textFont);
	p.setPen(textFg.value_or((out ? st::historyTextOutFg : st::historyTextInFg)->c));
	p.drawText(rect.x() + padding.left() + textIndent, baseline, textFont->elided(text, std::max(room, 0)));
	p.setFont(st::msgDateFont);
	p.setPen(timeFg.value_or((out ? st::msgOutDateFg : st::msgInDateFg)->c));
	p.drawText(
		rect.right() + 1 - padding.right() - timeWidth,
		rect.bottom() + 1 - padding.bottom() - st::msgDateFont->descent,
		time);
	return rect;
}

// A chat list row: photo (initials), name, message preview.
void PaintChatRow(
		QPainter &p,
		QRect row,
		const QString &id,
		const QString &name,
		const QString &text,
		const QString &date,
		int textRight = 0) {
	const auto &padding = st::dialogsPadding;
	Ui::Whatagram::PaintInitialsUserpic(
		p,
		row.x() + padding.left(),
		row.y() + padding.top(),
		st::dialogsPhotoSize,
		id,
		name);
	const auto left = row.x() + st::dialogsNameLeft;
	const auto right = row.right() + 1 - padding.right();
	p.setFont(st::dialogsDateFont);
	p.setPen(st::dialogsDateFg);
	const auto dateWidth = st::dialogsDateFont->width(date);
	p.drawText(right - dateWidth, row.y() + st::dialogsNameTop + st::dialogsNameFont->ascent, date);
	p.setFont(st::dialogsNameFont);
	p.setPen(st::dialogsNameFg);
	p.drawText(
		left,
		row.y() + st::dialogsNameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(name, std::max(right - dateWidth - S(8) - left, 0)));
	p.setFont(st::dialogsDateFont);
	p.setPen(st::dialogsTextFg);
	p.drawText(
		left,
		row.y() + st::dialogsTextTop + st::dialogsDateFont->ascent,
		st::dialogsDateFont->elided(text, std::max((textRight ? textRight : right) - left, 0)));
}

[[nodiscard]] qint64 NowMs() {
	return QDateTime::currentMSecsSinceEpoch();
}

// The settings' keycap (Keyboard shortcuts): a raised face over a darker
// base; `pressed` sinks it and tints it with the accent.
int PaintKeycap(QPainter &p, int x, int centerY, const QString &key, bool pressed) {
	const auto &font = st::semiboldFont;
	const auto height = S(22);
	const auto width = font->width(key) + S(14);
	const auto radius = S(5);
	auto cap = QRect(x, centerY - height / 2, width, height);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::shadowFg);
	p.drawRoundedRect(cap.translated(0, S(1)), radius, radius);
	if (pressed) {
		cap.translate(0, S(1));
	}
	auto face = st::windowBg->c;
	if (pressed) {
		face = anim::color(face, st::windowActiveTextFg->c, 0.25);
	}
	p.setBrush(face);
	p.drawRoundedRect(cap, radius, radius);
	p.setFont(font);
	p.setPen(st::windowBoldFg);
	p.drawText(cap, Qt::AlignCenter, key);
	return width;
}

// Keys side by side with "+" between them; returns their whole width.
int KeysWidth(const std::vector<QString> &keys) {
	auto result = 0;
	for (auto i = 0; i != int(keys.size()); ++i) {
		result += (i ? (st::normalFont->width(u"+"_q) + S(10)) : 0)
			+ st::semiboldFont->width(keys[i]) + S(14);
	}
	return result;
}

void PaintKeys(QPainter &p, int x, int centerY, const std::vector<QString> &keys, bool pressed) {
	for (auto i = 0; i != int(keys.size()); ++i) {
		if (i) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(x + S(5), centerY - st::normalFont->height / 2 + st::normalFont->ascent, u"+"_q);
			x += st::normalFont->width(u"+"_q) + S(10);
		}
		x += PaintKeycap(p, x, centerY, keys[i], pressed);
	}
}

// The message field at the bottom of a chat, with its send button.
QRect PaintComposeField(QPainter &p, QRect field) {
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::historyComposeAreaBg);
	p.drawRoundedRect(field, field.height() / 2., field.height() / 2.);
	const auto &send = st::historySend.icon;
	send.paint(
		p,
		field.right() + 1 - S(6) - send.width(),
		field.y() + (field.height() - send.height()) / 2,
		field.x() + field.width() + S(20));
	return field.adjusted(S(16), 0, -(S(6) + send.width() + S(8)), 0);
}

// The mouse pointer, its tip at `tip`.
void PaintPointer(QPainter &p, QPointF tip) {
	const auto u = S(1);
	auto arrow = QPolygonF({
		QPointF(0, 0), QPointF(0, 16), QPointF(4, 12.5), QPointF(7, 18.5),
		QPointF(9.5, 17.5), QPointF(6.5, 11.5), QPointF(11.5, 11.5),
	});
	for (auto &point : arrow) {
		point = tip + point * u;
	}
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(QColor(0, 0, 0, 200), 1.2 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.setBrush(Qt::white);
	p.drawPolygon(arrow);
}


void RepaintOnSettings(Ui::RpWidget *widget) {
	SettingsChanges() | rpl::on_next([=] { widget->update(); }, widget->lifetime());
}

} // namespace

MessageSpacingPreview::MessageSpacingPreview(QWidget *parent)
: RpWidget(parent) {
	// Room for the widest spacing, so the page doesn't move while sliding.
	const auto most = st::msgMargin.top() + 16 + st::msgMargin.bottom()
		+ st::msgMarginTopAttached + 8 + st::msgMargin.bottom();
	resize(S(kWidth), 3 * BubbleHeight() + most + 2 * S(14) + S(8));
	RepaintOnSettings(this);
}

void MessageSpacingPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto canvas = Canvas(this);
	PaintCanvas(p, canvas);
	// As a chat spaces them: the full spacing between senders, half of it
	// within one sender's run.
	const auto spacing = MessageSpacing();
	const auto attached = st::msgMargin.bottom() + st::msgMarginTopAttached + spacing / 2;
	const auto apart = st::msgMargin.bottom() + st::msgMargin.top() + spacing;
	const auto total = 3 * BubbleHeight() + attached + apart;
	const auto x = canvas.x() + S(14);
	const auto maxWidth = canvas.width() - 2 * S(14) - S(40);
	auto y = canvas.y() + (canvas.height() - total) / 2;
	const auto time = Now();
	PaintBubble(p, x, y, maxWidth, false, u"Are we still on for lunch?"_q, time);
	y += BubbleHeight() + attached;
	PaintBubble(p, x, y, maxWidth, false, u"I found a new place nearby"_q, time);
	y += BubbleHeight() + apart;
	PaintBubble(p, x + S(40), y, maxWidth, true, u"Sounds good, see you there"_q, time);
}

ScreenPrivacyPreview::ScreenPrivacyPreview(QWidget *parent)
: RpWidget(parent) {
	resize(S(kWidth), S(8) + st::dialogsRowHeight + S(10) + S(56) + S(8) + BubbleHeight() + S(14));
	RepaintOnSettings(this);
}

void ScreenPrivacyPreview::enterEventHook(QEnterEvent *e) {
	_over = true;
	update();
}

void ScreenPrivacyPreview::leaveEventHook(QEvent *e) {
	_over = false;
	update();
}

void ScreenPrivacyPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	auto clip = QPainterPath();
	clip.addRoundedRect(canvas, S(10), S(10));
	p.setClipPath(clip);
	const auto hides = [&](PrivacyPart part) {
		return ScreenPrivacy() && !_over && ScreenPrivacyHides(part);
	};
	const auto cover = [&](QRectF area, const QColor &bg, const QColor &ink) {
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(bg, ink, .28));
		p.drawRoundedRect(area, 4., 4.);
	};

	// The chat in the list.
	const auto row = QRect(canvas.x(), canvas.y(), canvas.width(), st::dialogsRowHeight);
	p.fillRect(row, st::dialogsBg);
	const auto name = u"Alex"_q;
	const auto text = u"Are we still on for lunch?"_q;
	const auto noName = hides(PrivacyPart::Names);
	const auto noText = hides(PrivacyPart::Previews);
	PaintChatRow(p, row, u"preview-alex"_q, name, noText ? QString() : text, Now());
	const auto left = row.x() + st::dialogsNameLeft;
	const auto wipe = [&](QRect area) {
		p.fillRect(area, st::dialogsBg);
	};
	if (noName) {
		const auto area = QRect(left, row.y() + st::dialogsNameTop, st::dialogsNameFont->width(name) + S(2), st::dialogsNameFont->height);
		wipe(area);
		cover(QRectF(area).adjusted(0, 3, 0, -3), st::dialogsBg->c, st::dialogsTextFg->c);
	}
	if (noText) {
		cover(
			QRectF(left, row.y() + st::dialogsTextTop + 3, st::dialogsDateFont->width(text), st::dialogsDateFont->height - 6),
			st::dialogsBg->c,
			st::dialogsTextFg->c);
	}
	if (hides(PrivacyPart::Avatars)) {
		const auto photo = QRect(
			row.x() + st::dialogsPadding.left(),
			row.y() + st::dialogsPadding.top(),
			st::dialogsPhotoSize,
			st::dialogsPhotoSize);
		wipe(photo.adjusted(-1, -1, 1, 1));
		p.setPen(Qt::NoPen);
		p.setBrush(anim::color(st::dialogsBg, st::dialogsTextFg, .28));
		p.drawEllipse(photo);
	}

	// A photo and a message in the chat.
	const auto chat = canvas.adjusted(0, st::dialogsRowHeight, 0, 0);
	p.fillRect(chat, st::windowBgOver);
	const auto x = chat.x() + S(14);
	auto y = chat.y() + S(10);
	const auto photo = QRect(x, y, S(100), S(56));
	auto shape = QPainterPath();
	shape.addRoundedRect(photo, st::msgRadius, st::msgRadius);
	if (hides(PrivacyPart::Media)) {
		p.fillPath(shape, anim::color(st::msgInBg, st::msgInDateFg, .28));
	} else {
		auto sky = QLinearGradient(photo.topLeft(), photo.bottomLeft());
		sky.setColorAt(0., QColor(0xf6, 0x8d, 0x5f));
		sky.setColorAt(1., QColor(0x8f, 0x9f, 0xc8));
		p.fillPath(shape, sky);
		p.save();
		p.setClipPath(shape, Qt::IntersectClip);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0xff, 0xd2, 0x5a));
		p.drawEllipse(QPointF(photo.x() + photo.width() * 0.7, photo.y() + photo.height() * 0.55), S(9), S(9));
		p.fillRect(photo.adjusted(0, S(38), 0, 0), QColor(0x2b, 0x5a, 0x74));
		p.restore();
	}
	y += photo.height() + S(8);
	const auto bubble = PaintBubble(p, x, y, chat.width() - S(28), false, text, Now());
	if (hides(PrivacyPart::Messages)) {
		const auto area = QRectF(
			bubble.x() + st::msgPadding.left(),
			bubble.y() + st::msgPadding.top(),
			st::normalFont->width(text),
			st::normalFont->height);
		p.fillRect(area, st::msgInBg);
		cover(area.adjusted(0, 2, 0, -2), st::msgInBg->c, st::msgInDateFg->c);
	}
}

StatusPreview::StatusPreview(QWidget *parent)
: RpWidget(parent) {
	resize(S(kWidth), st::dialogsFiltersHeight + st::dialogsRowHeight + S(8) + S(8));
	RepaintOnSettings(this);
}

void StatusPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	auto clip = QPainterPath();
	clip.addRoundedRect(canvas, S(10), S(10));
	p.setClipPath(clip);
	p.fillRect(canvas, st::dialogsBg);

	// The category tabs, Status among them while it is on.
	auto tabs = std::vector<QString>{ u"All chats"_q, u"Unread"_q, u"Groups"_q };
	if (StatusEnabled()) {
		tabs.push_back(u"Status"_q);
	}
	const auto &font = st::dialogsFilterFont;
	const auto barTop = canvas.y();
	auto x = canvas.x() + S(14);
	for (auto i = 0; i != int(tabs.size()); ++i) {
		const auto w = font->width(tabs[i]);
		const auto active = (i == 0);
		const auto status = (tabs[i] == u"Status"_q);
		p.setFont(font);
		p.setPen(active ? st::windowActiveTextFg : st::dialogsTextFg);
		p.drawText(QRect(x, barTop, w, st::dialogsFiltersHeight), Qt::AlignCenter, tabs[i]);
		if (active) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			const auto bar = st::dialogsFilterBar;
			p.drawRoundedRect(QRect(x, barTop + st::dialogsFiltersHeight - bar, w, bar + S(3)), bar, bar);
		}
		if (status) {
			// Updates waiting: the tab's own dot.
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(QPointF(x + w + S(5), barTop + st::dialogsFiltersHeight / 2. - S(5)), S(3), S(3));
		}
		x += w + S(20);
	}
	auto line = st::windowFg->c;
	line.setAlphaF(0.08);
	p.fillRect(QRect(canvas.x(), barTop + st::dialogsFiltersHeight, canvas.width(), 1), line);

	const auto row = QRect(canvas.x(), barTop + st::dialogsFiltersHeight + S(4), canvas.width(), st::dialogsRowHeight);
	// The menu below covers the time.
	PaintChatRow(p, row, u"preview-alex"_q, u"Alex"_q, u"Are we still on for lunch?"_q, StatusInChatMenu() ? QString() : Now());
	if (StatusRingsShown()) {
		const auto &padding = st::dialogsPadding;
		const auto size = st::dialogsPhotoSize;
		// Two updates not seen yet, one seen.
		PaintStatusRing(
			p,
			QRectF(row.x() + padding.left() - 2., row.y() + padding.top() - 2., size + 4., size + 4.),
			{ true, true, false });
	}
	if (StatusInChatMenu()) {
		// The chat's menu, open over the row.
		const auto text = u"View status"_q;
		const auto &icon = st::menuIconStatus;
		const auto w = S(12) + icon.width() + S(10) + st::normalFont->width(text) + S(16);
		const auto h = st::dialogsRowHeight - S(26);
		const auto menu = QRect(row.right() - S(16) - w, row.y() + S(8), w, h);
		Ui::Whatagram::PaintPanelShadow(p, menu, S(8));
		p.setPen(Qt::NoPen);
		p.setBrush(st::menuBg);
		p.drawRoundedRect(menu, S(8), S(8));
		icon.paint(p, menu.x() + S(12), menu.y() + (h - icon.height()) / 2, width());
		p.setFont(st::normalFont);
		p.setPen(st::windowFg);
		p.drawText(
			QRect(menu.x() + S(12) + icon.width() + S(10), menu.y(), w, h),
			Qt::AlignVCenter | Qt::AlignLeft,
			text);
	}
}

LoopingPreview::LoopingPreview(QWidget *parent, int periodMs, int stillMs)
: RpWidget(parent)
, _period(periodMs)
, _still(stillMs)
, _started(NowMs()) {
	RepaintOnSettings(this);
	auto timer = new QTimer(this);
	timer->callOnTimeout(this, [=] {
		if (isVisible() && EffectiveAnimationsEnabled()) {
			update();
		}
	});
	timer->start(16);
}

int LoopingPreview::phase() const {
	return EffectiveAnimationsEnabled()
		? int((NowMs() - _started) % _period)
		: _still;
}

namespace {

constexpr auto kTypedRaw = "see you at *lunch*";
constexpr auto kTypeMs = 75;
constexpr auto kHoldMs = 900;
constexpr auto kSentMs = 2300;

[[nodiscard]] int TypedLength() {
	return int(QString::fromLatin1(kTypedRaw).size());
}

} // namespace

ComposerPreview::ComposerPreview(QWidget *parent)
: LoopingPreview(
	parent,
	TypedLength() * kTypeMs + kHoldMs + kSentMs,
	TypedLength() * kTypeMs + kHoldMs / 2) {
	resize(S(kWidth), S(14) + 2 * BubbleHeight() + S(4) + S(12) + S(40) + S(12) + S(8));
}

void ComposerPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	PaintCanvas(p, canvas);
	const auto now = phase();
	const auto raw = QString::fromLatin1(kTypedRaw);
	const auto typingEnd = TypedLength() * kTypeMs;
	const auto sentAt = typingEnd + kHoldMs;
	const auto sent = (now >= sentAt);
	const auto typed = sent ? 0 : std::min(int(raw.size()), now / kTypeMs);
	const auto capitalize = CapitalizeFirstLetter();
	const auto capitalized = [&](QString text) {
		if (capitalize && !text.isEmpty()) {
			text[0] = text[0].toUpper();
		}
		return text;
	};

	const auto x = canvas.x() + S(14);
	const auto inner = canvas.width() - 2 * S(14);
	auto y = canvas.y() + S(14);
	PaintBubble(p, x, y, inner - S(40), false, u"Lunch tomorrow?"_q, Now());
	y += BubbleHeight() + S(4);

	// The message, sent: its formatting applied, markers gone.
	const auto &normal = st::normalFont;
	const auto bold = st::normalFont->bold();
	if (sent) {
		const auto fade = std::clamp((now - sentAt) / 180., 0., 1.);
		const auto head = capitalized(u"see you at "_q);
		const auto word = u"lunch"_q;
		const auto time = Now();
		const auto &padding = st::msgPadding;
		const auto width = padding.left() + normal->width(head) + bold->width(word)
			+ st::msgDateSpace + st::msgDateFont->width(time) + padding.right();
		const auto bubble = QRect(x + inner - width, y + int((1. - fade) * S(10)), width, BubbleHeight());
		p.setOpacity(fade);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgOutBg);
		p.drawRoundedRect(bubble, st::msgRadius, st::msgRadius);
		const auto baseline = bubble.y() + padding.top() + normal->ascent;
		p.setPen(st::historyTextOutFg);
		p.setFont(normal);
		p.drawText(bubble.x() + padding.left(), baseline, head);
		p.setFont(bold);
		p.drawText(bubble.x() + padding.left() + normal->width(head), baseline, word);
		p.setFont(st::msgDateFont);
		p.setPen(st::msgOutDateFg);
		p.drawText(
			bubble.right() + 1 - padding.right() - st::msgDateFont->width(time),
			bubble.bottom() + 1 - padding.bottom() - st::msgDateFont->descent,
			time);
		p.setOpacity(1.);
	}

	// The field: what is typed so far, the keys that send it.
	const auto field = QRect(canvas.x() + S(10), canvas.bottom() + 1 - S(12) - S(40), canvas.width() - 2 * S(10), S(40));
	const auto text = PaintComposeField(p, field);
	const auto baseline = text.y() + (text.height() - normal->height) / 2 + normal->ascent;
	auto caret = text.x();
	if (!typed) {
		p.setFont(normal);
		p.setPen(st::windowSubTextFg);
		p.drawText(text.x(), baseline, u"Message"_q);
	} else {
		const auto shown = capitalized(raw.left(typed));
		const auto closed = (typed == int(raw.size()));
		// Highlighted as typed: markers faint, the word bold, once closed.
		const auto formatted = FormatAsYouType() && closed;
		const auto star = shown.indexOf(u'*');
		struct Run { QString text; bool bold = false; bool marker = false; };
		auto runs = std::vector<Run>();
		if (formatted) {
			runs.push_back({ shown.left(star) });
			runs.push_back({ u"*"_q, false, true });
			runs.push_back({ shown.mid(star + 1, shown.size() - star - 2), true });
			runs.push_back({ u"*"_q, false, true });
		} else {
			runs.push_back({ shown });
		}
		for (const auto &run : runs) {
			const auto &font = run.bold ? bold : normal;
			p.setFont(font);
			p.setPen(run.marker ? st::windowSubTextFg : st::historyComposeField.textFg);
			p.drawText(caret, baseline, run.text);
			caret += font->width(run.text);
		}
		const auto keys = SendWithEnter()
			? std::vector<QString>{ u"Enter"_q }
			: std::vector<QString>{ u"Ctrl"_q, u"Enter"_q };
		const auto pressed = (now >= sentAt - 260);
		PaintKeys(p, text.right() + 1 - KeysWidth(keys), field.center().y(), keys, pressed);
	}
	if (!sent && ((now / 530) % 2 == 0 || (typed > 0 && now < typingEnd))) {
		p.fillRect(QRect(caret + S(1), baseline - normal->ascent, std::max(S(1), 1), normal->height), st::historyComposeField.textFg);
	}
}

namespace {

// The "Reply to" bar over the field: its two lines and their margins.
[[nodiscard]] int ReplyBarHeight() {
	return S(4) + st::semiboldFont->height + st::normalFont->height + S(4);
}

} // namespace

DoubleClickPreview::DoubleClickPreview(QWidget *parent)
: LoopingPreview(parent, 3600, 2000) {
	resize(S(kWidth), S(14) + BubbleHeight() + S(4) + st::msgReactionHeight + S(8) + ReplyBarHeight() + S(40) + S(12) + S(8));
}

void DoubleClickPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	PaintCanvas(p, canvas);
	const auto now = phase();
	const auto action = DoubleClickAction(); // 0 nothing, 1 reply, 2 react
	const auto x = canvas.x() + S(14);
	const auto top = canvas.y() + S(14);
	const auto quoted = u"Are we still on for lunch?"_q;
	const auto bubble = PaintBubble(p, x, top, canvas.width() - 2 * S(14) - S(40), false, quoted, Now());

	constexpr auto kFirstClick = 700;
	constexpr auto kSecondClick = 860;
	constexpr auto kResult = 960;
	constexpr auto kFadeOut = 3250;
	const auto result = std::clamp((now - kResult) / 200., 0., 1.)
		* (1. - std::clamp((now - kFadeOut) / 300., 0., 1.));

	// The answer: a heart under the message, or a reply over the field.
	if (action == 2 && result > 0.) {
		const auto height = st::msgReactionHeight;
		const auto size = st::msgReactionSize;
		const auto pill = QRect(bubble.x(), bubble.bottom() + 1 + S(4), size + 2 * S(8), height);
		const auto pop = 0.6 + 0.4 * std::min(1., result * 1.15);
		p.save();
		p.translate(pill.center());
		p.scale(pop, pop);
		p.translate(-pill.center());
		p.setOpacity(result);
		auto bg = st::msgFileInBg->c;
		bg.setAlphaF(0.12);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(pill, height / 2., height / 2.);
		if (const auto heart = Ui::Emoji::Find(u"\u2764\uFE0F"_q)) {
			Ui::Whatagram::DrawEmoji(p, heart, size, pill.x() + (pill.width() - size) / 2, pill.y() + (height - size) / 2);
		}
		p.restore();
	}
	const auto field = QRect(canvas.x() + S(10), canvas.bottom() + 1 - S(12) - S(40), canvas.width() - 2 * S(10), S(40));
	if (action == 1 && result > 0.) {
		p.setOpacity(result);
		const auto bar = QRect(field.x(), field.y() - S(4) - ReplyBarHeight(), field.width(), ReplyBarHeight());
		const auto &icon = st::historyReplyIcon;
		icon.paint(p, bar.x() + S(10), bar.y() + (bar.height() - icon.height()) / 2, width());
		const auto left = bar.x() + S(10) + icon.width() + S(12);
		auto line = st::historyReplyIconFg->c;
		p.fillRect(QRect(left - S(6), bar.y() + S(4), S(2), bar.height() - S(8)), line);
		p.setFont(st::semiboldFont);
		p.setPen(st::historyReplyIconFg);
		p.drawText(left, bar.y() + S(4) + st::semiboldFont->ascent, u"Reply to Alex"_q);
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(left, bar.y() + S(4) + st::semiboldFont->height + st::normalFont->ascent, quoted);
		p.setOpacity(1.);
	}
	const auto text = PaintComposeField(p, field);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(text, Qt::AlignVCenter | Qt::AlignLeft, u"Message"_q);

	// The pointer comes to the message and clicks twice.
	const auto rest = QPointF(canvas.right() - S(30), canvas.y() + canvas.height() * 0.55);
	const auto target = QPointF(bubble.x() + bubble.width() * 0.6, bubble.center().y());
	const auto travel = std::clamp((now - 150) / 450., 0., 1.);
	const auto eased = 1. - std::pow(1. - travel, 3.);
	const auto leave = std::clamp((now - kFadeOut) / 300., 0., 1.);
	const auto tip = rest + (target - rest) * eased * (1. - leave);
	for (const auto click : { kFirstClick, kSecondClick }) {
		const auto t = (now - click) / 260.;
		if (t >= 0. && t <= 1.) {
			auto ring = st::windowActiveTextFg->c;
			ring.setAlphaF(0.5 * (1. - t));
			p.setPen(QPen(ring, S(2)));
			p.setBrush(Qt::NoBrush);
			const auto r = S(4) + t * S(12);
			p.drawEllipse(target, r, r);
		}
	}
	PaintPointer(p, tip);
}

CommunityTagPreview::CommunityTagPreview(QWidget *parent)
: RpWidget(parent) {
	resize(S(kWidth), st::dialogsRowHeight + 2 * S(8) + S(8));
	RepaintOnSettings(this);
}

void CommunityTagPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	auto clip = QPainterPath();
	clip.addRoundedRect(canvas, S(10), S(10));
	p.setClipPath(clip);
	p.fillRect(canvas, st::dialogsBg);
	const auto row = QRect(canvas.x(), canvas.y() + S(8), canvas.width(), st::dialogsRowHeight);
	const auto right = row.right() + 1 - st::dialogsPadding.right();
	auto textRight = right;
	if (CommunityTagsShown()) {
		// As the chat list draws it: right-aligned on the message line.
		const auto &font = st::dialogsCommunityTagFont;
		const auto label = u"Trail Club"_q;
		const auto w = font->width(label) + 2 * st::dialogsCommunityTagPadding;
		const auto h = font->height + 2;
		const auto rect = QRect(right - w, row.y() + st::dialogsTextTop + (st::dialogsDateFont->height - h) / 2, w, h);
		const auto color = st::dialogsCommunityTagFg->c;
		p.setPen(Qt::NoPen);
		p.setBrush(anim::with_alpha(color, .15));
		p.drawRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), h / 3., h / 3.);
		p.setFont(font);
		p.setPen(color);
		p.drawText(rect, Qt::AlignCenter, label);
		textRight = rect.x() - st::dialogsUnreadPadding;
	}
	PaintChatRow(p, row, u"preview-hikes"_q, u"Weekend hikes"_q, u"Sam: Meet at the trailhead at eight"_q, Now(), textRight);
}

DeletedMessagePreview::DeletedMessagePreview(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
	resize(S(kWidth), 2 * BubbleHeight() + st::msgMargin.top() + st::msgMargin.bottom() + 2 * S(14) + S(8));
	SettingsChanges() | rpl::on_next([=] {
		// A new choice starts hidden or folded again.
		if (_shownOption != KeepDeleted()) {
			_unfolded = false;
		}
		update();
	}, lifetime());
}

QRect DeletedMessagePreview::deletedRect() const {
	const auto canvas = Canvas(this);
	const auto top = canvas.y() + S(14) + BubbleHeight() + st::msgMargin.top() + st::msgMargin.bottom();
	return QRect(canvas.x() + S(14), top, canvas.width() - 2 * S(14) - S(40), BubbleHeight());
}

void DeletedMessagePreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto canvas = Canvas(this);
	PaintCanvas(p, canvas);
	const auto option = KeepDeleted();
	_shownOption = option;
	const auto time = Now();
	const auto area = deletedRect();
	PaintBubble(p, area.x(), canvas.y() + S(14), area.width(), false, u"Are we still on for lunch?"_q, time);

	const auto text = u"Sorry, something came up"_q;
	const auto deletedTime = u"deleted "_q + time;
	const auto attention = st::attentionButtonFg->c;
	const auto showKept = [&] {
		PaintBubble(p, area.x(), area.y(), area.width(), false, text, deletedTime, st::normalFont, std::nullopt, attention);
	};
	switch (option) {
	case 0: {
		// Removed: WhatsApp's "This message was deleted".
		const auto &font = st::normalFont->italic();
		const auto ink = st::msgInDateFg->c;
		const auto skip = font->ascent + S(6);
		const auto bubble = PaintBubble(p, area.x(), area.y(), area.width(), false, u"This message was deleted"_q, time, font, ink, std::nullopt, skip);
		auto hq = PainterHighQualityEnabler(p);
		const auto side = double(font->ascent) * 0.9;
		const auto mark = QRectF(
			bubble.x() + st::msgPadding.left() + 0.75,
			bubble.y() + st::msgPadding.top() + (font->height - side) / 2.,
			side,
			side);
		p.setPen(QPen(ink, 1.4, Qt::SolidLine, Qt::RoundCap));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(mark);
		const auto c = mark.center();
		const auto d = side * 0.5 * 0.7071;
		p.drawLine(QPointF(c.x() - d, c.y() - d), QPointF(c.x() + d, c.y() + d));
	} break;
	case 1: showKept(); break;
	case 2: {
		if (_over) {
			showKept();
			break;
		}
		// Hidden: the bubble's shape with a note until pointed at.
		const auto width = std::min(
			st::msgPadding.left() + st::normalFont->width(text) + st::msgDateSpace
				+ st::msgDateFont->width(deletedTime) + st::msgPadding.right(),
			area.width());
		const auto rect = QRect(area.x(), area.y(), width, area.height());
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgInBg);
		p.drawRoundedRect(rect, st::msgRadius, st::msgRadius);
		p.setFont(st::msgDateFont);
		p.setPen(attention);
		p.drawText(rect, Qt::AlignCenter, st::msgDateFont->elided(u"Deleted by Alex \u00B7 point to show"_q, rect.width() - S(12)));
	} break;
	case 3: {
		if (_unfolded) {
			showKept();
			break;
		}
		// Folded: one line in the middle, as a chat's notices.
		const auto label = u"Deleted by Alex \u00B7 click to show"_q;
		const auto &font = st::msgServiceFont;
		const auto &padding = st::msgServicePadding;
		const auto w = font->width(label) + padding.left() + padding.right();
		const auto h = font->height + padding.top() + padding.bottom();
		const auto pill = QRect(canvas.x() + (canvas.width() - w) / 2, area.y() + (area.height() - h) / 2, w, h);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgServiceBg);
		p.drawRoundedRect(pill, h / 2., h / 2.);
		p.setFont(font);
		p.setPen(st::msgServiceFg);
		p.drawText(pill, Qt::AlignCenter, label);
	} break;
	}
}

void DeletedMessagePreview::mouseMoveEvent(QMouseEvent *e) {
	const auto over = deletedRect().contains(e->pos());
	const auto clickable = (KeepDeleted() == 3 && !_unfolded);
	setCursor(over && clickable ? style::cur_pointer : style::cur_default);
	if (_over != over) {
		_over = over;
		update();
	}
}

void DeletedMessagePreview::mousePressEvent(QMouseEvent *e) {
	if (KeepDeleted() == 3 && deletedRect().contains(e->pos())) {
		_unfolded = !_unfolded;
		update();
	}
}

void DeletedMessagePreview::leaveEventHook(QEvent *e) {
	if (_over) {
		_over = false;
		update();
	}
}

ArchivePlacementPreview::ArchivePlacementPreview(QWidget *parent)
: RpWidget(parent) {
	resize(S(kWidth), S(48) + st::dialogsRowHeight * 2 + S(8));
	RepaintOnSettings(this);
}

void ArchivePlacementPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	auto clip = QPainterPath();
	clip.addRoundedRect(canvas, S(10), S(10));
	p.setClipPath(clip);
	p.fillRect(canvas, st::dialogsBg);
	const auto place = ArchiveDisplay();
	const auto accent = st::dialogsBgActive->c;

	// The top bar: menu, search field, and the archive button beside it.
	const auto barHeight = S(44);
	const auto menu = QRect(canvas.x() + S(8), canvas.y() + (barHeight - S(28)) / 2, S(28), S(28));
	auto ink = st::menuIconFg->c;
	if (place == ArchivePlace::MainMenu) {
		auto bg = accent;
		bg.setAlphaF(0.16);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(menu, S(6), S(6));
		ink = accent;
	}
	p.setPen(QPen(ink, S(1) * 1.6, Qt::SolidLine, Qt::RoundCap));
	for (auto i = -1; i != 2; ++i) {
		const auto y = menu.center().y() + i * S(5);
		p.drawLine(QPointF(menu.x() + S(8), y), QPointF(menu.right() - S(7), y));
	}
	const auto button = (place == ArchivePlace::TopButton)
		? QRect(canvas.right() + 1 - S(8) - S(28), menu.y(), S(28), S(28))
		: QRect();
	const auto searchLeft = menu.right() + 1 + S(8);
	const auto searchRight = button.isEmpty() ? (canvas.right() + 1 - S(10)) : (button.x() - S(8));
	const auto search = QRect(searchLeft, canvas.y() + (barHeight - S(30)) / 2, searchRight - searchLeft, S(30));
	p.setPen(Qt::NoPen);
	p.setBrush(st::filterInputInactiveBg);
	p.drawRoundedRect(search, search.height() / 2., search.height() / 2.);
	p.setFont(st::normalFont);
	p.setPen(st::dialogsTextFg);
	p.drawText(search.adjusted(S(14), 0, 0, 0), Qt::AlignVCenter | Qt::AlignLeft, u"Search"_q);
	if (!button.isEmpty()) {
		auto bg = accent;
		bg.setAlphaF(0.16);
		p.setPen(Qt::NoPen);
		p.setBrush(bg);
		p.drawRoundedRect(button, S(6), S(6));
		st::menuIconArchive.paint(
			p,
			button.x() + (button.width() - st::menuIconArchive.width()) / 2,
			button.y() + (button.height() - st::menuIconArchive.height()) / 2,
			width());
	}

	// The list: the archive's row first, when it is in the list.
	auto top = canvas.y() + barHeight;
	const auto &padding = st::dialogsPadding;
	if (place == ArchivePlace::List) {
		const auto size = st::dialogsPhotoSize;
		p.setPen(Qt::NoPen);
		p.setBrush(st::historyPeerArchiveUserpicBg);
		p.drawEllipse(canvas.x() + padding.left(), top + padding.top(), size, size);
		st::dialogsArchiveUserpic.paint(
			p,
			canvas.x() + padding.left() + (size - st::dialogsArchiveUserpic.width()) / 2,
			top + padding.top() + (size - st::dialogsArchiveUserpic.height()) / 2,
			width());
		p.setFont(st::dialogsNameFont);
		p.setPen(st::dialogsArchiveFg);
		p.drawText(canvas.x() + st::dialogsNameLeft, top + st::dialogsNameTop + st::dialogsNameFont->ascent, u"Archived chats"_q);
		p.setFont(st::dialogsDateFont);
		p.setPen(st::dialogsTextFg);
		p.drawText(canvas.x() + st::dialogsNameLeft, top + st::dialogsTextTop + st::dialogsDateFont->ascent, u"Sam, Family, Book club"_q);
		top += st::dialogsRowHeight;
	} else if (place == ArchivePlace::Collapsed || place == ArchivePlace::Compact) {
		const auto height = S(36);
		const auto icon = (place == ArchivePlace::Compact);
		if (icon) {
			const auto &glyph = st::dialogsArchiveCollapsedIcon;
			glyph.paint(
				p,
				canvas.x() + padding.left() + (st::dialogsPhotoSize - glyph.width()) / 2,
				top + (height - glyph.height()) / 2,
				width());
		}
		const auto left = canvas.x() + (icon ? st::dialogsNameLeft : (padding.left() + S(12)));
		p.setFont(st::dialogsNameFont);
		p.setPen(st::dialogsArchiveFg);
		p.drawText(QRect(left, top, canvas.right() - left, height), Qt::AlignVCenter | Qt::AlignLeft, u"Archived chats"_q);
		top += height;
	}
	PaintChatRow(p, QRect(canvas.x(), top, canvas.width(), st::dialogsRowHeight), u"preview-alex"_q, u"Alex"_q, u"Are we still on for lunch?"_q, Now());
	top += st::dialogsRowHeight;
	PaintChatRow(p, QRect(canvas.x(), top, canvas.width(), st::dialogsRowHeight), u"preview-jordan"_q, u"Jordan"_q, u"See you tomorrow"_q, Now());

	if (place == ArchivePlace::MainMenu) {
		// The menu, open, with the archive among its items.
		const auto label = u"Archived chats"_q;
		const auto &icon = st::menuIconArchive;
		const auto w = S(12) + icon.width() + S(10) + st::normalFont->width(label) + S(16);
		const auto h = S(36);
		const auto card = QRect(menu.x(), menu.bottom() + 1 + S(4), w, h);
		p.setPen(QPen(st::windowBgOver, 1.));
		p.setBrush(st::windowBg);
		p.drawRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), S(6), S(6));
		icon.paint(p, card.x() + S(12), card.y() + (h - icon.height()) / 2, width());
		p.setFont(st::normalFont);
		p.setPen(st::windowFg);
		p.drawText(
			QRect(card.x() + S(12) + icon.width() + S(10), card.y(), w, h),
			Qt::AlignVCenter | Qt::AlignLeft,
			label);
	}
}

MissingMediaPreview::MissingMediaPreview(QWidget *parent)
: RpWidget(parent) {
	resize(S(kWidth), S(120) + 2 * S(14) + S(8));
	RepaintOnSettings(this);
}

void MissingMediaPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto canvas = Canvas(this);
	PaintCanvas(p, canvas);
	const auto fg = st::msgInDateFg->c;
	auto faint = fg;
	faint.setAlpha(24);
	const auto x = canvas.x() + S(14);
	const auto time = Now();
	if (CompactMissingMedia()) {
		// One short line in its bubble, the time after it, under the
		// message that came with it.
		const auto &padding = st::msgPadding;
		const auto lineHeight = st::msgMissingHeight;
		const auto timeWidth = st::msgDateFont->width(time);
		const auto lineRoom = canvas.width() - 2 * S(14) - padding.left() - padding.right() - st::msgDateSpace - timeWidth;
		// The same said shorter where the full text would be cut.
		const auto full = u"Photo no longer on your phone"_q;
		const auto labelRoom = std::max(lineRoom - lineHeight - S(12), 0);
		const auto label = (st::msgFileInfoFont->width(full) <= labelRoom)
			? full
			: st::msgFileInfoFont->elided(u"Not on your phone"_q, labelRoom);
		const auto lineWidth = lineHeight + st::msgFileInfoFont->width(label) + S(12);
		const auto bubbleHeight = lineHeight + padding.top() + padding.bottom();
		const auto gap = st::msgMargin.bottom() + st::msgMarginTopAttached;
		auto y = canvas.y() + (canvas.height() - BubbleHeight() - gap - bubbleHeight) / 2;
		PaintBubble(p, x, y, canvas.width() - 2 * S(14) - S(40), false, u"The view from the top!"_q, time);
		y += BubbleHeight() + gap;
		const auto bubble = QRect(
			x,
			y,
			padding.left() + lineWidth + st::msgDateSpace + timeWidth + padding.right(),
			bubbleHeight);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgInBg);
		p.drawRoundedRect(bubble, st::msgRadius, st::msgRadius);
		const auto rect = QRect(bubble.x() + padding.left(), bubble.y() + padding.top(), lineWidth, lineHeight);
		p.setBrush(faint);
		p.drawRoundedRect(rect, st::msgMediaRadius, st::msgMediaRadius);
		const auto icon = QRect(rect.x(), rect.y(), rect.height(), rect.height());
		Ui::Whatagram::PaintMediaUnavailable(p, icon, QImage(), fg);
		p.setFont(st::msgFileInfoFont);
		p.setPen(fg);
		p.drawText(QRect(icon.right() + 1, rect.y(), rect.right() - icon.right(), rect.height()), Qt::AlignVCenter | Qt::AlignLeft, label);
		p.setFont(st::msgDateFont);
		p.drawText(
			bubble.right() + 1 - padding.right() - timeWidth,
			bubble.bottom() + 1 - padding.bottom() - st::msgDateFont->descent,
			time);
		return;
	}
	// The photo's full box, empty, its time over it.
	const auto media = QRect(x, canvas.y() + S(14), S(220), canvas.height() - 2 * S(14));
	auto path = QPainterPath();
	path.addRoundedRect(media, st::msgRadius, st::msgRadius);
	p.fillPath(path, st::msgInBg);
	p.fillPath(path, faint);
	Ui::Whatagram::PaintMediaUnavailable(p, media, QImage(), fg);
	p.setFont(st::msgDateFont);
	p.setPen(fg);
	p.drawText(
		media.right() + 1 - S(10) - st::msgDateFont->width(time),
		media.bottom() + 1 - S(8) - st::msgDateFont->descent,
		time);
}

BadgeCounterPreview::BadgeCounterPreview(
	QWidget *parent,
	std::function<std::pair<int, bool>()> unread)
: RpWidget(parent)
, _unread(std::move(unread)) {
	resize(S(kWidth), S(104));
	RepaintOnSettings(this);
	// The count moves on while the page is open.
	auto timer = new QTimer(this);
	timer->callOnTimeout(this, [=] { update(); });
	timer->start(5000);
}

void BadgeCounterPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	auto [count, muted] = _unread ? _unread() : std::pair{ 0, false };
	if (count <= 0) {
		// Nothing unread now: a few, so the settings still show.
		count = 3;
		muted = false;
	}
	const auto canvas = Canvas(this);
	auto clip = QPainterPath();
	clip.addRoundedRect(canvas, S(10), S(10));
	p.setClipPath(clip);
	p.fillRect(canvas, st::windowBgOver);

	// The window's title bar.
	const auto titleHeight = S(32);
	const auto window = QRect(canvas.x() + S(16), canvas.y() + S(12), canvas.width() - 2 * S(16), titleHeight);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBg);
	p.drawRoundedRect(window.adjusted(0, 0, 0, S(12)), S(6), S(6));
	const auto ratio = devicePixelRatioF();
	const auto small = S(16);
	const auto appIcon = AppIcon().pixmap(QSize(small, small), ratio);
	p.drawPixmap(QRect(window.x() + S(10), window.y() + (titleHeight - small) / 2, small, small), appIcon);
	p.setFont(st::normalFont);
	p.setPen(st::windowFg);
	const auto title = TitleCounter() ? u"Whatagram (%1)"_q.arg(count) : u"Whatagram"_q;
	p.drawText(
		QRect(window.x() + S(10) + small + S(8), window.y(), window.width(), titleHeight),
		Qt::AlignVCenter | Qt::AlignLeft,
		title);
	auto controls = st::windowFg->c;
	controls.setAlphaF(0.55);
	p.setPen(QPen(controls, 1.));
	const auto cy = window.y() + titleHeight / 2;
	const auto cx = window.right() + 1 - S(14);
	p.drawLine(cx - S(4), cy - S(4), cx + S(4), cy + S(4));
	p.drawLine(cx - S(4), cy + S(4), cx + S(4), cy - S(4));
	p.drawRect(QRectF(cx - S(30) - S(4), cy - S(4), S(8), S(8)));
	p.drawLine(cx - S(60) - S(4), cy, cx - S(60) + S(4), cy);

	// The taskbar, with Whatagram's button in the middle.
	const auto barHeight = S(40);
	const auto bar = QRect(canvas.x(), canvas.bottom() + 1 - barHeight, canvas.width(), barHeight);
	auto barBg = st::windowFg->c;
	barBg.setAlphaF(0.07);
	p.fillRect(bar, barBg);
	auto line = st::windowFg->c;
	line.setAlphaF(0.10);
	p.fillRect(QRect(bar.x(), bar.y(), bar.width(), 1), line);
	const auto size = S(24);
	const auto icon = QRect(bar.x() + (bar.width() - size) / 2, bar.y() + (barHeight - size) / 2, size, size);
	auto hover = st::windowFg->c;
	hover.setAlphaF(0.08);
	p.setPen(Qt::NoPen);
	p.setBrush(hover);
	p.drawRoundedRect(icon.marginsAdded({ S(6), S(4), S(6), S(4) }), S(4), S(4));
	p.drawPixmap(icon, AppIcon().pixmap(QSize(size, size), ratio));
	// Windows' running indicator under the button.
	p.setBrush(st::windowSubTextFg);
	p.drawRoundedRect(QRect(icon.center().x() - S(3), bar.bottom() - S(4), S(6), S(3)), S(1), S(1));
	if (TaskbarCounter()) {
		const auto badgeSize = S(16);
		auto badge = TaskbarBadge(count, int(std::ceil(badgeSize * ratio)), muted);
		badge.setDevicePixelRatio(ratio);
		const auto badgeTop = TaskbarBadgeOnTop()
			? (icon.y() - S(7))
			: (icon.bottom() + 1 - badgeSize + S(3));
		p.drawImage(QRect(icon.right() + 1 - badgeSize + S(6), badgeTop, badgeSize, badgeSize), badge);
	}
}

} // namespace Window
