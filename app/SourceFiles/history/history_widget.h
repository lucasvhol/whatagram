// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <QtCore/QTimer>
#include <QtCore/QPointer>

namespace Ui {
class ElasticScroll;
class InputField;
class IconButton;
class InnerDropdown;
} // namespace Ui

namespace History {

class Inner;
class EmojiPanel;

// Top bar + message list + compose area for the open chat.
class Widget final : public Ui::RpWidget {
public:
	Widget(QWidget *parent, not_null<Bridge::Core*> core);

	void showChat(const QString &chat, const QString &title, bool group);
	[[nodiscard]] QString chat() const;

	void messagesChanged(const Bridge::MessagesChanged &update);
	void typing(const Bridge::Typing &update);
	void presence(const Bridge::Presence &update);
	// The connection dropped: presence and typing are no longer known.
	void connectionLost();
	void showEmojiPanel();

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;

private:
	void updateControlsGeometry();
	void checkLoadOlder();
	void send();
	void composingChanged();
	void markReadIfVisible();
	[[nodiscard]] bool atBottom() const;
	void scrollToBottom();
	void updatePresenceText();
	void repaintTopBar();
	void setupEmojiPanel();
	void updateEmojiPanelGeometry();

	const not_null<Bridge::Core*> _core;
	QString _chat;
	QString _title;
	QString _typingText;
	QString _presenceText;
	std::optional<Bridge::Presence> _presence;
	QTimer _presenceRefresh;
	bool _group = false;
	bool _loadingOlder = false;
	bool _storeExhausted = false;
	bool _askedPhone = false;
	bool _composing = false;
	QTimer _composingTimer;
	QTimer _typingExpire;

	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<Inner> _inner;
	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::IconButton> _sendButton;
	object_ptr<Ui::IconButton> _emojiButton;
	object_ptr<Ui::InnerDropdown> _emojiDropdown = { nullptr };
	QPointer<EmojiPanel> _emojiPanel;
	QTimer _emojiHideCheck;
	int _composeHeight = 0;
};

} // namespace History
