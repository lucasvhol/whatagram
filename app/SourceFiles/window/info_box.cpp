// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/info_box.h"
#include "window/communities_data.h"

#include "ui/box_chrome.h"
#include "window/join_requests_box.h"
#include "window/photo_view.h"
#include "window/chat_privacy_box.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/text/text.h"
#include "ui/text/text_entity.h"
#include "ui/click_handler.h"
#include "ui/wa_markup.h"
#include "ui/qt_object_factory.h"
#include "styles/style_layers.h"
#include "window/feedback.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "window/chat_notifications_box.h"
#include "window/confirm_box.h"
#include "window/forward_box.h"
#include "window/group_boxes.h"
#include "window/shared_media_box.h"
#include "window/settings_box.h"
#include "settings/settings_preferences.h"

#include <QtCore/QTimer>
#include <QtCore/QBuffer>
#include <QtGui/QClipboard>
#include <QtGui/QKeySequence>
#include <QtWidgets/QApplication>
#include <QtGui/QGuiApplication>
#include <QtGui/QImageReader>
#include <QtWidgets/QFileDialog>
#include <QtCore/QDateTime>
#include "base/unique_qptr.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

#include <array>
#include <optional>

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

[[nodiscard]] QString CanonicalUser(const QString &jid) {
	const auto at = jid.indexOf(u'@');
	if (at <= 0) {
		return jid;
	}
	const auto colon = jid.indexOf(u':');
	if (colon > 0 && colon < at) {
		return jid.left(colon) + jid.mid(at);
	}
	return jid;
}

[[nodiscard]] QString LastSeenText(int64_t lastSeen) {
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
	return u"last seen %1"_q.arg(QLocale().toString(when.date(), QLocale::ShortFormat));
}

