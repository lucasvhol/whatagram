// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtWidgets/QTextEdit>
#include <array>
#include <optional>
#include <QtCore/QRegularExpression>
#include "ui/system_emoji.h"
#include <QtCore/QScopedValueRollback>
#include <QtWidgets/QTextEdit>
#include <QtGui/QSyntaxHighlighter>
#include <QtGui/QTextBlock>
#include <QtGui/QFontDatabase>
#include "history/history_widget.h"

#include "history/auto_capitalize.h"
#include "history/draft_highlighter.h"
#include "history/message_people.h"
#include <QtGui/QGuiApplication>
#include <QtGui/QInputMethod>

#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include "history/schedule_box.h"

#include "history/history_inner.h"
#include "media/playback.h"
#include "media/audio_output.h"
#include "media/audio_player.h"
#include "media/player_bar.h"
#include "window/poll_box.h"
#include "window/communities_data.h"
#include "window/communities_layout.h"
#include "window/communities_list.h"
#include "window/event_box.h"
#include "window/forward_box.h"
#include "window/confirm_box.h"
#include "window/group_boxes.h"
#include "window/translation.h"
#include "history/chat_search_bar.h"
#include "ui/wa_markup.h"
#include "ui/basic_click_handlers.h"
#include "window/settings_box.h"
#include "window/feedback.h"
#include "window/sound.h"
#include "window/background.h"
#include "window/message_info_box.h"
#include "history/emoji_panel.h"
#include "history/send_files.h"
#include "history/send_files_box.h"
#include <QtCore/QMimeData>
#include <QtWidgets/QFileDialog>
#include "ui/widgets/inner_dropdown.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/text_match.h"
#include "ui/ui_utility.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_item_base.h"
#include <QtWidgets/QToolTip>
#include "ui/qt_object_factory.h"
#include "ui/toast/toast.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QLocale>
#include <QtGui/QClipboard>
#include "ui/text/text_entity.h"
#include <QtCore/QMimeDatabase>
#include <QtCore/QStandardPaths>
#include <QtCore/QFileInfo>
#include <QtGui/QDesktopServices>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include "history/voice_recorder.h"
#include <QtCore/QUrl>
#include <QtGui/QGuiApplication>
#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kPage = 60;
// A chat keeps this many messages loaded; the rest is read again when the
// user scrolls there. Every change lays all loaded ones out.
constexpr auto kLoadedLimit = 600;
constexpr auto kReloadLimit = 4 * kPage;
// How long the window waits for a page before going on without it, ms: a
// chat just opened would show empty first; more to scroll to is out of view.
constexpr auto kOpenWait = 30;
constexpr auto kScrollWait = 8;
constexpr auto kComposingTimeout = 5000;
constexpr auto kTypingShownFor = 6000;
// "last seen N minutes ago" changes every minute.
constexpr auto kPresenceRefresh = 60 * 1000;

// tdesktop's wording (Data::OnlineText): relative within the hour, then
// "today/yesterday at", then a date.
QString LastSeenText(int64_t lastSeen) {
	if (lastSeen <= 0) {
		return u"last seen recently"_q;
	}
	const auto when = QDateTime::fromSecsSinceEpoch(lastSeen);
	const auto now = QDateTime::currentDateTime();
	const auto minutes = when.secsTo(now) / 60;
	if (minutes < 1) {
		return u"last seen just now"_q;
	} else if (minutes < 60) {
		return (minutes == 1)
			? u"last seen 1 minute ago"_q
			: u"last seen %1 minutes ago"_q.arg(minutes);
	}
	const auto time = QLocale().toString(when.time(), QLocale::ShortFormat);
	const auto days = when.date().daysTo(now.date());
	if (days == 0) {
		return u"last seen today at %1"_q.arg(time);
	} else if (days == 1) {
		return u"last seen yesterday at %1"_q.arg(time);
	}
	return u"last seen %1"_q.arg(
		QLocale().toString(when.date(), QLocale::ShortFormat));
}

// WhatsApp's limits: edits within 15 minutes, deletes for everyone
// within about 2 days (the server has the final word).
constexpr auto kEditWindow = 15 * 60;
constexpr auto kRevokeWindow = 2 * 24 * 3600;

// Ours, sent, and recent enough.
bool CanDeleteForEveryone(const Bridge::Message &message) {
	return message.fromMe
		&& message.kind != Bridge::Kind::Revoked
		&& message.status > Bridge::Status::Pending
		&& QDateTime::currentSecsSinceEpoch() - message.ts < kRevokeWindow;
}

const auto kQuickReactions = std::array{
	u"\U0001F44D"_q, // thumbs up
	u"\u2764\uFE0F"_q, // red heart
	u"\U0001F602"_q, // tears of joy
	u"\U0001F62E"_q, // open mouth
	u"\U0001F622"_q, // crying
	u"\U0001F64F"_q, // folded hands
};

struct ParsedLinkHeader {
	QString domain;
	QString path;
	QString copyText;
	bool isPhone = false;
};

[[nodiscard]] ParsedLinkHeader ParseLinkHeader(const QString &link) {
	if (link.startsWith(Ui::Whatagram::kPhoneScheme)) {
		const auto digits = link.mid(Ui::Whatagram::kPhoneScheme.size());
		return { u"+"_q + digits, QString(), u"+"_q + digits, true };
	}
	if (link.startsWith(u"mailto:"_q)) {
		const auto addr = link.mid(7);
		return { addr, QString(), addr, false };
	}
	const auto url = QUrl(link);
	const auto host = url.host();
	if (host.isEmpty()) {
		return { link, QString(), link, false };
	}
	auto rest = url.path();
	if (url.hasQuery()) {
		rest += u"?"_q + url.query();
	}
	if (url.hasFragment()) {
		rest += u"#"_q + url.fragment();
	}
	if (rest.startsWith(u'/')) {
		rest = rest.mid(1);
	}
	return { host, rest, link, false };
}

class LinkHeaderItem final : public Ui::Menu::ItemBase {
public:
	LinkHeaderItem(
		not_null<Ui::Menu::Menu*> menu,
		ParsedLinkHeader info,
		Fn<void()> onOpen,
		Fn<void()> onCopy)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get()))
	, _info(std::move(info))
	, _onOpen(std::move(onOpen))
	, _onCopy(std::move(onCopy)) {
		enableMouseSelecting();
		setMouseTracking(true);
		const auto domainW = st::semiboldFont->width(_info.domain);
		const auto pathW = _info.path.isEmpty() ? 0 : st::normalFont->width(_info.path);
		const auto textW = std::max(domainW, pathW);
		const auto desired = _st.itemPadding.left()
			+ textW
			+ kGap
			+ 2 * kBtnSize
			+ kBtnGap
			+ _st.itemPadding.right();
		setMinWidth(std::clamp(desired, 220, 300));
		fitToMenuWidth();
		connect(_action, &QAction::triggered, [=] {
			if (_focusPart == Part::Copy) {
				_onCopy();
			} else {
				_onOpen();
			}
		});
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return true;
	}
	QString accessibilityName() override {
		return _info.path.isEmpty()
			? _info.domain
			: (_info.domain + u" "_q + _info.path);
	}
	void handleKeyPress(not_null<QKeyEvent*> e) override {
		if (e->key() == Qt::Key_Right || e->key() == Qt::Key_Left) {
			_focusPart = (_focusPart == Part::Copy) ? Part::Open : Part::Copy;
			update();
			e->accept();
			return;
		}
		if (e->key() == Qt::Key_Return
			|| e->key() == Qt::Key_Enter
			|| e->key() == Qt::Key_Space) {
			_action->trigger();
			e->accept();
			return;
		}
		ItemBase::handleKeyPress(e);
	}

protected:
	int contentHeight() const override {
		return _info.path.isEmpty() ? 40 : 48;
	}
	void mouseMoveEvent(QMouseEvent *e) override {
		const auto part = partAt(e->pos());
		if (_overPart != part) {
			_overPart = part;
			update();
		}
		if (part == Part::Copy) {
			QToolTip::showText(
				e->globalPosition().toPoint(),
				_info.isPhone ? u"Copy phone number"_q : u"Copy link"_q,
				this);
		} else if (part == Part::Open) {
			QToolTip::showText(
				e->globalPosition().toPoint(),
				_info.isPhone ? u"Message contact"_q : u"Open link"_q,
				this);
		} else {
			QToolTip::hideText();
		}
		ItemBase::mouseMoveEvent(e);
	}
	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			const auto part = partAt(e->pos());
			_focusPart = (part == Part::Copy) ? Part::Copy : Part::Open;
		}
		ItemBase::mousePressEvent(e);
	}
	void leaveEventHook(QEvent *e) override {
		_overPart = Part::None;
		QToolTip::hideText();
		update();
		ItemBase::leaveEventHook(e);
	}

private:
	enum class Part { None, Row, Copy, Open };
	static constexpr auto kBtnSize = 28;
	static constexpr auto kBtnGap = 4;
	static constexpr auto kGap = 8;

	[[nodiscard]] QRect openRect() const {
		const auto x = width() - _st.itemPadding.right() - kBtnSize;
		const auto y = (height() - kBtnSize) / 2;
		return QRect(x, y, kBtnSize, kBtnSize);
	}
	[[nodiscard]] QRect copyRect() const {
		const auto o = openRect();
		return QRect(o.x() - kBtnGap - kBtnSize, o.y(), kBtnSize, kBtnSize);
	}
	[[nodiscard]] Part partAt(QPoint pos) const {
		if (copyRect().contains(pos)) {
			return Part::Copy;
		}
		if (openRect().contains(pos)) {
			return Part::Open;
		}
		return rect().contains(pos) ? Part::Row : Part::None;
	}
	void paint() {
		auto p = QPainter(this);
		const auto selected = isSelected();
		p.fillRect(rect(), selected ? _st.itemBgOver : _st.itemBg);
		paintRipple(p, 0, 0);

		const auto &icon = _info.isPhone ? st::menuIconPhone : st::menuIconLink;
		icon.paint(
			p,
			_st.itemIconPosition.x(),
			(height() - icon.height()) / 2,
			width());

		const auto copyR = copyRect();
		const auto openR = openRect();
		const auto copyActive = (_overPart == Part::Copy)
			|| (selected && _focusPart == Part::Copy);
		const auto openActive = (_overPart == Part::Open)
			|| (selected && _focusPart == Part::Open);
		if (copyActive) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(copyR);
		}
		if (openActive) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(openR);
		}

		// Copy icon inside copyR.
		const auto &copyIcon = st::menuIconCopy;
		copyIcon.paint(
			p,
			copyR.x() + (copyR.width() - copyIcon.width()) / 2,
			copyR.y() + (copyR.height() - copyIcon.height()) / 2,
			width());

		// Crisp external-link arrow (↗) inside openR.
		{
			auto hq = PainterHighQualityEnabler(p);
			auto pen = QPen(
				openActive ? st::menuIconFgOver : st::menuIconFg,
				1.6,
				Qt::SolidLine,
				Qt::RoundCap,
				Qt::RoundJoin);
			p.setPen(pen);
			const auto cx = openR.center().x() + 0.5;
			const auto cy = openR.center().y() + 0.5;
			const auto r = 4.5;
			p.drawLine(QPointF(cx - r, cy + r), QPointF(cx + r, cy - r));
			p.drawLine(QPointF(cx - 1., cy - r), QPointF(cx + r, cy - r));
			p.drawLine(QPointF(cx + r, cy - r), QPointF(cx + r, cy + 1.));
		}

		const auto textLeft = _st.itemPadding.left();
		const auto avail = std::max(copyR.x() - kGap - textLeft, 0);
		if (_info.path.isEmpty()) {
			const auto y = (height() - st::semiboldFont->height) / 2;
			p.setFont(st::semiboldFont);
			p.setPen(selected ? _st.itemFgOver : _st.itemFg);
			p.drawText(
				textLeft,
				y + st::semiboldFont->ascent,
				st::semiboldFont->elided(_info.domain, avail));
		} else {
			const auto totalH = st::semiboldFont->height + st::normalFont->height;
			const auto top = (height() - totalH) / 2;
			p.setFont(st::semiboldFont);
			p.setPen(selected ? _st.itemFgOver : _st.itemFg);
			p.drawText(
				textLeft,
				top + st::semiboldFont->ascent,
				st::semiboldFont->elided(_info.domain, avail));
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				textLeft,
				top + st::semiboldFont->height + st::normalFont->ascent,
				st::normalFont->elided(_info.path, avail));
		}
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	ParsedLinkHeader _info;
	Fn<void()> _onOpen;
	Fn<void()> _onCopy;
	Part _overPart = Part::None;
	Part _focusPart = Part::Open;
};

not_null<QAction*> AddAttentionAction(
		not_null<Ui::PopupMenu*> menu,
		const QString &text,
		Fn<void()> callback,
		const style::icon *icon,
		bool hasSubmenu = false) {
	const auto action = Ui::CreateChild<QAction>(menu->menu().get());
	action->setText(text);
	if (!hasSubmenu && callback) {
		QObject::connect(action, &QAction::triggered, std::move(callback));
	}
	auto item = base::make_unique_q<Ui::Menu::Action>(
		menu->menu(),
		st::menuWithIconsAttention,
		action,
		icon,
		icon);
	return menu->addAction(std::move(item));
}

// The row of quick reactions at the top of a message's context menu
// (tdesktop shows a strip like this above the menu).
class QuickReactions final : public Ui::Menu::ItemBase {
public:
	QuickReactions(
		not_null<Ui::Menu::Menu*> menu,
		QString mine,
		Fn<void(QString)> chosen,
		Fn<void()> more)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get()))
	, _mine(std::move(mine)) {
		const auto &padding = st::historyQuickReactionPadding;
		setMinWidth(padding.left()
			+ cells() * st::historyQuickReactionSize
			+ padding.right());
		fitToMenuWidth();
		setMouseTracking(true);
		connect(_action, &QAction::triggered, [=] {
			if (_pressed == int(kQuickReactions.size())) {
				more();
			} else if (_pressed >= 0) {
				chosen(kQuickReactions[_pressed]);
			}
		});
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return true;
	}

protected:
	int contentHeight() const override {
		const auto &padding = st::historyQuickReactionPadding;
		return padding.top() + st::historyQuickReactionSize + padding.bottom();
	}
	void mouseMoveEvent(QMouseEvent *e) override {
		setOver(indexAt(e->pos()));
		ItemBase::mouseMoveEvent(e);
	}
	void mousePressEvent(QMouseEvent *e) override {
		_pressed = indexAt(e->pos());
		ItemBase::mousePressEvent(e);
	}
	void leaveEventHook(QEvent *e) override {
		setOver(-1);
		ItemBase::leaveEventHook(e);
	}

private:
	// The quick emoji, then "+" for any emoji (tdesktop's expand button).
	static int cells() {
		return int(kQuickReactions.size()) + 1;
	}
	int left() const {
		return (width() - cells() * st::historyQuickReactionSize) / 2;
	}
	int indexAt(QPoint point) const {
		const auto x = point.x() - left();
		const auto index = (x >= 0) ? (x / st::historyQuickReactionSize) : -1;
		return (index < cells()) ? index : -1;
	}
	void setOver(int index) {
		if (_over != index) {
			_over = index;
			update();
		}
	}
	void paint() {
		auto p = QPainter(this);
		// The menu's own background: one surface with the items below.
		p.fillRect(rect(), _st.itemBg);
		const auto shown = st::historyQuickReactionEmojiSize;
		const auto cell = st::historyQuickReactionSize;
		const auto top = st::historyQuickReactionPadding.top();
		for (auto i = 0; i != int(kQuickReactions.size()); ++i) {
			const auto rect = QRect(left() + i * cell, top, cell, cell);
			if (i == _over || kQuickReactions[i] == _mine) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush((kQuickReactions[i] == _mine) ? st::lightButtonBgOver : st::windowBgOver);
				p.drawEllipse(rect.marginsRemoved({ 2, 2, 2, 2 }));
			}
			if (const auto emoji = Ui::Emoji::Find(kQuickReactions[i])) {
				Ui::Whatagram::DrawEmoji(
					p,
					emoji,
					shown,
					rect.x() + (cell - shown) / 2,
					rect.y() + (cell - shown) / 2);
			}
		}
		// "+": a ~30 px circle with a plus.
		const auto rect = QRect(left() + int(kQuickReactions.size()) * cell, top, cell, cell);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush((_over == int(kQuickReactions.size())) ? st::windowBgActive : st::windowBgOver);
		p.drawEllipse(rect.marginsRemoved({ 4, 4, 4, 4 }));
		auto pen = QPen((_over == int(kQuickReactions.size())) ? st::windowFgActive : st::menuIconFg, 2.);
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		const auto c = QPointF(rect.center()) + QPointF(0.5, 0.5);
		const auto r = cell / 6.;
		p.drawLine(c + QPointF(-r, 0), c + QPointF(r, 0));
		p.drawLine(c + QPointF(0, -r), c + QPointF(0, r));
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	const QString _mine;
	int _over = -1;
	int _pressed = -1;
};

[[nodiscard]] QString FormatReceiptTime(int64_t ts) {
	const auto date = QDateTime::fromSecsSinceEpoch(ts);
	const auto today = QDate::currentDate();
	const auto time = Ui::Whatagram::MessageTime(ts);
	if (date.date() == today) {
		return time;
	} else if (date.date() == today.addDays(-1)) {
		return u"Yesterday "_q + time;
	} else if (date.date().year() == today.year()) {
		// The menu's receipt row is one line: no year when it's this one.
		return QLocale().toString(date.date(), u"d MMM"_q) + u", "_q + time;
	}
	return QLocale().toString(date.date(), QLocale::ShortFormat) + u", "_q + time;
}

// A small round photo in the menu.
struct MenuFace {
	QString jid;
	QString name;
};

// The last row of the message menu: how far the message got and who reacted.
struct PeopleRowState {
	MessagePeople people;
	QString text;
	QString details;
	int reactions = 0;
	const style::icon *icon = nullptr;
	std::vector<MenuFace> faces;
	bool list = false; // there is somebody to list
};

[[nodiscard]] QString PersonName(not_null<Bridge::Core*> core, const QString &jid) {
	const auto name = core->chatTitle(jid);
	return name.isEmpty()
		? Ui::Whatagram::FormatPhoneNumber(Ui::Whatagram::FallbackTitle(jid))
		: name;
}

// `bubble`: the message, or all of its album (reactions are to either).
[[nodiscard]] PeopleRowState BuildPeopleRow(
		not_null<Bridge::Core*> core,
		const Bridge::Message &message,
		const QString &chat,
		const QStringList &bubble,
		bool isGroup) {
	auto state = PeopleRowState();
	const auto own = message.fromMe;
	const auto summary = own
		? core->receiptSummary(chat, message.id)
		: Bridge::Core::ReceiptSummary();
	auto receipts = std::vector<PersonReceipt>();
	if (own) {
		for (const auto &r : core->messageReceipts(chat, message.id)) {
			receipts.push_back({ r.participant, r.delivered, r.read, r.played });
		}
	}
	const auto status = (summary.aggregateStatus != Bridge::Status::None)
		? summary.aggregateStatus
		: message.status;
	const auto sentAt = (message.ts > 0) ? FormatReceiptTime(message.ts) : QString();
	const auto iconFor = [](int64_t status) {
		return (status == Bridge::Status::Read)
			? &st::historyReadIcon
			: (status >= Bridge::Status::Delivered)
			? &st::historyReceivedIcon
			: &st::historySentIcon;
	};

	if (!isGroup) {
		// One person: how far it got and when, no list.
		state.people = CollectMessagePeople(receipts, {}, {});
		state.icon = iconFor(status);
		if (const auto &seen = state.people.seen; !seen.empty()) {
			state.text = (seen.front().played > 0) ? u"Played"_q : u"Seen"_q;
			state.details = FormatReceiptTime(seen.front().seenAt());
		} else if (status == Bridge::Status::Read) {
			state.text = u"Seen"_q;
		} else if (const auto &got = state.people.delivered; !got.empty()) {
			state.text = u"Delivered"_q;
			state.details = FormatReceiptTime(got.front().delivered);
		} else if (status >= Bridge::Status::Delivered) {
			state.text = u"Delivered"_q;
		} else {
			state.text = u"Sent"_q;
			state.details = sentAt;
		}
		return state;
	}

	auto reactions = std::vector<PersonReaction>();
	for (const auto &r : core->reactors(chat, bubble)) {
		// Our own come with our device jid; the photo is stored under the
		// account's jid.
		const auto jid = (r.me && !core->myJid().isEmpty()) ? core->myJid() : r.sender;
		reactions.push_back({ jid, r.emoji, r.me, r.message });
	}
	state.people = CollectMessagePeople(receipts, reactions, {
		.total = summary.membershipKnown ? summary.applicableRecipients : 0,
		.delivered = summary.deliveredCount,
		.seen = summary.readCount,
	});
	const auto &people = state.people;
	const auto row = GroupPeopleRowText(people, own, sentAt);
	state.text = row.text;
	state.details = row.details;
	state.reactions = row.reactions;
	state.icon = !own
		? &st::menuIconReactions
		: (people.total > 0 && people.seenCount >= people.total)
		? &st::historyReadIcon
		: iconFor(status);
	state.list = !people.nobody();
	const auto &shown = (people.seenCount > 0 || !own) ? people.seen : people.delivered;
	for (const auto &person : shown) {
		if (state.faces.size() == 3) {
			break;
		} else if (!own || !person.me) {
			state.faces.push_back({ person.jid, PersonName(core, person.jid) });
		}
	}
	return state;
}

class ReceiptSectionHeaderItem final : public Ui::Menu::ItemBase {
public:
	ReceiptSectionHeaderItem(
		not_null<Ui::Menu::Menu*> menu,
		const QString &title,
		const QString &countText,
		const style::icon *icon,
		bool readAccent)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get()))
	, _title(title)
	, _countText(countText)
	, _icon(icon)
	, _readAccent(readAccent) {
		_action->setEnabled(false);
		const auto w = _st.itemPadding.left()
			+ st::semiboldFont->width(_title)
			+ 12
			+ st::normalFont->width(_countText)
			+ _st.itemPadding.right();
		setMinWidth(std::max(w, 220));
		fitToMenuWidth();
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return false;
	}

protected:
	int contentHeight() const override {
		return 30;
	}

private:
	void paint() {
		auto p = QPainter(this);
		p.fillRect(rect(), _st.itemBg);
		if (_icon) {
			_icon->paint(
				p,
				_st.itemIconPosition.x(),
				(height() - _icon->height()) / 2,
				width());
		}
		const auto left = _st.itemPadding.left();
		const auto right = width() - _st.itemPadding.right();
		p.setFont(st::semiboldFont);
		p.setPen(_readAccent ? st::windowActiveTextFg : _st.itemFg);
		p.drawText(
			left,
			(height() - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			_title);
		if (!_countText.isEmpty()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			const auto cw = st::normalFont->width(_countText);
			p.drawText(
				std::max(right - cw, left),
				(height() - st::normalFont->height) / 2 + st::normalFont->ascent,
				_countText);
		}
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	QString _title;
	QString _countText;
	const style::icon *_icon = nullptr;
	bool _readAccent = false;
};

// Enter clicks the selected row, as in the menu's plain items.
void ClickOnEnter(not_null<Ui::Menu::ItemBase*> item, not_null<QKeyEvent*> e) {
	if (item->isSelected() && (e->key() == Qt::Key_Enter || e->key() == Qt::Key_Return)) {
		item->setClicked(Ui::Menu::TriggeredSource::Keyboard);
	}
}

// "Seen by 3 of 4", a heart with the number of reactions, up to three small
// photos and an arrow when there is a list.
class PeopleRowItem final : public Ui::Menu::ItemBase {
public:
	PeopleRowItem(
		not_null<Ui::Menu::Menu*> menu,
		const PeopleRowState &state,
		Fn<void()> onClick)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get())) {
		enableMouseSelecting();
		setActionTriggered(std::move(onClick));
		refresh(state);
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	void refresh(const PeopleRowState &state) {
		_text = state.text;
		_subtitle = state.details;
		_reactions = state.reactions ? QString::number(state.reactions) : QString();
		_icon = state.icon;
		_avatars = state.faces;
		_hasSubmenu = state.list;
		updateMinWidth();
		update();
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return true;
	}
	void handleKeyPress(not_null<QKeyEvent*> e) override {
		ClickOnEnter(this, e);
	}

protected:
	// One line, as tall as the menu's other rows: "Seen · 10:11 PM".
	int contentHeight() const override {
		return _st.itemPadding.top() + _st.itemStyle.font->height + _st.itemPadding.bottom();
	}

	[[nodiscard]] QString subtitlePart() const {
		return _subtitle.isEmpty() ? QString() : (u" \u00B7 "_q + _subtitle);
	}

	// The heart is drawn with air around it in its icon.
	static constexpr auto kHeartSkip = 2;
	[[nodiscard]] int reactionsWidth() const {
		return _reactions.isEmpty()
			? 0
			: (kHeartSkip + st::menuPeopleHeart.width() + _st.itemStyle.font->width(_reactions));
	}

private:
	void updateMinWidth() {
		const auto avCount = std::min(int(_avatars.size()), 3);
		const auto avWidth = avCount ? (18 + (avCount - 1) * 12 + 8) : 0;
		const auto arrowW = _hasSubmenu ? (_st.arrow.width() + 8) : 0;
		const auto textW = _st.itemStyle.font->width(_text)
			+ _st.itemStyle.font->width(subtitlePart())
			+ reactionsWidth();
		const auto minW = _st.itemPadding.left()
			+ textW
			+ avWidth
			+ arrowW
			+ _st.itemPadding.right();
		setMinWidth(minW);
		fitToMenuWidth();
	}

	void paint() {
		auto p = QPainter(this);
		const auto selected = isSelected();
		p.fillRect(rect(), selected ? _st.itemBgOver : _st.itemBg);
		paintRipple(p, 0, 0);
		if (_icon) {
			_icon->paint(
				p,
				_st.itemIconPosition.x(),
				(height() - _icon->height()) / 2,
				width());
		}
		auto right = width() - _st.itemPadding.right();
		if (_hasSubmenu) {
			const auto &arrow = _st.arrow;
			arrow.paint(p, right - arrow.width(), (height() - arrow.height()) / 2, width());
			right -= arrow.width() + 8;
		}
		const auto avCount = std::min(int(_avatars.size()), 3);
		if (avCount > 0) {
			constexpr auto kAvSize = 18;
			constexpr auto kAvStep = 12;
			const auto totalW = kAvSize + (avCount - 1) * kAvStep;
			const auto startX = right - totalW;
			const auto y = (height() - kAvSize) / 2;
			for (auto i = avCount - 1; i >= 0; --i) {
				const auto x = startX + i * kAvStep;
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(selected ? _st.itemBgOver : _st.itemBg);
				p.drawEllipse(x - 1, y - 1, kAvSize + 2, kAvSize + 2);
				Ui::Whatagram::PaintInitialsUserpic(p, x, y, kAvSize, _avatars[i].jid, _avatars[i].name);
			}
			right = startX - 8;
		}
		const auto left = _st.itemPadding.left();
		const auto avail = std::max(right - left, 0);
		const auto &font = _st.itemStyle.font;
		const auto baseline = _st.itemPadding.top() + font->ascent;
		const auto title = font->elided(_text, avail);
		p.setFont(font);
		p.setPen(selected ? _st.itemFgOver : _st.itemFg);
		p.drawText(left, baseline, title);
		// The time follows the status, dimmed, on the same line.
		auto x = left + font->width(title);
		p.setPen(st::windowSubTextFg);
		if (const auto rest = left + avail - x; rest > 0 && !_subtitle.isEmpty()) {
			const auto subtitle = font->elided(subtitlePart(), rest);
			p.drawText(x, baseline, subtitle);
			x += font->width(subtitle);
		}
		// All of it or nothing: the list has the reactions too.
		if (!_reactions.isEmpty() && x + reactionsWidth() <= left + avail) {
			const auto &heart = st::menuPeopleHeart;
			heart.paint(p, x + kHeartSkip, (height() - heart.height()) / 2, width());
			p.drawText(x + kHeartSkip + heart.width(), baseline, _reactions);
		}
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	QString _text;
	QString _subtitle;
	QString _reactions;
	const style::icon *_icon = nullptr;
	std::vector<MenuFace> _avatars;
	bool _hasSubmenu = false;
};

// One person in a list of the menu: photo, name, when (or a hint) under it
// and what they reacted with on the right.
class PersonItem final : public Ui::Menu::ItemBase {
public:
	PersonItem(
		not_null<Ui::Menu::Menu*> menu,
		QString jid,
		QString name,
		QString details,
		const QStringList &emoji,
		Fn<void()> onClick)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get()))
	, _jid(std::move(jid))
	, _name(std::move(name))
	, _details(std::move(details))
	, _emoji(emoji.mid(0, kMaxEmoji)) {
		enableMouseSelecting();
		setActionTriggered(std::move(onClick));
		const auto text = std::max(
			nameFont()->width(_name),
			_details.isEmpty() ? 0 : st::normalFont->width(_details));
		const auto shown = emojiWidth();
		setMinWidth(kLeft + kSize + kGap + text + (shown ? (kGap + shown) : 0) + kRight);
		fitToMenuWidth();
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return true;
	}
	void handleKeyPress(not_null<QKeyEvent*> e) override {
		ClickOnEnter(this, e);
	}

