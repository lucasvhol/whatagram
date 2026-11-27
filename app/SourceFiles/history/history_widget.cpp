// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/history_widget.h"

#include "history/history_inner.h"
#include "history/emoji_panel.h"
#include "ui/widgets/inner_dropdown.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>

namespace History {
namespace {

constexpr auto kPage = 60;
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

} // namespace

Widget::Widget(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core)
, _scroll(this)
, _field(
	this,
	st::historyComposeField,
	Ui::InputField::Mode::MultiLine,
	rpl::single(u"Write a message..."_q))
, _sendButton(this, st::historySend)
, _emojiButton(this, st::historyEmoji) {
	_field->setSubmitSettings(Ui::InputField::SubmitSettings::Enter);
	_field->submits() | rpl::on_next([=] { send(); }, lifetime());
	_field->changes() | rpl::on_next([=] { composingChanged(); }, lifetime());
	_field->heightChanges() | rpl::on_next([=] { updateControlsGeometry(); }, lifetime());
	_sendButton->setClickedCallback([=] { send(); });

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

	_scroll->scrolls() | rpl::on_next([=] { checkLoadOlder(); }, lifetime());
	setupEmojiPanel();
	hide();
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
	_emojiPanel->chosen() | rpl::on_next([=](EmojiPtr emoji) {
		auto cursor = _field->textCursor();
		Ui::InsertEmojiAtCursor(cursor, emoji);
		_field->setTextCursor(cursor);
		RememberEmoji(emoji);
	}, lifetime());

	// tdesktop: hovering the button opens the panel; it closes once the
	// mouse has left both. Clicking toggles it.
	_emojiButton->setClickedCallback([=] {
		if (_emojiDropdown->isHidden() || _emojiDropdown->isHiding()) {
			showEmojiPanel();
		} else {
			_emojiDropdown->hideAnimated();
		}
	});
	_emojiButton->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Enter) {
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
	_emojiPanel->refreshRecent();
	updateEmojiPanelGeometry();
	_emojiDropdown->raise();
	_emojiDropdown->showAnimated(Ui::PanelAnimation::Origin::BottomRight);
}

void Widget::updateEmojiPanelGeometry() {
	if (!_emojiDropdown) {
		return;
	}
	// Bottom-right corner over the emoji button; the dropdown's padding is
	// its shadow, so overlap by it.
	const auto &padding = st::emojiPanDropdown.padding;
	_emojiDropdown->move(
		width() - _emojiDropdown->width() + padding.right() - _sendButton->width() / 2,
		height() - _composeHeight - _emojiDropdown->height() + padding.bottom());
}

QString Widget::chat() const {
	return _chat;
}

void Widget::showChat(const QString &chat, const QString &title, bool group) {
	if (_composing && !_chat.isEmpty()) {
		_core->setComposing(_chat, false);
		_composing = false;
	}
	_chat = chat;
	_title = title;
	_group = group;
	_typingText.clear();
	_typingExpire.stop();
	_presence.reset();
	updatePresenceText();
	if (!group) {
		_core->watchPresence(chat);
	}
	_loadingOlder = _storeExhausted = _askedPhone = false;
	_inner = _scroll->setOwnedWidget(object_ptr<Inner>(_scroll.data(), group));
	// ElasticScroll shows the widget only when it reparents it; ours is
	// created already parented, and a child created under a visible parent
	// stays hidden (the second chat opened showed an empty, black area).
	_inner->show();
	updateControlsGeometry();
	_inner->setMessages(_core->messagesBefore(chat, std::nullopt, kPage));
	show();
	scrollToBottom();
	_field->setFocus();
	_core->markRead(chat);
	update();
}

bool Widget::atBottom() const {
	return _scroll->scrollTop() >= _scroll->scrollTopMax() - 4;
}

void Widget::scrollToBottom() {
	_scroll->scrollToY(_scroll->scrollTopMax());
}

void Widget::checkLoadOlder() {
	if (!_inner || _loadingOlder || _scroll->scrollTop() > height()) {
		return;
	}
	if (_storeExhausted) {
		// Nothing older stored here: ask the phone once per chat; its answer
		// arrives as a history sync and reloads the chat.
		if (!_askedPhone && !_inner->empty()) {
			_askedPhone = true;
			_core->loadOlder(_chat);
		}
		return;
	}
	_loadingOlder = true;
	const auto older = _core->messagesBefore(_chat, _inner->firstAnchor(), kPage);
	if (older.empty()) {
		_storeExhausted = true;
	} else {
		const auto before = _inner->height();
		const auto top = _scroll->scrollTop();
		_inner->prepend(std::move(older));
		_scroll->scrollToY(top + (_inner->height() - before));
	}
	_loadingOlder = false;
}

void Widget::messagesChanged(const Bridge::MessagesChanged &update) {
	if (update.chat != _chat || !_inner) {
		return;
	}
	const auto wasAtBottom = atBottom();
	if (update.ids.isEmpty()) {
		// History arrived (sync or phone answer): reload what we show,
		// extended to anything older that now exists.
		const auto count = std::max(_inner->itemCount(), kPage);
		_storeExhausted = false;
		_askedPhone = false;
		const auto bottomOffset = _scroll->scrollTopMax() - _scroll->scrollTop();
		_inner->setMessages(_core->messagesBefore(_chat, std::nullopt, count + kPage));
		_scroll->scrollToY(_scroll->scrollTopMax() - bottomOffset);
	} else {
		_inner->upsert(_core->messagesById(_chat, update.ids));
	}
	if (wasAtBottom) {
		scrollToBottom();
	}
	markReadIfVisible();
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
			_typingText = (name.isEmpty() ? Ui::Telezap::FallbackTitle(update.sender) : name)
				+ u" is typing..."_q;
		} else {
			_typingText = u"typing..."_q;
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
	_typingText.clear();
	_typingExpire.stop();
	_presence.reset();
	updatePresenceText();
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

void Widget::composingChanged() {
	if (_chat.isEmpty()) {
		return;
	}
	const auto empty = _field->getLastText().trimmed().isEmpty();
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

void Widget::send() {
	const auto text = _field->getLastText().trimmed();
	if (text.isEmpty() || _chat.isEmpty()) {
		return;
	}
	_core->sendText(_chat, text);
	_field->clear();
	_composing = false;
	_composingTimer.stop();
	scrollToBottom();
}

void Widget::resizeEvent(QResizeEvent *e) {
	updateControlsGeometry();
}

void Widget::updateControlsGeometry() {
	const auto &padding = st::historyComposePadding;
	const auto sendWidth = _sendButton->width();
	const auto emojiWidth = _emojiButton->width();
	_field->resizeToWidth(
		width() - padding.left() - padding.right() - sendWidth - emojiWidth);
	_composeHeight = std::max(
		_field->height() + padding.top() + padding.bottom(),
		_sendButton->height());
	_field->moveToLeft(padding.left(), height() - _composeHeight + padding.top());
	_sendButton->moveToRight(0, height() - _sendButton->height());
	_emojiButton->moveToRight(sendWidth, height() - _emojiButton->height());
	updateEmojiPanelGeometry();

	const auto top = st::historyTopBarHeight;
	const auto wasAtBottom = _inner && atBottom();
	_scroll->setGeometry(0, top, width(), height() - top - _composeHeight);
	if (_inner) {
		_inner->setMinHeight(_scroll->height());
		_inner->resizeToWidth(_scroll->width());
		if (wasAtBottom) {
			scrollToBottom();
		}
	}
	update();
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto &padding = st::historyTopBarPadding;
	// Top bar.
	p.fillRect(0, 0, width(), st::historyTopBarHeight, st::windowBg);
	p.fillRect(0, st::historyTopBarHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	p.setFont(st::historyTopBarNameFont);
	p.setPen(st::windowBoldFg);
	const auto textWidth = width() - padding.left() - padding.right();
	p.drawText(
		padding.left(),
		padding.top() + st::historyTopBarNameFont->ascent,
		st::historyTopBarNameFont->elided(_title, textWidth));
	// tdesktop: typing and "online" in the active color, last seen in gray.
	const auto &status = _typingText.isEmpty() ? _presenceText : _typingText;
	if (!status.isEmpty()) {
		const auto active = !_typingText.isEmpty() || (_presence && _presence->online);
		p.setFont(st::historyTopBarStatusFont);
		p.setPen(active ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			padding.left(),
			st::historyTopBarHeight - padding.bottom() - st::historyTopBarStatusFont->descent,
			st::historyTopBarStatusFont->elided(status, textWidth));
	}
	// Compose area.
	const auto composeTop = height() - _composeHeight;
	p.fillRect(0, composeTop, width(), _composeHeight, st::historyComposeAreaBg);
	p.fillRect(0, composeTop, width(), st::lineWidth, st::shadowFg);
}

} // namespace History
