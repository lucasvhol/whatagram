// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/account_boxes.h"
#include "window/photo_view.h"

#include "ui/fade.h"
#include "window/confirm_box.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QProcess>
#include <QtCore/QTimer>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kPhotoSize = 96;
constexpr auto kRowHeight = 52;

QString ValueName(const QString &value) {
	if (value == u"all"_q) return u"Everybody"_q;
	if (value == u"contacts"_q) return u"My contacts"_q;
	if (value == u"contact_blacklist"_q) return u"My contacts except…"_q;
	if (value == u"none"_q) return u"Nobody"_q;
	if (value == u"match_last_seen"_q) return u"Same as last seen"_q;
	if (value == u"known"_q) return u"Known numbers"_q;
	return value;
}

} // namespace

// ---- ProfileBox

ProfileBox::ProfileBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"My Profile"_q)
, _core(core)
, _nameField(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Your name"_q))
, _aboutField(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"About"_q))
, _logout(this, rpl::single(u"Log out"_q), st::attentionBoxButton)
, _save(this, rpl::single(u"Save"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_nameField->setMaxLength(25);
	_aboutField->setMaxLength(139);
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		const auto first = !_loaded;
		_loaded = true;
		_jid = profile.jid;
		// Keep what is being typed; fill what is untouched.
		if (first || _nameField->getLastText() == _name) {
			_nameField->setText(profile.name);
		}
		if (first || _aboutField->getLastText() == _about) {
			_aboutField->setText(profile.about);
		}
		_name = profile.name;
		_about = profile.about;
		update();
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		if (jid == _jid) {
			update();
		}
	}, lifetime());
	_nameField->submits() | rpl::on_next([=] { _aboutField->setFocus(); }, lifetime());
	_aboutField->submits() | rpl::on_next([=] { save(); }, lifetime());
	_save->setClickedCallback([=] { save(); });
	_cancel->setClickedCallback([=] { close(); });
	_logout->setClickedCallback([=] { confirmLogout(); });
	_core->fetchProfile();
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	_nameField->setFocus();
}

QRect ProfileBox::photoRect() const {
	const auto panel = panelRect();
	return QRect(panel.x() + (panel.width() - kPhotoSize) / 2, _photoTop, kPhotoSize, kPhotoSize);
}

int ProfileBox::layoutContent(int left, int top, int width) {
	auto y = top;
	_photoTop = y;
	y += kPhotoSize + st::normalFont->height + 16;
	_nameField->resizeToWidth(width);
	_nameField->moveToLeft(left, y);
	y += _nameField->height() + 8;
	_aboutField->resizeToWidth(width);
	_aboutField->moveToLeft(left, y);
	y += _aboutField->height() + 22;
	const auto right = left + width + st::forwardPadding.right();
	_save->moveToLeft(right - 10 - _save->width(), y);
	_cancel->moveToLeft(_save->x() - _cancel->width(), y);
	_logout->moveToLeft(left - st::forwardPadding.left() + 10, y);
	y += _save->height() + 10;
	return y - top;
}