protected:
	int contentHeight() const override {
		return _details.isEmpty() ? 40 : 44;
	}

private:
	static constexpr auto kSize = 28;
	static constexpr auto kLeft = 14;
	static constexpr auto kGap = 12;
	static constexpr auto kRight = 16;
	static constexpr auto kMaxEmoji = 3; // different ones, on an album
	static constexpr auto kEmojiSkip = 4;

	[[nodiscard]] static int EmojiShown() {
		return Ui::Emoji::GetSizeNormal() / style::DevicePixelRatio();
	}
	[[nodiscard]] int emojiWidth() const {
		const auto count = int(_emoji.size());
		return count ? (count * EmojiShown() + (count - 1) * kEmojiSkip) : 0;
	}
	[[nodiscard]] const style::font &nameFont() const {
		return _details.isEmpty() ? _st.itemStyle.font : st::semiboldFont;
	}

	void paint() {
		auto p = QPainter(this);
		const auto selected = isSelected();
		p.fillRect(rect(), selected ? _st.itemBgOver : _st.itemBg);
		paintRipple(p, 0, 0);
		Ui::Whatagram::PaintInitialsUserpic(p, kLeft, (height() - kSize) / 2, kSize, _jid, _name);
		const auto shown = EmojiShown();
		const auto emojiLeft = width() - kRight - emojiWidth();
		auto x = emojiLeft;
		for (const auto &text : _emoji) {
			if (const auto emoji = Ui::Emoji::Find(text)) {
				Ui::Emoji::Draw(p, emoji, Ui::Emoji::GetSizeNormal(), x, (height() - shown) / 2);
			} else {
				p.setFont(_st.itemStyle.font);
				p.setPen(selected ? _st.itemFgOver : _st.itemFg);
				p.drawText(QRect(x, 0, shown, height()), Qt::AlignCenter, text);
			}
			x += shown + kEmojiSkip;
		}
		const auto left = kLeft + kSize + kGap;
		const auto avail = std::max(emojiLeft - (_emoji.isEmpty() ? 0 : kGap) - left, 0);
		const auto &font = nameFont();
		const auto textHeight = font->height + (_details.isEmpty() ? 0 : st::normalFont->height);
		const auto top = (height() - textHeight) / 2;
		p.setFont(font);
		p.setPen(selected ? _st.itemFgOver : _st.itemFg);
		p.drawText(left, top + font->ascent, font->elided(_name, avail));
		if (!_details.isEmpty()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				left,
				top + font->height + st::normalFont->ascent,
				st::normalFont->elided(_details, avail));
		}
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	const QString _jid;
	const QString _name;
	const QString _details;
	const QStringList _emoji;
};

// ZF15 (tdesktop's topic menus): one group of the community switcher, its
// 20px photo (Announcements: the megaphone), its name, and its unread count
// on the right. The open group's name is bold.
class CommunitySwitcherItem final : public Ui::Menu::ItemBase {
public:
	CommunitySwitcherItem(
		not_null<Ui::Menu::Menu*> menu,
		QString id,
		QString title,
		int unread,
		bool current,
		Fn<void()> onClick)
	: ItemBase(menu, menu->st())
	, _st(menu->st())
	, _action(Ui::CreateChild<QAction>(menu.get()))
	, _id(std::move(id))
	, _title(std::move(title))
	, _unread(unread)
	, _current(current) {
		enableMouseSelecting();
		setActionTriggered(std::move(onClick));
		const auto &font = _current ? st::semiboldFont : _st.itemStyle.font;
		setMinWidth(_st.itemPadding.left() + st::communitySwitcherPhotoSize + kGap
			+ font->width(_title) + kGap + unreadWidth() + _st.itemPadding.right());
		fitToMenuWidth();
		paintRequest() | rpl::on_next([=] { paint(); }, lifetime());
	}

	not_null<QAction*> action() const override {
		return _action;
	}
	bool isEnabled() const override {
		return true;
	}

protected:
	int contentHeight() const override {
		return _st.itemPadding.top() + _st.itemStyle.font->height + _st.itemPadding.bottom();
	}

private:
	static constexpr auto kGap = 12;

	[[nodiscard]] int unreadWidth() const {
		if (_unread <= 0) {
			return 0;
		}
		const auto h = st::dialogsUnreadHeight;
		return std::max(st::dialogsUnreadFont->width(QString::number(_unread)) + 2 * st::dialogsUnreadPadding, h);
	}

	void paint() {
		auto p = QPainter(this);
		const auto selected = isSelected();
		p.fillRect(rect(), selected ? _st.itemBgOver : _st.itemBg);
		paintRipple(p, 0, 0);
		const auto size = st::communitySwitcherPhotoSize;
		const auto left = _st.itemPadding.left();
		Ui::Whatagram::PaintInitialsUserpic(p, left, (height() - size) / 2, size, _id, _title);
		auto right = width() - _st.itemPadding.right();
		right = Window::PaintCommunityUnread(p, right, height() / 2, _unread, false, false);
		if (_unread > 0) {
			right -= kGap;
		}
		const auto &font = _current ? st::semiboldFont : _st.itemStyle.font;
		const auto x = left + size + kGap;
		p.setFont(font);
		p.setPen(selected ? _st.itemFgOver : _st.itemFg);
		p.drawText(x, (height() - font->height) / 2 + font->ascent, font->elided(_title, std::max(right - x, 0)));
	}

	const style::Menu &_st;
	const not_null<QAction*> _action;
	QString _id;
	QString _title;
	int _unread = 0;
	bool _current = false;
};

// The Formatting menu writes WhatsApp's own markers around the selection
// (*bold*, _italic_, ~strike~, `mono`, "> " quotes), like WhatsApp and
// ZapFast: what the field shows is exactly what is sent. Per line, spaces
// at the edges stay outside the markers; a second time removes them.
void WrapSelection(QTextEdit *edit, const QString &marker) {
	auto cursor = edit->textCursor();
	if (!cursor.hasSelection()) {
		return;
	}
	const auto from = cursor.selectionStart();
	const auto till = cursor.selectionEnd();
	const auto text = edit->document()->toPlainText().mid(from, till - from);
	const auto quote = (marker == u"> "_q);
	const auto plain = marker.isEmpty();
	static const auto kMarkers = std::array{
		u"```"_q, u"`"_q, u"*"_q, u"_"_q, u"~"_q,
	};
	const auto wrapped = [](const QString &core, const QString &m) {
		return core.size() >= 2 * m.size() + 1
			&& core.startsWith(m)
			&& core.endsWith(m);
	};
	auto lines = text.split(QChar('\n'));
	for (auto &line : lines) {
		auto a = 0;
		auto b = int(line.size());
		while (a < b && line[a].isSpace()) ++a;
		while (b > a && line[b - 1].isSpace()) --b;
		if (a == b) {
			continue;
		}
		auto core = line.mid(a, b - a);
		if (quote) {
			core = core.startsWith(u"> "_q) ? core.mid(2) : (u"> "_q + core);
		} else if (plain) {
			for (auto changed = true; changed;) {
				changed = false;
				if (core.startsWith(u"> "_q)) {
					core = core.mid(2);
					changed = true;
				}
				for (const auto &m : kMarkers) {
					if (wrapped(core, m)) {
						core = core.mid(m.size(), core.size() - 2 * m.size());
						changed = true;
					}
				}
			}
		} else if (wrapped(core, marker)) {
			core = core.mid(marker.size(), core.size() - 2 * marker.size());
		} else {
			core = marker + core + marker;
		}
		line = line.left(a) + core + line.mid(b);
	}
	const auto result = lines.join(QChar('\n'));
	cursor.beginEditBlock();
	cursor.insertText(result);
	cursor.endEditBlock();
	cursor.setPosition(from);
	cursor.setPosition(from + int(result.size()), QTextCursor::KeepAnchor);
	edit->setTextCursor(cursor);
}

} // namespace

// tdesktop's EmojiButton: the smile icon is only the face; the circle
// around it is drawn separately.
class EmojiToggle final : public Ui::IconButton {
public:
	using IconButton::IconButton;

protected:
	void paintEvent(QPaintEvent *e) override {
		IconButton::paintEvent(e);
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		auto pen = QPen(isOver() ? st::historyComposeIconFgOver : st::historyComposeIconFg);
		pen.setWidthF(st::historyEmojiCircleLine);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto size = st::historyEmojiCircle;
		const auto center = QPointF(width() / 2., height() / 2.);
		p.drawEllipse(center, (size - st::historyEmojiCircleLine) / 2., (size - st::historyEmojiCircleLine) / 2.);
	}
};

// A button that paints itself through a callback (record stop / preview).
class PaintedButton final : public Ui::AbstractButton {
public:
	PaintedButton(QWidget *parent, QSize size, Fn<void(QPainter&, QRect, bool)> paint)
	: AbstractButton(parent)
	, _paint(std::move(paint)) {
		resize(size);
		setCursor(style::cur_pointer);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		_paint(p, rect(), isOver() || isDown());
	}
	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	Fn<void(QPainter&, QRect, bool)> _paint;
};

// tdesktop's "to down" button: a round arrow above the compose area with
// the count of new messages below.
// tdesktop's send button: the arrow and the microphone swap with a
// quick scale and fade as the field fills or empties.
class SendIconButton final : public Ui::IconButton {
public:
	SendIconButton(QWidget *parent, const style::IconButton &st)
	: IconButton(parent, st)
	, _st(st) {
	}

	void setRecord(bool record) {
		if (_record != record) {
			_record = record;
			_animation.start([=] { update(); }, record ? 0. : 1., record ? 1. : 0., 160);
		}
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		paintRipple(p, _st.rippleAreaPosition, nullptr);
		const auto over = isOver() || isDown();
		const auto progress = _animation.value(_record ? 1. : 0.);
		paintIcon(p, over ? _st.iconOver : _st.icon, 1. - progress);
		paintIcon(p, over ? st::historyRecordIconOver : st::historyRecordIcon, progress);
	}

private:
	void paintIcon(QPainter &p, const style::icon &icon, double shown) {
		if (shown <= 0.) {
			return;
		}
		auto hq = PainterHighQualityEnabler(p);
		p.save();
		p.setOpacity(shown);
		const auto scale = 0.6 + 0.4 * shown;
		p.translate(width() / 2., height() / 2.);
		p.scale(scale, scale);
		icon.paint(p, -icon.width() / 2, -icon.height() / 2, width());
		p.restore();
	}

	const style::IconButton &_st;
	Ui::Animations::Simple _animation;
	bool _record = false;
};

class ToDownButton final : public Ui::AbstractButton {
public:
	ToDownButton(
		QWidget *parent,
		Fn<int()> unread,
		const style::icon &above = st::historyToDownAbove,
		const style::icon &aboveOver = st::historyToDownAboveOver)
	: AbstractButton(parent)
	, _unread(std::move(unread))
	, _above(above)
	, _aboveOver(aboveOver) {
		resize(st::historyToDownWidth, st::historyToDownHeight);
		setCursor(style::cur_pointer);
	}

	void setOpacity(double opacity) {
		_opacity = opacity;
		update();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.setOpacity(_opacity);
		const auto over = isOver() || isDown();
		const auto top = st::historyToDownPaddingTop;
		(over ? st::historyToDownBelowOver : st::historyToDownBelow).paint(p, 0, top, width());
		(over ? _aboveOver : _above).paint(p, 0, top, width());
		if (const auto count = _unread()) {
			const auto text = (count > 999) ? u"999+"_q : QString::number(count);
			const auto &font = st::historyToDownBadgeFont;
			const auto h = st::historyToDownBadgeSize;
			const auto w = std::max(font->width(text) + h / 2, h);
			const auto rect = QRect((width() - w) / 2, 0, w, h);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::dialogsUnreadBg);
			p.drawRoundedRect(rect, h / 2., h / 2.);
			p.setFont(font);
			p.setPen(st::dialogsUnreadFg);
			p.drawText(rect, Qt::AlignCenter, text);
		}
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

private:
	Fn<int()> _unread;
	const style::icon &_above;
	const style::icon &_aboveOver;
	double _opacity = 1.;
};

constexpr auto kHeaderHoverDuration = crl::time(120);

Widget::Widget(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core)
, _scroll(this)
, _field(
	this,
	st::historyComposeField,
	Ui::InputField::Mode::MultiLine,
	rpl::single(u"Write a message…"_q))
, _sendButton(object_ptr<SendIconButton>(this, st::historySend))
, _emojiButton(object_ptr<EmojiToggle>(this, st::historyEmoji))
, _scheduledButton(this, st::historyScheduled)
, _topBarBack(this, st::dialogsBack)
, _infoButton(this, st::historyTopBarInfo)
, _searchButton(this, st::historyTopBarSearch)
, _callButton(this, st::historyTopBarCall)
, _videoCallButton(this, st::historyTopBarVideoCall)
, _moreButton(this, st::historyTopBarMore)
, _searchBar(this)
, _restrictBar(this)
, _toDown(object_ptr<ToDownButton>(this, [=] { return _toDownUnread; }))
, _toMention(object_ptr<ToDownButton>(
	this,
	[=] { return int(_unreadMentions.size()); },
	st::historyMentionsAbove,
	st::historyMentionsAboveOver))
, _mentionList(this)
, _attachButton(this, st::historyAttach)
, _barCancel(this, st::historyReplyCancel)
, _selectForward(this, rpl::single(u"Forward"_q), st::defaultLightButton)
, _selectCopy(this, rpl::single(u"Copy"_q), st::defaultLightButton)
, _selectDelete(this, rpl::single(u"Delete"_q), st::defaultLightButton)
, _selectCancel(this, rpl::single(u"Cancel"_q), st::defaultLightButton)
, _player(std::make_unique<Media::AudioPlayer>())
, _playerBar(this, _player.get())
, _pinnedBar(this)
, _pinnedClose(_pinnedBar.data(), st::historyPinnedClose)
, _recordDelete(this, st::historyRecordDelete)
, _recordStop(object_ptr<PaintedButton>(
	this,
	QSize(st::historyEmoji.width, st::historyEmoji.height),
	[=](QPainter &p, QRect r, bool over) {
		if (_recorded) {
			const auto playing = _previewPlayer && _previewPlayer->playing();
			const auto &icon = playing ? st::historyRecordPreviewPause : st::historyRecordPreviewPlay;
			icon.paint(p, r.x() + (r.width() - icon.width()) / 2, r.y() + (r.height() - icon.height()) / 2, width());
		} else {
			// Stop: a red rounded square (tdesktop's locked recording).
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(over ? st::attentionButtonFgOver : st::attentionButtonFg);
			const auto side = 14;
			p.drawRoundedRect(QRect(r.center().x() - side / 2, r.center().y() - side / 2, side, side), 3, 3);
		}
	})) {
	_recordDelete->hide();
	_recordStop->hide();
	for (const auto button : { _selectForward.data(), _selectCopy.data(), _selectDelete.data(), _selectCancel.data() }) {
		button->hide();
	}
	_selectCancel->setClickedCallback([=] {
		if (_inner) {
			_inner->clearSelection();
		}
	});
	_selectCopy->setClickedCallback([=] { copySelected(); });
	_selectDelete->setClickedCallback([=] { deleteSelected(); });
	_selectForward->setClickedCallback([=] {
		if (!_inner) {
			return;
		}
		auto ids = QStringList();
		for (const auto &message : _inner->selectedMessages()) {
			ids.push_back(message.id);
		}
		_inner->clearSelection();
		_forwardManyRequests.fire({ _chat, ids });
	});
	_recordDelete->setClickedCallback([=] {
		if (_recorded) {
			discardRecording();
		} else {
			finishRecording(false);
		}
	});
	_recordStop->setClickedCallback([=] {
		if (_recorded) {
			toggleRecordedPreview();
		} else {
			stopRecordingToPreview();
		}
	});
	_barCancel->hide();
	// Warm the first message menu: its quick reactions were the cold-start
	// stall (rendering their emoji on first show). Done once, when idle.
	QTimer::singleShot(1500, this, [=] {
		auto image = QImage(
			QSize(st::historyQuickReactionEmojiSize, st::historyQuickReactionEmojiSize)
				* style::DevicePixelRatio(),
			QImage::Format_ARGB32_Premultiplied);
		image.setDevicePixelRatio(style::DevicePixelRatio());
		image.fill(Qt::transparent);
		auto p = QPainter(&image);
		for (const auto &text : kQuickReactions) {
			Ui::Whatagram::DrawEmoji(
				p,
				Ui::Emoji::Find(text),
				st::historyQuickReactionEmojiSize,
				0,
				0);
		}
	});
	_attachButton->setClickedCallback([=] {
		// tdesktop's attach menu: files, or a poll.
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_menu->addAction(u"Photo, video or file"_q, [=] { chooseFiles(); }, &st::menuIconAttachFile);
		_menu->addAction(u"Poll"_q, [=] {
			const auto box = Ui::CreateChild<Window::PollBox>(window());
			box->created() | rpl::on_next([=](Window::NewPoll poll) {
				_core->createPoll(_chat, poll.question, poll.options, poll.multiple);
			}, box->lifetime());
		}, &st::menuIconPoll);
		_menu->addAction(u"Event"_q, [=] { showEventBox(); }, &st::menuIconCalendar);
		_menu->addAction(u"Contact"_q, [=] { chooseContact(); }, &st::menuIconContact);
		_menu->addAction(u"Location"_q, [=] { chooseLocation(); }, &st::menuIconLocation);
		_menu->popup(_attachButton->mapToGlobal(QPoint(0, 0)) - QPoint(0, _menu->height()));
	});
	_sendButton->events() | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::MouseButtonPress && recordMode() && !_recording && !_recorded) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			if (mouse->button() == Qt::LeftButton) {
				_recordPressPos = mouse->pos();
				startRecording();
			}
		} else if (type == QEvent::MouseMove && _recording && !_recordLocked) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			// tdesktop / WhatsApp: slide up to lock.
			const auto drag = std::max(0, _recordPressPos.y() - mouse->pos().y());
			const auto progress = std::clamp(double(drag) / st::historyRecordLockDistance, 0., 1.);
			if (_recordDragProgress != progress) {
				_recordDragProgress = progress;
				updateRecordLockGeometry();
				if (_recordLockBubble) {
					_recordLockBubble->update();
				}
			}
			if (drag > st::historyRecordLockDistance) {
				lockRecording();
				return;
			}
			const auto cancel = !_sendButton->rect().contains(mouse->pos());
			if (_recordCancelHint != cancel) {
				_recordCancelHint = cancel;
				update();
			}
		} else if (type == QEvent::MouseButtonRelease && _recording && !_recordLocked) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			finishRecording(_sendButton->rect().contains(mouse->pos()));
		}
	}, lifetime());
	_field->changes() | rpl::on_next([=] { updateSendButton(); }, lifetime());
	_recordTick.setInterval(200);
	connect(&_recordTick, &QTimer::timeout, [=] {
		// The chat state lapses after a while: say it again every 8 s.
		if (_recording && _recordStarted.elapsed() - _recordStateSent > 8000) {
			_recordStateSent = _recordStarted.elapsed();
			announceRecording(true);
		}
		update();
	});
	updateSendButton();
	// A fixed-height, emoji-only line can paint below its reported bounds.
	// Keep the padding inside the document so the viewport can show it.
	_field->setDocumentMargin(st::historyComposeDocumentMargin);
	Ui::Whatagram::LimitToLines(_field.get(), st::historyComposeField, 8);
	_field->document()->clearUndoRedoStacks();
	setAcceptDrops(true);
	// Ctrl+V of an image or of copied files opens the send box (tdesktop).
	_field->setMimeDataHook([=](not_null<const QMimeData*> data, Ui::InputField::MimeAction action) {
		auto files = PendingFromMime(data.get());
		if (files.empty()) {
			return false;
		}
		if (action == Ui::InputField::MimeAction::Insert) {
			showSendFiles(std::move(files));
		}
		return true;
	});
	_barCancel->setClickedCallback([=] { cancelReplyOrEdit(); });
	_field->cancelled() | rpl::on_next([=] { escape(); }, lifetime());
	// tdesktop's formatting (Ctrl+B, Ctrl+I, Ctrl+Shift+X, Ctrl+Shift+M,
	// Ctrl+Shift+., and the Formatting menu), limited to what WhatsApp
	// shows; sent as WhatsApp's *bold*, _italic_, ~strike~ and code.
	// The Formatting menu's items write WhatsApp markers (WrapSelection);
	// lib_ui's own handlers applied hidden formatting that did not show.
	_field->addContextMenuHook([=](Ui::InputField::ContextMenuRequest request) {
		const auto edit = _field->rawTextEdit().get();
		for (const auto action : request.menu->actions()) {
			const auto submenu = action->menu();
			if (!submenu) {
				continue;
			}
			for (const auto item : submenu->actions()) {
				const auto label = item->text().section(QChar('\t'), 0, 0);
				const auto marker = (label == u"Bold"_q) ? std::optional(u"*"_q)
					: (label == u"Italic"_q) ? std::optional(u"_"_q)
					: (label == u"Strike-through"_q) ? std::optional(u"~"_q)
					: (label == u"Monospace"_q) ? std::optional(u"`"_q)
					: (label == u"Quote"_q) ? std::optional(u"> "_q)
					: (label == u"Plain text"_q) ? std::optional(QString())
					: std::nullopt;
				if (!marker) {
					continue;
				}
				QObject::disconnect(item, &QAction::triggered, nullptr, nullptr);
				item->setEnabled(edit->textCursor().hasSelection());
				QObject::connect(item, &QAction::triggered, edit, [=] {
					WrapSelection(edit, *marker);
				});
			}
		}
	});
	_field->setMarkdownReplacesEnabled(rpl::single(Ui::MarkdownEnabledState{
		Ui::MarkdownEnabled{
			.tagsSubset = {
				Ui::InputField::kTagBold,
				Ui::InputField::kTagItalic,
				Ui::InputField::kTagStrikeOut,
				Ui::InputField::kTagCode,
				Ui::InputField::kTagPre,
				Ui::InputField::kTagBlockquote,
			},
			.typedTags = false,
		},
	}));
	SetupDraftHighlighter(_field.get(), [=] { return mentionNames(); });
	const auto applySubmit = [=] {
		_field->setSubmitSettings(Window::SendWithEnter()
			? Ui::InputField::SubmitSettings::Enter
			: Ui::InputField::SubmitSettings::CtrlEnter);
	};
	applySubmit();
	Window::SettingsChanges() | rpl::on_next(applySubmit, lifetime());
	_field->submits() | rpl::on_next([=] { send(); }, lifetime());
	_field->changes() | rpl::on_next([=] { composingChanged(); }, lifetime());
	// Chat Settings > Capitalize first letter: "hi" becomes "Hi" as the
	// first letter is typed (history/auto_capitalize.h has the rules).
	new AutoCapitalizer(
		_field->rawTextEdit(),
		[] { return Window::CapitalizeFirstLetter(); },
		[] { return QGuiApplication::inputMethod()->locale(); });
	// Drafts: saved shortly after typing stops, on chat switch and on quit.
	_draftTimer.setSingleShot(true);
	_draftTimer.setInterval(1500);
	connect(&_draftTimer, &QTimer::timeout, [=] { saveDraft(); });
	_field->changes() | rpl::on_next([=] { _draftTimer.start(); }, lifetime());
	connect(qApp, &QCoreApplication::aboutToQuit, this, [=] { saveDraft(); });
	_field->heightChanges() | rpl::on_next([=] { updateControlsGeometry(); }, lifetime());
	_sendButton->setClickedCallback([=] { send(); });
	// tdesktop: right-click Send to schedule the message.
	_sendButton->events() | rpl::filter([](not_null<QEvent*> e) {
		return e->type() == QEvent::ContextMenu;
	}) | rpl::on_next([=] { showSendMenu(); }, _sendButton->lifetime());
	_scheduledButton->hide();
	_scheduledButton->setClickedCallback([=] {
		if (!_chat.isEmpty()) {
			Ui::CreateChild<ScheduledListBox>(window(), _core, _chat);
		}
	});
	_core->scheduledChanges() | rpl::on_next([=](QString chat) {
		if (chat == _chat) {
			refreshScheduled();
		}
	}, lifetime());

	_composingTimer.setSingleShot(true);
	connect(&_composingTimer, &QTimer::timeout, [=] {
		if (_composing && !_chat.isEmpty()) {
			_composing = false;
			_core->setComposing(_chat, false);
		}
	});
	_typingExpire.setSingleShot(true);
	connect(&_typingExpire, &QTimer::timeout, [=] {
		_typingText.clear();
		repaintTopBar();
	});
	connect(&_presenceRefresh, &QTimer::timeout, [=] {
		updatePresenceText();
	});

	setMouseTracking(true);
	_infoButton->setClickedCallback([=] {
		if (!_chat.isEmpty()) {
			_infoRequests.fire_copy(_chat);
		}
	});
	_infoButton->hide();
	_searchButton->hide();
	_searchBar->hide();
	_restrictBar->hide();
	_floatingDate.create(this);
	// tdesktop: the date opens the calendar; the wheel still scrolls.
	_floatingDate->setCursor(style::cur_pointer);
	_floatingDate->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Wheel) {
			_scroll->viewportEvent(e);
		} else if (e->type() == QEvent::MouseButtonRelease
			&& static_cast<QMouseEvent*>(e.get())->button() == Qt::LeftButton
			&& _floatingDate->rect().contains(static_cast<QMouseEvent*>(e.get())->pos())) {
			showJumpToDate();
		}
	}, _floatingDate->lifetime());
	_floatingDate->hide();
	_floatingDate->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_floatingDate.data());
		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(_floatingDateAnimation.value(_floatingDateShown ? 1. : 0.));
		const auto font = st::msgServiceFont;
		const auto h = _floatingDate->height();
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgServiceBg);
		p.drawRoundedRect(_floatingDate->rect(), h / 2., h / 2.);
		p.setFont(font);
		p.setPen(st::msgServiceFg);
		p.drawText(_floatingDate->rect(), Qt::AlignCenter, _floatingDateText);
	}, _floatingDate->lifetime());
	_floatingDateHide.setSingleShot(true);
	connect(&_floatingDateHide, &QTimer::timeout, [=] {
		if (_floatingDate->underMouse()) {
			_floatingDateHide.start(1200); // about to be clicked
			return;
		}
		_floatingDateShown = false;
		_floatingDateAnimation.start([=] {
			_floatingDate->update();
			if (!_floatingDateAnimation.animating() && !_floatingDateShown) {
				_floatingDate->hide();
			}
		}, 1., 0., 220);
	});
	_restrictBar->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_restrictBar.data());
		if (_modern) {
			const auto r = QRectF(_restrictBar->rect()).adjusted(0.5, 0.5, -0.5, -0.5);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(QPen(st::shadowFg, 1.));
			p.setBrush(st::historyComposeAreaBg);
			p.drawRoundedRect(r, r.height() / 2., r.height() / 2.);
		} else {
			// The compose area under it already has the line on top.
			p.fillRect(_restrictBar->rect(), st::historyComposeAreaBg);
		}
		const auto &font = _restrictionClickable ? st::semiboldFont : st::normalFont;
		p.setFont(font);
		p.setPen(_restrictionClickable ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(_restrictBar->rect(), Qt::AlignCenter, _restriction);
	}, _restrictBar->lifetime());
	_restrictBar->setClickedCallback([=] {
		if (_restrictionClickable && !_chat.isEmpty()) {
			_core->setBlocked(_chat, false);
		}
	});
	_core->blockedChanged() | rpl::on_next([=] { updateRestriction(); }, lifetime());
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"channel_post"_q && !status.active) {
			channelPostDone(status.ok, status.text);
		}
	}, lifetime());
	_core->groupChanged() | rpl::on_next([=](const QString &chat) {
		if (chat == _chat) {
			updateRestriction();
		}
	}, lifetime());
	_searchButton->setClickedCallback([=] { showSearch(); });
	_callButton->hide();
	_videoCallButton->hide();
	_topBarBack->hide();
	_topBarBack->setAccessibleName(u"Back to chats"_q);
	_topBarBack->setClickedCallback([=] { _closeRequests.fire({}); });
	_moreButton->hide();
	_moreButton->setClickedCallback([=] {
		_moreRequests.fire(_moreButton->mapToGlobal(QPoint(_moreButton->width(), _moreButton->height())));
	});
	_callButton->setClickedCallback([=] {
		if (!_chat.isEmpty()) {
			_callRequests.fire({ _chat, false });
		}
	});
	_videoCallButton->setClickedCallback([=] {
		if (!_chat.isEmpty()) {
			_callRequests.fire({ _chat, true });
		}
	});
	_searchBar->queries() | rpl::on_next([=](const QString &query) {
		_searchQuery = query;
		_searchBar->setResults(query.isEmpty() ? std::vector<QString>() : _core->searchInChat(_chat, query, 500));
	}, lifetime());
	_searchBar->jumps() | rpl::on_next([=](const QString &id) {
		jumpToMessage(id);
		if (_inner) {
			_inner->selectMatch(id, _searchQuery);
		}
	}, lifetime());
	_searchBar->closes() | rpl::on_next([=] { hideSearch(); }, lifetime());
	_toDown->hide();
	_playerBar->hide();
	_pinnedBar->hide();
	_previewCancel.create(this, st::historyReplyCancel);
	_previewCancel->hide();
	_previewCancel->setClickedCallback([=] {
		_previewTimer.stop();
		_previewController.dismiss();
		if (_previewFetcher) {
			_previewFetcher->cancel();
		}
		syncPreviewBar(true);
		saveDraft();
	});
	_previewTimer.setSingleShot(true);
	_previewTimer.setInterval(700);
	connect(&_previewTimer, &QTimer::timeout, [=] { checkLinkPreview(); });
	_field->changes() | rpl::on_next([=] { _previewTimer.start(); }, lifetime());
	Window::SettingsChanges() | rpl::on_next([=] { checkLinkPreview(); }, lifetime());
	_mentionList->hide();
	_mentionList->setMouseTracking(true);
	_mentionList->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_mentionList.data());
		p.fillRect(_mentionList->rect(), st::windowBg);
		p.fillRect(QRect(0, 0, _mentionList->width(), st::lineWidth), st::shadowFg);
		const auto h = st::mentionRowHeight;
		for (auto i = 0; i != int(_mentionShown.size()); ++i) {
			const auto &[jid, name] = _mentionShown[i];
			const auto top = i * h;
			if (i == _mentionSelected) {
				p.fillRect(0, top, _mentionList->width(), h, st::windowBgOver);
			}
			const auto size = st::mentionPhotoSize;
			Ui::Whatagram::PaintInitialsUserpic(p, 12, top + (h - size) / 2, size, jid, name);
			const auto left = 12 + size + 10;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(left, top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				st::semiboldFont->elided(
					Ui::Whatagram::FormatPhoneNumber(name),
					_mentionList->width() - left - 8));
		}
	}, _mentionList->lifetime());
	_mentionList->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseMove) {
			const auto y = static_cast<QMouseEvent*>(e.get())->pos().y();
			const auto index = y / st::mentionRowHeight;
			if (index != _mentionSelected && index < int(_mentionShown.size())) {
				_mentionSelected = index;
				_mentionList->update();
			}
		} else if (e->type() == QEvent::MouseButtonPress) {
			const auto y = static_cast<QMouseEvent*>(e.get())->pos().y();
			chooseMention(y / st::mentionRowHeight);
		}
	}, _mentionList->lifetime());
	_mentionList->setCursor(style::cur_pointer);
	_field->rawTextEdit()->installEventFilter(this);
	_field->changes() | rpl::on_next([=] { updateMentionList(); }, lifetime());
	_pinnedBar->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_pinnedBar.data());
		paintPinnedBar(p);
	}, _pinnedBar->lifetime());
	_pinnedBar->setCursor(style::cur_pointer);
	_pinnedBar->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseButtonPress && !_pins.empty()) {
			// tdesktop: show this pin, then step to the next (older) one.
			jumpToMessage(_pins[_pinIndex].id);
			_pinIndex = (_pinIndex + 1) % int(_pins.size());
			_pinnedBar->update();
		}
	}, _pinnedBar->lifetime());
	_pinnedClose->setClickedCallback([=] {
		if (!_pins.empty()) {
			_core->pinMessage(_chat, _pins[_pinIndex].id, 0);
		}
	});
	_identityRefresh.setSingleShot(true);
	connect(&_identityRefresh, &QTimer::timeout, [=] {
		if (!_chat.isEmpty() && _inner) {
			messagesChanged({ .chat = _chat });
		}
	});
	_core->identityChanged() | rpl::on_next([=](const std::pair<QString, QString> &identity) {
		if (_chat.isEmpty() || !_inner) {
			return;
		}
		const auto &[jid, alias] = identity;
		if (_group || jid.isEmpty() || _chat == jid || (!alias.isEmpty() && _chat == alias)) {
			if (!_identityRefresh.isActive()) {
				_identityRefresh.start(50);
			}
		}
	}, lifetime());
	_core->chatsChanged() | rpl::on_next([=] {
		if (_chat.isEmpty()) {
			return;
		}
		updateCommunity();
		const auto info = _core->chat(_chat);
		const auto ephemeral = info ? info->ephemeral : 0;
		const auto verified = info && info->verified;
		const auto title = info && !info->title.isEmpty() ? info->title : _title;
		if (_ephemeral != ephemeral || _verified != verified || _title != title) {
			_ephemeral = ephemeral;
			_verified = verified;
			_title = title;
			repaintTopBar();
		}
	}, lifetime());
	_core->mediaProgress() | rpl::on_next([=](const Bridge::MediaProgress &progress) {
		if (_inner && progress.chat == _chat) {
			_inner->setProgress(progress.id, progress.done, progress.total);
		}
		if (progress.done < 0) {
			_openWhenReady.erase(progress.id);
			if (progress.id == _continueId) {
				_continueId.clear();
			}
		}
	}, lifetime());
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &failed) {
		if (_inner && failed.chat == _chat) {
			_inner->setMediaFailed(failed.id, failed.permanent);
		}
		_openWhenReady.erase(failed.id);
		if (failed.id == _continueId) {
			_continueId.clear();
		}
	}, lifetime());
	_player->updates() | rpl::on_next([=] {
		const auto shown = _player->track().has_value();
		if (_playerBarShown != shown) {
			const auto from = playerBarHeight();
			_playerBarShown = shown;
			if (shown) {
				_playerBar->show();
			}
			if (isVisible() && !anim::Disabled()) {
				_playerBarAnimation.start([=] {
					updateControlsGeometry();
					if (!_playerBarAnimation.animating() && !_playerBarShown) {
						_playerBar->hide();
					}
				}, from, shown ? st::playerBarHeight : 0, 160, anim::easeOutCirc);
			} else {
				_playerBarAnimation.stop();
				_playerBar->setVisible(shown);
				updateControlsGeometry();
			}
		}
		updatePlayback();
	}, lifetime());
	_player->finished() | rpl::on_next([=](Media::Track track) {
		playNextAfter(track);
	}, lifetime());
	_player->errors() | rpl::on_next([=](QString text) {
		Window::ShowFeedbackToast(
			window(),
			text.isEmpty()
				? u"Could not play this audio: the file is damaged or in an unknown format."_q
				: (u"Could not play this audio: "_q + text),
			Window::FeedbackCategory::MediaDownload,
			Window::FeedbackSeverity::Warning);
	}, lifetime());
	_playerBar->showRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		if (target.first == _chat) {
			jumpToMessage(target.second);
		} else {
			_showMessageRequests.fire_copy(target);
		}
	}, lifetime());
	_playerBar->stepRequests() | rpl::on_next([=](int delta) {
		playAdjacentAudio(delta);
	}, lifetime());
	_toDown->setClickedCallback([=] { toDownClicked(); });
	_toMention->hide();
	_phoneHistoryTimer.setSingleShot(true);
	// The core always answers, a phone that stays silent included; this is
	// for an answer that got lost.
	_phoneHistoryTimer.setInterval(60000);
	const auto phoneSilent = [=] {
		Window::ShowFeedbackToast(
			window(),
			u"No older messages arrived. Keep WhatsApp open on your phone and try again."_q,
			Window::FeedbackCategory::Sync,
			Window::FeedbackSeverity::Warning);
	};
	connect(&_phoneHistoryTimer, &QTimer::timeout, [=] {
		if (_chat.isEmpty() || !_askedPhone) {
			return;
		}
		phoneSilent();
		clearOlderPhoneRequest();
	});
	_core->olderHistoryFinished() | rpl::on_next([=](const Bridge::OlderHistoryFinished &done) {
		if (done.chat != _chat || !_askedPhone) {
			return;
		}
		clearOlderPhoneRequest();
		if (done.added == 0 && done.timedOut) {
			phoneSilent();
		} else if (done.added == 0 && done.remoteState == Bridge::RemoteHistoryState::NoAccess) {
			Window::ShowFeedbackToast(
				window(),
				u"Older messages are on your phone, but this linked device does not have access to them."_q,
				Window::FeedbackCategory::Action);
		}
	}, lifetime());
	_toMention->setClickedCallback([=] {
		if (_unreadMentions.empty()) {
			return;
		}
		const auto id = _unreadMentions.front();
		_unreadMentions.erase(_unreadMentions.begin());
		jumpToMessage(id);
		updateToDown();
	});
	// Groups show their member count under the name, as in Telegram.
	_core->chatInfo() | rpl::on_next([=](Bridge::ChatInfo info) {
		if (info.chat == _chat) {
			updateRestriction();
		}
		if (_group && info.chat == _chat) {
			_groupMembers.clear();
			const auto user = [](const QString &jid) {
				return jid.section(u'@', 0, 0).section(u':', 0, 0)
					+ u'@' + jid.section(u'@', 1);
			};
			const auto me = info.me.isEmpty() ? _core->myJid() : info.me;
			for (const auto &[jid, role] : info.members) {
				if (!me.isEmpty() && user(jid) == user(me)) {
					continue; // for mentions: nobody mentions themselves
				}
				auto name = _core->chatTitle(jid);
				_groupMembers.push_back({ jid, name.isEmpty() ? Ui::Whatagram::FallbackTitle(jid) : name });
			}
		}
		if (_group && info.chat == _chat && !info.members.empty()) {
			_membersText = (info.members.size() == 1)
				? u"1 member"_q
				: u"%1 members"_q.arg(info.members.size());
			repaintTopBar();
		}
	}, lifetime());
	_scroll->setCustomWheelProcess([=](not_null<QWheelEvent*> event) {
		_scrollAnimation.stop();
		const auto delta = event->pixelDelta().isNull() ? event->angleDelta() : event->pixelDelta();
		if (delta.y() > std::abs(delta.x()) && _scroll->scrollTop() <= 0) {
			checkLoadOlder();
		}
		return false;
	});
	_scroll->installEventFilter(this);
	_scroll->scrolls() | rpl::on_next([=] {
		if (_inner) {
			_inner->update(); // keep the wallpaper fixed
			// Media near the viewport downloads ahead of the scroll.
			_inner->setVisibleRange(_scroll->scrollTop(), _scroll->scrollTop() + _scroll->height());
		}
		if (_adjustingHistory) {
			return;
		}
		if (!atBottom()) {
			_pinToBottomOnOpen = false;
		}
		_scrollAnimation.stop();
		updateFloatingDate();
		checkLoadOlder();
		checkLoadNewer();
		updateToDown();
	}, lifetime());
	setupEmojiPanel();
	_modern = Window::ModernLook();
	Window::SettingsChanges() | rpl::on_next([=] {
		const auto modern = Window::ModernLook();
		if (_modern != modern) {
			_modern = modern;
			updateControlsGeometry();
			update();
		}
	}, lifetime());
	_recordPulse.init([=](crl::time) {
		if (!_recording) {
			return false;
		}
		update(0, height() - _composeHeight, width(), _composeHeight);
		return true;
	});
	_recordLockBubble.create(this);
	_recordLockBubble->setAttribute(Qt::WA_TransparentForMouseEvents);
	_recordLockBubble->resize(38, 56);
	_recordLockBubble->hide();
	_recordLockBubble->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_recordLockBubble.data());
		auto hq = PainterHighQualityEnabler(p);
		const auto r = QRectF(_recordLockBubble->rect()).adjusted(1, 1, -1, -1);
		p.setPen(QPen(st::shadowFg, 1.));
		p.setBrush(st::historyComposeAreaBg);
		p.drawRoundedRect(r, r.width() / 2., r.width() / 2.);
		const auto &lock = st::historyRecordLockIcon;
		lock.paint(
			p,
			(_recordLockBubble->width() - lock.width()) / 2,
			8 + int(std::round(4 * (1. - _recordDragProgress))),
			_recordLockBubble->width());
		// Subtle upward chevron hinting drag-to-lock.
		auto pen = QPen(anim::color(st::historyComposeIconFg, st::windowActiveTextFg, _recordDragProgress), 1.8);
		pen.setCapStyle(Qt::RoundCap);
		pen.setJoinStyle(Qt::RoundJoin);
		p.setPen(pen);
		const auto cx = _recordLockBubble->width() / 2.;
		const auto cy = _recordLockBubble->height() - 13. - _recordDragProgress * 3.;
		p.drawPolyline(QPolygonF({ QPointF(cx - 4, cy + 3), QPointF(cx, cy - 1), QPointF(cx + 4, cy + 3) }));
	}, _recordLockBubble->lifetime());
	hide();
}

