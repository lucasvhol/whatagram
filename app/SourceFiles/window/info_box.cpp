// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/info_box.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QtEvents>

namespace Window {

// Group members: userpic, name, role on the right.
class InfoMembers final : public Ui::RpWidget {
public:
	InfoMembers(QWidget *parent, not_null<Bridge::Core*> core)
	: RpWidget(parent)
	, _core(core) {
		setMouseTracking(true);
	}

	void setMembers(std::vector<std::pair<QString, int>> members) {
		_members.clear();
		for (auto &[jid, role] : members) {
			auto name = _core->chatTitle(jid);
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
		resizeToWidth(width());
		update();
	}

	[[nodiscard]] rpl::producer<QString> clicks() const {
		return _clicks.events();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return int(_members.size()) * st::infoMemberHeight;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		const auto h = st::infoMemberHeight;
		const auto from = std::max(e->rect().top() / h, 0);
		const auto till = std::min(e->rect().bottom() / h + 1, int(_members.size()));
		for (auto i = from; i < till; ++i) {
			const auto &m = _members[i];
			const auto top = i * h;
			if (i == _over) {
				p.fillRect(0, top, width(), h, st::windowBgOver);
			}
			const auto size = st::infoMemberPhotoSize;
			const auto left = st::settingsPadding.left();
			Ui::Telezap::PaintInitialsUserpic(p, left, top + (h - size) / 2, size, m.jid, m.name);
			const auto textLeft = left + size + 12;
			auto right = width() - st::settingsPadding.right();
			if (m.role > 0) {
				const auto role = (m.role == 2) ? u"owner"_q : u"admin"_q;
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				const auto w = st::normalFont->width(role);
				p.drawText(right - w, top + (h - st::normalFont->height) / 2 + st::normalFont->ascent, role);
				right -= w + 12;
			}
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				textLeft,
				top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				st::semiboldFont->elided(m.name, std::max(right - textLeft, 0)));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto index = e->pos().y() / st::infoMemberHeight;
		const auto over = (index >= 0 && index < int(_members.size())) ? index : -1;
		if (_over != over) {
			_over = over;
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton && _over >= 0) {
			_clicks.fire_copy(_members[_over].jid);
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

private:
	struct Member {
		QString jid;
		QString name;
		int role = 0;
	};
	const not_null<Bridge::Core*> _core;
	std::vector<Member> _members;
	int _over = -1;
	rpl::event_stream<QString> _clicks;
};

InfoBox::InfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: RpWidget(parent)
, _core(core)
, _chat(chat)
, _group(chat.endsWith(u"@g.us"_q))
, _mute(this, rpl::single(QString()), st::defaultLightButton)
, _pin(this, rpl::single(QString()), st::defaultLightButton)
, _archive(this, rpl::single(QString()), st::defaultLightButton)
, _scroll(this) {
	_list = _scroll->setOwnedWidget(object_ptr<InfoMembers>(_scroll.data(), core));
	_list->show(); // ElasticScroll shows only widgets it reparents.
	_list->clicks() | rpl::on_next([=](QString jid) {
		_openChatRequests.fire_copy(jid);
		close();
	}, lifetime());
	_scroll->setVisible(_group);
	refreshChat();
	_mute->setClickedCallback([=] {
		_core->setMuted(_chat, _info.muted ? 0 : -1);
	});
	_pin->setClickedCallback([=] {
		_core->setPinned(_chat, !_info.pinned);
	});
	_archive->setClickedCallback([=] {
		_core->setArchived(_chat, !_archived);
	});
	_core->chatsChanged() | rpl::on_next([=] {
		refreshChat();
		update();
	}, lifetime());
	_core->chatInfo() | rpl::on_next([=](Bridge::ChatInfo info) {
		if (info.chat != _chat) {
			return;
		}
		_loaded = true;
		_about = info.about;
		_members = info.members;
		_list->setMembers(_members);
		resizeEvent(nullptr);
		update();
	}, lifetime());
	_core->fetchChatInfo(_chat);

	setGeometry(parent->rect());
	show();
	raise();
	setFocus();
}

rpl::producer<QString> InfoBox::openChatRequests() const {
	return _openChatRequests.events();
}

void InfoBox::refreshChat() {
	for (const auto archived : { false, true }) {
		for (const auto &chat : _core->chats(archived, 0, 100000)) {
			if (chat.id == _chat) {
				_info = chat;
				_archived = archived;
			}
		}
	}
	if (_info.id.isEmpty()) {
		_info.id = _chat;
	}
	updateButtons();
}

void InfoBox::updateButtons() {
	_mute->setText(rpl::single(_info.muted ? u"Unmute"_q : u"Mute"_q));
	_pin->setText(rpl::single(_info.pinned ? u"Unpin"_q : u"Pin"_q));
	_archive->setText(rpl::single(_archived ? u"Unarchive"_q : u"Archive"_q));
	_pin->setVisible(!_archived);
	resizeEvent(nullptr);
}

int InfoBox::headerHeight() const {
	// Photo, name, subtitle.
	return st::infoPhotoTop
		+ st::infoPhotoSize
		+ st::infoNameSkip
		+ st::infoNameFont->height
		+ st::normalFont->height
		+ st::infoSectionSkip;
}

int InfoBox::aboutHeight(int width) const {
	if (_about.isEmpty()) {
		return 0;
	}
	const auto rect = QFontMetrics(st::normalFont->f).boundingRect(
		QRect(0, 0, width, 10000),
		Qt::TextWordWrap,
		_about);
	return st::infoLabelHeight + std::min(rect.height(), st::infoAboutMax) + st::infoSectionSkip;
}

QRect InfoBox::panelRect() const {
	const auto w = std::min(st::infoWidth, width() - 2 * st::forwardMargin);
	const auto inner = w - st::settingsPadding.left() - st::settingsPadding.right();
	auto h = headerHeight()
		+ aboutHeight(inner)
		+ _mute->height()
		+ st::infoSectionSkip
		+ st::settingsPadding.bottom();
	if (_group) {
		h += st::infoLabelHeight + std::max(int(_members.size()), 1) * st::infoMemberHeight;
	}
	h = std::min(h, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void InfoBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto &padding = st::settingsPadding;
	const auto inner = panel.width() - padding.left() - padding.right();
	auto y = panel.y() + headerHeight() + aboutHeight(inner);
	// Buttons in one row, centered.
	auto buttons = std::vector<Ui::RoundButton*>{ _mute.data() };
	if (!_pin->isHidden()) {
		buttons.push_back(_pin.data());
	}
	buttons.push_back(_archive.data());
	auto total = 0;
	for (const auto b : buttons) {
		total += b->width();
	}
	total += (int(buttons.size()) - 1) * st::sendFilesButtonSkip;
	auto x = panel.x() + (panel.width() - total) / 2;
	for (const auto b : buttons) {
		b->move(x, y);
		x += b->width() + st::sendFilesButtonSkip;
	}
	y += _mute->height() + st::infoSectionSkip;
	if (_group) {
		y += st::infoLabelHeight;
		_scroll->setGeometry(panel.x(), y, panel.width(), panel.bottom() + 1 - padding.bottom() - y);
		_list->resizeToWidth(panel.width());
	}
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
	const auto &padding = st::settingsPadding;
	const auto inner = panel.width() - padding.left() - padding.right();
	const auto title = _info.title.isEmpty() ? Ui::Telezap::FallbackTitle(_chat) : _info.title;
	const auto size = st::infoPhotoSize;
	Ui::Telezap::PaintInitialsUserpic(
		p,
		panel.x() + (panel.width() - size) / 2,
		panel.y() + st::infoPhotoTop,
		size,
		_chat,
		title);
	auto y = panel.y() + st::infoPhotoTop + size + st::infoNameSkip;
	p.setFont(st::infoNameFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		QRect(panel.x() + padding.left(), y, inner, st::infoNameFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		st::infoNameFont->elided(title, inner));
	y += st::infoNameFont->height;
	const auto subtitle = _group
		? (_loaded && !_members.empty() ? u"%1 members"_q.arg(_members.size()) : u"group"_q)
		: Ui::Telezap::FallbackTitle(_chat);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(QRect(panel.x() + padding.left(), y, inner, st::normalFont->height), Qt::AlignHCenter, subtitle);
	y += st::normalFont->height + st::infoSectionSkip;

	if (!_about.isEmpty()) {
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			panel.x() + padding.left(),
			y + (st::infoLabelHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			_group ? u"Description"_q : u"About"_q);
		y += st::infoLabelHeight;
		p.setFont(st::normalFont);
		p.setPen(st::windowFg);
		const auto h = aboutHeight(inner) - st::infoLabelHeight - st::infoSectionSkip;
		p.drawText(QRect(panel.x() + padding.left(), y, inner, h), Qt::TextWordWrap, _about);
	}
	if (_group) {
		const auto top = _scroll->y() - st::infoLabelHeight;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			panel.x() + padding.left(),
			top + (st::infoLabelHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			_loaded ? (_members.empty() ? u"Members unavailable"_q : u"Members"_q) : u"Loading members..."_q);
	}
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
	hide();
	deleteLater();
}

} // namespace Window
