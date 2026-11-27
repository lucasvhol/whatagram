// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/history_widget.h"

#include "history/history_inner.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

namespace History {
namespace {

constexpr auto kPage = 60;
constexpr auto kComposingTimeout = 5000;
constexpr auto kTypingShownFor = 6000;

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
, _sendButton(this, st::historySend) {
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
		_status.clear();
		update();
	});

	_scroll->scrolls() | rpl::on_next([=] { checkLoadOlder(); }, lifetime());
	hide();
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
	_status.clear();
	_loadingOlder = _storeExhausted = _askedPhone = false;
	_inner = _scroll->setOwnedWidget(object_ptr<Inner>(_scroll.data(), group));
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
			_status = (name.isEmpty() ? Ui::Telezap::FallbackTitle(update.sender) : name)
				+ u" is typing..."_q;
		} else {
			_status = u"typing..."_q;
		}
		_typingExpire.start(kTypingShownFor);
	} else {
		_status.clear();
		_typingExpire.stop();
	}
	this->update(0, 0, width(), st::historyTopBarHeight);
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
	_field->resizeToWidth(width() - padding.left() - padding.right() - sendWidth);
	_composeHeight = std::max(
		_field->height() + padding.top() + padding.bottom(),
		_sendButton->height());
	_field->moveToLeft(padding.left(), height() - _composeHeight + padding.top());
	_sendButton->moveToRight(0, height() - _sendButton->height());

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
	if (!_status.isEmpty()) {
		p.setFont(st::historyTopBarStatusFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			padding.left(),
			st::historyTopBarHeight - padding.bottom() - st::historyTopBarStatusFont->descent,
			st::historyTopBarStatusFont->elided(_status, textWidth));
	}
	// Compose area.
	const auto composeTop = height() - _composeHeight;
	p.fillRect(0, composeTop, width(), _composeHeight, st::historyComposeAreaBg);
	p.fillRect(0, composeTop, width(), st::lineWidth, st::shadowFg);
}

} // namespace History