void Widget::debugType(const QString &text) {
	_field->setTextWithTags(Ui::Whatagram::TagsFromWhatsApp(text));
	auto cursor = _field->textCursor();
	cursor.movePosition(QTextCursor::End);
	_field->setTextCursor(cursor);
	updateMentionList();
}

void Widget::debugSelectText(const QString &id) {
	_inner->debugSelectText(id, 0, 14);
}

void Widget::debugSelectLast(int count) {
	for (const auto &message : _core->messagesBefore(_chat, std::nullopt, count)) {
		_inner->toggleSelected(message.id);
	}
}

void Widget::debugRingTest() {
	// Fakes a 3 s download on the newest media that is not here, with
	// progress every 100 ms like the core, and logs the ring's paint rate.
	auto id = QString();
	for (const auto &message : _core->messagesBefore(_chat, std::nullopt, 50)) {
		if (message.media && !message.media->cached) {
			id = message.id;
		}
	}
	if (id.isEmpty() || !_inner) {
		qWarning() << "ring test: no media to fake";
		return;
	}
	(void)_inner->takeRingPaints();
	const auto started = crl::now();
	const auto timer = new QTimer(this);
	timer->setInterval(100);
	connect(timer, &QTimer::timeout, this, [=] {
		const auto elapsed = crl::now() - started;
		if (elapsed >= 3000) {
			timer->deleteLater();
			const auto paints = _inner->takeRingPaints();
			qWarning().noquote() << QString("ring test: %1 paints in %2 ms (%3 fps)")
				.arg(paints).arg(elapsed).arg(paints * 1000. / elapsed, 0, 'f', 1);
			_inner->setProgress(id, -1, 0);
			return;
		}
		_inner->setProgress(id, elapsed * 1000 / 3000, 1000);
	});
	timer->start();
}

void Widget::debugShowMessageMenu(const QString &id) {
	if (!_inner || _inner->empty()) {
		return;
	}
	const auto rows = id.isEmpty()
		? _core->messagesBefore(_chat, std::nullopt, 1)
		: _core->messagesById(_chat, { id });
	if (!rows.empty()) {
		showMessageMenu(rows.front(), mapToGlobal(QPoint(width() / 2, height() / 2)));
	}
}

void Widget::debugReact(const QString &id, const QString &emoji) {
	_core->react(_chat, id, emoji);
}

void Widget::debugHeldTargets() {
	if (_inner) {
		_inner->debugHeldTargets();
	}
}

void Widget::debugShowReactors(const QString &emoji) {
	if (const auto last = _core->messagesBefore(_chat, std::nullopt, 1); !last.empty()) {
		showReactorsMenu(last.front().id, emoji, mapToGlobal(QPoint(width() / 2, height() / 2)));
		menuShot();
	}
}

// Tests: a picture of the menu (WHATAGRAM_MENU_SHOT=file).
void Widget::menuShot() {
	if (const auto shot = qEnvironmentVariable("WHATAGRAM_MENU_SHOT"); !shot.isEmpty()) {
		QTimer::singleShot(600, this, [=] {
			if (_menu) {
				_menu->grab().save(shot);
			}
		});
	}
}

void Widget::debugShowStickers() {
	showEmojiPanel();
	_emojiPanel->setStickersMode(true);
}

void Widget::debugSendFiles(const QStringList &paths) {
	showSendFiles(PendingFromPaths(paths));
}

void Widget::debugReplyToLast() {
	const auto last = _core->messagesBefore(_chat, std::nullopt, 1);
	if (!last.empty()) {
		startReply(last.front());
	}
}

rpl::producer<std::pair<QString, QStringList>> Widget::forwardManyRequests() const {
	return _forwardManyRequests.events();
}

void Widget::startSelecting() {
	if (_inner) {
		_inner->startSelecting();
		focusField(); // Esc there ends it
	}
}

void Widget::updateSelectionBar() {
	const auto shown = _inner && _inner->selecting();
	const auto any = shown && !_inner->selected().empty();
	auto right = width() - st::historyTopBarRight;
	for (const auto button : { _selectCancel.data(), _selectDelete.data(), _selectCopy.data(), _selectForward.data() }) {
		const auto visible = any || (shown && button == _selectCancel.data());
		button->setVisible(visible);
		if (visible) {
			right -= button->width();
			button->moveToLeft(right, (st::historyTopBarHeight - button->height()) / 2);
			button->raise();
			right -= 4;
		}
	}
	_infoButton->setVisible(!shown && !_chat.isEmpty() && !_backShown);
	_searchButton->setVisible(!shown && !_chat.isEmpty() && !narrowTopBar());
	_callButton->setVisible(!shown && (_chat.endsWith(u"@s.whatsapp.net"_q) || _chat.endsWith(u"@g.us"_q)));
	_videoCallButton->setVisible(!_callButton->isHidden());
	_moreButton->setVisible(!shown && !_chat.isEmpty());
	repaintTopBar();
}

void Widget::copySelected() {
	if (!_inner) {
		return;
	}
	// WhatsApp's copied form: "[time, date] Name: text".
	auto lines = QStringList();
	for (const auto &message : _inner->selectedMessages()) {
		const auto when = QDateTime::fromSecsSinceEpoch(message.ts);
		const auto name = message.fromMe
			? u"You"_q
			: !message.senderName.isEmpty()
			? message.senderName
			: _group ? Ui::Whatagram::FallbackTitle(message.sender) : _title;
		const auto stamp = u"[%1, %2] "_q
			.arg(Ui::Whatagram::MessageTime(message.ts))
			.arg(QLocale().toString(when.date(), QLocale::ShortFormat));
		const auto text = _core->plainText(message);
		lines.push_back((message.kind == Bridge::Kind::Notice)
			? (stamp + text) // nobody wrote it
			: (stamp + name + u": "_q + text));
	}
	QGuiApplication::clipboard()->setText(lines.join(u'\n'));
	_inner->clearSelection();
	Window::ShowFeedbackToast(window(), u"%1 messages copied."_q.arg(lines.size()), Window::FeedbackCategory::Clipboard);
}

void Widget::deleteSelected() {
	if (!_inner) {
		return;
	}
	const auto messages = _inner->selectedMessages();
	// For everyone only when all are ours, sent, and recent enough.
	const auto everyone = !channel() && ranges::all_of(messages, CanDeleteForEveryone);
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto chat = _chat;
	AddAttentionAction(_menu.get(), u"Delete for me"_q, [=] {
		for (const auto &m : messages) {
			_core->deleteForMe(chat, m.id);
		}
		if (_inner) {
			_inner->clearSelection();
		}
	}, &st::menuIconDeleteAttention);
	if (everyone) {
		_menu->addAction(u"Delete for everyone"_q, [=] {
			for (const auto &m : messages) {
				_core->revokeMessage(chat, m.id);
			}
			if (_inner) {
				_inner->clearSelection();
			}
		}, &st::menuIconDelete);
	}
	_menu->popup(QCursor::pos());
}

rpl::producer<std::pair<QString, QString>> Widget::showMessageRequests() const {
	return _showMessageRequests.events();
}

void Widget::updateMentionList() {
	// "@query" right before the cursor, at a word start, in a group.
	auto query = std::optional<QString>();
	// Offline (no group metadata yet): the people who wrote here.
	const auto members = (!_groupMembers.empty() || !_inner)
		? _groupMembers
		: _inner->senders();
	if (_group && !members.empty()) {
		const auto cursor = _field->textCursor();
		const auto before = _field->getLastText().left(cursor.position());
		static const auto re = QRegularExpression(u"(?:^|\\s)@([^\\s@]{0,30})$"_q);
		if (const auto match = re.match(before); match.hasMatch()) {
			query = match.captured(1);
		}
	}
	_mentionShown.clear();
	if (query) {
		const auto words = Ui::Whatagram::SearchWords(*query);
		for (const auto &member : members) {
			if (words.matches(member.second, member.first)) {
				_mentionShown.push_back(member);
			}
		}
		// People with a name first, then those known only by a number.
		const auto unnamed = [](const auto &member) {
			return member.second.startsWith(u'+')
				|| (member.second == Ui::Whatagram::UnknownContactTitle());
		};
		const auto name = [](const auto &member) {
			return member.second.startsWith(u'~') ? member.second.mid(1) : member.second;
		};
		std::sort(_mentionShown.begin(), _mentionShown.end(), [&](const auto &a, const auto &b) {
			return (unnamed(a) != unnamed(b))
				? unnamed(b)
				: (name(a).localeAwareCompare(name(b)) < 0);
		});
	}
	if (_mentionShown.empty()) {
		_mentionList->hide();
		return;
	}
	_mentionSelected = std::clamp(_mentionSelected, 0, int(_mentionShown.size()) - 1);
	const auto rows = std::min(int(_mentionShown.size()), st::mentionMaxRows);
	if (int(_mentionShown.size()) > rows) {
		_mentionShown.resize(rows);
	}
	const auto h = rows * st::mentionRowHeight;
	const auto w = std::min(st::mentionWidth, width() - _field->x());
	_mentionList->setGeometry(_field->x() - 8, height() - _composeHeight - h, w, h);
	_mentionList->show();
	_mentionList->raise();
	_mentionList->update();
}

void Widget::chooseMention(int index) {
	if (index < 0 || index >= int(_mentionShown.size())) {
		return;
	}
	const auto [jid, name] = _mentionShown[index];
	// Replace "@query" before the cursor with "@Name ".
	auto cursor = _field->textCursor();
	const auto before = _field->getLastText().left(cursor.position());
	const auto at = before.lastIndexOf(u'@');
	if (at < 0) {
		return;
	}
	cursor.setPosition(at);
	cursor.setPosition(before.size(), QTextCursor::KeepAnchor);
	const auto typed = u"@"_q + name;
	cursor.insertText(typed + u' ');
	_field->setTextCursor(cursor);
	_mentionsTyped.push_back({ typed, jid });
	_mentionList->hide();
	focusField();
}

bool Widget::eventFilter(QObject *o, QEvent *e) {
	if (o == _field->rawTextEdit() && e->type() == QEvent::InputMethod) {
		const auto ime = static_cast<QInputMethodEvent*>(e);
		const auto &text = ime->commitString();
		const auto hasReplacement = ime->replacementStart() || ime->replacementLength();
		if (hasReplacement && Ui::Emoji::Find(text)) {
			// The toolkit routes emoji commits through paste, losing the IME's
			// replacement range. Finish preedit and restore that range first.
			const auto edit = _field->rawTextEdit();
			QInputMethodEvent clear;
			QCoreApplication::sendEvent(edit, &clear);
			auto cursor = edit->textCursor();
			cursor.beginEditBlock();
			cursor.removeSelectedText();
			const auto limit = edit->document()->characterCount() - 1;
			const auto replacement = int64_t(cursor.position()) + ime->replacementStart();
			const auto start = std::clamp<int64_t>(replacement, 0, limit);
			const auto end = std::clamp<int64_t>(replacement + ime->replacementLength(), start, limit);
			cursor.setPosition(int(start));
			cursor.setPosition(int(end), QTextCursor::KeepAnchor);
			edit->setTextCursor(cursor);
			edit->insertPlainText(text);
			cursor.endEditBlock();
			if (!ime->preeditString().isEmpty() || !ime->attributes().isEmpty()) {
				QInputMethodEvent continuation(ime->preeditString(), ime->attributes());
				QCoreApplication::sendEvent(edit, &continuation);
			}
			ime->accept();
			return true;
		}
	}
	if (o == _scroll.data()) {
		if (e->type() == QEvent::KeyPress) {
			_scrollAnimation.stop();
			const auto key = static_cast<QKeyEvent*>(e);
			if (key->modifiers() == Qt::NoModifier && _scroll->scrollTop() <= 0
				&& (key->key() == Qt::Key_Up || key->key() == Qt::Key_PageUp)) {
				checkLoadOlder();
			}
		}
		return RpWidget::eventFilter(o, e);
	}
	if (e->type() == QEvent::KeyPress && handleChatKey(static_cast<QKeyEvent*>(e))) {
		return true;
	}
	// tdesktop: Up in an empty field edits our last message; Ctrl+Up and
	// Ctrl+Down pick the message to reply to.
	if (e->type() == QEvent::KeyPress && o == _field->rawTextEdit() && _mentionList->isHidden()) {
		const auto key = static_cast<QKeyEvent*>(e);
		const auto ctrl = (key->modifiers() & Qt::ControlModifier);
		if (key->key() == Qt::Key_Up && !ctrl && key->modifiers() == Qt::NoModifier
			&& _field->getLastText().isEmpty() && _replyTo.isEmpty() && _editing.isEmpty()) {
			if (editLastMessage()) {
				return true;
			}
		} else if ((key->key() == Qt::Key_Up || key->key() == Qt::Key_Down) && ctrl) {
			if (replyStep(key->key() == Qt::Key_Up)) {
				return true;
			}
		}
	}
	// Arrows, Enter and Tab drive the @mention picker while it is open.
	if (e->type() == QEvent::KeyPress && !_mentionList->isHidden()) {
		const auto key = static_cast<QKeyEvent*>(e)->key();
		if (key == Qt::Key_Down || key == Qt::Key_Up) {
			const auto count = int(_mentionShown.size());
			_mentionSelected = (_mentionSelected + (key == Qt::Key_Down ? 1 : count - 1)) % count;
			_mentionList->update();
			return true;
		} else if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Tab) {
			chooseMention(_mentionSelected);
			return true;
		} else if (key == Qt::Key_Escape) {
			_mentionList->hide();
			return true;
		}
	}
	return RpWidget::eventFilter(o, e);
}

int Widget::pinnedBarHeight() const {
	const auto full = _pinnedBarShown ? st::historyPinnedHeight : 0;
	return _pinnedBarAnimation.animating()
		? int(std::round(_pinnedBarAnimation.value(full)))
		: full;
}

void Widget::refreshPins() {
	_pins = _chat.isEmpty() ? std::vector<Bridge::Message>() : _core->pinnedMessages(_chat);
	for (auto &pin : _pins) {
		pin.text = _core->withNames(pin.text);
	}
	_pinIndex = _pins.empty() ? 0 : std::min(_pinIndex, int(_pins.size()) - 1);
	const auto shown = !_pins.empty();
	if (_pinnedBarShown != shown) {
		const auto from = pinnedBarHeight();
		_pinnedBarShown = shown;
		if (shown) {
			_pinnedBar->show();
		}
		if (isVisible() && !anim::Disabled()) {
			_pinnedBarAnimation.start([=] {
				updateControlsGeometry();
				if (!_pinnedBarAnimation.animating() && !_pinnedBarShown) {
					_pinnedBar->hide();
				}
			}, from, shown ? st::historyPinnedHeight : 0, 160, anim::easeOutCirc);
		} else {
			_pinnedBarAnimation.stop();
			_pinnedBar->setVisible(shown);
			updateControlsGeometry();
		}
	}
	_pinnedBar->update();
}

void Widget::paintPinnedBar(QPainter &p) {
	const auto r = _pinnedBar->rect();
	p.fillRect(r, st::windowBg);
	p.fillRect(QRect(0, r.height() - st::lineWidth, r.width(), st::lineWidth), st::shadowFg);
	if (_pins.empty()) {
		return;
	}
	const auto &padding = st::historyPinnedPadding;
	// The accent line, split into one segment per pin (current one solid).
	const auto count = int(_pins.size());
	const auto lineTop = padding.top();
	const auto lineHeight = r.height() - padding.top() - padding.bottom();
	const auto gap = 2;
	const auto segment = (lineHeight - (count - 1) * gap) / count;
	for (auto i = 0; i != count; ++i) {
		const auto y = lineTop + i * (segment + gap);
		auto color = st::windowActiveTextFg->c;
		if (i != _pinIndex) {
			color.setAlphaF(0.35);
		}
		p.fillRect(QRect(padding.left(), y, st::historyPinnedLineWidth, segment), color);
	}
	const auto &pin = _pins[_pinIndex];
	const auto left = padding.left() + st::historyPinnedLineWidth + 10;
	const auto available = std::max(_pinnedClose->x() - left - 8, 0);
	const auto title = (count > 1)
		? u"Pinned message #%1"_q.arg(count - _pinIndex)
		: u"Pinned message"_q;
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(left, padding.top() + st::semiboldFont->ascent, st::semiboldFont->elided(title, available));
	const auto label = Bridge::KindLabel(pin.kind);
	auto text = Ui::Whatagram::WhatsAppPlain(pin.text).simplified();
	if (!label.isEmpty()) {
		text = text.isEmpty() ? label : (label + u", "_q + text);
	}
	p.setFont(st::normalFont);
	p.setPen(st::windowFg);
	Ui::Whatagram::PaintTextLine(
		p,
		left,
		r.height() - padding.bottom() - st::normalFont->descent,
		st::normalFont,
		st::normalFont->elided(text, available));
}