void ProfileBox::paintContent(QPainter &p, QRect panel) {
	const auto photo = photoRect();
	Ui::Telezap::PaintInitialsUserpic(p, photo.x(), photo.y(), kPhotoSize, _jid.isEmpty() ? u"me"_q : _jid, _name);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto phone = _jid.isEmpty()
		? (_loaded ? QString() : u"Loading…"_q)
		: Ui::Telezap::FallbackTitle(_jid);
	p.drawText(
		QRect(panel.x(), photo.bottom() + 8, panel.width(), st::normalFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		phone);
}

void ProfileBox::mouseMoveEvent(QMouseEvent *e) {
	setCursor(photoRect().contains(e->pos()) ? style::cur_pointer : style::cur_default);
}

void ProfileBox::mousePressEvent(QMouseEvent *e) {
	if (!photoRect().contains(e->pos())) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	if (!_jid.isEmpty() && !_core->pictureBytes(_jid).isEmpty()) {
		_menu->addAction(u"View photo"_q, [=] {
			Ui::CreateChild<PhotoView>(window(), _core, _jid, u"My photo"_q);
		}, &st::menuIconPhoto);
	}
	_menu->addAction(u"Set new photo"_q, [=] {
		const auto jpeg = ChooseSquarePhoto(window());
		if (!jpeg.isEmpty()) {
			_core->setProfilePhoto(jpeg);
			Ui::Toast::Show(window(), u"Updating your photo…"_q);
		}
	}, &st::menuIconPhotoSet);
	if (!_jid.isEmpty() && !_core->pictureBytes(_jid).isEmpty()) {
		Ui::Menu::CreateAddActionCallback(_menu)({
			.text = u"Remove photo"_q,
			.handler = [=] { _core->setProfilePhoto(QByteArray()); },
			.icon = &st::menuIconDeleteAttention,
			.isAttention = true,
		});
	}
	_menu->popup(QCursor::pos());
}

void ProfileBox::save() {
	const auto name = _nameField->getLastText().trimmed();
	const auto about = _aboutField->getLastText().trimmed();
	if (name.isEmpty()) {
		_nameField->showError();
		return;
	}
	if (_loaded && name != _name) {
		_core->setProfileName(name);
	}
	if (_loaded && about != _about) {
		_core->setAbout(about);
	}
	close();
}

void ProfileBox::confirmLogout() {
	const auto parent = parentWidget();
	const auto core = _core;
	Ui::CreateChild<ConfirmBox>(
		parent,
		u"Log out"_q,
		u"Log out of WhatsApp on this computer? Your chats stay on your phone; everything Whatagram stored here is deleted and you will need to link it again."_q,
		u"Log out"_q,
		[=] {
			core->logout();
			// The data is wiped by the next start, which then shows a new
			// QR code. Give the unlink request a moment to go out.
			Ui::Toast::Show(parent, u"Logging out…"_q);
			QTimer::singleShot(2500, qApp, [] {
				QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
				QCoreApplication::quit();
			});
		});
	close();
}

// ---- ShortcutsBox

ShortcutsBox::ShortcutsBox(QWidget *parent)
: LayerPanel(parent, u"Keyboard Shortcuts"_q)
, _rows({
	{ u"Next / previous chat"_q, u"Alt+\u2193 / Alt+\u2191, Ctrl+Tab"_q },
	{ u"All, Unread, Personal, Groups"_q, u"Ctrl+1 \u2026 Ctrl+4"_q },
	{ u"Search chats"_q, u"Ctrl+J"_q },
	{ u"Search in this chat"_q, u"Ctrl+F"_q },
	{ u"Edit last message"_q, u"\u2191 in an empty field"_q },
	{ u"Reply to a message"_q, u"Ctrl+\u2191 / Ctrl+\u2193"_q },
	{ u"New chat / new group"_q, u"Ctrl+N / Ctrl+Shift+N"_q },
	{ u"Mute or unmute chat"_q, u"Ctrl+Shift+M"_q },
	{ u"Mark as unread / read"_q, u"Ctrl+Shift+U"_q },
	{ u"Archive chat"_q, u"Ctrl+E"_q },
	{ u"My profile / settings"_q, u"Ctrl+P / Ctrl+,"_q },
	{ u"Cancel, close"_q, u"Esc"_q },
	{ u"Hide window / quit"_q, u"Ctrl+W / Ctrl+Q"_q },
	{ u"This list"_q, u"Ctrl+/ or F1"_q },
})
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	_done->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

int ShortcutsBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top + int(_rows.size()) * 30 + 16;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

void ShortcutsBox::paintContent(QPainter &p, QRect panel) {
	const auto left = panel.x() + st::forwardPadding.left();
	const auto right = panel.right() + 1 - st::forwardPadding.right();
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto top = _listTop + i * 30;
		const auto baseline = top + (30 - st::normalFont->height) / 2 + st::normalFont->ascent;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		const auto keys = _rows[i].second;
		p.drawText(right - st::semiboldFont->width(keys), baseline, keys);
		p.setFont(st::normalFont);
		p.setPen(st::windowBoldFg);
		p.drawText(left, baseline, _rows[i].first);
	}
}

// ---- PrivacyBox