constexpr auto kMemberSearchMinCount = 9;
constexpr auto kMemberSearchHeight = 36;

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
		// Members are named by the chat's sender-name settings: follow them.
		SettingsChanges() | rpl::on_next([=] {
			update();
		}, lifetime());
		refreshChat();
		_privacy = _core->chatPrivacy(_chat);
		_core->chatsChanged() | rpl::on_next([=] {
			refreshChat();
			_privacy = _core->chatPrivacy(_chat);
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
		_sharedRefresh.setSingleShot(true);
		_sharedRefresh.setInterval(80);
		connect(&_sharedRefresh, &QTimer::timeout, this, [=] {
			const auto counts = _shared;
			const auto groups = _commonGroups;
			refreshShared();
			if (_shared != counts || _commonGroups != groups) {
				relayout();
			}
		});
		_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
			if (change.chat == _chat && !_sharedRefresh.isActive()) {
				_sharedRefresh.start();
			}
		}, lifetime());
		_blocked = _core->isBlocked(_chat);
		_core->blockedChanged() | rpl::on_next([=] {
			_blocked = _core->isBlocked(_chat);
			update();
		}, lifetime());
		_core->groupChanged() | rpl::on_next([=](QString chat) {
			if (chat == _chat) {
				_core->fetchChatInfo(_chat);
			} else if (!_group && !_sharedRefresh.isActive()) {
				_sharedRefresh.start();
			}
		}, lifetime());
		_core->fetchChatInfo(_chat);
		_core->fetchFullPicture(_chat);
		if (!_group && _chat.endsWith(u"@s.whatsapp.net"_q)) {
			_core->businessProfile() | rpl::on_next([=](const Bridge::BusinessProfile &profile) {
				if (profile.jid == _chat) {
					_business = profile.rows;
					relayout();
				}
			}, lifetime());
			_core->fetchBusinessProfile(_chat);
		}
		if (!_group) {
			_core->watchPresence(_chat);
			_core->presence() | rpl::on_next([=](const Bridge::Presence &p) {
				if (p.chat == _chat) {
					_presence = p;
					update();
				}
			}, lifetime());
		}
		_memberSearch.create(
			this,
			st::forwardSearchField,
			Ui::InputField::Mode::SingleLine,
			rpl::single(u"Search members"_q));
		_memberSearch->hide();
		_memberSearch->changes() | rpl::on_next([=] {
			filterMembers();
			relayout();
		}, lifetime());
	}

	[[nodiscard]] rpl::producer<QString> openChatRequests() const {
		return _openChat.events();
	}
	[[nodiscard]] rpl::producer<QString> viewProfileRequests() const {
		return _viewProfile.events();
	}
	[[nodiscard]] rpl::producer<SharedKind> sharedMediaRequests() const {
		return _sharedMediaRequests.events();
	}
	[[nodiscard]] rpl::producer<> heightChanges() const {
		return _heightChanges.events();
	}
	// The quick tiles: a call (true: video), and a search in the chat.
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const {
		return _callRequests.events();
	}
	[[nodiscard]] rpl::producer<QString> searchRequests() const {
		return _searchRequests.events();
	}

	void debugAction(const QString &name) {
		if (name == u"photo"_q) {
			showPhotoMenu();
			return;
		} else if (name.startsWith(u"shared"_q)) {
			const auto index = name.mid(6).toInt();
			activate(std::array{
				Action::SharedMedia,
				Action::SharedVideos,
				Action::SharedGifs,
				Action::SharedFiles,
				Action::SharedLinks,
				Action::SharedAudio,
				Action::SharedVoice,
				Action::SharedPolls,
				Action::CommonGroups,
			}[std::clamp(index, 0, 8)]);
			return;
		}
		const auto action = (name == u"privacy"_q)
			? Action::Privacy
			: (name == u"edit"_q)
			? Action::EditGroup
			: (name == u"add"_q)
			? Action::AddMembers
			: (name == u"invite"_q)
			? Action::InviteLink
			: (name == u"contact"_q)
			? Action::Contact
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
		paintQuick(p);
		paintLabeled(p);
		// tdesktop's subsection titles.
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		for (const auto &[top, title] : _headers) {
			p.drawText(
				st::infoIconLeft,
				top + (st::infoSectionHeader - st::semiboldFont->height) / 2 + st::semiboldFont->ascent + 2,
				title);
		}
		for (auto i = 0; i != int(_actions.size()); ++i) {
			paintAction(p, i);
		}
		if (_group && _membersTop >= 0) {
			paintMembers(p, e->rect());
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		if (_textPressed && (e->buttons() & Qt::LeftButton)) {
			if (!_textDragging
				&& (e->pos() - _textPress).manhattanLength() >= QApplication::startDragDistance()) {
				_textDragging = true;
			}
			if (_textDragging) {
				const auto symbol = symbolAt(_selectionRow, e->pos());
				_textSelection = TextSelection(std::min(_textAnchor, symbol), std::max(_textAnchor, symbol));
				update();
			}
			return;
		}
		// Over a description or bio: a text cursor, a hand over its links.
		if (const auto rich = richRowAt(e->pos()); rich >= 0) {
			setCursor(richState(rich, e->pos()).link ? style::cur_pointer : style::cur_text);
		}
		const auto over = itemAt(e->pos());
		if (_over != over) {
			_over = over;
			const auto key = (over >= 0 && (over < kCoverPhoto || over >= kQuickBase)) ? std::optional{ over } : std::nullopt;
			_hover.setOver(key, [=] { update(); });
			if (richRowAt(e->pos()) < 0) {
				setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			}
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		_hover.clear([=] { update(); });
	}

	void mouseDoubleClickEvent(QMouseEvent *e) override {
		const auto rich = richRowAt(e->pos());
		if (e->button() != Qt::LeftButton || rich < 0) {
			RpWidget::mouseDoubleClickEvent(e);
			return;
		}
		// The word under the pointer.
		const auto symbol = symbolAt(rich, e->pos());
		_selectionRow = rich;
		_textSelection = _labeled[rich].rich->adjustSelection(
			TextSelection(symbol, symbol + 1),
			TextSelectType::Words);
		_textPressed = false;
		_textDragging = false;
		update();
	}

	void contextMenuEvent(QContextMenuEvent *e) override {
		const auto rich = richRowAt(e->pos());
		if (rich < 0) {
			// A member: the same menu as a click.
			const auto item = itemAt(e->pos());
			const auto index = item - int(_actions.size());
			if (item >= 0 && item < kCoverPhoto && index >= 0 && index < _shownMembers) {
				memberClicked(_members[_filteredMembers[index]]);
			}
			return;
		}
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		if (hasTextSelection() && _selectionRow == rich) {
			_menu->addAction(u"Copy selected text"_q, [=] { copySelectedText(); }, &st::menuIconCopy);
		}
		const auto label = _labeled[rich].label;
		_menu->addAction(u"Copy %1"_q.arg(label.toLower()), [=] {
			if (rich < int(_labeled.size())) {
				copyWholeRow(rich);
			}
		}, &st::menuIconCopy);
		_menu->addAction(u"Select all"_q, [=] {
			if (rich < int(_labeled.size())) {
				_selectionRow = rich;
				_textSelection = TextSelection(0, uint16(_labeled[rich].rich->length()));
				update();
			}
		}, &st::menuIconSelect);
		_menu->popup(e->globalPos());
	}

	void keyPressEvent(QKeyEvent *e) override {
		if (e->matches(QKeySequence::Copy) && hasTextSelection()) {
			copySelectedText();
		} else if (e->matches(QKeySequence::SelectAll) && _selectionRow >= 0 && _selectionRow < int(_labeled.size())) {
			_textSelection = TextSelection(0, uint16(_labeled[_selectionRow].rich->length()));
			update();
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			if (const auto rich = richRowAt(e->pos()); rich >= 0) {
				// Starts a selection there; a click alone selects nothing.
				clearTextSelection();
				_selectionRow = rich;
				_textAnchor = symbolAt(rich, e->pos());
				_textPress = e->pos();
				_textPressed = true;
				_textDragging = false;
				_textLink = richState(rich, e->pos()).link;
				setFocus();
				return;
			}
			clearTextSelection();
		}
		if (e->button() != Qt::LeftButton || _over < 0) {
			return;
		}
		if (_over >= kCoverPhoto) {
			_pressed = _over;
			return;
		}
		_pressed = _over;
		if (_over < int(_actions.size())) {
			const auto top = _actions[_over].top;
			_ripple.start(_over, QSize(width(), RowHeight(_actions[_over])), e->pos() - QPoint(0, top), [=] { update(); });
		} else {
			const auto index = _over - int(_actions.size());
			if (index < _shownMembers) {
				const auto top = membersListTop() + index * st::infoMemberHeight;
				_ripple.start(_over, QSize(width(), st::infoMemberHeight), e->pos() - QPoint(0, top), [=] { update(); });
			}
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (std::exchange(_textPressed, false)) {
			const auto link = std::exchange(_textLink, nullptr);
			if (!std::exchange(_textDragging, false)
				&& link
				&& (richRowAt(e->pos()) == _selectionRow)
				&& (richState(_selectionRow, e->pos()).link == link)) {
				ActivateClickHandler(window(), link, e->button());
			}
			return;
		}
		_ripple.stop();
		const auto pressed = std::exchange(_pressed, -1);
		if (e->button() != Qt::LeftButton || pressed < 0 || pressed != itemAt(e->pos())) {
			return;
		}
		if (pressed >= kQuickBase) {
			if (const auto index = pressed - kQuickBase; index < int(_quick.size())) {
				activateQuick(_quick[index]);
			}
		} else if (pressed == kCoverPhoto) {
			showPhotoMenu();
		} else if (pressed == kCoverName) {
			const auto rawPhone = (_info.title.isEmpty() && _chat.endsWith(u"@s.whatsapp.net"_q) && _chat != u"0@s.whatsapp.net"_q)
				? Ui::Whatagram::FallbackTitle(_chat)
				: QString();
			const auto copyText = rawPhone.isEmpty() ? title() : rawPhone;
			if (!copyText.isEmpty()) {
				QGuiApplication::clipboard()->setText(copyText);
				ShowFeedbackToast(window(), rawPhone.isEmpty() ? u"Copied."_q : u"Phone number copied."_q, FeedbackCategory::Clipboard);
			}
		} else if (pressed >= kLabeledBase) {
			const auto idx = pressed - kLabeledBase;
			if (idx >= 0 && idx < int(_labeled.size())) {
				const auto &row = _labeled[idx];
				const auto isMobile = (row.label == u"Mobile"_q);
				const auto copyText = isMobile ? Ui::Whatagram::FallbackTitle(_chat) : row.value;
				if (!copyText.isEmpty()) {
					QGuiApplication::clipboard()->setText(copyText);
					ShowFeedbackToast(window(), isMobile ? u"Phone number copied."_q : u"Copied."_q, FeedbackCategory::Clipboard);
				}
			}
		} else if (pressed < int(_actions.size())) {
			const auto &row = _actions[pressed];
			if (row.kind == Action::CommunityGroup || row.kind == Action::ViewCommunity) {
				// A community parent opens as its overview.
				_openChat.fire_copy(row.target);
			} else if (row.kind == Action::LeaveCommunity) {
				_core->linkCommunityGroup(row.target, _chat, false);
			} else {
				activate(row.kind);
			}
		} else {
			const auto index = pressed - int(_actions.size());
			if (index < _shownMembers) {
				memberClicked(_members[_filteredMembers[index]]);
			}
		}
	}

private:
	enum class Action {
		SendMessage,
		Mute,
		Pin,
		Archive,
		Ephemeral,
		Privacy,
		EditGroup,
		AddMembers,
		InviteLink,
		JoinRequests,
		Leave,
		Block,
		SharedMedia,
		SharedVideos,
		SharedGifs,
		SharedFiles,
		SharedLinks,
		SharedAudio,
		SharedVoice,
		SharedPolls,
		CommonGroups,
		Contact,
		// ZF11: the community card.
		CommunityGroup,
		ViewCommunity,
		LeaveCommunity,
		// The rest of a section, shown on request.
		SharedMore,
		ShowAllMembers,
	};
	// The tiles under the photo.
	enum class Quick {
		Message,
		Call,
		Video,
		Search,
		Mute,
	};
	static constexpr auto kQuickBase = 300000;
	// Rows a section shows before "Show more" / "View all".
	static constexpr auto kSharedPreview = 3;
	static constexpr auto kMembersPreview = 10;
	static constexpr auto kCoverPhoto = 100000;
	static constexpr auto kCoverName = 100001;
	static constexpr auto kLabeledBase = 200000;
	struct ActionRow {
		Action kind;
		int top = 0;
		QString target; // the card's rows: a group, or the community
		QString text;
		int height = 0; // 0: st::infoActionHeight
	};
	[[nodiscard]] static int RowHeight(const ActionRow &row) {
		return row.height ? row.height : st::infoActionHeight;
	}
	struct Labeled {
		QString value;
		QString label;
		int top = 0;
		int valueHeight = 0;
		QString avatar; // a photo in place of the icon
		// A description or bio: WhatsApp formatting (*bold*, _italic_...).
		std::shared_ptr<Ui::Text::String> rich;
	};
	// ZF11 (ZapFast info_section): this group's community, read on events.
	struct CommunityCard {
		QString id;
		QString name;
		QString meta;
		std::vector<std::pair<QString, QString>> siblings; // id, title
	};
	std::optional<CommunityCard> _card;

	void loadCommunityCard() {
		_card.reset();
		if (!_group) {
			return;
		}
		using namespace Window::Communities;
		const auto all = Load(_core);
		const auto community = FindByGroup(all, _chat);
		if (!community) {
			return;
		}
		auto card = CommunityCard{
			.id = community->id,
			.name = CommunityTitle(community->name),
			// "N groups · M members": the row already says it's a community.
			.meta = [&] {
				auto parts = QStringList();
				if (!community->groups.empty()) {
					parts.push_back(GroupsCount(int(community->groups.size())));
				}
				if (community->members > 0) {
					parts.push_back(MembersCount(community->members));
				}
				return parts.join(u" \u00b7 "_q);
			}(),
		};
		for (const auto &entry : SwitcherEntries(*community, VisibleUnread(_core))) {
			if (entry.id != _chat) {
				card.siblings.push_back({ entry.id, entry.title });
			}
		}
		_card = std::move(card);
	}
	struct Member {
		QString jid;
		QString name; // contact, business or profile name; empty: none
		int role = 0;
		bool isSelf = false;
		bool saved = false; // a contact of yours
		QString phone; // formatted, empty when unknown (a privacy id)
	};
	// As the member appears: the chat's "Group sender names" settings,
	// so the list names people the way their messages do.
	struct MemberLabel {
		QString name;
		QString secondary; // the phone number beside the name
		bool unsaved = false; // italic when the style says so
	};
	[[nodiscard]] static MemberLabel LabelFor(const Member &m) {
		if (m.isSelf) {
			return { .name = u"You"_q };
		}
		const auto mode = GroupSenderNameMode();
		const auto style = GroupUnsavedNameStyle();
		const auto tilde = (style == UnsavedNameStyle::Tilde || style == UnsavedNameStyle::TildeItalic);
		const auto fallback = m.phone.isEmpty() ? Ui::Whatagram::FallbackTitle(m.jid) : m.phone;
		if (m.name.isEmpty()) {
			if (mode == GroupSenderDisplay::Both && GroupSenderUnknownRight() && !m.phone.isEmpty()) {
				return { .name = u"Unknown"_q, .secondary = m.phone, .unsaved = true };
			}
			return { .name = fallback };
		} else if (mode == GroupSenderDisplay::NumberOnly) {
			return { .name = fallback };
		} else if (m.saved) {
			return { .name = m.name };
		}
		// A profile name: the core marks an unresolved privacy id's with "~".
		auto bare = m.name.startsWith(u'~') ? m.name.mid(1).trimmed() : m.name;
		return {
			.name = tilde ? (u"~ "_q + bare) : bare,
			.secondary = (mode == GroupSenderDisplay::Both) ? m.phone : QString(),
			.unsaved = true,
		};
	}

	static QString Plural(int count, const QString &one, const QString &many) {
		return u"%1 %2"_q.arg(count).arg((count == 1) ? one : many);
	}

	void refreshShared() {
		_shared = _core->sharedCategoryCounts(_chat);
		_commonGroups = _group ? 0 : int(_core->commonGroups(_chat).size());
	}

	void refreshChat() {
		loadCommunityCard();
		if (auto chat = _core->chat(_chat)) {
			_archived = chat->archived;
			_info = std::move(*chat);
			return;
		}
		if (_info.id.isEmpty()) {
			_info.id = _chat;
		}
		if (_info.title.isEmpty()) {
			_info.title = _core->chatTitle(_chat);
		}
	}

	void setMembers(const std::vector<std::pair<QString, int>> &members) {
		_members.clear();
		const auto selfCanon = CanonicalUser(_me);
		auto seen = std::map<QString, int>();
		for (const auto &[jid, role] : members) {
			const auto canon = CanonicalUser(jid);
			const auto isSelf = (jid == _me)
				|| (!selfCanon.isEmpty() && canon == selfCanon);
			const auto key = isSelf ? u"__self__"_q : canon;
			if (const auto it = seen.find(key); it != seen.end()) {
				_members[it->second].role = std::max(_members[it->second].role, role);
				continue;
			}
			const auto name = isSelf ? u"You"_q : _core->chatTitle(jid);
			const auto rawPhone = jid.endsWith(u"@s.whatsapp.net"_q)
				? Ui::Whatagram::FallbackTitle(jid)
				: QString();
			seen.emplace(key, int(_members.size()));
			_members.push_back({
				.jid = jid,
				.name = name,
				.role = role,
				.isSelf = isSelf,
				.saved = !isSelf && !name.isEmpty() && _core->contactSaved(jid),
				.phone = Ui::Whatagram::FormatPhoneNumber(rawPhone),
			});
		}
		// You, the owner and admins, then your contacts, then those with
		// only a profile name, then numbers alone (as WhatsApp lists them).
		const auto rank = [](const Member &m) {
			return m.saved ? 1 : !m.name.isEmpty() ? 2 : 3;
		};
		const auto key = [](const Member &m) {
			return m.name.isEmpty() ? m.phone : m.name.startsWith(u'~') ? m.name.mid(1) : m.name;
		};
		// You first, as WhatsApp lists a group's members.
		std::sort(_members.begin(), _members.end(), [&](const Member &a, const Member &b) {
			return (a.isSelf != b.isSelf)
				? a.isSelf
				: (a.role != b.role)
				? (a.role > b.role)
				: (rank(a) != rank(b))
				? (rank(a) < rank(b))
				: (key(a).localeAwareCompare(key(b)) < 0);
		});
		filterMembers();
	}

	void filterMembers() {
		_filteredMembers.clear();
		const auto query = (_memberSearch && _members.size() >= kMemberSearchMinCount)
			? _memberSearch->getLastText().trimmed()
			: QString();
		for (auto i = 0; i != int(_members.size()); ++i) {
			if (query.isEmpty()
				|| _members[i].name.contains(query, Qt::CaseInsensitive)
				|| _members[i].phone.contains(query, Qt::CaseInsensitive)
				|| _members[i].jid.contains(query, Qt::CaseInsensitive)) {
				_filteredMembers.push_back(i);
			}
		}
	}

	[[nodiscard]] int membersListTop() const {
		return _membersListTop;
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
		if (!_info.title.isEmpty()) {
			return _info.title;
		}
		return Ui::Whatagram::FormatPhoneNumber(Ui::Whatagram::FallbackTitle(_chat));
	}

	[[nodiscard]] QString status() const {
		if (!_group) {
			if (!_presence) {
				return QString();
			}
			return _presence->online
				? u"online"_q
				: LastSeenText(_presence->lastSeen);
		}
		return (_loaded && !_members.empty())
			? ((_members.size() == 1) ? u"1 member"_q : u"%1 members"_q.arg(_members.size()))
			: u"group"_q;
	}

	void layout(int width) {
		const auto textWidth = width - st::infoRowLeft - st::infoRowRight;
		auto y = st::infoCoverHeight;
		// The rows are built again: a selection stays if its text does.
		const auto selected = (_selectionRow >= 0 && _selectionRow < int(_labeled.size()))
			? std::optional(std::pair{ _labeled[_selectionRow].label, _labeled[_selectionRow].value })
			: std::nullopt;
		_dividers.clear();
		_headers.clear();
		_labeled.clear();
		_actions.clear();
		const auto channel = _chat.endsWith(u"@newsletter"_q);
		const auto person = !_group && !channel;
		const auto section = [&](const QString &title) {
			_dividers.push_back(y);
			y += st::infoDividerHeight;
			if (!title.isEmpty()) {
				_headers.push_back({ y, title });
				y += st::infoSectionHeader;
			} else {
				y += st::infoSectionPadding;
			}
		};
		const auto rows = [&](const std::vector<Action> &list) {
			for (const auto action : list) {
				_actions.push_back({ action, y });
				y += st::infoActionHeight;
			}
		};

		// Quick actions under the photo.
		_quick.clear();
		const auto calls = (_group || _chat.endsWith(u"@s.whatsapp.net"_q))
			&& (_chat != u"0@s.whatsapp.net"_q);
		if (person) {
			_quick.push_back(Quick::Message);
		}
		if (calls) {
			_quick.push_back(Quick::Call);
			_quick.push_back(Quick::Video);
		}
		if (!person || !calls) {
			_quick.push_back(Quick::Search); // the five don't fit in a column
		}
		_quick.push_back(Quick::Mute);
		_quickTop = y + st::infoQuickPadding.top();
		y = _quickTop + st::infoQuickHeight + st::infoQuickPadding.bottom();

		// About: the phone and bio, or the description.
		auto info = std::vector<std::pair<QString, QString>>();
		if (person && _chat.endsWith(u"@s.whatsapp.net"_q)
			&& _chat != u"0@s.whatsapp.net"_q) { // The official account has no number.
			info.push_back({ Ui::Whatagram::FormatPhoneNumber(Ui::Whatagram::FallbackTitle(_chat)), u"Mobile"_q });
		}
		if (channel) {
			// Kept by the core as last fetched (ChatInfo packs group bits).
			const auto followers = _core->channelFollowers(_chat);
			const auto role = _core->channelRole(_chat);
			if (followers > 0 || role >= 0) {
				info.push_back({
					(followers == 1) ? u"1 follower"_q : u"%1 followers"_q.arg(QLocale().toString(qlonglong(followers))),
					role == 2 ? u"Your channel"_q : role == 1 ? u"You are an admin"_q : u"Channel"_q,
				});
			}
		}
		if (!_about.isEmpty()) {
			info.push_back({ _about, person ? u"Bio"_q : u"Description"_q });
		}
		for (const auto &[label, value] : _business) {
			info.push_back({ value, label });
		}
		if (!info.empty()) {
			section(QString());
			for (const auto &[value, label] : info) {
				auto rich = std::shared_ptr<Ui::Text::String>();
				if (label == u"Description"_q || label == u"Bio"_q) {
					rich = std::make_shared<Ui::Text::String>(st::msgMinWidth);
					rich->setMarkedText(
						st::defaultTextStyle,
						Ui::Whatagram::WhatsAppMarkup(value),
						TextParseOptions{ TextParseMultiline | TextParseMarkdown, 0, 0, Qt::LayoutDirectionAuto });
				}
				const auto valueHeight = rich
					? rich->countHeight(textWidth)
					: TextHeight(value, textWidth);
				_labeled.push_back({ value, label, y, valueHeight, QString(), rich });
				y += st::infoLabeledPadding.top()
					+ valueHeight
					+ st::infoLabelSkip
					+ st::infoLabelFont->height
					+ st::infoLabeledPadding.bottom();
			}
			// A person's contact entry (WhatsApp keeps it by phone number).
			if (person && _chat.endsWith(u"@s.whatsapp.net"_q)) {
				_contactSaved = _core->contactSaved(_chat);
				rows({ Action::Contact });
			}
			y += st::infoSectionPadding;
		}
		_selectionRow = -1;
		for (auto i = 0; selected && i != int(_labeled.size()); ++i) {
			if (_labeled[i].label == selected->first && _labeled[i].value == selected->second) {
				_selectionRow = i;
			}
		}
		if (_selectionRow < 0) {
			_textSelection = TextSelection();
			_textPressed = _textDragging = false;
		}

		// ZF15 (tdesktop's linked-chat block): the community as a row that
		// opens its overview, the sibling groups, and the admin's unlink.
		if (_card) {
			section(u"Community"_q);
			_actions.push_back({ Action::ViewCommunity, y, _card->id, _card->name, st::communityInfoRowHeight });
			y += st::communityInfoRowHeight;
			for (const auto &[id, title] : _card->siblings) {
				_actions.push_back({ Action::CommunityGroup, y, id, title, st::infoMemberHeight });
				y += st::infoMemberHeight;
			}
			y += st::infoSectionPadding;
		}

		// Media, links and files: one row per kind; past a few, the rest
		// behind "Show more".
		auto shared = std::vector<Action>();
		for (const auto &[action, count] : {
			std::pair{ Action::SharedMedia, _shared[0] + _shared[1] },
			std::pair{ Action::SharedFiles, _shared[3] },
			std::pair{ Action::SharedLinks, _shared[4] },
			std::pair{ Action::SharedVoice, _shared[6] },
			std::pair{ Action::SharedGifs, _shared[2] },
			std::pair{ Action::SharedAudio, _shared[5] },
			std::pair{ Action::SharedPolls, _shared[7] },
		}) {
			if (count > 0) {
				shared.push_back(action);
			}
		}
		if (!shared.empty()) {
			section(u"Media, links and files"_q);
			_sharedHidden = 0;
			if (!_sharedExpanded && int(shared.size()) > kSharedPreview + 1) {
				_sharedHidden = int(shared.size()) - kSharedPreview;
				shared.resize(kSharedPreview);
				shared.push_back(Action::SharedMore);
			}
			rows(shared);
			y += st::infoSectionPadding;
		}

		// Chat settings (Notifications is the Mute tile above).
		if (!channel) {
			section(u"Chat settings"_q);
			rows({ Action::Ephemeral, Action::Privacy });
			y += st::infoSectionPadding;
		}

		if (person && _commonGroups > 0) {
			section(QString());
			rows({ Action::CommonGroups });
			y += st::infoSectionPadding;
		}

		// Members: the count (and search), adding and inviting, then the
		// people, a few at first.
		_membersTop = -1;
		_shownMembers = 0;
		_membersHidden = 0;
		if (_group) {
			_dividers.push_back(y);
			y += st::infoDividerHeight;
			_membersTop = y;
			y += st::infoMembersHeader;
			const auto searchable = (_members.size() >= kMemberSearchMinCount)
				&& (_membersExpanded || int(_members.size()) <= kMembersPreview + 1);
			if (_memberSearch) {
				if (searchable) {
					const auto searchWidth = std::max(width - st::infoRowLeft - st::infoRowRight + 4, 40);
					_memberSearch->resizeToWidth(searchWidth);
					_memberSearch->moveToLeft(st::infoRowLeft - 4, y + (kMemberSearchHeight - _memberSearch->height()) / 2);
					_memberSearch->show();
					y += kMemberSearchHeight;
				} else {
					_memberSearch->hide();
				}
			}
			auto manage = std::vector<Action>();
			if (_myRole >= 0) {
				if (_myRole > 0 || (_settings & Bridge::GroupSetting::AllAdd)) {
					manage.push_back(Action::AddMembers);
				}
				if (_myRole > 0) {
					manage.push_back(Action::InviteLink);
				}
				if (_myRole > 0 && (_settings & Bridge::GroupSetting::Approval)) {
					manage.push_back(Action::JoinRequests);
				}
			}
			rows(manage);
			_membersListTop = y;
			_shownMembers = int(_filteredMembers.size());
			if (!_membersExpanded && _shownMembers > kMembersPreview + 1) {
				_membersHidden = _shownMembers - kMembersPreview;
				_shownMembers = kMembersPreview;
			}
			y += _shownMembers * st::infoMemberHeight;
			if (_membersHidden) {
				rows({ Action::ShowAllMembers });
			}
			y += st::infoSectionPadding;
		} else if (_memberSearch) {
			_memberSearch->hide();
		}

		// Managing the group: for whoever may edit it.
		if (_group && _myRole >= 0 && canEditInfo()) {
			section(u"Manage group"_q);
			rows({ Action::EditGroup });
			y += st::infoSectionPadding;
		}

		// Last, apart: taking it out of its community, leaving, blocking.
		auto last = std::vector<Action>();
		if (_card && _myRole > 0) {
			last.push_back(Action::LeaveCommunity);
		}
		if (_group && _myRole >= 0) {
			last.push_back(Action::Leave);
		}
		if (person && _chat.endsWith(u"@s.whatsapp.net"_q)) {
			last.push_back(Action::Block);
		}
		if (!last.empty()) {
			section(QString());
			rows(last);
			y += st::infoSectionPadding;
		}
		_height = y;
	}

	void paintCover(QPainter &p) {
		const auto size = st::infoCoverPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(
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
			if (!row.avatar.isEmpty()) {
				const auto size = 30;
				Ui::Whatagram::PaintInitialsUserpic(p, st::infoIconLeft - 3, row.top + st::infoIconTop - 3, size, row.avatar, row.value);
			} else if (i == 0) {
				st::infoIconInformation.paint(p, st::infoIconLeft, row.top + st::infoIconTop, width());
			}
			auto y = row.top + st::infoLabeledPadding.top();
			p.setFont(st::normalFont);
			p.setPen(st::windowFg);
			if (row.rich) {
				row.rich->draw(p, {
					.position = QPoint(st::infoRowLeft, y),
					.availableWidth = textWidth,
					.palette = &Ui::Whatagram::WithTextSelection(st::defaultTextPalette),
					.selection = (i == _selectionRow) ? _textSelection : TextSelection(),
				});
			} else {
				p.drawText(QRect(st::infoRowLeft, y, textWidth, row.valueHeight), Qt::TextWordWrap, row.value);
			}
			y += row.valueHeight + st::infoLabelSkip;
			p.setFont(st::infoLabelFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(st::infoRowLeft, y + st::infoLabelFont->ascent, row.label);
		}
	}

	void paintCommunityRow(QPainter &p, const ActionRow &row) {
		// The community: photo, name, counts and a chevron; a sibling group:
		// photo and name (tdesktop's infoMember rows).
		const auto community = (row.kind == Action::ViewCommunity);
		const auto h = RowHeight(row);
		const auto size = st::infoMemberPhotoSize;
		Ui::Whatagram::PaintInitialsUserpic(p, st::infoMemberPhotoLeft, row.top + (h - size) / 2, size, row.target, row.text);
		const auto left = st::infoMemberPhotoLeft + size + st::infoMemberPhotoLeft;
		auto right = width() - st::infoRowRight;
		if (community) {
			const auto &chevron = st::communityInfoChevron;
			chevron.paint(p, right - chevron.width(), row.top + (h - chevron.height()) / 2, width());
			right -= chevron.width() + 8;
		}
		const auto available = std::max(right - left, 1);
		if (community && _card) {
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(left, row.top + h / 2 - 2 - st::semiboldFont->descent, st::semiboldFont->elided(row.text, available));
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(left, row.top + h / 2 + 2 + st::normalFont->ascent, st::normalFont->elided(_card->meta, available));
		} else {
			p.setFont(st::infoActionFont);
			p.setPen(st::windowBoldFg);
			p.drawText(left, row.top + (h - st::infoActionFont->height) / 2 + st::infoActionFont->ascent, st::infoActionFont->elided(row.text, available));
		}
	}

	void paintAction(QPainter &p, int index) {
		const auto &row = _actions[index];
		if (const auto over = _hover.value(index); over > 0.) {
			p.fillRect(0, row.top, width(), RowHeight(row), anim::color(st::boxBg, st::windowBgOver, over));
		}
		_ripple.paint(p, index, 0, row.top, width());
		if (row.kind == Action::ViewCommunity || row.kind == Action::CommunityGroup) {
			paintCommunityRow(p, row);
			return;
		}
		const auto &icon = [&]() -> const style::icon& {
			switch (row.kind) {
			case Action::SendMessage: return st::menuIconChats;
			case Action::Mute: return _info.muted ? st::menuIconUnmute : st::menuIconMute;
			case Action::Pin: return _info.pinned ? st::menuIconUnpin : st::menuIconPin;
			case Action::Archive: return _archived ? st::menuIconUnarchive : st::menuIconArchive;
			case Action::Ephemeral: return st::infoIconEphemeral;
			case Action::Privacy: return st::menuIconGhost;
			case Action::EditGroup: return st::menuIconEdit;
			case Action::AddMembers: return st::menuIconAddMembers;
			case Action::InviteLink: return st::menuIconLink;
			case Action::JoinRequests: return st::menuIconInvite;
			case Action::Leave: return st::menuIconLeaveAttention;
			case Action::Block: return _blocked ? st::menuIconUnblock : st::menuIconBlockAttention;
			case Action::SharedMedia: return st::infoIconMediaPhoto;
			case Action::SharedVideos: return st::infoIconMediaVideo;
			case Action::SharedGifs: return st::menuIconPhoto;
			case Action::SharedFiles: return st::infoIconMediaFile;
			case Action::SharedLinks: return st::infoIconMediaLink;
			case Action::SharedAudio: return st::infoIconMediaAudio;
			case Action::SharedVoice: return st::infoIconMediaVoice;
			case Action::SharedPolls: return st::menuIconPoll;
			case Action::CommonGroups: return st::infoIconCommonGroups;
			case Action::Contact: return _contactSaved ? st::menuIconEdit : st::menuIconAddMembers;
			case Action::CommunityGroup: return st::menuIconGroups;
			case Action::ViewCommunity: return st::menuIconInfo;
			case Action::LeaveCommunity: return st::communityRemoveIcon;
			case Action::SharedMore: return st::infoIconShowMore;
			case Action::ShowAllMembers: return st::infoIconShowMore;
			}
			Unexpected("Action in InfoContent::paintAction.");
		}();
		// The menu icons are smaller than the info ones: one line for all.
		const auto box = st::infoIconInformation.width();
		icon.paint(
			p,
			st::infoIconLeft + (box - icon.width()) / 2,
			row.top + (st::infoActionHeight - icon.height()) / 2,
			width());
		const auto text = [&] {
			switch (row.kind) {
			case Action::SendMessage: return u"Send message"_q;
			case Action::Mute: return u"Notifications"_q;
			case Action::Pin: return _info.pinned ? u"Unpin chat"_q : u"Pin chat"_q;
			case Action::Archive: return _archived ? u"Unarchive chat"_q : u"Archive chat"_q;
			case Action::Ephemeral: return u"Disappearing messages"_q;
			case Action::Privacy: return u"Privacy in this chat"_q;
			case Action::EditGroup: return u"Edit group"_q;
			case Action::AddMembers: return u"Add members"_q;
			case Action::InviteLink: return u"Invite link"_q;
			case Action::JoinRequests: return u"Pending requests"_q;
			case Action::Leave: return u"Exit group"_q;
			case Action::Block: return _blocked ? u"Unblock"_q : u"Block"_q;
			case Action::SharedMedia: return !_shared[1]
				? Plural(_shared[0], u"photo"_q, u"photos"_q)
				: !_shared[0]
				? Plural(_shared[1], u"video"_q, u"videos"_q)
				: u"%1 photos and videos"_q.arg(_shared[0] + _shared[1]);
			case Action::SharedVideos: return Plural(_shared[1], u"video"_q, u"videos"_q);
			case Action::SharedGifs: return Plural(_shared[2], u"GIF"_q, u"GIFs"_q);
			case Action::SharedFiles: return Plural(_shared[3], u"file"_q, u"files"_q);
			case Action::SharedLinks: return Plural(_shared[4], u"shared link"_q, u"shared links"_q);
			case Action::SharedAudio: return Plural(_shared[5], u"audio file"_q, u"audio files"_q);
			case Action::SharedVoice: return Plural(_shared[6], u"voice message"_q, u"voice messages"_q);
			case Action::SharedPolls: return Plural(_shared[7], u"poll"_q, u"polls"_q);
			case Action::Contact: return _contactSaved ? u"Edit contact"_q : u"Add to contacts"_q;
			case Action::CommonGroups: return Plural(_commonGroups, u"group in common"_q, u"groups in common"_q);
			case Action::CommunityGroup: return row.text;
			case Action::ViewCommunity: return u"View community"_q;
			case Action::LeaveCommunity: return u"Remove from community"_q;
			case Action::SharedMore: return u"Show %1 more"_q.arg(_sharedHidden);
			case Action::ShowAllMembers: return u"View all %1 members"_q.arg(QLocale().toString(int(_filteredMembers.size())));
			}
			Unexpected("Action in InfoContent::paintAction.");
		}();
		if (row.kind == Action::Ephemeral || row.kind == Action::Mute || row.kind == Action::Privacy) {
			// The current setting on the right, as tdesktop's value rows.
			const auto value = (row.kind == Action::Privacy)
				? (_privacy ? u"Custom"_q : u"Default"_q)
				: (row.kind == Action::Ephemeral)
				? Ui::Whatagram::TtlText(_info.ephemeral)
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
		const auto attention = (row.kind == Action::Leave) || (row.kind == Action::LeaveCommunity) || (row.kind == Action::Block && !_blocked);
		const auto more = (row.kind == Action::SharedMore) || (row.kind == Action::ShowAllMembers);
		p.setPen(attention ? st::attentionButtonFg : more ? st::windowActiveTextFg : st::windowBoldFg);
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
		const auto top = membersListTop();
		const auto h = st::infoMemberHeight;
		const auto from = std::max((clip.top() - top) / h, 0);
		const auto till = std::min((clip.bottom() - top) / h + 1, _shownMembers);
		for (auto i = from; i < till; ++i) {
			const auto &m = _members[_filteredMembers[i]];
			const auto y = top + i * h;
			const auto key = int(_actions.size()) + i;
			if (const auto over = _hover.value(key); over > 0.) {
				p.fillRect(0, y, width(), h, anim::color(st::boxBg, st::windowBgOver, over));
			}
			_ripple.paint(p, key, 0, y, width());
			const auto size = st::infoMemberPhotoSize;
			const auto label = LabelFor(m);
			Ui::Whatagram::PaintInitialsUserpic(p, st::infoMemberPhotoLeft, y + (h - size) / 2, size, m.jid, m.name.isEmpty() ? label.name : m.name);
			auto right = width() - st::infoRowRight;
			if (m.role > 0) {
				// A small tag, as Telegram's member badges.
				const auto role = (m.role == 2) ? u"Owner"_q : u"Admin"_q;
				const auto &font = st::infoRoleFont;
				const auto &padding = st::infoRolePadding;
				const auto w = font->width(role) + padding.left() + padding.right();
				const auto th = font->height + padding.top() + padding.bottom();
				const auto tag = QRect(right - w, y + (h - th) / 2, w, th);
				auto bg = st::windowActiveTextFg->c;
				bg.setAlphaF(0.14);
				{
					PainterHighQualityEnabler hq(p);
					p.setPen(Qt::NoPen);
					p.setBrush(bg);
					p.drawRoundedRect(tag, th / 2., th / 2.);
				}
				p.setFont(font);
				p.setPen(st::windowActiveTextFg);
				p.drawText(tag.x() + padding.left(), tag.y() + padding.top() + font->ascent, role);
				right -= w + 10;
			}
			const auto style = GroupUnsavedNameStyle();
			const auto italic = label.unsaved
				&& (style == UnsavedNameStyle::Italic || style == UnsavedNameStyle::TildeItalic);
			const auto &nameFont = italic ? st::semiboldFont->italic() : st::semiboldFont;
			const auto baseline = y + (h - nameFont->height) / 2 + nameFont->ascent;
			const auto &small = st::normalFont;
			const auto gap = small->spacew * 2;
			auto available = std::max(right - st::infoRowLeft, 0);
			if (!label.secondary.isEmpty() && GroupSenderNumberLayout() == GroupSenderLayout::Split) {
				// The number at the right, as in the chat.
				const auto secW = small->width(label.secondary);
				if (available > secW + gap) {
					p.setFont(small);
					p.setPen(st::windowSubTextFg);
					p.drawText(right - secW, baseline, label.secondary);
					available -= secW + gap;
				}
				p.setFont(nameFont);
				p.setPen(st::windowBoldFg);
				p.drawText(st::infoRowLeft, baseline, nameFont->elided(label.name, available));
			} else if (!label.secondary.isEmpty()) {
				// "Name · number", the number dropped first when narrow.
				const auto secText = u" \u00B7 "_q + label.secondary;
				const auto secW = small->width(secText);
				const auto shown = nameFont->elided(label.name, std::max(available - secW, available / 2));
				const auto nameW = nameFont->width(shown);
				p.setFont(nameFont);
				p.setPen(st::windowBoldFg);
				p.drawText(st::infoRowLeft, baseline, shown);
				if (nameW + secW <= available) {
					p.setFont(small);
					p.setPen(st::windowSubTextFg);
					p.drawText(st::infoRowLeft + nameW, baseline, secText);
				}
			} else {
				p.setFont(nameFont);
				p.setPen(st::windowBoldFg);
				p.drawText(st::infoRowLeft, baseline, nameFont->elided(label.name, available));
			}
		}
	}

	[[nodiscard]] QRect quickRect(int index) const {
		const auto count = int(_quick.size());
		const auto &padding = st::infoQuickPadding;
		const auto skip = st::infoQuickSkip;
		const auto available = width() - padding.left() - padding.right() - skip * (count - 1);
		const auto w = std::max(available / std::max(count, 1), 1);
		return QRect(padding.left() + index * (w + skip), _quickTop, w, st::infoQuickHeight);
	}

	void paintQuick(QPainter &p) {
		for (auto i = 0; i != int(_quick.size()); ++i) {
			const auto rect = quickRect(i);
			auto bg = st::windowActiveTextFg->c;
			bg.setAlphaF(0.08 + 0.06 * _hover.value(kQuickBase + i));
			{
				PainterHighQualityEnabler hq(p);
				p.setPen(Qt::NoPen);
				p.setBrush(bg);
				p.drawRoundedRect(rect, st::infoQuickRadius, st::infoQuickRadius);
			}
			const auto kind = _quick[i];
			const auto &icon = [&]() -> const style::icon& {
				switch (kind) {
				case Quick::Message: return st::infoQuickMessage;
				case Quick::Call: return st::infoQuickCall;
				case Quick::Video: return st::infoQuickVideo;
				case Quick::Search: return st::infoQuickSearch;
				case Quick::Mute: return _info.muted ? st::infoQuickUnmute : st::infoQuickMute;
				}
				Unexpected("Quick in InfoContent::paintQuick.");
			}();
			icon.paint(p, rect.x() + (rect.width() - icon.width()) / 2, rect.y() + st::infoQuickIconTop - (icon.height() - 24) / 2, width());
			const auto label = [&] {
				switch (kind) {
				case Quick::Message: return u"Message"_q;
				case Quick::Call: return u"Voice"_q;
				case Quick::Video: return u"Video"_q;
				case Quick::Search: return u"Search"_q;
				case Quick::Mute: return _info.muted ? u"Unmute"_q : u"Mute"_q;
				}
				return QString();
			}();
			const auto &font = st::infoQuickFont;
			p.setFont(font);
			p.setPen(st::windowActiveTextFg);
			const auto shown = font->elided(label, rect.width() - 6);
			p.drawText(rect.x() + (rect.width() - font->width(shown)) / 2, rect.y() + st::infoQuickLabelTop + font->ascent, shown);
		}
	}

	void activateQuick(Quick kind) {
		switch (kind) {
		case Quick::Message: _openChat.fire_copy(_chat); break;
		case Quick::Call: _callRequests.fire({ _chat, false }); break;
		case Quick::Video: _callRequests.fire({ _chat, true }); break;
		case Quick::Search: _searchRequests.fire_copy(_chat); break;
		case Quick::Mute: ShowChatNotifications(window(), _core, _chat); break;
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
			ShowFeedbackToast(window(), u"Updating the group photo\u2026"_q);
		}
	}

	void memberClicked(const Member &member) {
		if (member.isSelf) {
			return;
		}
		const auto jid = member.jid;
		const auto name = member.name;
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_menu->addAction(u"View profile"_q, [=] { _viewProfile.fire_copy(jid); }, &st::menuIconProfile);
		_menu->addAction(u"Message"_q, [=] { _openChat.fire_copy(jid); }, &st::menuIconChats);
		if (jid.endsWith(u"@s.whatsapp.net"_q) && jid != u"0@s.whatsapp.net"_q) {
			const auto rawPhone = Ui::Whatagram::FallbackTitle(jid);
			_menu->addAction(u"Copy phone number"_q, [=] {
				QGuiApplication::clipboard()->setText(rawPhone);
				ShowFeedbackToast(window(), u"Phone number copied."_q, FeedbackCategory::Clipboard);
			}, &st::menuIconCopy);
		}
		if (_myRole > 0 && member.role < 2) {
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
		}
		_menu->popup(QCursor::pos());
	}

	[[nodiscard]] QRect coverNameRect() const {
		const auto size = st::infoCoverPhotoSize;
		const auto left = st::infoCoverNameLeft;
		const auto available = std::max(0, width() - left - st::infoRowRight);
		const auto status = this->status();
		const auto nameTop = status.isEmpty()
			? (st::infoCoverPhotoTop + (size - st::infoNameFont->height) / 2)
			: st::infoCoverNameTop;
		const auto badgeWidth = _info.verified ? st::dialogsVerifiedBadge.width() + st::dialogsVerifiedSkip : 0;
		const auto shown = st::infoNameFont->elided(title(), std::max(0, available - badgeWidth));
		return QRect(left, nameTop, st::infoNameFont->width(shown), st::infoNameFont->height);
	}

	[[nodiscard]] int richTextWidth() const {
		return width() - st::infoRowLeft - st::infoRowRight;
	}

	[[nodiscard]] QPoint richPosition(const Labeled &row) const {
		return QPoint(st::infoRowLeft, row.top + st::infoLabeledPadding.top());
	}

	// The description or bio row under `point`, -1 if none.
	[[nodiscard]] int richRowAt(QPoint point) const {
		const auto item = itemAt(point);
		const auto index = item - kLabeledBase;
		return (item >= kLabeledBase && index < int(_labeled.size()) && _labeled[index].rich)
			? index
			: -1;
	}

	[[nodiscard]] Ui::Text::StateResult richState(int index, QPoint point) const {
		const auto &row = _labeled[index];
		auto request = Ui::Text::StateRequest();
		request.flags |= Ui::Text::StateRequest::Flag::LookupSymbol;
		return row.rich->getState(point - richPosition(row), richTextWidth(), request);
	}

	[[nodiscard]] uint16 symbolAt(int index, QPoint point) const {
		const auto &row = _labeled[index];
		const auto local = point - richPosition(row);
		// Above or below the text: its start or end.
		if (local.y() < 0) {
			return 0;
		} else if (local.y() >= row.valueHeight) {
			return uint16(row.rich->length());
		}
		const auto state = richState(index, point);
		return uint16(state.symbol + (state.afterSymbol ? 1 : 0));
	}

	[[nodiscard]] bool hasTextSelection() const {
		return (_selectionRow >= 0)
			&& (_selectionRow < int(_labeled.size()))
			&& !_textSelection.empty();
	}

	void clearTextSelection() {
		if (_selectionRow >= 0 || !_textSelection.empty()) {
			_selectionRow = -1;
			_textSelection = TextSelection();
			update();
		}
	}

	void copySelectedText() {
		if (!hasTextSelection()) {
			return;
		}
		const auto &row = _labeled[_selectionRow];
		TextUtilities::SetClipboardText(row.rich->toTextForMimeData(_textSelection));
		ShowFeedbackToast(window(), u"Copied."_q, FeedbackCategory::Clipboard);
	}

	void copyWholeRow(int index) {
		const auto &row = _labeled[index];
		QGuiApplication::clipboard()->setText(row.value);
		ShowFeedbackToast(window(), u"%1 copied."_q.arg(row.label), FeedbackCategory::Clipboard);
	}

	[[nodiscard]] int itemAt(QPoint point) const {
		if (coverPhotoRect().contains(point)) {
			return kCoverPhoto;
		}
		for (auto i = 0; i != int(_quick.size()); ++i) {
			if (quickRect(i).contains(point)) {
				return kQuickBase + i;
			}
		}
		if (coverNameRect().marginsAdded({ 4, 4, 4, 4 }).contains(point)) {
			return kCoverName;
		}
		for (auto i = 0; i != int(_labeled.size()); ++i) {
			const auto &row = _labeled[i];
			const auto h = st::infoLabeledPadding.top()
				+ row.valueHeight
				+ st::infoLabelSkip
				+ st::infoLabelFont->height
				+ st::infoLabeledPadding.bottom();
			if (point.y() >= row.top && point.y() < row.top + h) {
				return kLabeledBase + i;
			}
		}
		for (auto i = 0; i != int(_actions.size()); ++i) {
			const auto top = _actions[i].top;
			if (point.y() >= top && point.y() < top + RowHeight(_actions[i])) {
				return i;
			}
		}
		if (_group) {
			const auto top = membersListTop();
			if (point.y() >= top) {
				const auto index = (point.y() - top) / st::infoMemberHeight;
				if (index < _shownMembers) {
					return int(_actions.size()) + index;
				}
			}
		}
		return -1;
	}

	void activate(Action action) {
		switch (action) {
		case Action::CommunityGroup:
		case Action::ViewCommunity:
		case Action::LeaveCommunity:
			break; // handled with their target on release
		case Action::SendMessage:
			_openChat.fire_copy(_chat);
			break;
		case Action::Mute:
			ShowChatNotifications(window(), _core, _chat);
			break;
		case Action::Privacy:
			ShowChatPrivacy(window(), _core, _chat);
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
			const auto box = Ui::CreateChild<ForwardBox>(window(), _core, u"Add members"_q, u"Add"_q, exclude);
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
		case Action::Contact:
			Ui::CreateChild<ContactBox>(
				window(),
				_core,
				_chat,
				Ui::Whatagram::FallbackTitle(_chat) == title() ? QString() : title());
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
		case Action::SharedVideos:
		case Action::SharedGifs:
		case Action::SharedFiles:
		case Action::SharedLinks:
		case Action::SharedAudio:
		case Action::SharedVoice:
		case Action::SharedPolls:
		case Action::CommonGroups: {
			const auto kind = (action == Action::SharedMedia)
				? SharedKind::Media
				: (action == Action::SharedVideos)
				? SharedKind::Videos
				: (action == Action::SharedGifs)
				? SharedKind::Gifs
				: (action == Action::SharedFiles)
				? SharedKind::Files
				: (action == Action::SharedLinks)
				? SharedKind::Links
				: (action == Action::SharedAudio)
				? SharedKind::Audio
				: (action == Action::SharedVoice)
				? SharedKind::Voice
				: (action == Action::SharedPolls)
				? SharedKind::Polls
				: SharedKind::CommonGroups;
			_sharedMediaRequests.fire_copy(kind);
		} break;
		case Action::SharedMore:
			_sharedExpanded = true;
			relayout();
			break;
		case Action::ShowAllMembers:
			_membersExpanded = true;
			relayout();
			break;
		case Action::Pin: _core->setPinned(_chat, !_info.pinned); break;
		case Action::Archive: _core->setArchived(_chat, !_archived); break;
		case Action::Ephemeral: {
			_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
			for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
				const auto text = Ui::Whatagram::TtlText(secs)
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
	std::vector<std::pair<QString, QString>> _business; // label, value
	int _myRole = -1;
	bool _blocked = false;
	bool _contactSaved = false;
	int _privacy = 0; // Bridge::ChatPrivacy bits
	std::optional<Bridge::Presence> _presence;
	std::array<int, 8> _shared = {};
	QTimer _sharedRefresh;
	int _commonGroups = 0;
	rpl::event_stream<SharedKind> _sharedMediaRequests;
	int _settings = 0;
	QString _me;
	std::vector<Member> _members;
	std::vector<int> _filteredMembers;
	object_ptr<Ui::InputField> _memberSearch = { nullptr };
	std::vector<int> _dividers;
	std::vector<Labeled> _labeled;
	// A description or bio's text is selected as a message's is (drag,
	// double-click a word); copied with Ctrl+C or from its context menu.
	int _selectionRow = -1;
	TextSelection _textSelection;
	uint16 _textAnchor = 0;
	bool _textPressed = false;
	bool _textDragging = false;
	QPoint _textPress;
	ClickHandlerPtr _textLink;
	std::vector<ActionRow> _actions;
	std::vector<std::pair<int, QString>> _headers; // a section title's top
	std::vector<Quick> _quick;
	int _quickTop = 0;
	bool _sharedExpanded = false;
	int _sharedHidden = 0;
	bool _membersExpanded = false;
	int _membersListTop = 0;
	int _shownMembers = 0;
	int _membersHidden = 0;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
	rpl::event_stream<QString> _searchRequests;
	int _membersTop = 0;
	int _height = 0;
	int _over = -1;
	int _pressed = -1;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	base::unique_qptr<Ui::PopupMenu> _menu;
	rpl::event_stream<QString> _openChat;
	rpl::event_stream<QString> _viewProfile;
	rpl::event_stream<> _heightChanges;
};

InfoBox::InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: RpWidget(parent)
, _core(core)
, _scroll(this)
, _back(this, st::settingsBack)
, _close(this, st::infoBoxClose) {
	_back->setClickedCallback([=] { popChat(); });
	_close->setClickedCallback([=] { close(); });
	pushChat(chat);

	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	// Telegram Desktop's layers only fade; the panel does not move.
	if (!anim::Disabled() && !Ui::Whatagram::TelegramAnimationProfile()) {
		_slide.start([=] {
			positionPanel();
		}, 0., 1., 180, anim::easeOutCubic);
		positionPanel();
	}
	setFocus();
}

void InfoBox::pushChat(const QString &chat) {
	const auto slide = !_stack.empty();
	auto from = slide ? capturePanel() : QPixmap();
	_stack.push_back(chat);
	rebuildContent(chat);
	if (slide) {
		slidePanel(std::move(from), true);
	}
}

void InfoBox::popChat() {
	if (_stack.size() <= 1) {
		return;
	}
	auto from = capturePanel();
	_stack.pop_back();
	rebuildContent(_stack.back());
	slidePanel(std::move(from), false);
}

QPixmap InfoBox::capturePanel() {
	// Telegram Desktop slides Info sections like Settings pages.
	if (!Ui::Whatagram::TelegramAnimationProfile() || anim::Disabled() || !isVisible()) {
		return {};
	}
	return SettingsBox::CapturePage(this, panelRect());
}

void InfoBox::slidePanel(QPixmap from, bool forward) {
	if (from.isNull()) {
		return;
	}
	auto to = SettingsBox::CapturePage(this, panelRect());
	SettingsBox::SlidePages(this, std::move(from), std::move(to), forward, [] {});
}

void InfoBox::rebuildContent(const QString &chat) {
	_contentLifetime.destroy();
	_group = chat.endsWith(u"@g.us"_q);
	_back->setVisible(_stack.size() > 1);
	_content = _scroll->setOwnedWidget(object_ptr<InfoContent>(_scroll.data(), _core, chat));
	_content->show(); // ElasticScroll shows only widgets it reparents.
	_content->openChatRequests() | rpl::on_next([=](QString jid) {
		_openChatRequests.fire_copy(jid);
		close();
	}, _contentLifetime);
	_content->viewProfileRequests() | rpl::on_next([=](QString jid) {
		pushChat(jid);
	}, _contentLifetime);
	_content->sharedMediaRequests() | rpl::on_next([=](SharedKind kind) {
		_sharedMediaRequests.fire({ chat, kind });
	}, _contentLifetime);
	_content->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		_callRequests.fire_copy(request);
	}, _contentLifetime);
	_content->searchRequests() | rpl::on_next([=](QString jid) {
		_searchRequests.fire_copy(jid);
	}, _contentLifetime);
	_content->heightChanges() | rpl::on_next([=] {
		resizeEvent(nullptr);
		update();
	}, _contentLifetime);
	resizeEvent(nullptr);
	update();
}

InfoColumn::InfoColumn(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: RpWidget(parent)
, _core(core)
, _scroll(this)
, _back(this, st::settingsBack)
, _close(this, st::infoColumnClose)
, _popout(this, st::infoColumnPopout)
, _resizer(this) {
	_back->setClickedCallback([=] { popChat(); });
	_close->setClickedCallback([=] { _closeRequests.fire({}); });
	_popout->setClickedCallback([=] { _popoutRequests.fire({}); });
	// The left edge resizes the column, as the chat list's right edge does.
	_resizer->setCursor(style::cur_sizehor);
	_resizer->events() | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::MouseButtonPress) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			if (m->button() == Qt::LeftButton) {
				_resizeStart = std::pair{ m->globalPosition().x(), width() };
			}
		} else if (type == QEvent::MouseMove && _resizeStart) {
			const auto m = static_cast<QMouseEvent*>(e.get());
			const auto [x, from] = *_resizeStart;
			_widthRequests.fire(int(std::round(from + (x - m->globalPosition().x()))));
		} else if (type == QEvent::MouseButtonRelease && _resizeStart) {
			_resizeStart.reset();
			_widthChosen.fire({});
		}
	}, lifetime());
	pushChat(chat);
	show();
}

void InfoColumn::pushChat(const QString &chat) {
	_stack.push_back(chat);
	rebuildContent(chat);
}

void InfoColumn::popChat() {
	if (_stack.size() <= 1) {
		return;
	}
	_stack.pop_back();
	rebuildContent(_stack.back());
}

void InfoColumn::rebuildContent(const QString &chat) {
	_contentLifetime.destroy();
	_chat = chat;
	_group = chat.endsWith(u"@g.us"_q);
	_back->setVisible(_stack.size() > 1);
	_content = _scroll->setOwnedWidget(object_ptr<InfoContent>(_scroll.data(), _core, chat));
	_content->show();
	_content->openChatRequests() | rpl::on_next([=](QString jid) {
		_openChatRequests.fire_copy(jid);
	}, _contentLifetime);
	_content->viewProfileRequests() | rpl::on_next([=](QString jid) {
		pushChat(jid);
	}, _contentLifetime);
	_content->sharedMediaRequests() | rpl::on_next([=](SharedKind kind) {
		_sharedMediaRequests.fire({ chat, kind });
	}, _contentLifetime);
	_content->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		_callRequests.fire_copy(request);
	}, _contentLifetime);
	_content->searchRequests() | rpl::on_next([=](QString jid) {
		_searchRequests.fire_copy(jid);
	}, _contentLifetime);
	_content->heightChanges() | rpl::on_next([=] {
		resizeEvent(nullptr);
	}, _contentLifetime);
	resizeEvent(nullptr);
	update();
}