int Widget::playerBarHeight() const {
	const auto full = _playerBarShown ? st::playerBarHeight : 0;
	return _playerBarAnimation.animating()
		? int(std::round(_playerBarAnimation.value(full)))
		: full;
}

rpl::producer<QString> Widget::chatRequests() const {
	return _chatRequests.events();
}

rpl::producer<QString> Widget::profileRequests() const {
	return _profileRequests.events();
}

void Widget::updateToDown() {
	if (_chat.isEmpty() || !_inner) {
		_toDown->hide();
		_toMention->hide();
		return;
	}
	const auto below = _scroll->scrollTopMax() - _scroll->scrollTop();
	if (below <= 4 && !_hasNewer && _toDownUnread) {
		_toDownUnread = 0;
	}
	const auto shown = _hasNewer || below > st::historyToDownShownAfter || (_toDownUnread > 0 && below > 4);
	_toDown->moveToRight(
		st::historyToDownPosition.x(),
		height() - _composeHeight - _toDown->height() - st::historyToDownPosition.y());
	// Mentions seen on screen are read.
	if (!_unreadMentions.empty()) {
		const auto top = _scroll->scrollTop();
		const auto bottom = top + _scroll->height();
		_unreadMentions.erase(ranges::remove_if(_unreadMentions, [&](const QString &id) {
			const auto at = _inner->bubbleTop(id);
			return at && *at >= top && *at < bottom - 20;
		}), _unreadMentions.end());
	}
	const auto downTop = height() - _composeHeight - _toDown->height() - st::historyToDownPosition.y();
	_toMention->moveToRight(
		st::historyToDownPosition.x(),
		shown ? (downTop - _toMention->height() + st::historyToDownPaddingTop - st::historyMentionsSkip) : downTop);
	const auto mentionShown = !_unreadMentions.empty();
	if (_toMentionShown != mentionShown) {
		_toMentionShown = mentionShown;
		const auto button = static_cast<ToDownButton*>(_toMention.data());
		if (mentionShown) {
			_toMention->show();
			_toMention->raise();
		}
		_toMentionAnimation.start([=] {
			const auto value = _toMentionAnimation.value(_toMentionShown ? 1. : 0.);
			button->setOpacity(value);
			if (!_toMentionAnimation.animating() && !_toMentionShown) {
				_toMention->hide();
			}
		}, mentionShown ? 0. : 1., mentionShown ? 1. : 0., 150);
	} else if (mentionShown) {
		_toMention->raise();
		_toMention->update();
	}
	if (_toDownShown != shown) {
		_toDownShown = shown;
		const auto button = static_cast<ToDownButton*>(_toDown.data());
		if (shown) {
			_toDown->show();
			_toDown->raise();
		}
		_toDownAnimation.start([=] {
			const auto value = _toDownAnimation.value(_toDownShown ? 1. : 0.);
			button->setOpacity(value);
			if (!_toDownAnimation.animating() && !_toDownShown) {
				_toDown->hide();
			}
		}, shown ? 0. : 1., shown ? 1. : 0., 150);
	} else if (shown) {
		_toDown->raise();
		_toDown->update();
	}
}

rpl::producer<QRect> Widget::messagesGeometryValue() const {
	return _scroll->geometryValue();
}

QRect Widget::messagesGeometry() const {
	return _scroll ? _scroll->geometry() : QRect();
}

void Widget::toDownClicked() {
	if (_hasNewer) {
		// We show an older part of the chat: load the newest page.
		loadPage({ .chat = _chat, .before = kPage }, kOpenWait, [=](std::vector<Bridge::Message> rows) {
			_hasNewer = false;
			_storeExhausted = false;
			_inner->setMessages(std::move(rows));
			enqueueMissingPreviews();
			toDownClicked();
		});
		return;
	}
	_toDownUnread = 0;
	animatedScrollTo(_scroll->scrollTopMax());
	updateToDown();
	markReadIfVisible();
}

rpl::producer<QString> Widget::phoneRequests() const {
	return _phoneRequests.events();
}

rpl::producer<QPoint> Widget::moreRequests() const {
	return _moreRequests.events();
}

void Widget::setInfoShown(bool shown) {
	if (_infoShown != shown) {
		_infoShown = shown;
		_infoButton->setIconOverride(
			shown ? &st::historyTopBarInfoActive : nullptr,
			shown ? &st::historyTopBarInfoActive : nullptr);
	}
}

rpl::producer<std::pair<QString, bool>> Widget::callRequests() const {
	return _callRequests.events();
}

rpl::producer<QString> Widget::infoRequests() const {
	return _infoRequests.events();
}

rpl::producer<QString> Widget::communityOpens() const {
	return _communityOpens.events();
}

rpl::producer<QString> Widget::communityOverviewRequests() const {
	return _communityOverviewRequests.events();
}

void Widget::updateCommunity() {
	auto id = QString();
	auto name = QString();
	if (_group && !_chat.isEmpty()) {
		const auto community = _core->communityOf(_chat);
		id = community.first;
		name = Window::Communities::CommunityTitle(community.second);
	}
	if (id != _communityId || (!id.isEmpty() && name != _communityName)) {
		_communityId = id;
		_communityName = id.isEmpty() ? QString() : name;
		repaintTopBar();
	}
}

// ZF11 (ZapFast switcher_popup): the community's Announcements and joined
// groups with their unread counts, then its overview.
void Widget::showCommunitySwitcher() {
	using namespace Window::Communities;
	const auto all = Load(_core);
	const auto community = Find(all, _communityId);
	if (!community) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	for (const auto &entry : SwitcherEntries(*community, VisibleUnread(_core))) {
		const auto id = entry.id;
		_menu->addAction(base::make_unique_q<CommunitySwitcherItem>(
			_menu->menu(),
			entry.id,
			entry.title,
			entry.unread,
			entry.id == _chat,
			[=] { _communityOpens.fire_copy(id); }));
	}
	_menu->addSeparator();
	const auto overview = _communityId;
	_menu->addAction(u"Community overview"_q, [=] {
		_communityOverviewRequests.fire_copy(overview);
	}, &st::communityMenuIcon);
	_menu->popup(mapToGlobal(_switcherRect.bottomLeft()));
}

void Widget::mousePressEvent(QMouseEvent *e) {
	// tdesktop: clicking the top bar opens the profile.
	if (e->button() == Qt::LeftButton
		&& !_switcherRect.isEmpty()
		&& _switcherRect.contains(e->pos())) {
		showCommunitySwitcher();
		return;
	}
	if (e->button() == Qt::LeftButton
		&& e->pos().y() < st::historyTopBarHeight
		&& !_chat.isEmpty()) {
		_infoRequests.fire_copy(_chat);
	}
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	const auto over = (e->pos().y() < st::historyTopBarHeight)
		&& !_chat.isEmpty()
		&& (!_inner || !_inner->selecting());
	setCursor(over ? style::cur_pointer : style::cur_default);
	if (_headerOver != over) {
		_headerOver = over;
		const auto from = _headerHoverAnimation.value(over ? 0. : 1.);
		_headerHoverAnimation.start([=] { repaintTopBar(); }, from, over ? 1. : 0., kHeaderHoverDuration, anim::easeOutCirc);
	}
}

void Widget::leaveEventHook(QEvent *e) {
	if (_headerOver) {
		_headerOver = false;
		const auto from = _headerHoverAnimation.value(1.);
		_headerHoverAnimation.start([=] { repaintTopBar(); }, from, 0., kHeaderHoverDuration, anim::easeOutCirc);
	}
}

rpl::producer<Bridge::Message> Widget::viewRequests() const {
	return _viewRequests.events();
}

rpl::producer<std::pair<QString, QString>> Widget::forwardRequests() const {
	return _forwardRequests.events();
}

void Widget::setupInner() {
	_inner->contextRequests() | rpl::on_next([=](ContextRequest request) {
		_menuLink = request.link;
		showMessageMenu(request.message, request.globalPosition);
	}, _inner->lifetime());
	_inner->quickActions() | rpl::on_next([=](QString id) {
		const auto action = Window::DoubleClickAction();
		const auto message = _inner->find(id);
		if (!message || message->kind == Bridge::Kind::Revoked) {
			return;
		} else if (action == 1) {
			startReply(*message);
		} else if (action == 2) {
			_core->react(_chat, ownReaction(*message).id, u"\u2764\uFE0F"_q);
		}
	}, _inner->lifetime());
	_inner->phoneClicks() | rpl::on_next([=](QString digits) {
		_phoneRequests.fire_copy(digits);
	}, _inner->lifetime());
	_inner->autoScrollRequests() | rpl::on_next([=](int delta) {
		_scrollAnimation.stop();
		_scroll->scrollToY(_scroll->scrollTop() + delta);
	}, _inner->lifetime());
	_inner->reactionClicks() | rpl::on_next([=](ReactionClick click) {
		if (_group) {
			// WhatsApp: in a group the reaction shows who reacted.
			showReactorsMenu(click.id, click.emoji, QCursor::pos());
			return;
		}
		// With one person it can only be them (or us): clicking our own
		// reaction removes it; another one sets it.
		_core->react(_chat, click.id, click.mine ? QString() : click.emoji);
	}, _inner->lifetime());
	_inner->replyRequests() | rpl::on_next([=](QString id) {
		if (const auto message = _inner->find(id); message && message->kind != Bridge::Kind::Revoked) {
			startReply(*message);
		}
	}, _inner->lifetime());
	_inner->reactRequests() | rpl::on_next([=](QString id) {
		if (const auto message = _inner->find(id); message && message->kind != Bridge::Kind::Revoked) {
			const auto heart = u"\u2764\uFE0F"_q;
			const auto own = ownReaction(*message);
			_core->react(_chat, own.id, (own.emoji == heart) ? QString() : heart);
		}
	}, _inner->lifetime());
	_inner->quoteClicks() | rpl::on_next([=](QString id) {
		jumpToMessage(id);
	}, _inner->lifetime());
	_inner->pollClicks() | rpl::on_next([=](std::pair<QString, int> click) {
		const auto message = _inner->find(click.first);
		if (!message || !message->poll) {
			return;
		}
		const auto &poll = *message->poll;
		// One choice: pick it (again: retract). Several: toggle it.
		auto chosen = QStringList();
		for (auto i = 0; i != int(poll.options.size()); ++i) {
			const auto mine = i < int(poll.mine.size()) && poll.mine[i];
			const auto clicked = (i == click.second);
			if (poll.multiple ? (mine != clicked) : (clicked && !mine)) {
				chosen.push_back(poll.options[i]);
			}
		}
		_core->pollVote(_chat, click.first, chosen);
	}, _inner->lifetime());
	_inner->soundClicks() | rpl::on_next([=](QString id) {
		playStickerSound(id);
	}, _inner->lifetime());
	_inner->buttonClicks() | rpl::on_next([=](std::pair<QString, int> click) {
		businessButtonClicked(click.first, click.second);
	}, _inner->lifetime());
	_inner->selectionChanges() | rpl::on_next([=] {
		updateSelectionBar();
	}, _inner->lifetime());
	_inner->chatClicks() | rpl::on_next([=](QString jid) {
		_chatRequests.fire_copy(jid);
	}, _inner->lifetime());
	_inner->avatarClicks() | rpl::on_next([=](QString jid) {
		_profileRequests.fire_copy(jid);
	}, _inner->lifetime());
	// "@digits" in WhatsApp text: a phone number or a LID; show the name we
	// know for it (otherwise leave it as typed).
	// Our own name for our photo (Telegram's layout shows it).
	const auto me = std::make_shared<Bridge::Profile>();
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		*me = profile;
		Window::SetOwnProfileName(profile.name);
		_inner->update();
	}, _inner->lifetime());
	_core->fetchProfile();
	_inner->setEditHistory([=](const QString &id) {
		auto result = _core->editHistory(_chat, id);
		for (auto &[ts, text] : result) {
			text = _core->withNames(text);
		}
		return result;
	});
	_inner->setNameResolver([=](const QString &jid) {
		const auto user = [](const QString &j) { return j.section(u'@', 0, 0).section(u':', 0, 0); };
		if (!me->jid.isEmpty() && user(jid) == user(me->jid) && !me->name.isEmpty()) {
			return me->name;
		}
		return _core->chatTitle(jid);
	});
	_inner->setMentionResolver([=](const QString &digits) {
		const auto person = _core->mentioned(digits);
		return Ui::Whatagram::MentionTarget{ person.name, person.jid };
	});
	_inner->setMediaLoader([=](const QString &id) {
		return _core->mediaBytes(_chat, id);
	});
	_inner->setPhotoStreamLoader([=](const QString &id) {
		return _core->openMediaStream(_chat, id);
	});
	_inner->thumbRequests() | rpl::on_next([=](QString id) {
		_core->downloadThumb(_chat, id);
	}, _inner->lifetime());
	_inner->downloadRequests() | rpl::on_next([=](QString id) {
		_core->downloadMedia(_chat, id);
	}, _inner->lifetime());
	_inner->prefetchRequests() | rpl::on_next([=](QStringList ids) {
		_core->prefetchMedia(_chat, ids);
	}, _inner->lifetime());
	_inner->mediaClicks() | rpl::on_next([=](QString id) {
		openMedia(id);
	}, _inner->lifetime());
	_inner->seekRequests() | rpl::on_next([=](std::pair<QString, double> seek) {
		const auto &track = _player->track();
		if (track && track->chat == _chat && track->id == seek.first) {
			_player->seek(seek.second);
		} else if (const auto message = _inner->find(seek.first)) {
			playVoice(*message, seek.second);
		}
	}, _inner->lifetime());
	_inner->speedRequests() | rpl::on_next([=](std::optional<QPoint> menuAt) {
		if (!menuAt) {
			_player->cycleSpeed();
			return;
		}
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		Media::FillSpeedMenu(_menu.get(), _player->speed(), [=](double speed) {
			_player->setSpeed(speed);
		});
		_menu->popup(*menuAt);
	}, _inner->lifetime());
}

struct ResolvedReactor {
	QString jid;
	QString name;
	QString emoji;
	bool me = false;
	QString message;
};

// Who reacted to a message, or to any of an album's, newest first, with
// names to show.
[[nodiscard]] static std::vector<ResolvedReactor> ResolveReactors(
		not_null<Bridge::Core*> core,
		const QString &chat,
		const QStringList &ids) {
	auto result = std::vector<ResolvedReactor>();
	for (const auto &reactor : core->reactors(chat, ids)) {
		const auto name = reactor.me
			? u"You"_q
			: [&] {
				const auto title = core->chatTitle(reactor.sender);
				return title.isEmpty()
					? Ui::Whatagram::FormatPhoneNumber(Ui::Whatagram::FallbackTitle(reactor.sender))
					: title;
			}();
		// Our own reactions come with our device jid; the photo is
		// stored under the account's jid.
		const auto jid = (reactor.me && !core->myJid().isEmpty())
			? core->myJid()
			: reactor.sender;
		result.push_back({ jid, name, reactor.emoji, reactor.me, reactor.message });
	}
	return result;
}

QStringList Widget::bubbleIds(const QString &id) const {
	const auto album = _inner->albumIds(id);
	return album.empty() ? QStringList{ id } : QStringList(album.begin(), album.end());
}

Widget::OwnReaction Widget::ownReaction(const Bridge::Message &message) const {
	const auto mine = [](const Bridge::Message &m) {
		const auto i = ranges::find(m.reactions, true, &Bridge::Reaction::mine);
		return (i != end(m.reactions)) ? i->emoji : QString();
	};
	auto result = OwnReaction{ message.id, mine(message) };
	if (result.emoji.isEmpty() && !message.album.isEmpty()) {
		// What was given to the album as a whole shows on its first photo.
		if (const auto first = _inner->find(bubbleIds(message.id).front())) {
			if (const auto emoji = mine(*first); !emoji.isEmpty()) {
				result = { first->id, emoji };
			}
		}
	}
	return result;
}

void Widget::showReactorsMenu(const QString &id, const QString &emoji, QPoint globalPosition) {
	// WhatsApp: a group's reaction shows who reacted with it. Our own row
	// takes it back; adding this reaction is one more click, not a slip.
	const auto chat = _chat;
	auto reactors = ResolveReactors(_core, chat, bubbleIds(id));
	reactors.erase(ranges::remove_if(reactors, [&](const ResolvedReactor &r) {
		return r.emoji != emoji;
	}), reactors.end());
	if (reactors.empty()) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	constexpr auto kMaxShown = 30;
	auto shown = 0;
	auto mine = false;
	for (const auto &reactor : reactors) {
		if (++shown > kMaxShown) {
			_menu->addAction(u"and %1 more"_q.arg(int(reactors.size()) - kMaxShown), [] {})->setEnabled(false);
			break;
		}
		const auto jid = reactor.jid;
		if (reactor.me) {
			mine = true;
			const auto on = reactor.message;
			_menu->addAction(base::make_unique_q<PersonItem>(
				_menu->menu(),
				jid,
				u"You \u00B7 click to remove"_q,
				QString(),
				QStringList{ reactor.emoji },
				[=] { _core->react(chat, on, QString()); }));
		} else {
			_menu->addAction(base::make_unique_q<PersonItem>(
				_menu->menu(),
				jid,
				reactor.name,
				QString(),
				QStringList{ reactor.emoji },
				[=] { _profileRequests.fire_copy(jid); }));
		}
	}
	if (!mine) {
		_menu->addSeparator();
		_menu->addAction(u"React with %1"_q.arg(emoji), [=] {
			_core->react(chat, id, emoji);
		}, &st::menuIconReactions);
	}
	_menu->popup(globalPosition);
}

void Widget::addPeopleRow(const Bridge::Message &message) {
	// As in tdesktop: one row at the end for who saw and who reacted. In a
	// chat with one person the reaction under a message says who it was.
	const auto chat = _chat;
	const auto id = message.id;
	const auto own = message.fromMe;
	const auto bubble = bubbleIds(id);
	const auto build = [=, group = _group] {
		return BuildPeopleRow(_core, message, chat, bubble, group);
	};
	const auto state = build();
	if (!own && (!_group || !state.list)) {
		return;
	}
	const auto showInfo = [=] {
		if (own) {
			Ui::CreateChild<Window::MessageInfoBox>(window(), _core, chat, id);
		}
	};
	_menu->addSeparator();
	auto item = base::make_unique_q<PeopleRowItem>(_menu->menu(), state, showInfo);
	const auto row = item.get();
	const auto menu = _menu.get();
	const auto action = menu->addAction(std::move(item));
	const auto fill = [=](const MessagePeople &people) {
		const auto sub = menu->ensureSubmenu(action, st::popupMenuWithIcons);
		if (!sub->isHidden()) {
			return; // Somebody is reading it: not under their mouse.
		}
		sub->clearActions();
		fillPeopleList(sub, people, own, showInfo);
	};
	if (state.list) {
		fill(state.people);
	}
	const auto refresh = [=] {
		const auto updated = build();
		if (updated.list) {
			fill(updated.people);
		} else {
			menu->removeSubmenu(action);
		}
		row->refresh(updated);
	};
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
		const auto ours = change.ids.isEmpty() || ranges::any_of(bubble, [&](const QString &one) {
			return change.ids.contains(one);
		});
		if (change.chat == chat && ours) {
			// Not from inside a click in the list, which this may remove.
			QTimer::singleShot(0, row, refresh);
		}
	}, row->lifetime());
}

void Widget::fillPeopleList(
		not_null<Ui::PopupMenu*> menu,
		const MessagePeople &people,
		bool own,
		Fn<void()> showInfo) {
	constexpr auto kMaxSeen = 20;
	constexpr auto kMaxDelivered = 10;
	const auto chat = _chat;
	const auto addPeople = [&](const std::vector<MessagePerson> &list, int limit) {
		auto shown = 0;
		for (const auto &person : list) {
			if (++shown > limit) {
				const auto more = u"and %1 more"_q.arg(int(list.size()) - limit);
				if (own) {
					menu->addAction(more, showInfo);
				} else {
					menu->addAction(more, [] {})->setEnabled(false);
				}
				break;
			}
			const auto jid = person.jid;
			if (person.me) {
				menu->addAction(base::make_unique_q<PersonItem>(
					menu->menu(),
					jid,
					u"You"_q,
					u"Click to remove"_q,
					person.emoji,
					[=, ids = person.reactedTo] {
						for (const auto &id : ids) {
							_core->react(chat, id, QString());
						}
					}));
				continue;
			}
			const auto when = person.played
				? (u"Played "_q + FormatReceiptTime(person.played))
				: person.seen
				? FormatReceiptTime(person.seen)
				: (own && !person.emoji.isEmpty())
				? u"Reacted"_q
				: person.delivered
				? FormatReceiptTime(person.delivered)
				: QString();
			menu->addAction(base::make_unique_q<PersonItem>(
				menu->menu(),
				jid,
				PersonName(_core, jid),
				when,
				person.emoji,
				[=] { _profileRequests.fire_copy(jid); }));
		}
	};
	if (!own) {
		addPeople(people.seen, kMaxSeen);
		return;
	}
	const auto addHeader = [&](const QString &text, const QString &count, const style::icon &icon, bool accent) {
		if (!menu->empty()) {
			menu->addSeparator();
		}
		menu->addAction(base::make_unique_q<ReceiptSectionHeaderItem>(
			menu->menu(),
			text,
			count,
			&icon,
			accent));
	};
	if (!people.seen.empty()) {
		// Only our own reaction so far: nobody saw it yet.
		addHeader(
			people.seenCount ? u"Seen by"_q : u"Reactions"_q,
			!people.seenCount
				? QString()
				: people.total
				? u"%1 of %2"_q.arg(people.seenCount).arg(people.total)
				: QString::number(people.seenCount),
			people.seenCount ? st::historyReadIcon : st::menuIconReactions,
			people.seenCount > 0);
		addPeople(people.seen, kMaxSeen);
	}
	if (!people.delivered.empty()) {
		addHeader(
			u"Delivered to"_q,
			QString::number(people.delivered.size()),
			st::historyReceivedIcon,
			false);
		addPeople(people.delivered, kMaxDelivered);
	}
	if (people.awaiting > 0) {
		addHeader(u"Awaiting delivery"_q, QString::number(people.awaiting), st::historySentIcon, false);
	}
	menu->addSeparator();
	menu->addAction(u"Message info"_q, showInfo, &st::menuIconInfo);
}

void Widget::showMessageMenu(const Bridge::Message &message, QPoint globalPosition) {
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto chat = _chat;
	const auto id = message.id;
	const auto revoked = (message.kind == Bridge::Kind::Revoked);
	const auto pending = (message.fromMe && message.status <= Bridge::Status::Pending);
	const auto failed = (message.fromMe && message.status == Bridge::Status::Failed);
	const auto age = QDateTime::currentSecsSinceEpoch() - message.ts;
	auto needSeparator = false;
	const auto beginGroup = [&] {
		if (needSeparator) {
			_menu->addSeparator();
			needSeparator = false;
		}
	};
	// Reactions first on every message, always in the same place.
	if (!revoked && !pending) {
		const auto [reactTo, mine] = ownReaction(message);
		_menu->addAction(base::make_unique_q<QuickReactions>(
			_menu->menu(),
			mine,
			[=, reactTo = reactTo, mine = mine](QString emoji) {
				_core->react(chat, reactTo, (emoji == mine) ? QString() : emoji);
			},
			[=, reactTo = reactTo] {
				// Any emoji: the panel picks the reaction.
				_reactTarget = reactTo;
				showEmojiPanel();
			}));
		needSeparator = true;
	}
	// Right click on a link: compact contextual link header (domain, path, copy, open).
	auto linkCopyText = QString();
	if (const auto link = std::exchange(_menuLink, QString());
			!link.isEmpty() && !link.startsWith(Ui::Whatagram::kMentionScheme)) {
		const auto info = ParseLinkHeader(link);
		linkCopyText = info.copyText;
		const auto isPhone = info.isPhone;
		const auto digits = isPhone ? link.mid(Ui::Whatagram::kPhoneScheme.size()) : QString();
		beginGroup();
		_menu->addAction(base::make_unique_q<LinkHeaderItem>(
			_menu->menu(),
			info,
			[=] {
				if (isPhone) {
					_phoneRequests.fire_copy(digits);
				} else {
					UrlClickHandler::Open(link);
				}
			},
			[=] {
				QGuiApplication::clipboard()->setText(linkCopyText);
				Window::ShowFeedbackToast(
					window(),
					isPhone ? u"Phone number copied."_q : u"Link copied."_q,
					Window::FeedbackCategory::Clipboard);
			}));
		needSeparator = true;
	}
	// Group 3: Frequent messaging actions.
	const auto album = !revoked ? _inner->albumIds(id) : std::vector<QString>();
	const auto hasTextCopy = !message.text.isEmpty()
		&& (_inner->hasTextSelection() && _inner->textSelectionItem() == message.id
			|| linkCopyText.isEmpty()
			|| message.text.trimmed() != linkCopyText);
	const auto editable = (message.kind == Bridge::Kind::Text)
		|| (!message.text.isEmpty()
			&& (message.kind == Bridge::Kind::Image
				|| message.kind == Bridge::Kind::Video
				|| message.kind == Bridge::Kind::Document));
	const auto canEdit = message.fromMe
		&& !channel()
		&& !revoked
		&& !pending
		&& editable
		&& age < kEditWindow;
	auto failedAlbumMembers = std::vector<QString>();
	if (album.size() > 1 && !revoked) {
		for (const auto &member : album) {
			if (const auto row = _inner->find(member); row && row->status == Bridge::Status::Failed) {
				failedAlbumMembers.push_back(member);
			}
		}
	}
	const auto hasFrequent = failed
		|| (!revoked && !pending)
		|| (message.kind == Bridge::Kind::Sticker && !revoked)
		|| (message.card && !message.card->phone.isEmpty())
		|| (message.media && message.media->cached && !revoked && !message.expiresAt)
		|| (!failedAlbumMembers.empty() && (!failed || failedAlbumMembers.size() > 1))
		|| (album.size() > 1 && !revoked && !message.expiresAt)
		|| hasTextCopy
		|| canEdit;
	if (hasFrequent) {
		beginGroup();
		if (failed) {
			_menu->addAction(u"Retry"_q, [=] {
				_core->retry(chat, id);
			}, &st::menuIconRetry);
		}
		if (!revoked && !pending) {
			if (!channel()) {
				_menu->addAction(u"Reply"_q, [=, message = message] {
					startReply(message);
				}, &st::menuIconReply);
			}
			if (_group && !message.fromMe && message.sender.endsWith(u"@s.whatsapp.net"_q)) {
				_menu->addAction(u"Reply privately"_q, [=, message = message] {
					_privateReply = std::make_pair(chat, message);
					_chatRequests.fire_copy(message.sender);
				}, &st::menuIconReply);
			}
			_menu->addAction(u"Forward"_q, [=] {
				_forwardRequests.fire({ chat, id });
			}, &st::menuIconForward);
			if (album.size() > 1) {
				auto list = QStringList();
				list.reserve(album.size());
				for (const auto &memberId : album) {
					list.push_back(memberId);
				}
				_menu->addAction(u"Forward album"_q, [=] {
					_forwardManyRequests.fire({ chat, list });
				}, &st::menuIconForward);
			}
		}
		if (message.kind == Bridge::Kind::Sticker && !revoked) {
			const auto favorite = _core->stickerIsFavorite(chat, id);
			_menu->addAction(favorite ? u"Remove from favorites"_q : u"Add to favorites"_q, [=] {
				_core->setFavoriteSticker(chat, id, !favorite);
				Window::ShowFeedbackToast(window(), favorite ? u"Removed from favorites."_q : u"Added to favorites."_q);
			}, favorite ? &st::menuIconUnfave : &st::menuIconFave);
		}
		if (message.card && !message.card->phone.isEmpty()) {
			const auto phone = message.card->phone;
			_menu->addAction(u"Copy phone number"_q, [=] {
				QGuiApplication::clipboard()->setText(u"+"_q + phone);
				Window::ShowFeedbackToast(window(), u"Phone number copied."_q, Window::FeedbackCategory::Clipboard);
			}, &st::menuIconCopy);
		}
		// Disappearing media is not copied out of the chat (as in the viewer).
		if (message.media && message.media->cached && !revoked && !message.expiresAt) {
			const auto media = *message.media;
			_menu->addAction(u"Save as\u2026"_q, [=] {
				saveMedia(chat, id, media);
			}, &st::menuIconDownload);
		}
		if (!failedAlbumMembers.empty() && (!failed || failedAlbumMembers.size() > 1)) {
			_menu->addAction(u"Retry failed album items"_q, [=] {
				for (const auto &member : failedAlbumMembers) {
					_core->retry(chat, member);
				}
			}, &st::menuIconRetry);
		}
		if (album.size() > 1 && !revoked && !message.expiresAt) {
			_menu->addAction(u"Save all…"_q, [=] {
				saveAlbum(chat, album);
			}, &st::menuIconDownload);
		}
		if (hasTextCopy) {
			if (_inner->hasTextSelection() && _inner->textSelectionItem() == message.id) {
				_menu->addAction(u"Copy selected text"_q, [selected = _inner->selectedText()] {
					TextUtilities::SetClipboardText(selected);
				}, &st::menuIconCopy);
			} else {
				_menu->addAction(u"Copy text"_q, [text = _core->plainText(message)] {
					QGuiApplication::clipboard()->setText(text);
				}, &st::menuIconCopy);
			}
			if (Window::Translation::CurrentProvider() != Window::Translation::Provider::Off
				&& !message.text.trimmed().isEmpty()) {
				_menu->addAction(u"Translate"_q, [=, text = _core->plainText(message)] {
					Window::Translation::ShowTranslation(window(), text);
				}, &st::menuIconTranslate);
			}
		}
		if (canEdit) {
			_menu->addAction(u"Edit"_q, [=, message = message] {
				startEdit(message);
			}, &st::menuIconEdit);
		}
		needSeparator = true;
	}
	// Group 4: Star (before Pin), Pin, Select, Report.
	beginGroup();
	if (!revoked && !pending) {
		const auto starred = message.starred;
		_menu->addAction(starred ? u"Unstar"_q : u"Star"_q, [=] {
			_core->star(chat, id, !starred);
		}, &st::menuIconStar);
		if (album.size() > 1) {
			auto change = std::vector<QString>();
			const auto unstar = ranges::all_of(album, [&](const QString &member) {
				const auto row = _inner->find(member);
				return row && row->starred;
			});
			for (const auto &member : album) {
				if (const auto row = _inner->find(member); row
					&& row->starred == unstar
					&& !(row->fromMe && row->status <= Bridge::Status::Pending)) {
					change.push_back(member);
				}
			}
			if (!change.empty()) {
				_menu->addAction(unstar ? u"Unstar album"_q : u"Star album"_q, [=] {
					for (const auto &member : change) {
						_core->star(chat, member, !unstar);
					}
				}, &st::menuIconStar);
			}
		}
		if (message.expiresAt > 0 || message.kept) {
			const auto keep = !message.kept;
			_menu->addAction(keep ? u"Keep in chat"_q : u"Stop keeping"_q, [=] {
				_core->keepMessage(chat, id, keep);
			}, keep ? &st::menuIconKeep : &st::menuIconTimer);
		}
		const auto pinned = ranges::contains(_pins, id, &Bridge::Message::id);
		if (pinned) {
			_menu->addAction(u"Unpin"_q, [=] {
				_core->pinMessage(chat, id, 0);
			}, &st::menuIconUnpinMessage);
		} else if (!channel()) {
			const auto pinAction = _menu->addAction(
				u"Pin\u2026"_q,
				[] {},
				&st::menuIconPinMessage);
			const auto sub = _menu->ensureSubmenu(pinAction, st::popupMenuWithIcons);
			for (const auto &[secs, text] : {
					std::pair{ 86400, u"Pin for 24 hours"_q },
					std::pair{ 7 * 86400, u"Pin for 7 days"_q },
					std::pair{ 30 * 86400, u"Pin for 30 days"_q } }) {
				sub->addAction(text, [=, secs = secs] {
					_core->pinMessage(chat, id, secs);
				});
			}
		}
	}
	_menu->addAction(u"Select"_q, [=] {
		if (_inner) {
			_inner->toggleSelected(id);
		}
	}, &st::menuIconSelect);
	if (!message.fromMe && !revoked) {
		_menu->addAction(u"Report"_q, [=] {
			const auto group = chat.endsWith(u"@g.us"_q);
			const auto report = [=] { _core->report(chat, id); };
			if (group) {
				Ui::CreateChild<Window::ConfirmBox>(
					window(),
					u"Report this message?"_q,
					u"This message will be sent to WhatsApp. No one in the group will be notified."_q,
					u"Report"_q,
					report);
			} else {
				Ui::CreateChild<Window::ConfirmBox>(
					window(),
					u"Report this message?"_q,
					u"This message will be sent to WhatsApp. The contact won't be notified."_q,
					u"Block contact"_q,
					false,
					u"Report"_q,
					[=](bool block) {
						report();
						if (block) {
							_core->setBlocked(chat, true);
						}
					});
			}
		}, &st::menuIconReport);
	}
	needSeparator = true;
	// Group 5: Deletion.
	beginGroup();
	if (failed) {
		_menu->addAction(u"Cancel failed send"_q, [=] {
			_core->cancelFailed(chat, id);
		}, &st::menuIconDeleteMe);
	}
	if (album.size() > 1 && !revoked) {
		const auto everyone = !channel() && ranges::all_of(album, [&](const QString &member) {
			const auto row = _inner->find(member);
			return row && CanDeleteForEveryone(*row);
		});
		AddAttentionAction(_menu.get(), u"Delete album…"_q, [=] {
			const auto remove = crl::guard(this, [=](bool everyone) {
				for (const auto &member : album) {
					if (_replyTo == member || _editing == member) {
						cancelReplyOrEdit();
					}
					if (everyone) {
						_core->revokeMessage(chat, member);
					} else {
						_core->deleteForMe(chat, member);
					}
				}
			});
			const auto text = u"Delete all items in this album from your chat?"_q;
			if (everyone) {
				Ui::CreateChild<Window::ConfirmBox>(window(), u"Delete album"_q,
					text, u"Delete for everyone"_q, false, u"Delete"_q, remove);
			} else {
				Ui::CreateChild<Window::ConfirmBox>(window(), u"Delete album"_q,
					text, u"Delete"_q, [=] { remove(false); }, true);
			}
		}, &st::menuIconDeleteAttention);
	}
	if (!channel() && CanDeleteForEveryone(message)) {
		const auto deleteAction = AddAttentionAction(
			_menu.get(),
			u"Delete"_q,
			nullptr,
			&st::menuIconDeleteAttention,
			true);
		const auto sub = _menu->ensureSubmenu(deleteAction, st::popupMenuWithIcons);
		sub->addAction(u"For me"_q, [=] {
			if (_replyTo == id || _editing == id) {
				cancelReplyOrEdit();
			}
			_core->deleteForMe(chat, id);
		}, &st::menuIconDeleteMe);
		AddAttentionAction(
			sub,
			u"For everyone"_q,
			[=] {
				_core->revokeMessage(chat, id);
			},
			&st::menuIconDeleteAttention);
	} else {
		AddAttentionAction(_menu.get(), u"Delete for me"_q, [=] {
			if (_replyTo == id || _editing == id) {
				cancelReplyOrEdit();
			}
			_core->deleteForMe(chat, id);
		}, &st::menuIconDeleteAttention);
	}
	if (!revoked && !pending) {
		addPeopleRow(message);
	}
	_menu->popup(globalPosition);
	menuShot();
}

