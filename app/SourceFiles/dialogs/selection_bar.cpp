// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/selection_bar.h"

#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

void Describe(not_null<Ui::IconButton*> button, const QString &text) {
	button->setAccessibleName(text);
	button->setToolTip(text);
}

} // namespace

SelectionBar::SelectionBar(QWidget *parent)
: RpWidget(parent)
, _cancel(this, st::selectionBarCancel)
, _read(this, st::selectionBarButton)
, _mute(this, st::selectionBarButton)
, _archive(this, st::selectionBarButton)
, _delete(this, st::selectionBarDelete) {
	Describe(_cancel.data(), u"Cancel (Esc)"_q);
	Describe(_delete.data(), u"Delete chats"_q);
	const auto bind = [=](not_null<Ui::IconButton*> button, Action action) {
		button->setClickedCallback([=] { _actions.fire_copy(action); });
	};
	bind(_cancel.data(), Action::Cancel);
	bind(_read.data(), Action::Read);
	bind(_mute.data(), Action::Mute);
	bind(_archive.data(), Action::Archive);
	bind(_delete.data(), Action::Delete);
}

bool SelectionBar::AnyUnread(const std::vector<Bridge::Chat> &chats) {
	return ranges::any_of(chats, [](const Bridge::Chat &chat) {
		return chat.unread > 0 || chat.markedUnread;
	});
}

bool SelectionBar::AnyUnmuted(const std::vector<Bridge::Chat> &chats) {
	return ranges::any_of(chats, [](const Bridge::Chat &chat) {
		return !chat.muted;
	});
}

void SelectionBar::setChats(
		const std::vector<Bridge::Chat> &chats,
		std::optional<bool> archived) {
	_count = int(chats.size());
	const auto set = [](not_null<Ui::IconButton*> button, const style::icon &icon, const QString &text) {
		button->setIconOverride(&icon, &icon);
		Describe(button, text);
	};
	const auto unread = AnyUnread(chats);
	set(_read.data(), unread ? st::menuIconMarkRead : st::menuIconMarkUnread, unread ? u"Mark as read"_q : u"Mark as unread"_q);
	const auto unmuted = AnyUnmuted(chats);
	set(_mute.data(), unmuted ? st::menuIconMute : st::menuIconUnmute, unmuted ? u"Mute"_q : u"Unmute"_q);
	_archive->setVisible(archived.has_value());
	if (archived) {
		set(_archive.data(), *archived ? st::menuIconUnarchive : st::menuIconArchive, *archived ? u"Unarchive"_q : u"Archive"_q);
	}
	layoutButtons();
	update();
}

rpl::producer<SelectionBar::Action> SelectionBar::actions() const {
	return _actions.events();
}

void SelectionBar::layoutButtons() {
	_cancel->moveToLeft(0, (height() - _cancel->height()) / 2);
	auto right = width() - 4;
	for (const auto button : { _delete.data(), _archive.data(), _mute.data(), _read.data() }) {
		if (button->isHidden()) {
			continue;
		}
		right -= button->width();
		button->moveToLeft(right, (height() - button->height()) / 2);
	}
	_textRight = right;
}

void SelectionBar::resizeEvent(QResizeEvent *e) {
	layoutButtons();
}

void SelectionBar::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::dialogsBg);
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	const auto left = _cancel->width() + 4;
	p.setFont(st::dialogsHeaderFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		QRect(left, 0, std::max(_textRight - left, 0), height()),
		Qt::AlignVCenter | Qt::AlignLeft,
		st::dialogsHeaderFont->elided(u"%1 selected"_q.arg(_count), std::max(_textRight - left, 0)));
}

} // namespace Dialogs
