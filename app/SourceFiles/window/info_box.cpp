// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/info_box.h"

#include "window/join_requests_box.h"
#include "window/photo_view.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/style_layers.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "window/chat_notifications_box.h"
#include "window/confirm_box.h"
#include "window/forward_box.h"
#include "window/group_boxes.h"
#include "window/shared_media_box.h"
#include <QtCore/QBuffer>
#include <QtGui/QImageReader>
#include <QtWidgets/QFileDialog>
#include <QtCore/QDateTime>
#include "base/unique_qptr.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

#include <array>

namespace Window {
namespace {

// "5:00 PM" today, "Tue 5:00 PM" this week, else the date.
QString MuteEnd(int64_t until) {
	const auto when = QDateTime::fromSecsSinceEpoch(until);
	const auto days = QDate::currentDate().daysTo(when.date());
	const auto time = QLocale().toString(when.time(), QLocale::ShortFormat);
	if (days == 0) {
		return time;
	} else if (days > 0 && days < 7) {
		return QLocale().dayName(when.date().dayOfWeek(), QLocale::ShortFormat) + ' ' + time;
	}
	return QLocale().toString(when.date(), QLocale::ShortFormat);
}

} // namespace
namespace {

[[nodiscard]] int TextHeight(const QString &text, int width) {
	return QFontMetrics(st::normalFont->f).boundingRect(
		QRect(0, 0, std::max(width, 1), 100000),
		Qt::TextWordWrap,
		text).height();
}

} // namespace

// Everything below the title, scrolled as one.
class InfoContent final : public Ui::RpWidget {
public:
	InfoContent(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
	: RpWidget(parent)
	, _core(core)
	, _chat(chat)
	, _group(chat.endsWith(u"@g.us"_q)) {
		setMouseTracking(true);
		refreshChat();
		_core->chatsChanged() | rpl::on_next([=] {
			refreshChat();
			relayout();
		}, lifetime());
		_core->chatInfo() | rpl::on_next([=](Bridge::ChatInfo info) {
			if (info.chat != _chat) {
				return;
			}
			_loaded = true;
			_about = info.about.trimmed();
			_myRole = info.myRole;
			_settings = info.settings;
			_me = info.me;
			refreshShared();
			setMembers(info.members);
			relayout();
		}, lifetime());
		refreshShared();
		_blocked = _core->isBlocked(_chat);
		_core->blockedChanged() | rpl::on_next([=] {
			_blocked = _core->isBlocked(_chat);
			update();
		}, lifetime());
		_core->groupChanged() | rpl::on_next([=](QString chat) {
			if (chat == _chat) {
				_core->fetchChatInfo(_chat);
			}
		}, lifetime());
		_core->fetchChatInfo(_chat);
	}

	[[nodiscard]] rpl::producer<QString> openChatRequests() const {
		return _openChat.events();
	}
	[[nodiscard]] rpl::producer<Bridge::Message> viewRequests() const {
		return _view.events();
	}
	[[nodiscard]] rpl::producer<QString> showMessageRequests() const {
		return _showMessage.events();
	}
	[[nodiscard]] rpl::producer<> heightChanges() const {
		return _heightChanges.events();
	}

	void debugAction(const QString &name) {
		if (name == u"photo"_q) {
			showPhotoMenu();
			return;
		} else if (name.startsWith(u"shared"_q)) {
			const auto index = name.mid(6).toInt();
			activate(std::array{
				Action::SharedMedia,
				Action::SharedFiles,
				Action::SharedLinks,
				Action::SharedVoice,
				Action::CommonGroups,
			}[std::clamp(index, 0, 4)]);
			return;
		}
		const auto action = (name == u"edit"_q)
			? Action::EditGroup
			: (name == u"add"_q)
			? Action::AddMembers
			: (name == u"invite"_q)
			? Action::InviteLink
			: Action::Leave;
		activate(action);
	}

protected:
	int resizeGetHeight(int newWidth) override {
		layout(newWidth);
		return _height;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		paintCover(p);
		for (const auto &divider : _dividers) {
			p.fillRect(0, divider, width(), st::infoDividerHeight, st::boxDividerBg);
		}
		paintLabeled(p);
		for (auto i = 0; i != int(_actions.size()); ++i) {
			paintAction(p, i);
		}
		if (_group) {
			paintMembers(p, e->rect());
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = itemAt(e->pos());
		if (_over != over) {
			_over = over;
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton || _over < 0) {
			return;
		}
		if (_over == kCoverPhoto) {
			showPhotoMenu();
		} else if (_over < int(_actions.size())) {
			activate(_actions[_over].kind);
		} else {
			const auto index = _over - int(_actions.size());
			if (index < int(_members.size())) {
				memberClicked(_members[index]);
			}
		}
	}

private:
	enum class Action {
		Mute,
		Pin,
		Archive,
		Ephemeral,
		EditGroup,
		AddMembers,
		InviteLink,
		JoinRequests,
		Leave,
		Block,
		SharedMedia,
		SharedFiles,
		SharedLinks,
		SharedVoice,
		CommonGroups,
	};
	static constexpr auto kCoverPhoto = 100000;
	struct ActionRow {
		Action kind;
		int top = 0;
	};
	struct Labeled {
		QString value;
		QString label;
		int top = 0;
		int valueHeight = 0;
	};
	struct Member {
		QString jid;
		QString name;
		int role = 0;
	};

	static QString Plural(int count, const QString &one, const QString &many) {
		return u"%1 %2"_q.arg(count).arg((count == 1) ? one : many);
	}

	void refreshShared() {
		_shared = _core->sharedCounts(_chat);
		_commonGroups = _group ? 0 : int(_core->commonGroups(_chat).size());
	}

	void refreshChat() {
		for (const auto archived : { false, true }) {
			for (const auto &chat : _core->chats(archived, 0, 100000)) {
				if (chat.id == _chat) {
					_info = chat;
					_archived = archived;
					return;
				}
			}
		}
		if (_info.id.isEmpty()) {
			_info.id = _chat;
		}
	}

	void setMembers(const std::vector<std::pair<QString, int>> &members) {
		_members.clear();
		for (const auto &[jid, role] : members) {
			auto name = (jid == _me) ? u"You"_q : _core->chatTitle(jid);
			if (name.isEmpty()) {
				name = Ui::Telezap::FallbackTitle(jid);
			}
			_members.push_back({ jid, name, role });
		}
		// Owner and admins first, then by name (as WhatsApp lists them).
		std::sort(_members.begin(), _members.end(), [](const Member &a, const Member &b) {
			return (a.role != b.role)
				? (a.role > b.role)
				: (a.name.localeAwareCompare(b.name) < 0);
		});
	}

	void relayout() {
		const auto was = _height;
		resizeToWidth(width());
		if (_height != was) {
			_heightChanges.fire({});
		}
		update();
	}

	[[nodiscard]] QString title() const {
		return _info.title.isEmpty() ? Ui::Telezap::FallbackTitle(_chat) : _info.title;
	}

	[[nodiscard]] QString status() const {
		if (!_group) {
			return QString();
		}
		return (_loaded && !_members.empty())
			? ((_members.size() == 1) ? u"1 member"_q : u"%1 members"_q.arg(_members.size()))
			: u"group"_q;
	}

	void layout(int width) {
		const auto textWidth = width - st::infoRowLeft - st::infoRowRight;
		auto y = st::infoCoverHeight;
		_dividers.clear();
		_labeled.clear();
		_actions.clear();

		// Info rows: phone and bio, or the group description.
		auto rows = std::vector<std::pair<QString, QString>>();
		if (!_group) {
			rows.push_back({ Ui::Telezap::FallbackTitle(_chat), u"Mobile"_q });
		}
		if (!_about.isEmpty()) {
			rows.push_back({ _about, _group ? u"Description"_q : u"Bio"_q });
		}
		if (!rows.empty()) {
			_dividers.push_back(y);
			y += st::infoDividerHeight + st::infoSectionPadding;
			for (const auto &[value, label] : rows) {
				const auto valueHeight = TextHeight(value, textWidth);
				_labeled.push_back({ value, label, y, valueHeight });
				y += st::infoLabeledPadding.top()
					+ valueHeight
					+ st::infoLabelSkip
					+ st::infoLabelFont->height
					+ st::infoLabeledPadding.bottom();
			}
			y += st::infoSectionPadding;
		}

		// Shared media (tdesktop: under the info, one row per kind).
		auto shared = std::vector<Action>();
		for (const auto &[action, count] : {
			std::pair{ Action::SharedMedia, _shared[0] },
			std::pair{ Action::SharedFiles, _shared[1] },
			std::pair{ Action::SharedLinks, _shared[2] },
			std::pair{ Action::SharedVoice, _shared[3] },
			std::pair{ Action::CommonGroups, _commonGroups },
		}) {
			if (count > 0) {
				shared.push_back(action);
			}
		}
		if (!shared.empty()) {
			_dividers.push_back(y);
			y += st::infoDividerHeight + st::infoSectionPadding;
			for (const auto action : shared) {
				_actions.push_back({ action, y });
				y += st::infoActionHeight;
			}
			y += st::infoSectionPadding;
		}

		// Actions.
		_dividers.push_back(y);
		y += st::infoDividerHeight + st::infoSectionPadding;
		auto actions = std::vector<Action>{ Action::Mute };
		if (!_archived) {
			actions.push_back(Action::Pin);
		}
		actions.push_back(Action::Archive);
		actions.push_back(Action::Ephemeral);
		if (_group && _myRole >= 0) {
			if (canEditInfo()) {
				actions.push_back(Action::EditGroup);
			}
			if (_myRole > 0 || (_settings & Bridge::GroupSetting::AllAdd)) {
				actions.push_back(Action::AddMembers);
			}
			if (_myRole > 0) {
				actions.push_back(Action::InviteLink);
			}
			if (_myRole > 0 && (_settings & Bridge::GroupSetting::Approval)) {
				actions.push_back(Action::JoinRequests);
			}
			actions.push_back(Action::Leave);
		}
		if (!_group && _chat.endsWith(u"@s.whatsapp.net"_q)) {
			actions.push_back(Action::Block);
		}
		for (const auto action : actions) {
			_actions.push_back({ action, y });
			y += st::infoActionHeight;
		}
		y += st::infoSectionPadding;

		// Members.
		if (_group) {
			_dividers.push_back(y);
			y += st::infoDividerHeight;
			_membersTop = y;
			y += st::infoMembersHeader;
			y += int(_members.size()) * st::infoMemberHeight;
			y += st::infoSectionPadding;
		}
		_height = y;
	}

	void paintCover(QPainter &p) {
		const auto size = st::infoCoverPhotoSize;
		Ui::Telezap::PaintInitialsUserpic(
			p,
			st::infoCoverPhotoLeft,
			st::infoCoverPhotoTop,
			size,
			_chat,
			title());
		const auto left = st::infoCoverNameLeft;
		const auto available = width() - left - st::infoRowRight;
		const auto status = this->status();
		// Without a status the name is centered on the photo.
		const auto nameTop = status.isEmpty()
			? (st::infoCoverPhotoTop + (size - st::infoNameFont->height) / 2)
			: st::infoCoverNameTop;
		p.setFont(st::infoNameFont);
		p.setPen(st::windowBoldFg);
		const auto badgeWidth = _info.verified ? st::dialogsVerifiedBadge.width() + st::dialogsVerifiedSkip : 0;
		const auto shown = st::infoNameFont->elided(title(), std::max(0, available - badgeWidth));
		p.drawText(left, nameTop + st::infoNameFont->ascent, shown);
		if (_info.verified) {
			const auto x = left + st::infoNameFont->width(shown) + st::dialogsVerifiedSkip;
			const auto y = nameTop + (st::infoNameFont->height - st::dialogsVerifiedBadge.height()) / 2;
			st::dialogsVerifiedBadgeBg.paint(p, x, y, width());
			st::dialogsVerifiedBadge.paint(p, x, y, width());
		}
		if (!status.isEmpty()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(left, st::infoCoverStatusTop + st::normalFont->ascent, status);
		}
	}

	void paintLabeled(QPainter &p) {
		const auto textWidth = width() - st::infoRowLeft - st::infoRowRight;
		for (auto i = 0; i != int(_labeled.size()); ++i) {
			const auto &row = _labeled[i];
			if (i == 0) {
				st::infoIconInformation.paint(p, st::infoIconLeft, row.top + st::infoIconTop, width());
			}
			auto y = row.top + st::infoLabeledPadding.top();
			p.setFont(st::normalFont);
			p.setPen(st::windowFg);
			p.drawText(QRect(st::infoRowLeft, y, textWidth, row.valueHeight), Qt::TextWordWrap, row.value);
			y += row.valueHeight + st::infoLabelSkip;
			p.setFont(st::infoLabelFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(st::infoRowLeft, y + st::infoLabelFont->ascent, row.label);
		}
	}

	void paintAction(QPainter &p, int index) {
		const auto &row = _actions[index];
		if (_over == index) {
			p.fillRect(0, row.top, width(), st::infoActionHeight, st::windowBgOver);
		}
		const auto &icon = [&]() -> const style::icon& {
			switch (row.kind) {
			case Action::Mute: return _info.muted ? st::menuIconUnmute : st::menuIconMute;
			case Action::Pin: return _info.pinned ? st::menuIconUnpin : st::menuIconPin;
			case Action::Archive: return _archived ? st::menuIconUnarchive : st::menuIconArchive;
			case Action::Ephemeral: return st::infoIconEphemeral;
			case Action::EditGroup: return st::menuIconEdit;
			case Action::AddMembers: return st::menuIconAddMembers;
			case Action::InviteLink: return st::menuIconLink;
			case Action::JoinRequests: return st::menuIconInvite;
			case Action::Leave: return st::menuIconLeaveAttention;
			case Action::Block: return _blocked ? st::menuIconUnblock : st::menuIconBlockAttention;
			case Action::SharedMedia: return st::infoIconMediaPhoto;
			case Action::SharedFiles: return st::infoIconMediaFile;
			case Action::SharedLinks: return st::infoIconMediaLink;
			case Action::SharedVoice: return st::infoIconMediaVoice;
			case Action::CommonGroups: return st::infoIconCommonGroups;
			}
			Unexpected("Action in InfoContent::paintAction.");
		}();
		icon.paint(p, st::infoIconLeft, row.top + (st::infoActionHeight - icon.height()) / 2, width());
		const auto text = [&] {
			switch (row.kind) {
			case Action::Mute: return u"Notifications"_q;
			case Action::Pin: return _info.pinned ? u"Unpin chat"_q : u"Pin chat"_q;
			case Action::Archive: return _archived ? u"Unarchive chat"_q : u"Archive chat"_q;
			case Action::Ephemeral: return u"Disappearing messages"_q;
			case Action::EditGroup: return u"Edit group"_q;
			case Action::AddMembers: return u"Add members"_q;
			case Action::InviteLink: return u"Invite link"_q;
			case Action::JoinRequests: return u"Pending requests"_q;
			case Action::Leave: return u"Exit group"_q;
			case Action::Block: return _blocked ? u"Unblock user"_q : u"Block user"_q;
			case Action::SharedMedia: return Plural(_shared[0], u"photo or video"_q, u"photos and videos"_q);
			case Action::SharedFiles: return Plural(_shared[1], u"file"_q, u"files"_q);
			case Action::SharedLinks: return Plural(_shared[2], u"shared link"_q, u"shared links"_q);
			case Action::SharedVoice: return Plural(_shared[3], u"voice message"_q, u"voice messages"_q);
			case Action::CommonGroups: return Plural(_commonGroups, u"group in common"_q, u"groups in common"_q);
			}
			Unexpected("Action in InfoContent::paintAction.");
		}();
		if (row.kind == Action::Ephemeral || row.kind == Action::Mute) {
			// The current setting on the right, as tdesktop's value rows.
			const auto value = (row.kind == Action::Ephemeral)
				? Ui::Telezap::TtlText(_info.ephemeral)
				: !_info.muted
				? u"On"_q
				: (_info.mutedUntil < 0)
				? u"Off"_q
				: u"Off until "_q + MuteEnd(_info.mutedUntil);
			p.setFont(st::infoActionFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(
				width() - st::infoRowRight - st::infoActionFont->width(value),
				row.top + (st::infoActionHeight - st::infoActionFont->height) / 2 + st::infoActionFont->ascent,
				value);
		}
		p.setFont(st::infoActionFont);
		const auto attention = (row.kind == Action::Leave) || (row.kind == Action::Block && !_blocked);
		p.setPen(attention ? st::attentionButtonFg : st::windowBoldFg);
		p.drawText(
			st::infoRowLeft,
			row.top + (st::infoActionHeight - st::infoActionFont->height) / 2 + st::infoActionFont->ascent,
			text);
	}

	void paintMembers(QPainter &p, QRect clip) {
		st::infoIconMembers.paint(
			p,
			st::infoIconLeft,
			_membersTop + (st::infoMembersHeader - st::infoIconMembers.height()) / 2,
			width());
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		const auto header = !_loaded
			? u"Loading members…"_q
			: _members.empty()
			? u"Members unavailable"_q
			: status();
		p.drawText(
			st::infoRowLeft,
			_membersTop + (st::infoMembersHeader - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			header);
		const auto top = _membersTop + st::infoMembersHeader;
		const auto h = st::infoMemberHeight;
		const auto from = std::max((clip.top() - top) / h, 0);
		const auto till = std::min((clip.bottom() - top) / h + 1, int(_members.size()));
		for (auto i = from; i < till; ++i) {
			const auto &m = _members[i];
			const auto y = top + i * h;
			if (_over == int(_actions.size()) + i) {
				p.fillRect(0, y, width(), h, st::windowBgOver);
			}
			const auto size = st::infoMemberPhotoSize;
			Ui::Telezap::PaintInitialsUserpic(p, st::infoMemberPhotoLeft, y + (h - size) / 2, size, m.jid, m.name);
			auto right = width() - st::infoRowRight;
			if (m.role > 0 || m.jid == _me) {
				const auto role = (m.jid == _me)
					? u"you"_q
					: (m.role == 2)
					? u"owner"_q
					: u"admin"_q;
				p.setFont(st::normalFont);
				p.setPen(st::windowActiveTextFg);
				const auto w = st::normalFont->width(role);
				p.drawText(right - w, y + (h - st::normalFont->height) / 2 + st::normalFont->ascent, role);
				right -= w + 12;
			}
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				st::infoRowLeft,
				y + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				st::semiboldFont->elided(m.name, std::max(right - st::infoRowLeft, 0)));
		}
	}

	[[nodiscard]] bool canEditInfo() const {
		return _group && (_myRole > 0 || (_myRole == 0 && !(_settings & Bridge::GroupSetting::Locked)));
	}

	[[nodiscard]] QRect coverPhotoRect() const {
		const auto size = st::infoCoverPhotoSize;
		return QRect(st::infoCoverPhotoLeft, st::infoCoverPhotoTop, size, size);
	}

	// tdesktop: the group photo opens a menu for those who may edit it.
	void showPhotoMenu() {
		const auto view = [=] {
			Ui::CreateChild<PhotoView>(window(), _core, _chat, title());
		};
		if (!canEditInfo()) {
			view(); // WhatsApp: a click shows the photo
			return;
		}
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		if (!_core->pictureBytes(_chat).isEmpty()) {
			_menu->addAction(u"View photo"_q, view, &st::menuIconPhoto);
		}
		_menu->addAction(u"Set new photo"_q, [=] { choosePhoto(); }, &st::menuIconPhotoSet);
		if (!_core->pictureBytes(_chat).isEmpty()) {
			Ui::Menu::CreateAddActionCallback(_menu)({
				.text = u"Remove photo"_q,
				.handler = [=] { _core->setGroupPhoto(_chat, QByteArray()); },
				.icon = &st::menuIconDeleteAttention,
				.isAttention = true,
			});
		}
		_menu->popup(QCursor::pos());
	}

	void choosePhoto() {
		const auto jpeg = ChooseSquarePhoto(window());
		if (!jpeg.isEmpty()) {
			_core->setGroupPhoto(_chat, jpeg);
			Ui::Toast::Show(window(), u"Updating the group photo\u2026"_q);
		}
	}

	void memberClicked(const Member &member) {
		if (member.jid == _me) {
			return;
		}
		if (_myRole <= 0 || member.role == 2) {
			_openChat.fire_copy(member.jid);
			return;
		}
		// Admins: tdesktop's participant menu.
		const auto jid = member.jid;
		const auto name = member.name;
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_menu->addAction(u"Message"_q, [=] { _openChat.fire_copy(jid); }, &st::menuIconChats);
		if (member.role == 0) {
			_menu->addAction(u"Make group admin"_q, [=] {
				_core->changeGroupMembers(_chat, { jid }, Bridge::MemberChange::Promote);
			}, &st::menuIconAdmin);
		} else {
			_menu->addAction(u"Dismiss as admin"_q, [=] {
				_core->changeGroupMembers(_chat, { jid }, Bridge::MemberChange::Demote);
			}, &st::menuIconAdmin);
		}
		Ui::Menu::CreateAddActionCallback(_menu)({
			.text = u"Remove from group"_q,
			.handler = [=] {
				Ui::CreateChild<ConfirmBox>(
					window(),
					u"Remove member"_q,
					u"Remove %1 from \u201C%2\u201D?"_q.arg(name, title()),
					u"Remove"_q,
					[=] { _core->changeGroupMembers(_chat, { jid }, Bridge::MemberChange::Remove); });
			},
			.icon = &st::menuIconRemoveAttention,
			.isAttention = true,
		});
		_menu->popup(QCursor::pos());
	}

	[[nodiscard]] int itemAt(QPoint point) const {
		if (coverPhotoRect().contains(point)) {
			return kCoverPhoto;
		}
		for (auto i = 0; i != int(_actions.size()); ++i) {
			const auto top = _actions[i].top;
			if (point.y() >= top && point.y() < top + st::infoActionHeight) {
				return i;
			}
		}
		if (_group) {
			const auto top = _membersTop + st::infoMembersHeader;
			if (point.y() >= top) {
				const auto index = (point.y() - top) / st::infoMemberHeight;
				if (index < int(_members.size())) {
					return int(_actions.size()) + index;
				}
			}
		}
		return -1;
	}

	void activate(Action action) {
		switch (action) {
		case Action::Mute:
			ShowChatNotifications(window(), _core, _chat);
			break;
		case Action::EditGroup: {
			const auto box = Ui::CreateChild<EditGroupBox>(
				window(),
				_core,
				_chat,
				title(),
				_about,
				_settings,
				_myRole > 0);
			static_cast<void>(box);
		} break;
		case Action::AddMembers: {
			auto exclude = QStringList();
			for (const auto &m : _members) {
				exclude.push_back(m.jid);
			}
			const auto box = Ui::CreateChild<ForwardBox>(window(), _core, u"Add Members"_q, u"Add"_q, exclude);
			box->chosenMany() | rpl::on_next([=](QStringList jids) {
				_core->changeGroupMembers(_chat, jids, Bridge::MemberChange::Add);
			}, box->lifetime());
		} break;
		case Action::InviteLink:
			Ui::CreateChild<InviteLinkBox>(window(), _core, _chat, _myRole > 0);
			break;
		case Action::JoinRequests:
			Ui::CreateChild<JoinRequestsBox>(window(), _core, _chat);
			break;
		case Action::Leave:
			Ui::CreateChild<ConfirmBox>(
				window(),
				u"Exit group"_q,
				u"Exit \u201C%1\u201D? You will no longer get its messages. The chat stays in your list."_q.arg(title()),
				u"Exit group"_q,
				[=] { _core->leaveGroup(_chat); });
			break;
		case Action::Block:
			if (_blocked) {
				_core->setBlocked(_chat, false);
			} else {
				Ui::CreateChild<ConfirmBox>(
					window(),
					u"Block user"_q,
					u"Block %1? Blocked contacts can't call you or send you messages."_q.arg(title()),
					u"Block"_q,
					[=] { _core->setBlocked(_chat, true); });
			}
			break;
		case Action::SharedMedia:
		case Action::SharedFiles:
		case Action::SharedLinks:
		case Action::SharedVoice:
		case Action::CommonGroups: {
			const auto kind = (action == Action::SharedMedia)
				? SharedKind::Media
				: (action == Action::SharedFiles)
				? SharedKind::Files
				: (action == Action::SharedLinks)
				? SharedKind::Links
				: (action == Action::SharedVoice)
				? SharedKind::Voice
				: SharedKind::CommonGroups;
			const auto box = Ui::CreateChild<SharedMediaBox>(window(), _core, _chat, kind);
			box->viewRequests() | rpl::on_next([=](Bridge::Message message) {
				_view.fire(std::move(message));
			}, box->lifetime());
			box->showRequests() | rpl::on_next([=](QString id) {
				_showMessage.fire_copy(id);
			}, box->lifetime());
			box->openChatRequests() | rpl::on_next([=](QString chat) {
				_openChat.fire_copy(chat);
			}, box->lifetime());
		} break;
		case Action::Pin: _core->setPinned(_chat, !_info.pinned); break;
		case Action::Archive: _core->setArchived(_chat, !_archived); break;
		case Action::Ephemeral: {
			_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
			for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
				const auto text = Ui::Telezap::TtlText(secs)
					+ ((secs == _info.ephemeral) ? u"  \u2713"_q : QString());
				_menu->addAction(text, [=] { _core->setEphemeral(_chat, secs); });
			}
			_menu->popup(QCursor::pos());
		} break;
		}
	}

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const bool _group = false;
	Bridge::Chat _info;
	bool _archived = false;
	bool _loaded = false;
	QString _about;
	int _myRole = -1;
	bool _blocked = false;
	std::array<int, 4> _shared = {};
	int _commonGroups = 0;
	rpl::event_stream<Bridge::Message> _view;
	rpl::event_stream<QString> _showMessage;
	int _settings = 0;
	QString _me;
	std::vector<Member> _members;
	std::vector<int> _dividers;
	std::vector<Labeled> _labeled;
	std::vector<ActionRow> _actions;
	int _membersTop = 0;
	int _height = 0;
	int _over = -1;
	base::unique_qptr<Ui::PopupMenu> _menu;
	rpl::event_stream<QString> _openChat;
	rpl::event_stream<> _heightChanges;
};

InfoBox::InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: RpWidget(parent)
, _group(chat.endsWith(u"@g.us"_q))
, _scroll(this)
, _close(this, st::infoBoxClose) {
	_content = _scroll->setOwnedWidget(object_ptr<InfoContent>(_scroll.data(), core, chat));
	_content->show(); // ElasticScroll shows only widgets it reparents.
	_content->openChatRequests() | rpl::on_next([=](QString jid) {
		_openChatRequests.fire_copy(jid);
		close();
	}, lifetime());
	_content->viewRequests() | rpl::on_next([=](Bridge::Message message) {
		_viewRequests.fire({ chat, std::move(message) });
	}, lifetime());
	_content->showMessageRequests() | rpl::on_next([=](QString id) {
		_showMessageRequests.fire({ chat, id });
		close();
	}, lifetime());
	_content->heightChanges() | rpl::on_next([=] {
		resizeEvent(nullptr);
		update();
	}, lifetime());
	_close->setClickedCallback([=] { close(); });

	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	if (!anim::Disabled()) {
		_slide.start([=] {
			positionPanel();
		}, 0., 1., 180, anim::easeOutCubic);
		positionPanel();
	}
	setFocus();
}

InfoColumn::InfoColumn(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: RpWidget(parent)
, _chat(chat)
, _group(chat.endsWith(u"@g.us"_q))
, _scroll(this)
, _close(this, st::infoColumnClose) {
	_content = _scroll->setOwnedWidget(object_ptr<InfoContent>(_scroll.data(), core, chat));
	_content->show();
	_content->openChatRequests() | rpl::on_next([=](QString jid) {
		_openChatRequests.fire_copy(jid);
	}, lifetime());
	_content->viewRequests() | rpl::on_next([=](Bridge::Message message) {
		_viewRequests.fire({ chat, std::move(message) });
	}, lifetime());
	_content->showMessageRequests() | rpl::on_next([=](QString id) {
		_showMessageRequests.fire({ chat, id });
	}, lifetime());
	_content->heightChanges() | rpl::on_next([=] {
		resizeEvent(nullptr);
	}, lifetime());
	_close->setClickedCallback([=] { _closeRequests.fire({}); });
	show();
}

rpl::producer<QString> InfoColumn::openChatRequests() const {
	return _openChatRequests.events();
}

rpl::producer<std::pair<QString, Bridge::Message>> InfoColumn::viewRequests() const {
	return _viewRequests.events();
}

rpl::producer<std::pair<QString, QString>> InfoColumn::showMessageRequests() const {
	return _showMessageRequests.events();
}

rpl::producer<> InfoColumn::closeRequests() const {
	return _closeRequests.events();
}

void InfoColumn::setDockGeometry(QRect rect) {
	_dockGeometry = rect;
	const auto progress = _slide.value(_closing ? 0. : 1.);
	setGeometry(rect.translated(qRound(rect.width() * (1. - progress)), 0));
}

void InfoColumn::animateSlide(bool closing) {
	const auto from = _slide.value(closing ? 1. : 0.);
	_closing = closing;
	setAttribute(Qt::WA_TransparentForMouseEvents, closing);
	const auto updatePosition = [=] {
		setDockGeometry(_dockGeometry);
		if (_closing && !_slide.animating()) {
			hide();
			deleteLater();
		}
	};
	if (anim::Disabled()) {
		_slide.stop();
	} else {
		_slide.start(updatePosition, from, closing ? 0. : 1., closing ? 180 : 220,
			closing ? anim::easeInCubic : anim::easeOutCubic);
	}
	updatePosition();
}

void InfoColumn::resizeEvent(QResizeEvent *e) {
	const auto top = st::historyTopBarHeight;
	if (_content) {
		_content->resizeToWidth(width());
	}
	// No taller than the details, so the column's own background shows below.
	const auto available = height() - top;
	_scroll->setGeometry(0, top, width(), _content ? std::min(_content->height(), available) : available);
	update();
	_close->moveToRight(0, (top - _close->height()) / 2);
}

void InfoColumn::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::boxBg);
	p.fillRect(0, 0, width(), st::historyTopBarHeight, st::windowBg);
	p.fillRect(0, st::historyTopBarHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		st::settingsPadding.left(),
		(st::historyTopBarHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		_group ? u"Group Info"_q : u"User Info"_q);
}

rpl::producer<QString> InfoBox::openChatRequests() const {
	return _openChatRequests.events();
}

rpl::producer<std::pair<QString, Bridge::Message>> InfoBox::viewRequests() const {
	return _viewRequests.events();
}

rpl::producer<std::pair<QString, QString>> InfoBox::showMessageRequests() const {
	return _showMessageRequests.events();
}

void InfoBox::debugAction(const QString &name) {
	if (_content) {
		_content->debugAction(name);
	}
}

QRect InfoBox::panelRect() const {
	const auto w = std::min(st::infoWidth, width() - 2 * st::forwardMargin);
	const auto content = _content ? _content->height() : 0;
	const auto h = std::min(
		st::forwardTitleHeight + content + st::forwardRadius,
		height() - 2 * st::forwardMargin);
	const auto progress = _slide.value(_closing ? 0. : 1.);
	return QRect((width() - w) / 2, (height() - h) / 2 + qRound(16 * (1. - progress)), w, h);
}

void InfoBox::resizeEvent(QResizeEvent *e) {
	if (_content) {
		_content->resizeToWidth(std::min(st::infoWidth, width() - 2 * st::forwardMargin));
	}
	positionPanel();
}

void InfoBox::positionPanel() {
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	_scroll->setGeometry(panel.x(), top, panel.width(), panel.bottom() + 1 - st::forwardRadius - top);
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	update();
}

void InfoBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	// tdesktop: "User Info" / "Group Info" in the layer's title.
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::settingsPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		_group ? u"Group Info"_q : u"User Info"_q);
}

void InfoBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void InfoBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void InfoBox::close() {
	if (std::exchange(_closing, true)) {
		return;
	}
	if (!anim::Disabled()) {
		_slide.start([=] { positionPanel(); }, _slide.value(1.), 0., 140, anim::easeInCubic);
	}
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