int Widget::replyBarHeight() const {
	const auto full = _replyBarShown ? st::historyReplyHeight : 0;
	return _replyBarAnimation.animating()
		? int(std::round(_replyBarAnimation.value(full)))
		: full;
}

int Widget::previewBarHeight() const {
	const auto full = _previewBarShown ? st::historyReplyHeight : 0;
	return _previewBarAnimation.animating()
		? int(std::round(_previewBarAnimation.value(full)))
		: full;
}

int Widget::barHeight() const {
	return previewBarHeight() + replyBarHeight();
}

void Widget::saveMedia(const QString &chat, const QString &id, const Bridge::Media &media) {
	auto source = _core->openMediaStream(chat, id);
	if (!source) {
		Window::ShowFeedbackToast(window(), u"The file is not downloaded yet."_q, Window::FeedbackCategory::Storage, Window::FeedbackSeverity::Warning);
		return;
	}
	const auto suffix = QMimeDatabase().mimeTypeForName(media.mime.section(u';', 0, 0)).preferredSuffix();
	const auto name = !media.fileName.isEmpty()
		? media.fileName
		: u"whatsapp_"_q
			+ QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q)
			+ (suffix.isEmpty() ? QString() : (u'.' + suffix));
	const auto location = (media.kind == Bridge::Kind::Image)
		? QStandardPaths::PicturesLocation
		: (media.kind == Bridge::Kind::Video)
		? QStandardPaths::MoviesLocation
		: QStandardPaths::DownloadLocation;
	const auto folder = QStandardPaths::writableLocation(location);
	const auto path = QFileDialog::getSaveFileName(this, u"Save as"_q, folder + u'/' + name);
	if (path.isEmpty()) {
		return;
	}
	if (!Ui::Whatagram::CopyDeviceToFile(*source, path)) {
		Window::ShowFeedbackToast(window(), u"Could not save the file."_q, Window::FeedbackCategory::Storage, Window::FeedbackSeverity::Warning);
		return;
	}
	Window::ShowFeedbackToast(window(), u"Saved to "_q + QFileInfo(path).fileName(), Window::FeedbackCategory::Storage);
}

void Widget::saveAlbum(const QString &chat, const std::vector<QString> &ids) {
	if (ids.empty()) {
		return;
	}
	const auto folder = QFileDialog::getExistingDirectory(this, u"Save album"_q,
		QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
	if (folder.isEmpty()) {
		return;
	}
	struct Transfer {
		rpl::lifetime lifetime;
		QStringList pending;
		int saved = 0;
		bool finished = false;
	};
	const auto transfer = std::make_shared<Transfer>();
	for (const auto &id : ids) {
		transfer->pending.push_back(id);
	}
	const auto job = new QTimer(this);
	job->setSingleShot(true);
	QObject::connect(job, &QObject::destroyed, [transfer] { transfer->lifetime.destroy(); });
	const auto finish = [=] {
		if (std::exchange(transfer->finished, true)) {
			return;
		}
		job->stop();
		job->deleteLater();
		Window::ShowFeedbackToast(window(), transfer->saved == int(ids.size())
			? u"Saved %1 items."_q.arg(transfer->saved)
			: u"Saved %1 of %2 items."_q.arg(transfer->saved).arg(ids.size()),
			Window::FeedbackCategory::Storage);
	};
	const auto storeFiles = [=] {
		if (transfer->finished) {
			return;
		}
		const auto rows = _core->messagesById(chat, transfer->pending);
		const auto stamp = QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q);
		const auto dir = QDir(folder);
		for (const auto &message : rows) {
			if (!message.media || message.deleted || !message.media->cached) {
				continue;
			} else if (message.expiresAt > 0) {
				transfer->pending.removeAll(message.id);
				continue;
			}
			transfer->pending.removeAll(message.id);
			auto stream = _core->openMediaStream(chat, message.id);
			if (!stream) {
				continue;
			}
			const auto index = ranges::find(ids, message.id) - ids.begin() + 1;
			const auto base = u"whatsapp_%1_%2"_q.arg(stamp).arg(index);
			const auto suffix = QMimeDatabase().mimeTypeForName(message.media->mime.section(u';', 0, 0)).preferredSuffix();
			const auto ext = suffix.isEmpty() ? QString() : u'.' + suffix;
			auto name = base + ext;
			for (auto copy = 1; QFileInfo::exists(dir.filePath(name)); ++copy) {
				name = u"%1 (%2)%3"_q.arg(base).arg(copy).arg(ext);
			}
			if (Ui::Whatagram::CopyDeviceToFile(*stream, dir.filePath(name))) {
				++transfer->saved;
			}
		}
		if (transfer->pending.isEmpty()) {
			finish();
		}
	};
	connect(job, &QTimer::timeout, this, finish);
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &update) {
		if (update.chat == chat) {
			storeFiles();
		}
	}, transfer->lifetime);
	_core->mediaProgress() | rpl::on_next([=](const Bridge::MediaProgress &update) {
		if (!transfer->finished && update.chat == chat && update.done < 0 && transfer->pending.removeAll(update.id) && transfer->pending.isEmpty()) {
			finish();
		}
	}, transfer->lifetime);
	storeFiles();
	if (!transfer->finished) {
		job->start(60000);
		for (const auto &id : std::as_const(transfer->pending)) {
			_core->downloadMedia(chat, id);
		}
	}
}

void Widget::showEventBox() {
	const auto chat = _chat;
	const auto box = Ui::CreateChild<Window::EventBox>(window());
	box->created() | rpl::on_next([=](Window::NewEvent event) {
		_core->createEvent(chat, event.name, event.description, event.location, event.start.toSecsSinceEpoch());
	}, box->lifetime());
}

void Widget::chooseContact() {
	const auto chat = _chat;
	const auto box = Ui::CreateChild<Window::ForwardBox>(window(), _core, Window::ForwardBox::Mode::NewChat);
	box->chosen() | rpl::on_next([=](QString jid) {
		_core->sendContact(chat, jid, _core->chatTitle(jid));
	}, box->lifetime());
}

void Widget::chooseLocation() {
	// WhatsApp's computers can't pick a place on a map: coordinates, or
	// a map link that has them (Google Maps' "@lat,lng" or "q=lat,lng").
	const auto chat = _chat;
	Ui::CreateChild<Window::InputBox>(
		window(),
		u"Send location"_q,
		u"Coordinates or a Google Maps link"_q,
		QString(),
		u"Send"_q,
		[=](QString text) {
			static const auto re = QRegularExpression(u"(-?\\d{1,2}(?:\\.\\d+)?)\\s*,\\s*(-?\\d{1,3}(?:\\.\\d+)?)"_q);
			const auto match = re.match(text);
			const auto latitude = match.hasMatch() ? match.captured(1).toDouble() : 0.;
			const auto longitude = match.hasMatch() ? match.captured(2).toDouble() : 0.;
			if (!match.hasMatch() || std::abs(latitude) > 90. || std::abs(longitude) > 180.) {
				Window::ShowFeedbackToast(window(), u"No coordinates found. Paste them as \"-23.55, -46.63\" or a map link."_q, Window::FeedbackCategory::Action, Window::FeedbackSeverity::Warning);
				return;
			}
			_core->sendLocation(chat, latitude, longitude, QString(), QString());
		});
}

void Widget::playStickerSound(const QString &id) {
	const auto message = _inner ? _inner->find(id) : nullptr;
	if (!message || !message->sound || !Window::StickerSounds()) {
		return;
	}
	if (_soundPlayer && _soundPlayer->playbackState() == QMediaPlayer::PlayingState) {
		const auto same = (_soundPlayer->property("sticker").toString() == id);
		_soundPlayer->stop();
		_inner->setSoundPlaying(QString());
		if (same) {
			return; // a second click silences it
		}
	}
	if (!message->soundCached) {
		_soundPending = id;
		_core->downloadMedia(_chat, id + u"#audio"_q);
		return;
	}
	const auto path = _core->stickerSoundPath(_chat, id);
	if (path.isEmpty()) {
		return;
	}
	_player->pause();
	if (!_soundPlayer) {
		_soundPlayer = std::make_unique<QMediaPlayer>();
		_soundOutput = std::make_unique<QAudioOutput>();
		Media::ApplyOutputDevice(_soundOutput.get());
		_soundPlayer->setAudioOutput(_soundOutput.get());
		connect(_soundPlayer.get(), &QMediaPlayer::playbackStateChanged, this, [=](QMediaPlayer::PlaybackState state) {
			if (state == QMediaPlayer::StoppedState && _inner) {
				_inner->setSoundPlaying(QString());
			}
		});
	}
	_soundPlayer->setProperty("sticker", id);
	_soundPlayer->setSource(QUrl::fromLocalFile(path));
	_soundPlayer->setLoops(3);
	_soundPlayer->play();
	_inner->setSoundPlaying(id);
}

void Widget::businessButtonClicked(const QString &id, int index) {
	const auto message = _inner->find(id);
	if (!message || index < 0 || index >= int(message->buttons.size())) {
		return;
	}
	const auto button = message->buttons[index];
	using Kind = Bridge::BusinessButton::Kind;
	switch (button.kind) {
	case Kind::Url:
		UrlClickHandler::Open(QUrl::fromUserInput(button.target).toString());
		break;
	case Kind::Copy:
		QGuiApplication::clipboard()->setText(button.target);
		Window::ShowFeedbackToast(window(), u"Code copied."_q, Window::FeedbackCategory::Clipboard);
		break;
	case Kind::Call: {
		// A computer can't place a phone call itself: WhatsApp's choices.
		auto digits = button.target;
		digits.remove(QRegularExpression(u"[^0-9]"_q));
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_menu->addAction(u"Call "_q + button.target, [=] {
			QDesktopServices::openUrl(QUrl(u"tel:+"_q + digits));
		}, &st::menuIconPhone);
		if (!digits.isEmpty()) {
			_menu->addAction(u"Message "_q + button.target, [=] {
				_phoneRequests.fire_copy(digits);
			}, &st::menuIconChats);
		}
		_menu->addAction(u"Copy phone number"_q, [=] {
			QGuiApplication::clipboard()->setText(button.target);
		}, &st::menuIconCopy);
		_menu->popup(QCursor::pos());
	} break;
	case Kind::Reply:
	case Kind::Join:
	case Kind::Rsvp:
		_core->buttonReply(_chat, id, index);
		break;
	case Kind::List: {
		const auto rows = _core->listRows(_chat, id, index);
		if (rows.empty()) {
			Window::ShowFeedbackToast(window(), u"Open this list on your phone."_q);
			break;
		}
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		auto section = QString();
		for (auto i = 0; i != int(rows.size()); ++i) {
			const auto &row = rows[i];
			if (row.section != section && !row.section.isEmpty()) {
				if (i > 0) {
					_menu->addSeparator();
				}
				_menu->addAction(row.section, [] {})->setEnabled(false);
			}
			section = row.section;
			const auto text = row.description.isEmpty()
				? row.title
				: (row.title + u" \u2014 "_q + row.description);
			_menu->addAction(text, [=] {
				_core->buttonReply(_chat, id, index, i);
			});
		}
		_menu->popup(QCursor::pos());
	} break;
	case Kind::Phone:
		Window::ShowFeedbackToast(window(), u"Open this on your phone to continue."_q);
		break;
	}
}

void Widget::syncPreviewBar(bool animate) {
	const auto shown = _previewController.barVisible();
	if (shown) {
		_previewShownTitle = _previewController.displayTitle();
		_previewShownDesc = _previewController.displayDescription();
		_previewThumbnail = _previewController.displayThumbnail();
	} else if (!animate || !isVisible()) {
		_previewShownTitle.clear();
		_previewShownDesc.clear();
		_previewThumbnail = QImage();
	}
	_previewCancel->setVisible(_previewController.cancelVisible());
	if (_previewBarShown != shown) {
		const auto from = previewBarHeight();
		_previewBarShown = shown;
		if (animate && isVisible()) {
			_previewBarAnimation.start([=] {
				updateControlsGeometry();
				update();
			}, from, shown ? st::historyReplyHeight : 0, 160, anim::easeOutCirc);
		} else {
			_previewBarAnimation.stop();
		}
	}
	updateControlsGeometry();
	update();
}

void Widget::checkLinkPreview() {
	if (channel()) {
		return; // a post goes without one
	}
	const auto action = _previewController.evaluateText(
		_field->getLastText(),
		!_editing.isEmpty(),
		(Window::LinkPreviewsEnabled() && !_core->phoneDisabledLinkPreviews()));
	if (action == ComposerPreviewController::UpdateAction::None) {
		return;
	}
	if (action != ComposerPreviewController::UpdateAction::StartFetch) {
		if (_previewFetcher) {
			_previewFetcher->cancel();
		}
		syncPreviewBar(true);
		return;
	}
	syncPreviewBar(true);
	if (!_previewFetcher) {
		_previewFetcher = std::make_unique<Window::LinkPreviewFetcher>();
	}
	const auto chat = _chat;
	const auto rawUrl = _previewController.rawUrl();
	_previewFetcher->fetch(rawUrl, crl::guard(this, [=](std::optional<Window::LinkPreviewData> data) {
		if (_previewController.onFetchResult(chat, rawUrl, std::move(data))) {
			syncPreviewBar(true);
		}
	}));
}

void Widget::enqueueMissingPreviews() {
	if (!_inner || !(Window::LinkPreviewsEnabled() && !_core->phoneDisabledLinkPreviews())) {
		return;
	}
	for (const auto &url : _inner->missingPreviewUrls()) {
		if (url != _hydratingUrl && !_hydrateQueue.contains(url)) {
			_hydrateQueue.push_back(url);
		}
	}
	pumpHydration();
}

void Widget::pumpHydration() {
	if (!_hydratingUrl.isEmpty() || _hydrateQueue.isEmpty() || !_inner || !(Window::LinkPreviewsEnabled() && !_core->phoneDisabledLinkPreviews())) {
		return;
	}
	const auto url = _hydrateQueue.takeFirst();
	if (const auto cached = Window::CachedLinkPreview(url)) {
		const auto wasAtBottom = atLiveBottom() || _pinToBottomOnOpen;
		const auto position = wasAtBottom ? std::nullopt : readingPosition();
		_inner->hydrateLinkPreview(url, Bridge::WebPage{
			.url = url,
			.title = cached->title.isEmpty() ? cached->site : cached->title,
			.description = cached->description,
			.thumbnail = cached->thumbnail,
		});
		if (wasAtBottom && !_hasNewer) {
			scrollToBottom();
		} else if (position) {
			const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
			restoreReadingPosition(*position);
		}
		pumpHydration();
		return;
	}
	if (Window::FailedLinkPreviewRecently(url)) {
		pumpHydration();
		return;
	}
	if (!_hydrateFetcher) {
		_hydrateFetcher = std::make_unique<Window::LinkPreviewFetcher>();
	}
	_hydratingUrl = url;
	const auto chat = _chat;
	_hydrateFetcher->fetch(url, crl::guard(this, [=](std::optional<Window::LinkPreviewData> data) {
		if (_chat != chat || _hydratingUrl != url) {
			return;
		}
		if (data) {
			if (_inner) {
				const auto wasAtBottom = atLiveBottom() || _pinToBottomOnOpen;
				const auto position = wasAtBottom ? std::nullopt : readingPosition();
				_inner->hydrateLinkPreview(url, Bridge::WebPage{
					.url = url,
					.title = data->title.isEmpty() ? data->site : data->title,
					.description = data->description,
					.thumbnail = data->thumbnail,
				});
				if (wasAtBottom && !_hasNewer) {
					scrollToBottom();
				} else if (position) {
					const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
					restoreReadingPosition(*position);
				}
			}
			if (data->pendingImage) {
				return; // Wait for the thumbnail callback before starting the next URL.
			}
		}
		_hydratingUrl.clear();
		pumpHydration();
	}));
}

void Widget::setBar(bool edit, const QString &id, const QString &title, const QString &text) {
	_replyTo = edit ? QString() : id;
	_replyChat.clear();
	_editing = edit ? id : QString();
	if (!id.isEmpty()) {
		// Closing keeps the old text on the bar while it slides away.
		_barTitle = title;
		_barText = Ui::Whatagram::WhatsAppPlain(text).simplified();
	}
	_barCancel->setVisible(!id.isEmpty());
	const auto shown = !id.isEmpty();
	if (_replyBarShown != shown) {
		const auto from = replyBarHeight();
		_replyBarShown = shown;
		if (isVisible()) {
			_replyBarAnimation.start([=] {
				updateControlsGeometry();
				update();
			}, from, shown ? st::historyReplyHeight : 0, 160, anim::easeOutCirc);
		}
	}
	updateSendButton(); // editing shows the send arrow
	updateControlsGeometry();
	update();
}

bool Widget::editLastMessage() {
	if (channel()) {
		return false;
	}
	const auto now = QDateTime::currentSecsSinceEpoch();
	const auto rows = _core->messagesBefore(_chat, std::nullopt, 40);
	for (auto i = rows.rbegin(); i != rows.rend(); ++i) {
		const auto editable = (i->kind == Bridge::Kind::Text)
			|| (!i->text.isEmpty()
				&& (i->kind == Bridge::Kind::Image
					|| i->kind == Bridge::Kind::Video
					|| i->kind == Bridge::Kind::Document));
		if (i->fromMe
			&& editable
			&& i->status != Bridge::Status::Pending
			&& i->status != Bridge::Status::Failed
			&& now - i->ts < kEditWindow) {
			startEdit(*i);
			return true;
		}
	}
	return false;
}

bool Widget::replyStep(bool older) {
	if (channel()) {
		return false;
	}
	const auto rows = _core->messagesBefore(_chat, std::nullopt, 200);
	auto index = -1;
	for (auto i = 0; i != int(rows.size()); ++i) {
		if (rows[i].id == _replyTo) {
			index = i;
		}
	}
	const auto replyable = [&](const Bridge::Message &m) {
		return m.kind != Bridge::Kind::Revoked && m.status != Bridge::Status::Pending;
	};
	if (older) {
		for (auto i = (index < 0 ? int(rows.size()) : index) - 1; i >= 0; --i) {
			if (replyable(rows[i])) {
				startReply(rows[i]);
				jumpToMessage(rows[i].id);
				return true;
			}
		}
		return index >= 0;
	} else if (index >= 0) {
		for (auto i = index + 1; i < int(rows.size()); ++i) {
			if (replyable(rows[i])) {
				startReply(rows[i]);
				jumpToMessage(rows[i].id);
				return true;
			}
		}
		cancelReplyOrEdit();
		return true;
	}
	return false;
}

void Widget::startReply(const Bridge::Message &message) {
	if (channel()) {
		return;
	}
	const auto name = message.fromMe
		? Window::OwnReplyName()
		: !message.senderName.isEmpty()
		? message.senderName
		: Ui::Whatagram::FallbackTitle(message.sender);
	const auto wasEditing = !_editing.isEmpty();
	setBar(false, message.id, u"Reply to "_q + name, _core->plainText(message));
	if (wasEditing) {
		// Back to what was being typed before the edit.
		setFieldText(_core->draft(_chat).text);
	}
	_draftTimer.start();
	focusField();
}

void Widget::startEdit(const Bridge::Message &message) {
	if (channel()) {
		return;
	} else if (_editing.isEmpty()) {
		saveDraft(); // what was typed so far comes back after the edit
	}
	_previewTimer.stop();
	if (_previewFetcher) {
		_previewFetcher->cancel();
	}
	_previewController.onStartEdit();
	syncPreviewBar(true);
	setBar(true, message.id, u"Edit message"_q, _core->plainText(message));
	setFieldText(message.text);
	_editingText = fieldText().trimmed();
	focusField();
}

bool Widget::channel() const {
	return _chat.endsWith(u"@newsletter"_q);
}

QString Widget::fieldText() const {
	return Ui::Whatagram::WhatsAppFromTags(_field->getTextWithTags());
}

void Widget::setFieldText(const QString &stored) {
	auto editable = _core->forEditing(stored);
	_mentionsTyped = std::move(editable.mentions);
	_field->setTextWithTags(Ui::Whatagram::TagsFromWhatsApp(editable.text));
	auto cursor = _field->textCursor();
	cursor.movePosition(QTextCursor::End);
	_field->setTextCursor(cursor);
}

void Widget::postToChannel(const QString &text) {
	if (!_posting.first.isEmpty()) {
		Window::ShowFeedbackToast(window(), u"Still posting. Wait a moment."_q);
		return;
	}
	// The text stays in the field until the channel has it.
	_posting = { _chat, text };
	_core->postToChannel(_chat, text);
	Window::ShowFeedbackToast(window(), u"Posting\u2026"_q);
}

void Widget::channelPostDone(bool ok, const QString &error) {
	const auto [chat, text] = base::take(_posting);
	if (chat.isEmpty()) {
		return;
	} else if (!ok) {
		Window::ShowFeedbackToast(
			window(),
			error,
			Window::FeedbackCategory::Action,
			Window::FeedbackSeverity::Warning);
		return;
	}
	// Unless something else was written meanwhile.
	if (_chat == chat) {
		if (fieldText().trimmed() == text) {
			_field->clear();
			saveDraft();
		}
		scrollToBottom();
	} else if (_core->draft(chat).text.trimmed() == text) {
		_core->setDraft(chat, QString(), QString());
	}
	Window::ShowFeedbackToast(window(), u"Posted."_q);
}

void Widget::cancelReplyOrEdit() {
	if (_replyTo.isEmpty() && _editing.isEmpty()) {
		return;
	}
	const auto wasEditing = !_editing.isEmpty();
	if (wasEditing) {
		_field->clear();
		_mentionsTyped.clear();
	}
	setBar(false, QString(), QString(), QString());
	if (wasEditing) {
		loadDraft(); // back to what was being typed before the edit
	} else {
		_draftTimer.start();
	}
}

bool Widget::recordMode() const {
	return !_chat.isEmpty()
		&& !channel()
		&& _editing.isEmpty()
		&& _field->getLastText().trimmed().isEmpty();
}

void Widget::updateSendButton() {
	const auto record = !_recorded && !_recordLocked && (recordMode() || _recording);
	static_cast<SendIconButton*>(_sendButton.data())->setRecord(record);
}