rpl::producer<QString> InfoColumn::openChatRequests() const {
	return _openChatRequests.events();
}

rpl::producer<std::pair<QString, SharedKind>> InfoColumn::sharedMediaRequests() const {
	return _sharedMediaRequests.events();
}

rpl::producer<std::pair<QString, bool>> InfoColumn::callRequests() const {
	return _callRequests.events();
}

rpl::producer<QString> InfoColumn::searchRequests() const {
	return _searchRequests.events();
}

rpl::producer<> InfoColumn::closeRequests() const {
	return _closeRequests.events();
}

rpl::producer<> InfoColumn::popoutRequests() const {
	return _popoutRequests.events();
}

rpl::producer<int> InfoColumn::widthRequests() const {
	return _widthRequests.events();
}

rpl::producer<> InfoColumn::widthChosen() const {
	return _widthChosen.events();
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
	// Telegram profile: tdesktop's third column appears and goes at once.
	if (anim::Disabled() || Ui::Whatagram::TelegramAnimationProfile()) {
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
	_scroll->setGeometry(
		st::lineWidth,
		top,
		std::max(width() - st::lineWidth, 0),
		_content ? std::min(_content->height(), available) : available);
	update();
	_back->moveToLeft(st::lineWidth, (top - _back->height()) / 2);
	_close->moveToRight(0, (top - _close->height()) / 2);
	_popout->moveToRight(_close->width(), (top - _popout->height()) / 2);
	_resizer->setGeometry(0, 0, st::infoColumnResizeArea, height());
	_resizer->raise();
}

void InfoColumn::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::boxBg);
	p.fillRect(0, 0, width(), st::historyTopBarHeight, st::windowBg);
	p.fillRect(0, st::historyTopBarHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, 0, st::lineWidth, height(), st::shadowFg);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	const auto titleLeft = (_stack.size() > 1)
		? (_back->width() + 4)
		: st::settingsPadding.left();
	p.drawText(
		titleLeft,
		(st::historyTopBarHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		_group ? u"Group info"_q : _chat.endsWith(u"@newsletter"_q) ? u"Channel info"_q : u"Contact info"_q);
}

