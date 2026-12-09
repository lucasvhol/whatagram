// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/chat_notifications_box.h"

#include "window/group_boxes.h"
#include "ui/fade.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"
#include "styles/palette.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"

#include <QtCore/QDateTime>

#include <array>

namespace Window {
namespace {

enum Scope { Local, Synced };
constexpr auto kRowSkip = 8;

bool IsMuted(int64_t until) {
	return until < 0 || until > QDateTime::currentSecsSinceEpoch();
}

QString StatusText(int64_t until, const QString &unmuted) {
	if (!IsMuted(until)) {
		return unmuted;
	}
	return (until < 0)
		? u"Muted indefinitely"_q
		: u"Muted until %1"_q.arg(QLocale().toString(
			QDateTime::fromSecsSinceEpoch(until), QLocale::ShortFormat));
}

class ChatNotificationsBox final : public LayerPanel {
public:
	ChatNotificationsBox(QWidget *parent, not_null<Bridge::Core*> core, const Bridge::Chat &chat)
	: LayerPanel(parent, u"Notifications"_q)
	, _core(core)
	, _chat(chat.id)
	, _scope(std::make_shared<Ui::RadiobuttonGroup>())
	, _local(this, _scope, Local, u"This computer only"_q)
	, _localStatus(this, st::defaultSubTextLabel)
	, _synced(this, _scope, Synced, u"Sync with phone"_q)
	, _syncedStatus(this, st::defaultSubTextLabel)
	, _unmute(this, rpl::single(u"Unmute"_q), st::defaultBoxButton)
	, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
		const auto choices = std::array{
			std::pair{ u"Mute for 8 hours"_q, 8 * 3600 },
			std::pair{ u"Mute for 1 week"_q, 7 * 24 * 3600 },
			std::pair{ u"Mute always"_q, -1 },
		};
		for (const auto &[label, duration] : choices) {
			auto button = object_ptr<Ui::RoundButton>(this, rpl::single(label), st::defaultBoxButton);
			button->setFocusPolicy(Qt::StrongFocus);
			button->setClickedCallback([=] { apply(duration); });
			_durations.push_back(std::move(button));
		}
		_unmute->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
		_unmute->setFocusPolicy(Qt::StrongFocus);
		_cancel->setFocusPolicy(Qt::StrongFocus);
		_local->setFocusPolicy(Qt::StrongFocus);
		_synced->setFocusPolicy(Qt::StrongFocus);
		_unmute->setClickedCallback([=] { apply(0); });
		_cancel->setClickedCallback([=] { close(); });
		_scope->setChangedCallback([=](int) { refreshActions(); });
		_core->chatsChanged() | rpl::on_next([=] {
			if (const auto latest = _core->chat(_chat)) {
				refresh(*latest);
			} else {
				close();
			}
		}, lifetime());
		refresh(chat);
		show();
		raise();
		Ui::Whatagram::FadeInLayer(this);
		_local->setFocus();
	}

private:
	int layoutContent(int left, int top, int width) override {
		const auto start = top;
		const auto placeScope = [&](Ui::Radiobutton *radio, Ui::FlatLabel *status) {
			radio->resizeToWidth(width);
			radio->moveToLeft(left, top);
			top += radio->height();
			status->resizeToWidth(width);
			status->moveToLeft(left, top);
			top += status->height() + 2 * kRowSkip;
		};
		placeScope(_local, _localStatus);
		placeScope(_synced, _syncedStatus);
		for (const auto &button : _durations) {
			button->setFullWidth(width);
			button->moveToLeft(left, top);
			top += button->height();
		}
		_unmute->setFullWidth(width);
		_unmute->moveToLeft(left, top);
		top += _unmute->height() + kRowSkip;
		_cancel->moveToLeft(left + width - _cancel->width(), top);
		return top + _cancel->height() + kRowSkip - start;
	}

	void refresh(const Bridge::Chat &chat) {
		_localUntil = chat.localMutedUntil;
		_syncedUntil = chat.syncedMutedUntil;
		_localStatus->setText(StatusText(_localUntil, u"No desktop-only mute"_q));
		_syncedStatus->setText(StatusText(_syncedUntil, u"No synced mute"_q));
		refreshActions();
		relayout();
	}

	void refreshActions() {
		const auto selected = _scope->hasValue();
		const auto local = _scope->current() == Local;
		const auto inactive = std::optional<QColor>(st::windowSubTextFg->c);
		for (const auto &button : _durations) {
			button->setDisabled(!selected);
			button->setTextFgOverride(selected ? std::nullopt : inactive);
		}
		const auto canUnmute = selected && IsMuted(local ? _localUntil : _syncedUntil);
		_unmute->setDisabled(!canUnmute);
		_unmute->setTextFgOverride(canUnmute ? std::nullopt : inactive);
		_unmute->setText(rpl::single(!selected
			? u"Unmute"_q
			: local ? u"Unmute on this computer"_q : u"Unmute on phone and linked devices"_q));
	}

	void apply(int duration) {
		if (!_scope->hasValue() || _applied) {
			return;
		}
		_applied = true;
		const auto until = (duration > 0) ? QDateTime::currentSecsSinceEpoch() + duration : duration;
		if (_scope->current() == Local) {
			_core->setLocalMuted(_chat, until);
		} else {
			_core->setMuted(_chat, until);
		}
		close();
	}

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const std::shared_ptr<Ui::RadiobuttonGroup> _scope;
	object_ptr<Ui::Radiobutton> _local;
	object_ptr<Ui::FlatLabel> _localStatus;
	object_ptr<Ui::Radiobutton> _synced;
	object_ptr<Ui::FlatLabel> _syncedStatus;
	std::vector<object_ptr<Ui::RoundButton>> _durations;
	object_ptr<Ui::RoundButton> _unmute;
	object_ptr<Ui::RoundButton> _cancel;
	int64_t _localUntil = 0;
	int64_t _syncedUntil = 0;
	bool _applied = false;
};

} // namespace

void ShowChatNotifications(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat) {
	for (const auto child : parent->children()) {
		if (const auto box = dynamic_cast<ChatNotificationsBox*>(child);
			box && box->isVisible() && !box->testAttribute(Qt::WA_TransparentForMouseEvents)) {
			return;
		}
	}
	if (const auto info = core->chat(chat)) {
		Ui::CreateChild<ChatNotificationsBox>(parent, core, *info);
	}
}

} // namespace Window