void Widget::startRecording() {
	if (_recording) {
		return;
	}
	if (!_voiceRecorder) {
		_voiceRecorder = std::make_unique<VoiceRecorder>();
	}
	auto error = QString();
	if (!_voiceRecorder->start(&error)) {
		Window::ShowFeedbackToast(window(), error, Window::FeedbackCategory::Action, Window::FeedbackSeverity::Warning);
		return;
	}
	_player->pause();
	_recording = true;
	_recordLocked = false;
	_recordCancelHint = false;
	_recordDragProgress = 0.;
	_recordChat = _chat;
	_recordStarted.start();
	_recordStateSent = 0;
	announceRecording(true);
	_recordTick.start();
	if (!anim::Disabled()) {
		_recordPulse.start();
	}
	if (_recordLockBubble) {
		updateRecordLockGeometry();
		_recordLockBubble->show();
		_recordLockBubble->raise();
	}
	if (Ui::InFocusChain(_field.data())) {
		setFocus(); // or typing would go on in the chat search
	}
	_field->hide();
	_attachButton->hide();
	_emojiButton->hide();
	_scheduledButton->hide(); // the recording's texts take the row
	updateSendButton();
	update();
}

void Widget::finishRecording(bool send) {
	if (!_recording) {
		return;
	}
	_recording = false;
	_recordLocked = false;
	_recordDragProgress = 0.;
	_recordTick.stop();
	_recordPulse.stop();
	if (_recordLockBubble) {
		_recordLockBubble->hide();
	}
	announceRecording(false);
	if (send) {
		const auto result = _voiceRecorder->finish();
		sendRecorded(result);
	} else {
		_voiceRecorder->cancel();
	}
	restoreCompose();
}

void Widget::sendRecorded(const VoiceRecorder::Result &result) {
	// Taps shorter than a second are not sent (as in tdesktop).
	if (result.durationMs < 1000 || result.ogg.isEmpty() || _chat.isEmpty()) {
		return;
	}
	auto media = Bridge::Core::OutgoingMedia();
	media.kind = Bridge::Kind::Voice;
	media.bytes = result.ogg;
	media.mime = u"audio/ogg; codecs=opus"_q;
	media.duration = std::max(result.durationMs / 1000, 1);
	media.waveform = result.waveform;
	_core->sendMedia(_chat, media, _replyTo);
	cancelReplyOrEdit();
}

void Widget::debugRecord(bool preview) {
	startRecording();
	lockRecording();
	if (preview) {
		QTimer::singleShot(2500, this, [=] { stopRecordingToPreview(); });
	}
}

void Widget::lockRecording() {
	_recordLocked = true;
	_recordCancelHint = false;
	_recordDragProgress = 1.;
	if (_recordLockBubble) {
		_recordLockBubble->hide();
	}
	updateRecordControls();
	update();
}

void Widget::stopRecordingToPreview() {
	if (!_recording) {
		return;
	}
	_recording = false;
	_recordLocked = false;
	_recordDragProgress = 0.;
	_recordTick.stop();
	_recordPulse.stop();
	if (_recordLockBubble) {
		_recordLockBubble->hide();
	}
	announceRecording(false);
	auto result = _voiceRecorder->finish();
	if (result.durationMs < 1000 || result.ogg.isEmpty()) {
		restoreCompose();
		return;
	}
	_recorded = std::move(result);
	updateRecordControls();
	update();
}

void Widget::toggleRecordedPreview() {
	if (!_recorded) {
		return;
	}
	if (!_previewPlayer) {
		_previewPlayer = std::make_unique<Media::AudioPlayer>();
		_previewPlayer->updates() | rpl::on_next([=] {
			_recordStop->update();
			update(0, height() - _composeHeight, width(), _composeHeight);
		}, lifetime());
	}
	if (_previewPlayer->track()) {
		_previewPlayer->toggle();
	} else {
		_player->pause();
		_previewPlayer->play(
			Media::Track{ .id = u"preview"_q, .title = u"You"_q, .kind = Bridge::Kind::Voice, .fromMe = true },
			_recorded->ogg,
			u"audio/ogg"_q);
	}
}

void Widget::discardRecording() {
	if (_previewPlayer) {
		_previewPlayer->stop();
	}
	_recorded.reset();
	restoreCompose();
}

void Widget::restoreCompose() {
	_recordLocked = false;
	_field->show();
	_attachButton->show();
	_emojiButton->show();
	focusField();
	updateRecordControls();
	updateSendButton();
	updateRestriction();
	updateControlsGeometry();
	update();
}

// The message field; in a chat where nothing can be written, or while a
// voice message is recorded, the chat itself (Qt gives the focus to a hidden
// field too, which then took the typing).
void Widget::focusField() {
	if (_restriction.isEmpty() && !_recording && !_recorded) {
		_field->setFocus();
	} else {
		setFocus();
	}
}

void Widget::escape() {
	// Esc: first a text selection, then selected messages, then the emoji
	// panel, the reply or edit being composed, and the chat.
	if (_inner && _inner->hasTextSelection()) {
		_inner->clearTextSelection();
	} else if (_inner && _inner->selecting()) {
		_inner->clearSelection();
	} else if (_emojiDropdown && !_emojiDropdown->isHidden() && !_emojiDropdown->isHiding()) {
		_emojiDropdown->hideAnimated();
	} else if (!_replyTo.isEmpty() || !_editing.isEmpty()) {
		cancelReplyOrEdit();
	} else {
		// Not from inside the key press: the field is about to hide.
		crl::on_main(this, [=] { _closeRequests.fire({}); });
	}
}

// What works both from the message field and in a chat without one.
bool Widget::handleChatKey(not_null<QKeyEvent*> e) {
	if (e->matches(QKeySequence::Find)) {
		showSearch();
		return true;
	} else if (e->matches(QKeySequence::Copy)
		&& _inner && _inner->hasTextSelection()
		&& !_field->rawTextEdit()->textCursor().hasSelection()) {
		// Ctrl+C copies text selected in a message when the field has none.
		TextUtilities::SetClipboardText(_inner->selectedText());
		return true;
	}
	return false;
}

void Widget::keyPressEvent(QKeyEvent *e) {
	// Only its own: the field passes its Esc on to here after handling it.
	const auto own = (window()->focusWidget() == this) && !_chat.isEmpty();
	if (own && handleChatKey(e)) {
		return;
	} else if (own && e->key() == Qt::Key_Escape) {
		// Closing the chat would throw a voice message away.
		if (!_recording && !_recorded) {
			escape();
		}
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void Widget::updateRestriction() {
	auto text = QString();
	auto clickable = false;
	if (channel()) {
		if (_core->channelRole(_chat) < 1) {
			text = u"Only admins can post in this channel."_q;
		}
	} else if (!_chat.isEmpty() && !_group && _core->isBlocked(_chat)) {
		text = u"UNBLOCK"_q;
		clickable = true;
	} else if (!_chat.isEmpty() && _group) {
		if (const auto state = _core->groupState(_chat)) {
			if (state->myRole < 0) {
				text = u"You can't send messages to this group because you're no longer a member."_q;
			} else if (state->myRole == 0 && (state->settings & Bridge::GroupSetting::Announce)) {
				text = u"Only admins can send messages."_q;
			}
		}
	}
	const auto restricted = !text.isEmpty();
	const auto changed = (restricted != !_restrictBar->isHidden())
		|| (text != _restriction);
	_restriction = text;
	_restrictionClickable = clickable;
	_restrictBar->setCursor(clickable ? style::cur_pointer : style::cur_default);
	if (restricted && !_recording) {
		const auto pill = composePillRect();
		_restrictBar->setGeometry(pill.x(), pill.bottom() + 1 - _sendButton->height(), pill.width(), _sendButton->height());
		_restrictBar->show();
		_restrictBar->raise();
		// Before it hides: Qt would pass the focus on to the search.
		if (Ui::InFocusChain(_field.data())) {
			setFocus();
		}
		_field->hide();
		_attachButton->hide();
		_emojiButton->hide();
		_sendButton->hide();
	} else if (!_restrictBar->isHidden()) {
		_restrictBar->hide();
		_field->show();
		if (hasFocus()) {
			_field->setFocus();
		}
		_attachButton->show();
		_emojiButton->show();
		_sendButton->show();
	}
	const auto attach = !restricted && !channel() && !_recording && !_recordLocked && !_recorded;
	if (!_chat.isEmpty() && attach == _attachButton->isHidden()) {
		_attachButton->setVisible(attach);
		updateControlsGeometry();
	}
	if (changed) {
		_restrictBar->update();
	}
}

void Widget::updateRecordControls() {
	const auto controls = _recordLocked || _recorded.has_value();
	_recordDelete->setVisible(controls);
	_recordStop->setVisible(controls);
	if (controls) {
		_attachButton->hide();
		_emojiButton->hide();
		_field->hide();
		_recordDelete->raise();
		_recordStop->raise();
	}
	_recordStop->update();
	updateSendButton();
}

void Widget::chooseFiles() {
	if (_chat.isEmpty()) {
		return;
	}
	const auto paths = QFileDialog::getOpenFileNames(this, u"Choose files"_q);
	showSendFiles(PendingFromPaths(paths));
}

void Widget::setDropActive(bool active) {
	if (_dropActive == active) {
		return;
	}
	_dropActive = active;
	_dropAnimation.start(
		[=] { update(); },
		active ? 0. : 1.,
		active ? 1. : 0.,
		st::fadeWrapDuration);
	update();
}

void Widget::dragEnterEvent(QDragEnterEvent *e) {
	if (!_chat.isEmpty()
		&& !channel()
		&& _restriction.isEmpty()
		&& !PendingFromMime(e->mimeData()).empty()) {
		e->acceptProposedAction();
		setDropActive(true);
	}
}

void Widget::dragLeaveEvent(QDragLeaveEvent *e) {
	setDropActive(false);
}

void Widget::dropEvent(QDropEvent *e) {
	setDropActive(false);
	auto files = PendingFromMime(e->mimeData());
	if (!files.empty()) {
		e->acceptProposedAction();
		showSendFiles(std::move(files));
	}
}

std::vector<std::pair<QString, QString>> Widget::mentionsIn(const QString &text) const {
	return _mentionsTyped
		| ranges::views::filter([&](const auto &mention) { return text.contains(mention.first); })
		| ranges::to_vector;
}

std::vector<QString> Widget::mentionNames() const {
	return _mentionsTyped
		| ranges::views::transform([](const auto &mention) { return mention.first; })
		| ranges::to_vector;
}

void Widget::showSendFiles(std::vector<PendingFile> files) {
	if (files.empty() || _chat.isEmpty()) {
		return;
	} else if (channel() || !_restriction.isEmpty()) {
		Window::ShowFeedbackToast(
			window(),
			(!_restriction.isEmpty()
				? u"You can't send files to this chat."_q
				: u"Only text can be posted in channels here."_q),
			Window::FeedbackCategory::Action,
			Window::FeedbackSeverity::Warning);
		return;
	}
	const auto box = Ui::CreateChild<SendFilesBox>(
		window(),
		std::move(files),
		(_editing.isEmpty() ? fieldText().trimmed() : QString()),
		mentionNames());
	const auto chat = _chat;
	box->confirmed() | rpl::on_next([=](SendFilesResult result) {
		if (_chat != chat) {
			return; // the chat changed under the box
		}
		if (result.scheduleAt > 0) {
			scheduleFiles(box->files(), result.caption, result.compress, result.scheduleAt);
		} else {
			sendFiles(box->files(), result.caption, result.compress, result.viewOnce);
		}
		if (_editing.isEmpty()) {
			_field->clear();
		}
		cancelReplyOrEdit();
		focusField();
	}, box->lifetime());
}

void Widget::sendFiles(const std::vector<PendingFile> &files, const QString &caption, bool compress, bool viewOnce) {
	if (files.empty() || _chat.isEmpty()) {
		return;
	}
	const auto chat = _chat;
	const auto replyTo = _replyChat.isEmpty() ? _replyTo : (_replyChat + u'|' + _replyTo);
	const auto mentions = mentionsIn(caption);
	++_preparingAttachments;
	PrepareBatchAsync(this, files, compress, [=](
			std::vector<Bridge::Core::OutgoingMedia> items,
			QStringList errors) {
		--_preparingAttachments;
		if (!errors.isEmpty()) {
			if (const auto fb = Window::FeedbackController::ForWidget(this)) {
				fb->reportBatchErrors(errors);
			} else {
				Window::ShowFeedbackToast(
					window(),
					Window::FeedbackController::CoalesceBatchErrors(errors),
					Window::FeedbackCategory::MediaUpload,
					Window::FeedbackSeverity::Warning);
			}
		}
		if (items.empty()) {
			return;
		}
		const auto sendFlat = [&](std::vector<Bridge::Core::OutgoingMedia> &list) {
			auto first = true;
			const auto target = ranges::find_if(list, [](const auto &media) { return media.kind != Bridge::Kind::Audio; });
			if (target != list.end()) {
				target->caption = caption;
				target->mentions = mentions;
			} else if (!caption.trimmed().isEmpty()) {
				_core->sendText(chat, caption, replyTo, mentions);
				first = false;
			}
			for (auto &media : list) {
				media.viewOnce = viewOnce && list.size() == 1;
				_core->sendMedia(chat, media, first ? replyTo : QString());
				first = false;
			}
		};
		const auto visual = [](const Bridge::Core::OutgoingMedia &media) {
			return media.kind == Bridge::Kind::Image || media.kind == Bridge::Kind::Video;
		};
		if (compress && ranges::count_if(items, visual) > 1) {
			auto visuals = std::vector<Bridge::Core::OutgoingMedia>();
			auto others = std::vector<Bridge::Core::OutgoingMedia>();
			for (auto &media : items) {
				if (media.kind == Bridge::Kind::Image || media.kind == Bridge::Kind::Video) {
					visuals.push_back(std::move(media));
				} else {
					others.push_back(std::move(media));
				}
			}
			visuals.front().caption = caption;
			visuals.front().mentions = mentions;
			_core->sendAlbum(chat, visuals, replyTo);
			for (auto &media : others) {
				_core->sendMedia(chat, media);
			}
			return;
		}
		sendFlat(items);
	});
}

void Widget::openMedia(const QString &id) {
	if (const auto message = _inner->find(id); message && message->kind == Bridge::Kind::Call) {
		// Call back, the same kind of call.
		_callRequests.fire({ _chat, Bridge::ParseCallEntry(message->text).video });
		return;
	}
	if (const auto message = _inner->find(id); message && message->card) {
		const auto &card = *message->card;
		if (message->kind == Bridge::Kind::Location) {
			// The place in the browser's maps.
			QDesktopServices::openUrl(QUrl(u"https://www.google.com/maps/search/?api=1&query=%1,%2"_q
				.arg(card.latitude, 0, 'f', 6)
				.arg(card.longitude, 0, 'f', 6)));
		} else if (!card.phone.isEmpty()) {
			_chatRequests.fire(card.phone + u"@s.whatsapp.net"_q);
		}
		return;
	}
	const auto message = _inner->find(id);
	if (message && message->ownViewOnce) {
		if (auto own = _core->viewable(_chat, id); own && own->media) {
			_viewRequests.fire(std::move(*own));
		}
		return;
	}
	if (!message || !message->media) {
		return;
	}
	if (_inner->downloading(id)) {
		// tdesktop: clicking the progress ring cancels the transfer.
		_openWhenReady.erase(id);
		_core->cancelTransfer(_chat, id);
		return;
	}
	if (!message->media->cached) {
		// Download and display in the chat first; a subsequent click opens it.
		_inner->setProgress(id, 0, message->media->size);
		_core->downloadMedia(_chat, id);
		return;
	}
	switch (message->media->kind) {
	case Bridge::Kind::Image:
	case Bridge::Kind::Video:
	case Bridge::Kind::Sticker:
		_viewRequests.fire_copy(*message);
		return;
	case Bridge::Kind::Voice:
	case Bridge::Kind::Audio:
		toggleVoice(id);
		return;
	case Bridge::Kind::Document:
		if (Ui::Whatagram::IsAudioMedia(*message->media)) {
			toggleVoice(id);
			return;
		}
		break;
	default:
		break;
	}
	// Documents open in their app from a plaintext copy (cleared on the
	// next start), marked as downloaded from the Internet. Files that would
	// run code ask first, as in Telegram Desktop.
	const auto chat = _chat;
	const auto open = crl::guard(this, [=] {
		const auto path = _core->openMedia(chat, id);
		if (!path.isEmpty()) {
			QDesktopServices::openUrl(QUrl::fromLocalFile(path));
		}
	});
	const auto name = message->media->fileName;
	if (Bridge::IsExecutableName(name)) {
		Ui::CreateChild<Window::ConfirmBox>(
			window(),
			u"Open this file?"_q,
			u"“"_q + name + u"” can run programs on this computer. "
				"Open it only if you trust the sender and expected this file."_q,
			u"Open"_q,
			open,
			true);
		return;
	}
	open();
}

void Widget::toggleVoice(const QString &id) {
	const auto &track = _player->track();
	if (track && track->chat == _chat && track->id == id) {
		_player->toggle();
	} else if (const auto message = _inner->find(id)) {
		playVoice(*message);
	}
}

rpl::producer<QString> Widget::playingAudioValue(const QString &chat) const {
	return rpl::single(rpl::empty_value()) | rpl::then(_player->updates()) | rpl::map([=] {
		const auto &track = _player->track();
		return (track && track->chat == chat && _player->playing()) ? track->id : QString();
	}) | rpl::distinct_until_changed();
}

void Widget::playAudio(const QString &chat, const QString &id) {
	if (chat.isEmpty() || id.isEmpty()) {
		return;
	}
	const auto &track = _player->track();
	if (track && track->chat == chat && track->id == id) {
		_player->toggle();
		return;
	}
	const auto rows = _core->messagesById(chat, { id });
	if (rows.empty() || !rows.front().media) {
		return;
	}
	const auto &message = rows.front();
	if (message.media->cached) {
		playVoice(message, 0., chat);
	} else {
		if (chat == _chat) {
			_continueId = id;
		}
		_core->downloadMedia(chat, id);
	}
}

void Widget::playVoice(const Bridge::Message &message, double startAt, const QString &chatOverride) {
	if (!message.media) {
		return;
	}
	const auto targetChat = chatOverride.isEmpty() ? _chat : chatOverride;
	if (targetChat.isEmpty()) {
		return;
	}
	auto meta = Ui::Whatagram::AudioMetadata();
	if (message.media->kind != Bridge::Kind::Voice) {
		if (auto probe = _core->openMediaStream(targetChat, message.id)) {
			meta = Ui::Whatagram::ReadAudioMetadata(*probe, message.media->mime);
		}
	}
	auto stream = _core->openMediaStream(targetChat, message.id);
	if (!stream) {
		qWarning() << "playVoice: the downloaded audio could not be opened";
		Window::ShowFeedbackToast(window(), u"Could not open this audio. Try downloading it again."_q, Window::FeedbackCategory::MediaDownload, Window::FeedbackSeverity::Warning);
		return;
	}
	// Voice notes are small: decrypt them whole and play from memory, the
	// path --record-test proves with the shipped FFmpeg. Larger audio files
	// keep streaming from the encrypted cache.
	constexpr auto kInMemoryLimit = qint64(16 * 1024 * 1024);
	auto bytes = QByteArray();
	if (message.media->kind == Bridge::Kind::Voice && stream->size() <= kInMemoryLimit) {
		bytes = stream->readAll();
		if (bytes.size() != stream->size()) {
			qWarning() << "playVoice: read" << bytes.size() << "of" << stream->size() << "bytes";
			Window::ShowFeedbackToast(window(), u"Could not read this voice message."_q, Window::FeedbackCategory::MediaDownload, Window::FeedbackSeverity::Warning);
			return;
		}
		stream.reset();
	}
	_continueId.clear();
	const auto title = message.fromMe
		? u"You"_q
		: !message.senderName.isEmpty()
		? message.senderName
		: _group ? Ui::Whatagram::FallbackTitle(message.sender) : _title;
	if (_inner && targetChat == _chat && !meta.empty()) {
		_inner->setAudioMeta(message.id, meta);
	}
	auto track = Media::Track{
		.chat = targetChat,
		.id = message.id,
		.title = (message.media->kind != Bridge::Kind::Voice && !message.media->fileName.isEmpty())
			? message.media->fileName
			: title,
		.trackTitle = meta.title,
		.trackArtist = meta.artist,
		.trackAlbum = meta.album,
		.coverArt = meta.cover,
		.ts = message.ts,
		.seq = message.seq,
		.kind = (message.media->kind == Bridge::Kind::Document)
			? Bridge::Kind::Audio
			: message.media->kind,
		.fromMe = message.fromMe,
	};
	if (!bytes.isEmpty()) {
		_player->play(std::move(track), bytes, message.media->mime, startAt);
	} else {
		_player->playStream(std::move(track), std::move(stream), message.media->mime, startAt, message.media->fileName);
	}
	if (message.media->kind == Bridge::Kind::Voice && !message.fromMe && !message.played) {
		_core->markPlayed(targetChat, message.id);
	}
}

void Widget::playNextAfter(const Media::Track &track) {
	// tdesktop and WhatsApp: a voice note runs on into the next unheard one,
	// and sequential audio files continue to the next audio track in the chat.
	if ((track.kind != Bridge::Kind::Voice && track.kind != Bridge::Kind::Audio)
		|| track.chat != _chat) {
		return;
	}
	const auto after = _core->messagesAfter(_chat, Bridge::Anchor{ track.ts, track.seq }, 20);
	for (const auto &message : after) {
		if (!message.media) {
			continue;
		}
		const auto matchesVoice = (track.kind == Bridge::Kind::Voice)
			&& !message.fromMe
			&& !message.played
			&& (message.media->kind == Bridge::Kind::Voice);
		const auto isAudioMsg = Ui::Whatagram::IsAudioMedia(*message.media)
			&& (message.media->kind != Bridge::Kind::Voice);
		const auto matchesAudio = (track.kind == Bridge::Kind::Audio) && isAudioMsg;
		if (matchesVoice || matchesAudio) {
			if (message.media->cached) {
				if (matchesVoice) {
					Window::TriggerSoundEvent({
						.event = Window::SoundEvent::VoiceSeqNext,
						.eventKey = u"vnext:"_q + _chat + u':' + message.id,
					});
				}
				playVoice(message);
			} else {
				_continueId = message.id;
				_core->downloadMedia(_chat, message.id);
			}
			return;
		}
	}
	if (track.kind == Bridge::Kind::Voice) {
		Window::TriggerSoundEvent({
			.event = Window::SoundEvent::VoiceSeqEnd,
			.eventKey = u"vend:"_q + track.chat + u':' + track.id,
		});
	}
}

void Widget::playAdjacentAudio(int delta) {
	const auto &track = _player->track();
	if (!track || delta == 0) {
		return;
	}
	const auto targetChat = track->chat;
	const auto anchor = Bridge::Anchor{ track->ts, track->seq };
	auto list = (delta > 0)
		? _core->messagesAfter(targetChat, anchor, 40)
		: _core->messagesBefore(targetChat, anchor, 40);
	if (delta < 0) {
		std::reverse(list.begin(), list.end());
	}
	for (const auto &message : list) {
		if (!message.media || message.id == track->id) {
			continue;
		}
		const auto isAudio = Ui::Whatagram::IsAudioMedia(*message.media);
		if (!isAudio) {
			continue;
		}
		if (message.media->cached) {
			playVoice(message, 0., targetChat);
		} else {
			if (targetChat == _chat) {
				_continueId = message.id;
			}
			_core->downloadMedia(targetChat, message.id);
		}
		return;
	}
}

void Widget::stopVoice() {
	_player->stop();
}

void Widget::updatePlayback() {
	if (!_inner) {
		return;
	}
	const auto &track = _player->track();
	if (track && track->chat == _chat) {
		if (!track->trackTitle.isEmpty()
			|| !track->trackArtist.isEmpty()
			|| !track->trackAlbum.isEmpty()
			|| !track->coverArt.isNull()) {
			_inner->setAudioMeta(track->id, {
				.title = track->trackTitle,
				.artist = track->trackArtist,
				.album = track->trackAlbum,
				.cover = track->coverArt,
			});
		}
		_inner->setPlayback(
			track->id,
			_player->progress(),
			_player->playing(),
			int(_player->durationMs() / 1000),
			_player->speed());
	} else {
		_inner->setPlayback(QString(), 0., false, 0);
	}
}

void Widget::showSearch() {
	if (_chat.isEmpty()) {
		return;
	}
	_searchBar->showAnimated();
}

void Widget::debugSearch(const QString &query) {
	showSearch();
	_searchBar->setQuery(query);
}

void Widget::hideSearch() {
	if (!_searchBar->isHidden()) {
		_searchBar->hideAnimated();
		_searchBar->setResults({});
		_searchQuery.clear();
		if (_inner) {
			_inner->clearTextSelection();
		}
		if (!_chat.isEmpty()) {
			focusField();
		}
	}
}

void Widget::loadPage(Bridge::Core::PageRequest request, int wait, Fn<void(std::vector<Bridge::Message>)> apply) {
	_pageLoading = true;
	_core->readPage(std::move(request), wait, crl::guard(this, [=](std::vector<Bridge::Message> rows) {
		const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
		_pageLoading = false;
		apply(std::move(rows));
		// The page may have been read before these.
		for (const auto &update : base::take(_pageUpdates)) {
			messagesChanged(update);
		}
	}));
}

void Widget::loadAround(
		Bridge::Anchor anchor,
		int before,
		int after,
		int wait,
		Fn<void(std::vector<Bridge::Message>, bool hasNewer)> apply) {
	loadPage({
		.chat = _chat,
		.anchor = anchor,
		.inclusive = true,
		.before = before + 1,
		.after = after + 1,
	}, wait, [=](std::vector<Bridge::Message> rows) {
		const auto newer = ranges::count_if(rows, [&](const Bridge::Message &row) {
			return std::tie(row.ts, row.seq) > std::tie(anchor.ts, anchor.seq);
		});
		const auto hasNewer = (int(newer) > after);
		if (hasNewer) {
			rows.pop_back();
		}
		apply(std::move(rows), hasNewer);
	});
}

void Widget::cancelPage() {
	_core->cancelPage();
	_pageLoading = false;
	_pageUpdates.clear();
}

void Widget::checkLoadNewer() {
	if (!_inner || !_hasNewer || _pageLoading) {
		return;
	}
	if (_scroll->scrollTop() < _scroll->scrollTopMax() - height()) {
		return;
	}
	const auto last = _inner->lastAnchor();
	if (!last) {
		return;
	}
	loadPage({
		.chat = _chat,
		.anchor = last,
		.after = kPage + 1,
	}, kScrollWait, [=](std::vector<Bridge::Message> newer) {
		const auto position = readingPosition();
		_hasNewer = (int(newer.size()) > kPage);
		if (_hasNewer) {
			newer.pop_back();
		}
		if (!newer.empty()) {
			if (position && !_inner->selecting()
				&& _inner->makeRoom(kLoadedLimit - int(newer.size()), false)) {
				_storeExhausted = false;
			}
			_inner->upsert(std::move(newer), false);
			if (position) {
				restoreReadingPosition(*position);
			}
		}
	});
}

void Widget::jumpToMessage(const QString &target) {
	if (!_inner || target.isEmpty()) {
		return;
	}
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	_scrollAnimation.stop();
	// A reply to an album as a whole goes to its first photo.
	const auto id = _inner->bubbleTop(target) ? target : _core->bubbleOf(_chat, target);
	if (const auto top = _inner->bubbleTop(id)) {
		animatedScrollTo(std::max(*top - _scroll->height() / 3, 0), id);
		_inner->highlight(id);
		return;
	}
	const auto unavailable = [=] {
		Window::ShowFeedbackToast(window(), u"This message is unavailable."_q);
	};
	const auto rows = _core->messagesById(_chat, { id });
	if (rows.empty()) {
		unavailable();
		return;
	}
	const auto anchor = Bridge::Anchor{ rows.front().ts, rows.front().seq };
	loadAround(anchor, kPage / 2, kPage / 2, kOpenWait, [=](std::vector<Bridge::Message> rows, bool hasNewer) {
		_hasNewer = hasNewer;
		_storeExhausted = false;
		_inner->setMessages(std::move(rows));
		enqueueMissingPreviews();
		if (const auto top = _inner->bubbleTop(id)) {
			_scroll->scrollToY(std::max(*top - _scroll->height() / 3, 0));
			_inner->highlight(id);
			updateToDown();
		} else {
			unavailable();
		}
	});
}

void Widget::showJumpToDate() {
	const auto first = (_chat.isEmpty() || !_inner)
		? std::vector<Bridge::Message>()
		: _core->messagesAfter(_chat, { 0, 0 }, 1);
	if (first.empty()) {
		return;
	}
	const auto day = [](const Bridge::Message &message) {
		return QDateTime::fromSecsSinceEpoch(message.ts).date();
	};
	const auto top = _inner->messageAtViewportTop(_scroll->scrollTop());
	const auto chat = _chat;
	Ui::CreateChild<ScheduleBox>(window(), ScheduleBox::PastDay{
		.title = u"Jump to date"_q,
		.first = day(first.front()),
		.shown = top ? day(*top) : QDate::currentDate(),
	}, crl::guard(this, [=](QDate chosen) {
		if (_chat == chat) {
			jumpToDay(chosen);
		}
	}));
}

// To the day's first message, or the next one after it on a day without any.
void Widget::jumpToDay(QDate day) {
	const auto next = _core->messagesAfter(_chat, { day.startOfDay().toSecsSinceEpoch(), -1 }, 1);
	if (next.empty()) {
		toDownClicked();
		return;
	}
	const auto &padding = st::msgServicePadding;
	const auto &margin = st::msgServiceMargin;
	// Its date stays in view above it.
	const auto above = margin.top() + padding.top() + st::msgServiceFont->height + padding.bottom() + margin.bottom();
	const auto id = _core->bubbleOf(_chat, next.front().id);
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	_scrollAnimation.stop();
	if (const auto top = _inner->bubbleTop(id)) {
		animatedScrollTo(std::max(*top - above, 0), id, above);
		return;
	}
	const auto anchor = Bridge::Anchor{ next.front().ts, next.front().seq };
	loadAround(anchor, kPage / 2, kPage / 2, kOpenWait, [=](std::vector<Bridge::Message> rows, bool hasNewer) {
		_hasNewer = hasNewer;
		_storeExhausted = false;
		_inner->setMessages(std::move(rows));
		enqueueMissingPreviews();
		if (const auto top = _inner->bubbleTop(id)) {
			_scroll->scrollToY(std::max(*top - above, 0));
		}
		updateToDown();
	});
}

void Widget::setupEmojiPanel() {
	// Created last: the dropdown must stack above the message list.
	_emojiDropdown.create(this, st::emojiPanDropdown);
	_emojiDropdown->setOrigin(Ui::PanelAnimation::Origin::BottomRight);
	_emojiPanel = _emojiDropdown->setOwnedWidget(
		object_ptr<EmojiPanel>(_emojiDropdown.data()));
	// InnerDropdown sizes its content to its own width, which starts at 0.
	const auto &padding = st::emojiPanDropdown.padding;
	_emojiDropdown->resizeToWidth(
		EmojiPanel::NaturalWidth() + padding.left() + padding.right());
	_emojiDropdown->hide();
	_emojiPanel->setStickerSource({
		.list = [=] {
			auto all = _core->favoriteStickers();
			// WhatsApp's panel: Favorites, then Recent (the ones we sent).
			for (auto &sticker : _core->recentStickers()) {
				all.push_back(std::move(sticker));
			}
			return all;
		},
		.bytes = [=](const Bridge::Sticker &s) { return _core->mediaBytes(s.chat, s.id); },
		.download = [=](const Bridge::Sticker &s) { _core->downloadMedia(s.chat, s.id); },
	});
	_core->stickersChanged() | rpl::on_next([=] {
		_emojiPanel->refreshStickers();
	}, lifetime());
	_emojiPanel->menuShown() | rpl::on_next([=](bool shown) {
		_emojiDropdown->setAutoHiding(!shown);
		// Done typing an emoji search elsewhere: the mouse left long ago.
		if (!shown
			&& !_emojiDropdown->isHidden()
			&& !_emojiDropdown->isHiding()
			&& !_emojiDropdown->underMouse()
			&& !_emojiButton->underMouse()) {
			_emojiHideCheck.start(300);
		}
	}, lifetime());
	_emojiPanel->favoriteToggles() | rpl::on_next([=](Bridge::Sticker sticker) {
		_core->setFavoriteSticker(sticker.chat, sticker.id, !sticker.favorite);
		Window::ShowFeedbackToast(window(), sticker.favorite ? u"Removed from favorites."_q : u"Added to favorites."_q);
	}, lifetime());
	_emojiPanel->stickerChosen() | rpl::on_next([=](Bridge::Sticker sticker) {
		if (_chat.isEmpty()) {
			return;
		} else if (channel()) {
			Window::ShowFeedbackToast(window(), u"Only text can be posted in channels here."_q);
			return;
		}
		_core->sendSticker(_chat, sticker, _replyTo);
		cancelReplyOrEdit();
		_emojiDropdown->hideAnimated();
	}, lifetime());
	_emojiPanel->chosen() | rpl::on_next([=](EmojiPtr emoji) {
		if (!_reactTarget.isEmpty()) {
			_core->react(_chat, base::take(_reactTarget), emoji->text());
			RememberEmoji(emoji);
			_emojiDropdown->hideAnimated();
			return;
		}
		_field->rawTextEdit()->insertPlainText(emoji->text());
		focusField();
		RememberEmoji(emoji);
	}, lifetime());

	// tdesktop: hovering the button opens the panel; it closes once the
	// mouse has left both. Clicking toggles it.
	_emojiButton->setClickedCallback([=] {
		_reactTarget.clear();
		if (_emojiDropdown->isHidden() || _emojiDropdown->isHiding()) {
			showEmojiPanel();
		} else {
			_emojiDropdown->hideAnimated();
		}
	});
	_emojiButton->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Enter) {
			_reactTarget.clear();
			showEmojiPanel();
		} else if (e->type() == QEvent::Leave) {
			_emojiHideCheck.start(300);
		}
	}, lifetime());
	_emojiHideCheck.setSingleShot(true);
	connect(&_emojiHideCheck, &QTimer::timeout, [=] {
		if (!_emojiDropdown->underMouse() && !_emojiButton->underMouse()) {
			_emojiDropdown->hideAnimated();
		}
	});
}