rpl::producer<QString> InfoBox::openChatRequests() const {
	return _openChatRequests.events();
}

rpl::producer<std::pair<QString, SharedKind>> InfoBox::sharedMediaRequests() const {
	return _sharedMediaRequests.events();
}

rpl::producer<std::pair<QString, bool>> InfoBox::callRequests() const {
	return _callRequests.events();
}

rpl::producer<QString> InfoBox::searchRequests() const {
	return _searchRequests.events();
}

void InfoBox::debugAction(const QString &name) {
	if (_content) {
		_content->debugAction(name);
	}
}

QRect InfoBox::panelRect() const {
	const auto telegram = Ui::Whatagram::TelegramAnimationProfile();
	const auto w = std::min(st::infoWidth, width() - 2 * st::forwardMargin);
	const auto content = _content ? _content->height() : 0;
	const auto margin = telegram ? TelegramLayerTop(height()) : st::forwardMargin;
	const auto h = std::min(
		st::forwardTitleHeight + content + st::forwardRadius,
		height() - 2 * margin);
	if (telegram) {
		// Info::LayerWidget: a fixed top, growing down.
		return QRect((width() - w) / 2, margin, w, h);
	}
	const auto progress = Ui::Whatagram::TelegramAnimationProfile()
		? 1.
		: _slide.value(_closing ? 0. : 1.);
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
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	update();
}

void InfoBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	// tdesktop: "User Info" / "Group Info" in the layer's title.
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	const auto titleLeft = (_stack.size() > 1)
		? (_back->width() + 4)
		: st::settingsPadding.left();
	p.drawText(
		panel.x() + titleLeft,
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		_group ? u"Group info"_q : (!_stack.empty() && _stack.back().endsWith(u"@newsletter"_q)) ? u"Channel info"_q : u"Contact info"_q);
}

void InfoBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void InfoBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		if (_stack.size() > 1) {
			popChat();
		} else {
			close();
		}
	}
}

void InfoBox::close() {
	if (std::exchange(_closing, true)) {
		return;
	}
	if (!anim::Disabled() && !Ui::Whatagram::TelegramAnimationProfile()) {
		_slide.start([=] { positionPanel(); }, _slide.value(1.), 0., 140, anim::easeInCubic);
	}
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