PrivacyBox::PrivacyBox(QWidget *parent, not_null<Bridge::Core*> core, Fn<void()> showBlocked)
: LayerPanel(parent, u"Privacy"_q)
, _core(core)
, _showBlocked(std::move(showBlocked))
, _rows({
	{ u"last"_q, u"Last seen"_q },
	{ u"online"_q, u"Online"_q },
	{ u"profile"_q, u"Profile photo"_q },
	{ u"status"_q, u"About"_q },
	{ u"groupadd"_q, u"Who can add me to groups"_q },
	{ u"readreceipts"_q, u"Read receipts"_q },
	{ u"timer"_q, u"Default message timer"_q },
	{ QString(), u"Blocked users"_q },
})
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_core->privacy() | rpl::on_next([=](std::map<QString, QString> values) {
		_loaded = true;
		const auto timer = _values[u"timer"_q];
		_values = std::move(values);
		if (!timer.isEmpty()) {
			_values[u"timer"_q] = timer;
		}
		update();
	}, lifetime());
	_done->setClickedCallback([=] { close(); });
	_core->fetchPrivacy();
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

int PrivacyBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top + int(_rows.size()) * kRowHeight + 16;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

QString PrivacyBox::valueText(const Row &row) const {
	if (row.category.isEmpty()) {
		const auto count = _core->blocklist().size();
		return count ? QString::number(count) : u"None"_q;
	}
	const auto i = _values.find(row.category);
	if (row.category == u"timer"_q) {
		return (i == _values.end()) ? QString() : Ui::Telezap::TtlText(i->second.toInt());
	}
	if (i == _values.end()) {
		return _loaded ? QString() : u"…"_q;
	}
	if (row.category == u"readreceipts"_q) {
		return (i->second == u"all"_q) ? u"On"_q : u"Off"_q;
	}
	return ValueName(i->second);
}

void PrivacyBox::paintContent(QPainter &p, QRect panel) {
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto top = _listTop + i * kRowHeight;
		if (i == _over) {
			p.fillRect(panel.x(), top, panel.width(), kRowHeight, st::windowBgOver);
		}
		const auto left = panel.x() + st::forwardPadding.left();
		const auto right = panel.right() + 1 - st::forwardPadding.right();
		const auto value = valueText(_rows[i]);
		p.setFont(st::normalFont);
		p.setPen(st::windowActiveTextFg);
		const auto valueWidth = st::normalFont->width(value);
		p.drawText(right - valueWidth, top + (kRowHeight - st::normalFont->height) / 2 + st::normalFont->ascent, value);
		p.setPen(st::windowBoldFg);
		p.drawText(
			left,
			top + (kRowHeight - st::normalFont->height) / 2 + st::normalFont->ascent,
			st::normalFont->elided(_rows[i].title, right - valueWidth - 12 - left));
	}
}

int PrivacyBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / kRowHeight;
	return (index < int(_rows.size())) ? index : -1;
}

void PrivacyBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void PrivacyBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void PrivacyBox::mousePressEvent(QMouseEvent *e) {
	const auto index = rowAt(e->pos());
	if (index < 0) {
		LayerPanel::mousePressEvent(e);
	} else {
		choose(index);
	}
}

void PrivacyBox::choose(int index) {
	const auto &row = _rows[index];
	if (row.category.isEmpty()) {
		if (const auto show = _showBlocked) {
			close();
			show();
		}
		return;
	}
	const auto category = row.category;
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto current = _values.contains(category) ? _values.at(category) : QString();
	const auto add = [&](const QString &text, const QString &value) {
		const auto mark = (value == current) ? u"  ✓"_q : QString();
		_menu->addAction(text + mark, [=] {
			if (category == u"timer"_q) {
				_core->setDefaultTimer(value.toInt());
				_values[category] = value;
				update();
			} else {
				_core->setPrivacy(category, value);
			}
		});
	};
	if (category == u"timer"_q) {
		for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
			add(Ui::Telezap::TtlText(secs), QString::number(secs));
		}
	} else if (category == u"online"_q) {
		add(u"Everybody"_q, u"all"_q);
		add(u"Same as last seen"_q, u"match_last_seen"_q);
	} else if (category == u"readreceipts"_q) {
		add(u"On"_q, u"all"_q);
		add(u"Off"_q, u"none"_q);
	} else {
		add(u"Everybody"_q, u"all"_q);
		add(u"My contacts"_q, u"contacts"_q);
		if (category != u"groupadd"_q) {
			add(u"Nobody"_q, u"none"_q);
		}
	}
	_menu->popup(QCursor::pos());
}

} // namespace Window