void Widget::showEmojiPanel() {
	if (!_emojiDropdown->isHidden() && !_emojiDropdown->isHiding()) {
		return;
	}
	_emojiPanel->setEmojiOnly(!_reactTarget.isEmpty());
	_emojiPanel->refreshRecent();
	updateEmojiPanelGeometry();
	_emojiDropdown->raise();
	_emojiDropdown->showAnimated(Ui::PanelAnimation::Origin::BottomRight);
	if (QCoreApplication::arguments().contains(u"stickers"_q)) {
		_emojiPanel->setStickersMode(true); // screenshots
	}
	// --emoji-search QUERY (debug hooks): the search typed in, for screenshots.
	const auto args = QCoreApplication::arguments();
	if (const auto i = args.indexOf(u"--emoji-search"_q); i > 0 && i + 1 < args.size()) {
		_emojiPanel->setEmojiSearch(args[i + 1]);
	}
}

void Widget::updateEmojiPanelGeometry() {
	if (!_emojiDropdown) {
		return;
	}
	// Bottom-right corner over the emoji button; the dropdown's padding is
	// its shadow, so overlap by it.
	const auto &padding = st::emojiPanDropdown.padding;
	const auto side = _modern ? 10 : 0;
	_emojiDropdown->move(
		width() - side - _emojiDropdown->width() + padding.right() - _sendButton->width() / 2,
		height() - _composeHeight - _emojiDropdown->height() + padding.bottom());
}

QRect Widget::composePillRect() const {
	if (!_modern) {
		return QRect(0, height() - _composeHeight, width(), _composeHeight);
	}
	constexpr auto kSide = 10;
	constexpr auto kTop = 4;
	constexpr auto kBottom = 10;
	return QRect(
		kSide,
		height() - _composeHeight + kTop,
		std::max(width() - 2 * kSide, 0),
		std::max(_composeHeight - kTop - kBottom, 0));
}

void Widget::updateRecordLockGeometry() {
	if (!_recordLockBubble) {
		return;
	}
	const auto lift = int(std::round(_recordDragProgress * 18.));
	_recordLockBubble->move(
		_sendButton->x() + (_sendButton->width() - _recordLockBubble->width()) / 2,
		height() - _composeHeight - _recordLockBubble->height() - 6 - lift);
}

QString Widget::chat() const {
	return _chat;
}

std::vector<QString> Widget::albumIds(const QString &id) const {
	return _inner->albumIds(id);
}

void Widget::saveDraft() {
	_draftTimer.stop();
	// An edit in progress is not a draft (the original text stays).
	if (_chat.isEmpty() || !_editing.isEmpty()) {
		return;
	}
	_core->setDraft(
		_chat,
		Bridge::WithNumbers(fieldText(), _mentionsTyped),
		_replyTo,
		_previewController.draftSuppressedToSave(_chat));
}

void Widget::adoptAlias(const QString &alias, const QString &jid) {
	if (_chat != alias || alias == jid) {
		return;
	}
	if (const auto position = readingPosition()) {
		_readingPositions[jid] = *position;
	}
	_readingPositions.erase(alias);
	if (_editing.isEmpty()) {
		_core->setDraft(
			jid,
			Bridge::WithNumbers(fieldText(), _mentionsTyped),
			_replyTo,
			_previewController.draftSuppressedToSave(alias));
		// The alias's chat is gone: leaving it must not write a draft back.
		_field->clear();
	}
}

void Widget::loadDraft() {
	delete _draftEnd.data();
	const auto draft = _core->draft(_chat);
	_previewController.restoreDraftSuppressed(_chat, draft.suppressedPreview);
	if (!draft.replyTo.isEmpty()) {
		const auto found = _core->messagesById(_chat, { draft.replyTo });
		if (!found.empty()) {
			startReply(found.front());
		}
	}
	if (!draft.text.isEmpty()) {
		setFieldText(draft.text);
		_draftEnd = Ui::Whatagram::KeepAtEnd(_field.get());
	}
	_draftTimer.stop(); // loading is not typing
	_previewTimer.stop();
	checkLinkPreview();
}

void Widget::showChat(const QString &chat, const QString &title, bool group, const QString &messageId) {
	if (!chat.isEmpty() && chat == _chat && _inner) {
		jumpToMessage(messageId);
		focusField();
		markReadIfVisible();
		return;
	}
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	// Like Telegram Desktop: a chat opens at once. The cross-fade grabbed
	// the whole message area on every switch, which stuttered.
	const auto crossFade = false;
	const auto scrollArea = _scroll->geometry();
	auto from = (crossFade && !scrollArea.isEmpty())
		? Ui::GrabWidget(this, scrollArea)
		: QPixmap();
	_scrollAnimation.stop();
	clearOlderPhoneRequest();
	if (_pageLoading && _inner && _inner->empty()) {
		// Left before it showed: the place saved for it still holds.
	} else if (!_chat.isEmpty()) {
		if (const auto position = readingPosition(); position && !chat.isEmpty()) {
			_readingPositions[_chat] = *position;
		} else {
			_readingPositions.erase(_chat);
		}
	}
	cancelPage();
	// Keep what was typed in the chat we leave; start the next one clean.
	saveDraft();
	_previewTimer.stop();
	if (_previewFetcher) {
		_previewFetcher->cancel();
	}
	if (_composing && !_chat.isEmpty()) {
		_core->setComposing(_chat, false);
		_composing = false;
	}
	_chat = chat;
	_previewController.setActiveChat(chat);
	syncPreviewBar(false);
	_hasScheduled = false;
	QTimer::singleShot(0, this, [=] { refreshScheduled(); });
	_title = title;
	_group = group;
	_chatShownAt = crl::now();
	_floatingDateHide.stop();
	_floatingDateShown = false;
	_floatingDate->hide();
	_typingText.clear();
	_typingExpire.stop();
	_presence.reset();
	_membersText.clear();
	_communityId.clear();
	_communityName.clear();
	_switcherRect = QRect();
	_toDownUnread = 0;
	updateCommunity();
	_groupMembers.clear();
	_mentionsTyped.clear();
	_mentionList->hide();
	_ephemeral = [&] {
		const auto info = _core->chat(chat);
		_verified = info && info->verified;
		return info ? info->ephemeral : 0;
	}();
	updatePresenceText();
	// An empty chat clears the view (the open chat was deleted).
	if (!chat.isEmpty()) {
		if (!group) {
			_core->watchPresence(chat);
		}
		_core->fetchChatInfo(chat);
	}
	_infoButton->setVisible(!_backShown);
	_searchButton->setVisible(!narrowTopBar());
	// People and groups: voice and video calls.
	_callButton->setVisible(chat.endsWith(u"@s.whatsapp.net"_q) || chat.endsWith(u"@g.us"_q));
	_videoCallButton->setVisible(chat.endsWith(u"@s.whatsapp.net"_q) || chat.endsWith(u"@g.us"_q));
	_moreButton->show();
	hideSearch();
	_storeExhausted = _askedPhone = _hasNewer = false;
	cancelReplyOrEdit();
	finishRecording(false);
	if (_recorded) {
		discardRecording();
	}
	_continueId.clear();
	_openWhenReady.clear();
	_hydrateQueue.clear();
	_hydratingUrl.clear();
	if (_hydrateFetcher) {
		_hydrateFetcher->cancel();
	}
	_inner = _scroll->setOwnedWidget(object_ptr<Inner>(_scroll.data(), group));
	// ElasticScroll shows the widget only when it reparents it; ours is
	// created already parented, and a child created under a visible parent
	// stays hidden (the second chat opened showed an empty, black area).
	_inner->show();
	setupInner();
	_pinIndex = 0;
	refreshPins();
	updateControlsGeometry();
	updatePlayback();
	updateSelectionBar();
	const auto unread = [&] {
		const auto info = _core->chat(chat);
		return info ? int(std::min<int64_t>(info->unread, 300)) : 0;
	}();
	const auto saved = [&]() -> std::optional<ReadingPosition> {
		const auto i = _readingPositions.find(chat);
		return (i != end(_readingPositions)) ? std::make_optional(i->second) : std::nullopt;
	}();
	const auto target = messageId.isEmpty()
		? std::vector<Bridge::Message>()
		: _core->messagesById(chat, { messageId });
	const auto position = !target.empty()
		? std::optional{ Bridge::Anchor{ target.front().ts, target.front().seq } }
		: saved ? std::optional{ saved->anchor } : std::nullopt;
	_unreadMentions.clear();
	_field->clear();
	loadDraft();
	if (const auto reply = std::exchange(_privateReply, std::nullopt)) {
		if (reply->second.sender == chat) {
			auto quoted = reply->second;
			quoted.senderName = quoted.senderName.isEmpty()
				? _core->chatTitle(quoted.sender)
				: quoted.senderName;
			startReply(quoted);
			_replyChat = reply->first;
		}
	}
	show();
	updateSendButton(); // mic when the field is empty
	updateRestriction();
	updateControlsGeometry();
	_pinToBottomOnOpen = false;
	const auto apply = [=](std::vector<Bridge::Message> rows, bool hasNewer) {
		_hasNewer = hasNewer;
		auto firstUnread = QString();
		if (unread > 0 && !_hasNewer) {
			auto left = unread;
			for (auto i = rows.rbegin(); i != rows.rend() && left > 0; ++i) {
				if (!i->fromMe) {
					firstUnread = i->id;
					--left;
					if (group && _core->mentionsMe(chat, i->id)) {
						_unreadMentions.push_back(i->id);
					}
				}
			}
			std::reverse(begin(_unreadMentions), end(_unreadMentions));
		}
		if (!firstUnread.isEmpty()) {
			_inner->setUnreadBar(firstUnread);
		}
		const auto sparseInitialHistory = !position && !rows.empty() && int(rows.size()) < 20;
		_inner->setMessages(std::move(rows));
		enqueueMissingPreviews();
		if (sparseInitialHistory) {
			requestOlderFromPhone(false);
		}
		const auto targetTop = messageId.isEmpty() ? std::nullopt : _inner->bubbleTop(messageId);
		const auto unreadTop = firstUnread.isEmpty() ? std::nullopt : _inner->bubbleTop(firstUnread);
		if (targetTop) {
			_scroll->scrollToY(std::max(*targetTop - _scroll->height() / 3, 0));
			_inner->highlight(messageId);
		} else if (saved && restoreReadingPosition(*saved)) {
			// The saved position takes precedence over the unread bar.
		} else if (const auto top = unreadTop) {
			_scroll->scrollToY(std::max(*top - st::historyUnreadBarHeight - st::historyUnreadBarMargin - 8, 0));
		} else {
			_pinToBottomOnOpen = true;
			scrollToBottom();
			QTimer::singleShot(0, this, [=] {
				if (_chat == chat && _pinToBottomOnOpen && !_hasNewer) {
					scrollToBottom();
				}
			});
		}
		updateToDown();
		if (!messageId.isEmpty() && !targetTop) {
			Window::ShowFeedbackToast(window(), u"This message is unavailable."_q);
		}
	};
	if (chat.isEmpty()) {
		updateToDown();
	} else if (position) {
		loadAround(*position, kPage / 2, kPage / 2, kOpenWait, apply);
	} else {
		loadPage({ .chat = chat, .before = std::max(kPage, unread + 20) }, kOpenWait, [=](std::vector<Bridge::Message> rows) {
			apply(std::move(rows), false);
		});
	}
	focusField();
	_core->markRead(chat);
	if (!from.isNull() && _scroll->geometry() == scrollArea) {
		const auto overlay = Ui::CreateChild<Ui::RpWidget>(this);
		overlay->setGeometry(scrollArea);
		overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
		const auto anim = std::make_shared<Ui::Animations::Simple>();
		const auto pix = std::make_shared<QPixmap>(std::move(from));
		overlay->paintRequest() | rpl::on_next([=](QRect) {
			auto p = QPainter(overlay);
			p.setOpacity(1. - anim->value(1.));
			p.drawPixmap(0, 0, *pix);
		}, overlay->lifetime());
		overlay->show();
		overlay->raise();
		if (_toDown->isVisible()) {
			_toDown->raise();
		}
		if (_toMention->isVisible()) {
			_toMention->raise();
		}
		anim->start([=] {
			overlay->update();
			if (!anim->animating()) {
				overlay->hide();
				overlay->deleteLater();
			}
		}, 0., 1., 110, anim::easeOutCirc);
	}
	update();
}

bool Widget::atBottom() const {
	return _scroll->scrollTop() >= _scroll->scrollTopMax() - 4;
}

bool Widget::atLiveBottom() const {
	return !_hasNewer && atBottom();
}

void Widget::closeChat() {
	const auto chat = _chat;
	const auto position = readingPosition();
	showChat(QString(), QString(), false);
	if (position && !chat.isEmpty()) {
		_readingPositions[chat] = *position;
	}
	hide();
}

void Widget::setBackShown(bool shown) {
	if (_backShown != shown) {
		_backShown = shown;
		_topBarBack->moveToLeft(0, 0);
		_topBarBack->setVisible(shown);
		// The name opens the same; it needs the room more.
		_infoButton->setVisible(!shown && !_moreButton->isHidden());
		updateControlsGeometry();
		repaintTopBar();
	}
}

rpl::producer<> Widget::closeRequests() const {
	return _closeRequests.events();
}

// The menu has Search too, and the name needs the room more.
bool Widget::narrowTopBar() const {
	return _backShown && (width() < style::ConvertScale(480));
}

int Widget::topBarLeft() const {
	return _backShown ? _topBarBack->width() : st::historyTopBarPadding.left();
}

std::optional<Widget::ReadingPosition> Widget::readingPosition() const {
	if (!_inner || atLiveBottom()) {
		return std::nullopt;
	}
	const auto scrollTop = _scroll->scrollTop();
	if (const auto message = _inner->messageAtViewportTop(scrollTop)) {
		if (const auto top = _inner->bubbleTop(message->id)) {
			return ReadingPosition{ message->id, { message->ts, message->seq }, *top - scrollTop };
		}
	}
	return std::nullopt;
}

bool Widget::restoreReadingPosition(const ReadingPosition &position) {
	auto top = _inner->bubbleTop(position.id);
	if (!top) {
		top = _inner->nearestBubbleTop(position.anchor);
	}
	if (!top) {
		return false;
	}
	_scroll->scrollToY(std::clamp(*top - position.offset, 0, _scroll->scrollTopMax()));
	return true;
}

void Widget::updateFloatingDate() {
	if (!_inner || _chat.isEmpty() || _scroll->scrollTop() <= 0) {
		return;
	} else if (crl::now() - _chatShownAt < 700) {
		return; // opening a chat scrolls it; that is not the user
	}
	const auto text = _inner->dayTitleAt(_scroll->scrollTop() + st::msgServiceMargin.top());
	if (text.isEmpty()) {
		return;
	}
	if (_floatingDateText != text) {
		_floatingDateText = text;
		const auto font = st::msgServiceFont;
		const auto &padding = st::msgServicePadding;
		_floatingDate->resize(
			font->width(text) + padding.left() + padding.right(),
			font->height + padding.top() + padding.bottom());
	}
	_floatingDate->move((width() - _floatingDate->width()) / 2, _scroll->y() + st::msgServiceMargin.top());
	// The day's own chip is right there: let it show instead.
	const auto top = _scroll->scrollTop();
	if (_inner->dateChipWithin(top - 4, top + _floatingDate->height() + st::msgServiceMargin.top() + 4)) {
		_floatingDateShown = false;
		_floatingDateAnimation.stop();
		_floatingDate->hide();
		return;
	}
	if (!_floatingDateShown) {
		_floatingDateShown = true;
		_floatingDate->show();
		_floatingDate->raise();
		_floatingDateAnimation.start([=] { _floatingDate->update(); }, 0., 1., 150);
	}
	_floatingDate->update();
	_floatingDateHide.start(1200);
}

void Widget::animatedScrollTo(int top, const QString &messageId, std::optional<int> above) {
	_scrollAnimation.stop();
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	top = std::clamp(top, 0, _scroll->scrollTopMax());
	auto from = _scroll->scrollTop();
	if (from == top || anim::Disabled()) {
		_scroll->scrollToY(top);
		updateToDown();
		return;
	}
	// Far away: start a screen short of it (tdesktop does the same).
	const auto screen = _scroll->height();
	if (std::abs(top - from) > 2 * screen) {
		from = (top > from) ? (top - screen) : (top + screen);
		_scroll->scrollToY(from);
	}
	_scrollAnimation.start([=] {
		const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
		const auto target = (_inner && !messageId.isEmpty()) ? _inner->bubbleTop(messageId) : std::nullopt;
		const auto to = target
			? std::clamp(*target - above.value_or(_scroll->height() / 3), 0, _scroll->scrollTopMax())
			: top;
		const auto value = _scrollAnimation.value(1.);
		_scroll->scrollToY(int(std::round(from + (to - from) * value)));
		updateToDown();
	}, 0., 1., 260, anim::easeOutCubic);
}

void Widget::scrollToBottom() {
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	_scrollAnimation.stop();
	_scroll->scrollToY(_scroll->scrollTopMax());
	updateToDown();
}

void Widget::checkLoadOlder() {
	if (!_inner || _pageLoading || _scroll->scrollTop() > height()) {
		return;
	}
	if (_storeExhausted) {
		requestOlderFromPhone(false);
		return;
	}
	loadPage({
		.chat = _chat,
		.anchor = _inner->firstAnchor(),
		.before = kPage,
	}, kScrollWait, [=](std::vector<Bridge::Message> older) {
		if (older.empty()) {
			_storeExhausted = true;
			if (_scroll->scrollTop() <= 0) {
				requestOlderFromPhone(false);
			}
			return;
		}
		const auto position = readingPosition();
		if (position && !_inner->selecting()
			&& _inner->makeRoom(kLoadedLimit - int(older.size()), true)) {
			_hasNewer = true;
		}
		_inner->prepend(std::move(older));
		enqueueMissingPreviews();
		if (position) {
			restoreReadingPosition(*position);
		} else {
			scrollToBottom();
		}
	});
}

void Widget::requestOlderFromPhone(bool announce) {
	if (_askedPhone || _chat.isEmpty() || !_inner) {
		return;
	}
	if (_inner->empty()) {
		if (announce) {
			Window::ShowFeedbackToast(window(), u"This chat needs a synced message before it can request older history."_q, Window::FeedbackCategory::Action);
		}
		return;
	}
	if (!_backendConnected) {
		if (announce) {
			Window::ShowFeedbackToast(window(), u"You are offline. Try again when connected."_q,
				Window::FeedbackCategory::Sync, Window::FeedbackSeverity::Warning);
		}
		return;
	}
	_askedPhone = true;
	_phoneHistoryTimer.start();
	_core->loadOlder(_chat);
	// Scrolling up asks too, but quietly.
	if (const auto feedback = Window::FeedbackController::ForWidget(this); feedback && announce) {
		feedback->setOlderHistoryPending(true);
	}
}

void Widget::debugScroll(int delta) {
	_scroll->scrollToY(_scroll->scrollTop() + delta);
}

int Widget::loadedCount() const {
	return _inner ? _inner->itemCount() : 0;
}

void Widget::clearOlderPhoneRequest() {
	if (!std::exchange(_askedPhone, false)) {
		return;
	}
	_phoneHistoryTimer.stop();
	if (const auto feedback = Window::FeedbackController::ForWidget(this)) {
		feedback->setOlderHistoryPending(false);
	}
}

void Widget::messagesChanged(const Bridge::MessagesChanged &update) {
	if (update.chat != _chat || !_inner) {
		return;
	} else if (_pageLoading) {
		// One reload does for several in a row (a history sync sends many).
		if (!update.ids.isEmpty() || _pageUpdates.empty() || !_pageUpdates.back().ids.isEmpty()) {
			_pageUpdates.push_back(update);
		}
		return;
	}
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	const auto wasAtBottom = atLiveBottom();
	const auto position = readingPosition();
	const auto finish = [=](bool wasAtBottom, const std::optional<ReadingPosition> &position) {
		refreshPins();
		if (wasAtBottom) {
			scrollToBottom();
		} else if (position) {
			restoreReadingPosition(*position);
		}
		updateToDown();
		markReadIfVisible();
	};
	if (update.ids.isEmpty()) {
		// History arrived (sync or phone answer): reload what we show and
		// some of what is around it. No more than that: pages may arrive for
		// minutes. A selection keeps all its messages.
		const auto loaded = _inner->itemCount();
		const auto limit = _inner->selecting() ? std::max(loaded, kReloadLimit) : kReloadLimit;
		_storeExhausted = false;
		clearOlderPhoneRequest();
		const auto apply = [=](std::vector<Bridge::Message> rows, bool hasNewer) {
			// The user may have scrolled while it was read.
			const auto wasAtBottom = atLiveBottom();
			const auto position = readingPosition();
			_hasNewer = hasNewer;
			_inner->setMessages(std::move(rows));
			enqueueMissingPreviews();
			finish(wasAtBottom, position);
		};
		if (position) {
			const auto before = _inner->countBefore(position->id);
			const auto side = _inner->selecting() ? limit : (limit / 2);
			loadAround(
				position->anchor,
				std::clamp(before, kPage, side),
				std::clamp(loaded - before, kPage, side),
				kScrollWait,
				apply);
		} else {
			loadPage({ .chat = _chat, .before = std::clamp(loaded, kPage, limit) }, kScrollWait, [=](std::vector<Bridge::Message> rows) {
				apply(std::move(rows), false);
			});
		}
		return;
	} else {
		auto rows = _core->messagesById(_chat, update.ids);
		if (!wasAtBottom) {
			for (const auto &row : rows) {
				if (!row.fromMe && !_inner->find(row.id)) {
					++_toDownUnread;
					if (_group && _core->mentionsMe(_chat, row.id)) {
						_unreadMentions.push_back(row.id);
					}
				}
			}
		}
		// An id the store no longer has was deleted for me.
		auto missing = QStringList();
		for (const auto &id : update.ids) {
			if (!ranges::contains(rows, id, &Bridge::Message::id)) {
				missing.push_back(id);
			}
		}
		for (const auto &row : rows) {
			if (row.media && row.media->cached) {
				_inner->mediaCached(row.id);
			}
		}
		if (const auto last = _hasNewer ? _inner->lastAnchor() : std::nullopt) {
			// Leave the gap after a historical page to normal pagination.
			std::erase_if(rows, [&](const Bridge::Message &row) {
				return std::tie(row.ts, row.seq) > std::tie(last->ts, last->seq);
			});
		}
		if (!rows.empty()) {
			_inner->upsert(std::move(rows));
			enqueueMissingPreviews();
		}
		if (!missing.isEmpty()) {
			_inner->remove(missing);
		}
		if (!_soundPending.isEmpty() && update.ids.contains(_soundPending)) {
			const auto message = _inner->find(_soundPending);
			if (message && message->soundCached) {
				playStickerSound(base::take(_soundPending));
			}
		}
		if (!_continueId.isEmpty() && update.ids.contains(_continueId)) {
			const auto next = _inner->find(_continueId);
			if (next && next->media && next->media->cached && !_player->track()) {
				if (next->media->kind == Bridge::Kind::Voice) {
					Window::TriggerSoundEvent({
						.event = Window::SoundEvent::VoiceSeqNext,
						.eventKey = u"vnext:"_q + _chat + u':' + next->id,
					});
				}
				playVoice(*next);
			}
		}
		for (const auto &id : update.ids) {
			if (_openWhenReady.contains(id)) {
				const auto message = _inner->find(id);
				if (message && message->media && message->media->cached) {
					_openWhenReady.erase(id);
					openMedia(id);
				}
			}
		}
	}
	finish(wasAtBottom, position);
}

void Widget::markReadIfVisible() {
	if (isVisible() && window()->isActiveWindow()) {
		_core->markRead(_chat);
	}
}

void Widget::typing(const Bridge::Typing &update) {
	if (update.chat != _chat) {
		return;
	}
	if (update.active) {
		if (_group) {
			const auto name = _core->chatTitle(update.sender);
			_typingText = (name.isEmpty() ? Ui::Whatagram::FallbackTitle(update.sender) : name)
				+ u" is typing"_q;
		} else {
			_typingText = u"typing"_q;
		}
		_typingExpire.start(kTypingShownFor);
	} else {
		_typingText.clear();
		_typingExpire.stop();
	}
	repaintTopBar();
}

void Widget::presence(const Bridge::Presence &update) {
	if (update.chat != _chat || _group) {
		return;
	}
	_presence = update;
	if (!update.online) {
		// Typing ends when they leave.
		_typingText.clear();
		_typingExpire.stop();
	}
	updatePresenceText();
}

void Widget::connectionLost() {
	_backendConnected = false;
	clearOlderPhoneRequest();
	_typingText.clear();
	_typingExpire.stop();
	_presence.reset();
	updatePresenceText();
}

void Widget::connectionRestored() {
	_backendConnected = true;
	if (_inner) {
		// What failed while offline (or timed out) loads again by itself.
		_inner->retryFailedMedia();
	}
}

void Widget::updatePresenceText() {
	_presenceText = !_presence
		? QString()
		: _presence->online
		? u"online"_q
		: LastSeenText(_presence->lastSeen);
	if (_presence && !_presence->online && _presence->lastSeen > 0) {
		_presenceRefresh.start(kPresenceRefresh);
	} else {
		_presenceRefresh.stop();
	}
	repaintTopBar();
}

void Widget::repaintTopBar() {
	update(0, 0, width(), st::historyTopBarHeight);
}

// "Recording audio..." for the chat, unless ghost mode hides it; the end
// is only announced if the start was.
void Widget::announceRecording(bool recording) {
	if (recording && !Window::SendRecordingStatus()) {
		return;
	} else if (!recording && !_recordAnnounced) {
		return;
	}
	_recordAnnounced = recording;
	_core->setRecording(_recordChat, recording);
}

void Widget::composingChanged() {
	if (_chat.isEmpty() || channel()) {
		return;
	}
	const auto empty = _field->getLastText().trimmed().isEmpty();
	if (!Window::SendTypingStatus() && !_composing) {
		return;
	}
	if (!empty && !_composing) {
		_composing = true;
		_core->setComposing(_chat, true);
	} else if (empty && _composing) {
		_composing = false;
		_core->setComposing(_chat, false);
	}
	if (_composing) {
		_composingTimer.start(kComposingTimeout);
	}
}

void Widget::debugSchedule(int which) {
	if (which == 0) {
		Ui::CreateChild<ScheduleBox>(window(), [](int64_t) {});
	} else {
		Ui::CreateChild<ScheduledListBox>(window(), _core, _chat);
	}
}

void Widget::refreshScheduled() {
	const auto has = !_chat.isEmpty() && !_core->scheduled(_chat).empty();
	if (_hasScheduled != has) {
		_hasScheduled = has;
		updateControlsGeometry();
	}
}

void Widget::showSendMenu() {
	if (_chat.isEmpty() || channel() || _recording || _recorded || !_editing.isEmpty()) {
		return;
	}
	const auto text = fieldText().trimmed();
	_sendMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	if (!text.isEmpty()) {
		_sendMenu->addAction(u"Schedule message"_q, [=] {
			Ui::CreateChild<ScheduleBox>(window(), [=](int64_t at) { send(at); });
		}, &st::menuIconSchedule);
	}
	if (_hasScheduled) {
		_sendMenu->addAction(u"Scheduled messages"_q, [=] {
			Ui::CreateChild<ScheduledListBox>(window(), _core, _chat);
		}, &st::menuIconTimer);
	}
	if (_sendMenu->empty()) {
		_sendMenu = nullptr;
		return;
	}
	_sendMenu->popup(QCursor::pos());
}

void Widget::scheduleFiles(const std::vector<PendingFile> &files, const QString &caption, bool compress, int64_t at) {
	if (files.empty() || _chat.isEmpty()) {
		return;
	}
	const auto chat = _chat;
	const auto replyTo = _replyTo;
	const auto mentions = mentionsIn(caption);
	++_preparingAttachments;
	PrepareBatchAsync(this, files, compress, [=](
			std::vector<Bridge::Core::OutgoingMedia> items,
			QStringList errors) {
		--_preparingAttachments;
		if (!errors.isEmpty()) {
			if (const auto fb = Window::FeedbackController::ForWidget(this)) {
				fb->reportBatchErrors(errors);
			} else {
				Window::ShowFeedbackToast(
					window(),
					Window::FeedbackController::CoalesceBatchErrors(errors),
					Window::FeedbackCategory::MediaUpload,
					Window::FeedbackSeverity::Warning);
			}
		}
		if (items.empty()) {
			return;
		}
		const auto target = ranges::find_if(items, [](const auto &media) { return media.kind != Bridge::Kind::Audio; });
		if (target != items.end()) {
			target->caption = caption;
		}
		const auto separateText = target == items.end() && !caption.trimmed().isEmpty();
		if (separateText) {
			_core->scheduleMessage(chat, at, caption, replyTo, mentions, {});
		}
		_core->scheduleMessage(chat, at, QString(), separateText ? QString() : replyTo, mentions, items);
		Window::ShowFeedbackToast(window(), u"Scheduled for "_q + QLocale().toString(QDateTime::fromSecsSinceEpoch(at), QLocale::ShortFormat));
	});
}

void Widget::send(int64_t scheduleAt) {
	if (_recorded) {
		const auto recorded = *_recorded;
		discardRecording();
		sendRecorded(recorded);
		return;
	} else if (_recording) {
		if (_recordLocked) {
			finishRecording(true);
		}
		return;
	}
	const auto text = fieldText().trimmed();
	if (text.isEmpty() || _chat.isEmpty() || !_restriction.isEmpty()) {
		return;
	} else if (channel()) {
		postToChannel(text);
		return;
	}
	const auto mentions = mentionsIn(text);
	if (!_editing.isEmpty()) {
		if (text != _editingText) {
			_core->editMessage(_chat, _editing, text, mentions);
		}
	} else {
		auto page = _previewController.takePayloadForSend(text);
		if (scheduleAt > 0) {
			_core->scheduleMessage(_chat, scheduleAt, text, _replyTo, mentions, {});
			Window::ShowFeedbackToast(window(), u"Scheduled for "_q + QLocale().toString(QDateTime::fromSecsSinceEpoch(scheduleAt), QLocale::ShortFormat));
		} else {
			_core->sendText(
				_chat,
				text,
				_replyChat.isEmpty() ? _replyTo : (_replyChat + u'|' + _replyTo),
				mentions,
				page);
		}
	}
	_field->clear();
	_mentionsTyped.clear();
	_previewTimer.stop();
	if (_previewFetcher) {
		_previewFetcher->cancel();
	}
	syncPreviewBar(true);
	cancelReplyOrEdit();
	_composing = false;
	_composingTimer.stop();
	saveDraft(); // the sent text is no longer a draft
	scrollToBottom();
}

void Widget::resizeEvent(QResizeEvent *e) {
	updateControlsGeometry();
}

rpl::producer<int> Widget::feedbackBottomInset() const {
	return _feedbackBottomInset.value();
}

void Widget::updateControlsGeometry() {
	const auto &padding = st::historyComposePadding;
	const auto sendWidth = _sendButton->width();
	const auto emojiWidth = _emojiButton->width();
	// No files in a channel: the text starts at the edge.
	const auto attachWidth = channel() ? st::historyComposePadding.right() + 12 : _attachButton->width();
	const auto scheduled = _hasScheduled && !_emojiButton->isHidden();
	_scheduledButton->setVisible(scheduled);
	const auto scheduledWidth = scheduled ? _scheduledButton->width() : 0;
	const auto sideInset = _modern ? 14 : 0;
	const auto topPad = _modern ? 4 : 0;
	const auto bottomPad = _modern ? 10 : 0;
	const auto rightInset = _modern ? 14 : 0;
	const auto fieldTopPad = _modern ? 5 : padding.top();
	const auto fieldBottomPad = _modern ? 5 : padding.bottom();
	_field->resizeToWidth(
		std::max(width() - sideInset - rightInset - attachWidth - padding.right() - sendWidth - emojiWidth - scheduledWidth, 40));
	const auto rowHeight = std::max(
		_field->height() + fieldTopPad + fieldBottomPad,
		_sendButton->height());
	_composeHeight = rowHeight + barHeight() + topPad + bottomPad;
	_feedbackBottomInset = _chat.isEmpty() ? 0 : _composeHeight;
	const auto pillTop = height() - _composeHeight + topPad;
	const auto rowBottom = height() - bottomPad;
	const auto buttonBottomOffset = (_field->height() <= st::historyComposeField.heightMin + 6)
		? std::max((rowHeight - _sendButton->height()) / 2, 0)
		: (_modern ? 1 : 2);
	const auto buttonBottom = rowBottom - buttonBottomOffset;
	_scheduledButton->moveToRight(rightInset + sendWidth + emojiWidth, buttonBottom - _scheduledButton->height());
	_barCancel->moveToRight(rightInset, pillTop + previewBarHeight());
	if (_previewCancel) {
		_previewCancel->moveToRight(rightInset, pillTop);
	}
	_field->moveToLeft(sideInset + attachWidth, pillTop + barHeight() + fieldTopPad);
	_attachButton->moveToLeft(sideInset, buttonBottom - _attachButton->height());
	_sendButton->moveToRight(rightInset, buttonBottom - _sendButton->height());
	_emojiButton->moveToRight(rightInset + sendWidth, buttonBottom - _emojiButton->height());
	_recordDelete->moveToLeft(sideInset, buttonBottom - _recordDelete->height());
	_recordStop->moveToRight(rightInset + sendWidth, buttonBottom - _recordStop->height());
	const auto pill = composePillRect();
	_restrictBar->setGeometry(pill.x(), pillTop + barHeight(), pill.width(), rowHeight);
	updateRecordLockGeometry();
	updateEmojiPanelGeometry();

	_moreButton->moveToRight(st::historyTopBarRight, 0);
	_infoButton->moveToRight(st::historyTopBarRight + _moreButton->width(), 0);
	const auto infoWidth = _backShown ? 0 : _infoButton->width();
	if (!_moreButton->isHidden()) { // a chat is open, nothing selected
		_searchButton->setVisible(!narrowTopBar());
	}
	const auto searchWidth = narrowTopBar() ? 0 : _searchButton->width();
	_searchButton->moveToRight(st::historyTopBarRight + _moreButton->width() + infoWidth, 0);
	// WhatsApp's order: voice call, then video call, then search.
	_videoCallButton->moveToRight(st::historyTopBarRight + _moreButton->width() + infoWidth + searchWidth, 0);
	_callButton->moveToRight(
		st::historyTopBarRight + _moreButton->width() + infoWidth + searchWidth
			// Beside the video call wherever there is one: people and groups.
			+ ((_chat.endsWith(u"@s.whatsapp.net"_q) || _chat.endsWith(u"@g.us"_q)) ? _videoCallButton->width() : 0),
		0);
	_searchBar->setGeometry(0, 0, width(), st::historyTopBarHeight);
	const auto playerH = playerBarHeight();
	const auto pinnedH = pinnedBarHeight();
	_playerBar->setGeometry(0, st::historyTopBarHeight - (st::playerBarHeight - playerH), width(), st::playerBarHeight);
	_pinnedBar->setGeometry(0, st::historyTopBarHeight + playerH - (st::historyPinnedHeight - pinnedH), width(), st::historyPinnedHeight);
	_pinnedClose->moveToRight(0, 0);
	const auto top = st::historyTopBarHeight + playerH + pinnedH;
	const auto preservePosition = (!_adjustingHistory || _pinToBottomOnOpen) && _inner;
	const auto wasAtBottom = preservePosition && (atLiveBottom() || (_pinToBottomOnOpen && !_hasNewer));
	const auto position = (preservePosition && !wasAtBottom) ? readingPosition() : std::nullopt;
	const auto adjusting = QScopedValueRollback(_adjustingHistory, true);
	_scroll->setGeometry(0, top, width(), height() - top - _composeHeight);
	if (_inner) {
		_inner->setWallpaperArea(QRect(-_scroll->pos(), size()));
		_inner->setMinHeight(_scroll->height());
		_inner->resizeToWidth(_scroll->width());
		if (wasAtBottom) {
			scrollToBottom();
		} else if (position) {
			restoreReadingPosition(*position);
		}
	}
	updateToDown();
	update();
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	// One wallpaper behind the whole chat. The messages paint their part of
	// it; here is the rest: behind the header and the composer, and what the
	// list uncovers when it is pulled past its end.
	auto uncovered = e->region();
	if (_inner && !_inner->isHidden()) {
		uncovered -= _inner->geometry().translated(_scroll->pos()).intersected(_scroll->geometry());
	}
	for (const auto &part : uncovered) {
		Window::Background::Paint(p, rect(), part);
	}
	const auto &padding = st::historyTopBarPadding;
	// Top bar.
	const auto headerHover = _headerHoverAnimation.value(_headerOver ? 1. : 0.);
	auto header = anim::color(st::windowBg, st::windowBgOver, headerHover * 0.45);
	if (_modern) {
		header.setAlphaF(.88);
	}
	p.fillRect(0, 0, width(), st::historyTopBarHeight, header);
	p.fillRect(0, st::historyTopBarHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	const auto photo = st::historyTopBarPhotoSize;
	Ui::Whatagram::PaintInitialsUserpic(
		p,
		topBarLeft(),
		(st::historyTopBarHeight - photo) / 2,
		photo,
		_chat,
		_title);
	Ui::Whatagram::PaintTtlBadge(
		p,
		QRect(topBarLeft(), (st::historyTopBarHeight - photo) / 2, photo, photo),
		_ephemeral);
	const auto textLeft = topBarLeft() + photo + st::historyTopBarPhotoSkip;
	p.setFont(st::historyTopBarNameFont);
	p.setPen(st::windowBoldFg);
	const auto textWidth = width()
		- textLeft
		- st::historyTopBarRight
		- (_infoButton->isHidden() ? 0 : _infoButton->width())
		- (_searchButton->isHidden() ? 0 : _searchButton->width())
		- (_callButton->isHidden() ? 0 : _callButton->width())
		- (_videoCallButton->isHidden() ? 0 : _videoCallButton->width())
		- (_moreButton->isHidden() ? 0 : _moreButton->width())
		- padding.right() / 2;
	// tdesktop: typing and "online" in the active color, last seen in gray.
	const auto &status = !_typingText.isEmpty()
		? _typingText
		: !_presenceText.isEmpty()
		? _presenceText
		: _membersText;
	const auto selectedCount = _inner ? int(_inner->selected().size()) : 0;
	const auto selecting = _inner && _inner->selecting();
	// Without a status line the name sits in the middle of the bar; what is
	// selected takes the place of both.
	const auto withStatus = !status.isEmpty() && !selecting && !selectedCount;
	const auto nameBaseline = !withStatus
		? ((st::historyTopBarHeight - st::historyTopBarNameFont->height) / 2
			+ st::historyTopBarNameFont->ascent)
		: (padding.top() + st::historyTopBarNameFont->ascent);
	const auto shownTitle = (selecting && !selectedCount)
		? u"Select messages"_q
		: selectedCount
		? ((selectedCount == 1) ? u"1 message selected"_q : u"%1 messages selected"_q.arg(selectedCount))
		: _title;
	const auto shownWidth = selecting
		? std::max((selectedCount ? _selectForward->x() : _selectCancel->x()) - textLeft - 8, 0)
		: textWidth;
	const auto showBadge = _verified && !selecting;
	const auto badgeWidth = showBadge ? st::dialogsVerifiedBadge.width() + st::dialogsVerifiedSkip : 0;
	const auto elidedTitle = st::historyTopBarNameFont->elided(shownTitle, std::max(0, shownWidth - badgeWidth));
	Ui::Whatagram::PaintTextLine(
		p,
		textLeft,
		nameBaseline,
		st::historyTopBarNameFont,
		elidedTitle);
	if (showBadge) {
		const auto x = textLeft + st::historyTopBarNameFont->width(elidedTitle) + st::dialogsVerifiedSkip;
		const auto y = nameBaseline - st::historyTopBarNameFont->ascent
			+ (st::historyTopBarNameFont->height - st::dialogsVerifiedBadge.height()) / 2;
		st::dialogsVerifiedBadgeBg.paint(p, x, y, width());
		st::dialogsVerifiedBadge.paint(p, x, y, width());
	}
	if (!withStatus) {
		_switcherRect = QRect();
	} else {
		const auto active = !_typingText.isEmpty() || (_presence && _presence->online);
		p.setFont(st::historyTopBarStatusFont);
		p.setPen(active ? st::windowActiveTextFg : st::windowSubTextFg);
		const auto baseline = st::historyTopBarHeight - padding.bottom() - st::historyTopBarStatusFont->descent;
		const auto typing = !_typingText.isEmpty() && !anim::Disabled();
		const auto dotsWidth = typing ? 16 : 0;
		const auto switcher = !_communityId.isEmpty() && (&status == &_membersText) && !selectedCount;
		const auto &font = st::historyTopBarStatusFont;
		auto shown = QString();
		_switcherRect = QRect();
		if (switcher) {
			// ZF15 (tdesktop's topic header): "Community › · N members". The
			// community comes first and keeps its room; the members elide.
			const auto &arrow = st::communityTopicArrow;
			const auto arrowSkip = 2;
			const auto sep = u" \u00b7 "_q;
			const auto layout = Window::Communities::LayoutHeaderStatus(
				_communityName,
				status,
				textWidth - dotsWidth,
				arrow.width() + 2 * arrowSkip,
				sep,
				[&](const QString &text) { return font->width(text); },
				[&](const QString &text, int width) { return font->elided(text, width); });
			const auto pen = p.pen();
			p.setPen(st::windowActiveTextFg);
			p.drawText(textLeft, baseline, layout.community);
			const auto textEnd = textLeft + font->width(layout.community);
			arrow.paint(p, textEnd + arrowSkip, baseline - font->ascent + (font->height - arrow.height()) / 2, width());
			_switcherRect = QRect(textLeft, baseline - font->ascent - 2, layout.communityWidth, font->height + 4);
			p.setPen(pen);
			if (!layout.members.isEmpty()) {
				auto x = textLeft + layout.communityWidth;
				p.drawText(x, baseline, sep);
				x += font->width(sep);
				p.drawText(x, baseline, layout.members);
			}
		} else {
			shown = font->elided(status, textWidth - dotsWidth);
			p.drawText(textLeft, baseline, shown);
		}
		if (typing) {
			// tdesktop's typing dots: a wave running through three dots.
			if (!_typingAnimation.animating()) {
				_typingAnimation.init([=](crl::time now) {
					if (_typingText.isEmpty() || anim::Disabled()) {
						return false;
					}
					repaintTopBar();
					return true;
				});
				_typingAnimation.start();
			}
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			const auto color = st::windowActiveTextFg->c;
			const auto phase = (crl::now() % 1200) / 1200.;
			const auto x = textLeft + st::historyTopBarStatusFont->width(shown) + 4;
			const auto y = baseline - st::historyTopBarStatusFont->ascent / 3.;
			for (auto i = 0; i != 3; ++i) {
				const auto t = phase - i * 0.15;
				const auto wave = std::max(0., std::sin((t - std::floor(t)) * M_PI * 2));
				auto c = color;
				c.setAlphaF(0.3 + 0.7 * wave);
				p.setBrush(c);
				p.drawEllipse(QPointF(x + i * 5., y - wave * 1.5), 1.6, 1.6);
			}
		}
	}
	// Compose area.
	const auto composeTop = height() - _composeHeight;
	const auto pill = composePillRect();
	const auto pillRadius = (barHeight() > 0 || _field->height() > st::historyComposeField.heightMin + 8) ? 20. : 23.;
	if (_modern) {
		if (_restrictBar->isHidden()) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 22));
			p.drawRoundedRect(QRectF(pill).translated(0, 2), pillRadius, pillRadius);
			p.setPen(QPen(st::shadowFg, 1.));
			auto glass = st::historyComposeButtonBg->c;
			glass.setAlphaF(.86);
			p.setBrush(glass);
			p.drawRoundedRect(QRectF(pill).adjusted(0.5, 0.5, -0.5, -0.5), pillRadius, pillRadius);
		}
	} else {
		p.fillRect(0, composeTop, width(), _composeHeight, st::historyComposeAreaBg);
		p.fillRect(0, composeTop, width(), st::lineWidth, st::shadowFg);
		if (st::historyComposeButtonBg->c != st::historyComposeAreaBg->c
				&& _restrictBar->isHidden()
				&& !_recording) {
			const auto fieldRect = QRectF(_field->geometry()).adjusted(-8., -2., 8., 2.);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(QPen(st::menuSeparatorFg, 1.));
			p.setBrush(st::historyComposeButtonBg);
			p.drawRoundedRect(fieldRect, 16., 16.);
		}
	}
	const auto sideInset = _modern ? 14 : 0;
	const auto rightInset = _modern ? 14 : 0;
	const auto rowBottom = _sendButton->y() + _sendButton->height();
	const auto barsTop = pill.y();
	if (_recording) {
		// tdesktop: red dot with smooth breathing pulse, timer, and cancel/lock hints.
		const auto rowTop = rowBottom - _sendButton->height();
		const auto rowCenter = rowTop + _sendButton->height() / 2;
		const auto dotX = sideInset + (_recordLocked ? (_recordDelete->width() + 12) : 24);
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			const auto ms = _recordStarted.elapsed();
			const auto wave = anim::Disabled()
				? 0.5
				: (0.5 + 0.5 * std::sin((ms % 1000) / 1000. * M_PI * 2.));
			auto halo = st::attentionButtonFg->c;
			halo.setAlphaF(0.18 + 0.14 * wave);
			p.setBrush(halo);
			p.drawEllipse(QPointF(dotX, rowCenter), 8. + wave * 3., 8. + wave * 3.);
			p.setBrush(st::attentionButtonFg);
			const auto r = 4.8 + 1.4 * wave;
			p.drawEllipse(QPointF(dotX, rowCenter), r, r);
		}
		const auto ms = _recordStarted.elapsed();
		const auto time = u"%1:%2"_q.arg(ms / 60000).arg((ms / 1000) % 60, 2, 10, QChar('0'));
		p.setFont(st::historyReplyNameFont);
		p.setPen(st::windowFg);
		p.drawText(dotX + 18, rowCenter - st::historyReplyNameFont->height / 2 + st::historyReplyNameFont->ascent, time);
		p.setFont(st::historyReplyTextFont);
		p.setPen(_recordCancelHint ? st::attentionButtonFg : st::windowSubTextFg);
		const auto hint = _recordLocked
			? u"Recording \u2014 \u25A0 to listen first"_q
			: _recordCancelHint
			? u"Release to cancel"_q
			: u"Slide up to lock \u00B7 release to send \u00B7 move away to cancel"_q;
		const auto right = _recordLocked ? _recordStop->x() : (width() - rightInset - _sendButton->width());
		const auto available = std::max(right - 12 - dotX - 80, 0);
		p.drawText(
			QRect(dotX + 80, rowTop, available, _sendButton->height()),
			Qt::AlignVCenter | Qt::AlignRight,
			st::historyReplyTextFont->elided(hint, available));
	} else if (_recorded) {
		// Preview: the recording's waveform and length, filling as it plays.
		const auto rowTop = rowBottom - _sendButton->height();
		const auto left = sideInset + _recordDelete->width() + 8;
		const auto durationText = [&] {
			const auto secs = _recorded->durationMs / 1000;
			return u"%1:%2"_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'));
		}();
		p.setFont(st::historyReplyNameFont);
		const auto textWidth = st::historyReplyNameFont->width(durationText);
		const auto right = _recordStop->x() - 12 - textWidth - 12;
		const auto wave = QRect(left, rowTop + (_sendButton->height() - st::msgWaveformMax) / 2, std::max(right - left, 0), st::msgWaveformMax);
		const auto bars = _recorded->waveform;
		const auto step = st::msgWaveformBar + st::msgWaveformSkip;
		const auto count = std::max(wave.width() / step, 1);
		const auto played = (_previewPlayer && _previewPlayer->track()) ? _previewPlayer->progress() : 0.;
		for (auto i = 0; i != count; ++i) {
			const auto value = bars.isEmpty()
				? 0
				: uchar(bars[std::min(int(i * qint64(bars.size()) / count), int(bars.size()) - 1)]);
			const auto h = std::max(st::msgWaveformMin, int(std::min<int>(value, 100) * st::msgWaveformMax / 100));
			p.fillRect(
				QRect(wave.x() + i * step, wave.bottom() + 1 - h, st::msgWaveformBar, h),
				(double(i) + 0.5) / count <= played ? st::msgWaveformInActive : st::msgWaveformInInactive);
		}
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(right + 12, rowTop, textWidth, _sendButton->height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			durationText);
	}
	if (const auto shownPreview = previewBarHeight()) {
		// The link preview for the message being typed (tdesktop), clipped smoothly.
		const auto bar = st::historyReplyHeight;
		const auto previewTop = barsTop - (bar - shownPreview);
		p.save();
		p.setClipRect(pill.x(), barsTop, pill.width(), shownPreview);
		const auto &icon = st::historyLinkIcon;
		if (_previewThumbnail.isNull()) {
			icon.paint(p, sideInset + (st::historyReplyLeft - icon.width()) / 2, previewTop + (bar - icon.height()) / 2, width());
		} else {
			const auto side = std::min(st::historyReplyLeft - 16, bar - 12);
			const auto target = QRect(sideInset + (st::historyReplyLeft - side) / 2,
				previewTop + (bar - side) / 2, side, side);
			const auto size = std::min(_previewThumbnail.width(), _previewThumbnail.height());
			const auto source = QRect((_previewThumbnail.width() - size) / 2,
				(_previewThumbnail.height() - size) / 2, size, size);
			auto hq = PainterHighQualityEnabler(p);
			p.drawImage(target, _previewThumbnail, source);
		}
		const auto left = sideInset + st::historyReplyLeft;
		const auto available = width() - rightInset - left - _previewCancel->width();
		p.fillRect(left - st::msgReplyBarWidth * 3, previewTop + 8, st::msgReplyBarWidth, bar - 16, st::msgInReplyBarColor);
		p.setFont(st::historyReplyNameFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(left, previewTop + 6 + st::historyReplyNameFont->ascent,
			st::historyReplyNameFont->elided(_previewShownTitle, available));
		p.setFont(st::historyReplyTextFont);
		p.setPen(st::windowFg);
		p.drawText(left, previewTop + bar - 6 - st::historyReplyTextFont->descent,
			st::historyReplyTextFont->elided(_previewShownDesc, available));
		p.restore();
	}
	if (const auto shownBar = replyBarHeight()) {
		// Laid out at full height, clipped to what is open of it.
		const auto bar = st::historyReplyHeight;
		const auto replyTop = barsTop + previewBarHeight() - (bar - shownBar);
		p.save();
		p.setClipRect(pill.x(), barsTop + previewBarHeight(), pill.width(), shownBar);
		// tdesktop's reply/edit bar: icon, accent line, title and text.
		const auto &icon = _editing.isEmpty() ? st::historyReplyIcon : st::historyEditIcon;
		icon.paint(
			p,
			sideInset + (st::historyReplyLeft - icon.width()) / 2,
			replyTop + (bar - icon.height()) / 2,
			width());
		const auto left = sideInset + st::historyReplyLeft;
		const auto available = width() - rightInset - left - _barCancel->width();
		p.fillRect(left - st::msgReplyBarWidth * 3, replyTop + 8, st::msgReplyBarWidth, bar - 16, st::msgInReplyBarColor);
		p.setFont(st::historyReplyNameFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(left, replyTop + 6 + st::historyReplyNameFont->ascent,
			st::historyReplyNameFont->elided(_barTitle, available));
		p.setFont(st::historyReplyTextFont);
		p.setPen(st::windowFg);
		Ui::Whatagram::PaintTextLine(p, left, replyTop + bar - 6 - st::historyReplyTextFont->descent,
			st::historyReplyTextFont, st::historyReplyTextFont->elided(_barText, available));
		p.restore();
	}
	const auto dropAlpha = _dropAnimation.value(_dropActive ? 1. : 0.);
	if (dropAlpha > 0. && !_chat.isEmpty()) {
		const auto area = QRect(12, st::historyTopBarHeight + 12, std::max(width() - 24, 40), std::max(height() - st::historyTopBarHeight - 24, 40));
		auto hq = PainterHighQualityEnabler(p);
		auto bg = st::boxBg->c;
		bg.setAlphaF(0.92 * dropAlpha);
		auto border = st::windowActiveTextFg->c;
		border.setAlphaF(0.85 * dropAlpha);
		p.setBrush(bg);
		p.setPen(QPen(border, 2., Qt::DashLine));
		p.drawRoundedRect(area, st::forwardRadius, st::forwardRadius);
		auto titleFg = st::windowActiveTextFg->c;
		titleFg.setAlphaF(dropAlpha);
		auto subFg = st::windowSubTextFg->c;
		subFg.setAlphaF(dropAlpha);
		p.setFont(st::forwardTitleFont);
		p.setPen(titleFg);
		p.drawText(
			area.adjusted(16, 0, -16, -24),
			Qt::AlignCenter,
			u"Drop files here to send"_q);
		p.setFont(st::msgDateFont);
		p.setPen(subFg);
		p.drawText(
			area.adjusted(16, 26, -16, 0),
			Qt::AlignCenter,
			u"Photos, videos, audio or documents"_q);
	}
}

} // namespace History
