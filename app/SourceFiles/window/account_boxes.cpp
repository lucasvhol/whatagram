// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/account_boxes.h"
#include "window/photo_view.h"

#include "ui/fade.h"
#include "window/confirm_box.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "window/feedback.h"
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
#include <QtGui/QPainterPath>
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

void ConfirmLogout(QWidget *parent, not_null<Bridge::Core*> core) {
	Ui::CreateChild<ConfirmBox>(
		parent,
		u"Log out"_q,
		u"Log out of WhatsApp on this computer? Your chats stay on your phone; everything Whatagram stored here is deleted and you will need to link it again."_q,
		u"Log out"_q,
		[=] {
			core->logout();
			ShowFeedbackToast(parent, u"Logging out…"_q, FeedbackCategory::Connection);
			QTimer::singleShot(2500, qApp, [] {
				QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
				QCoreApplication::quit();
			});
		});
}

// ---- ProfileBox

ProfileBox::ProfileBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"My Profile"_q)
, _core(core)
, _nameField(this, st::defaultInputField, Ui::InputField::Mode::SingleLine, rpl::single(u"Your name"_q))
, _aboutField(this, st::defaultInputField, Ui::InputField::Mode::SingleLine, rpl::single(u"Bio"_q))
, _save(this, rpl::single(u"Save"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_nameField->setMaxLength(25);
	_aboutField->setMaxLength(139);
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		const auto first = !_loaded;
		_loaded = true;
		_jid = profile.jid;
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
	_nameField->changes() | rpl::on_next([=] { update(); }, lifetime());
	_aboutField->changes() | rpl::on_next([=] { update(); }, lifetime());
	_save->setClickedCallback([=] { save(); });
	_cancel->setClickedCallback([=] {
		if (hasUnsavedChanges()) {
			const auto parent = parentWidget();
			Ui::CreateChild<ConfirmBox>(
				parent,
				u"Discard changes?"_q,
				u"You have unsaved changes to your profile. Discard them?"_q,
				u"Discard"_q,
				[=] { close(); });
			return;
		}
		close();
	});
	_core->fetchProfile();
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	_nameField->setFocus();
}

int ProfileBox::preferredWidth() const {
	return std::min(420, width() - 2 * st::forwardMargin);
}

QRect ProfileBox::photoRect() const {
	const auto panel = panelRect();
	return QRect(panel.x() + (panel.width() - kPhotoSize) / 2, _photoTop, kPhotoSize, kPhotoSize);
}

int ProfileBox::layoutContent(int left, int top, int width) {
	auto y = top + 6;
	_photoTop = y;
	y += kPhotoSize + 10 + st::infoNameFont->height + 4 + st::normalFont->height + 16;
	_dividerTop = y;
	y += st::infoDividerHeight + 16;
	_nameLabelTop = y;
	y += st::semiboldFont->height + 4;
	_nameField->resizeToWidth(width);
	_nameField->moveToLeft(left, y);
	y += _nameField->height() + 6 + st::normalFont->height + 14;
	_aboutLabelTop = y;
	y += st::semiboldFont->height + 4;
	_aboutField->resizeToWidth(width);
	_aboutField->moveToLeft(left, y);
	y += _aboutField->height() + 6 + st::normalFont->height + 18;
	const auto right = left + width + st::forwardPadding.right();
	_save->moveToLeft(right - 10 - _save->width(), y);
	_cancel->moveToLeft(_save->x() - _cancel->width(), y);
	y += _save->height() + 10;
	return y - top;
}

void ProfileBox::paintContent(QPainter &p, QRect panel) {
	const auto photo = photoRect();
	const auto bytes = _jid.isEmpty() ? QByteArray() : _core->pictureBytes(_jid);
	auto avatar = QImage();
	if (!bytes.isEmpty()) {
		avatar.loadFromData(bytes);
	}
	if (!avatar.isNull()) {
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addEllipse(photo);
		p.save();
		p.setClipPath(path);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(photo, avatar, Ui::Telezap::CoverSourceRect(avatar.size(), photo.size()));
		p.restore();
	} else {
		Ui::Telezap::PaintInitialsUserpic(p, photo.x(), photo.y(), kPhotoSize, _jid.isEmpty() ? u"me"_q : _jid, _name);
	}
	if (_photoOver) {
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 95));
		p.drawEllipse(photo);
		p.setFont(st::semiboldFont);
		p.setPen(Qt::white);
		p.drawText(photo, Qt::AlignCenter, u"Edit"_q);
	}
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto badgeSize = 28;
		const auto badge = QRect(photo.right() - badgeSize + 2, photo.bottom() - badgeSize + 2, badgeSize, badgeSize);
		p.setPen(QPen(st::boxBg->c, 2.0));
		p.setBrush(st::activeButtonBg);
		p.drawEllipse(badge);
		const auto &cam = st::menuIconPhotoSet;
		cam.paint(p, badge.x() + (badge.width() - cam.width()) / 2, badge.y() + (badge.height() - cam.height()) / 2, panel.width(), st::activeButtonFg->c);
	}
	const auto shownName = _nameField->getLastText().trimmed().isEmpty()
		? (_name.isEmpty() ? u"Your Name"_q : _name)
		: _nameField->getLastText().trimmed();
	p.setFont(st::infoNameFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		QRect(panel.x() + st::forwardPadding.left(), photo.bottom() + 10, panel.width() - st::forwardPadding.left() - st::forwardPadding.right(), st::infoNameFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		st::infoNameFont->elided(shownName, panel.width() - 2 * st::forwardPadding.left()));
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto phone = _jid.isEmpty()
		? (_loaded ? QString() : u"Loading\u2026"_q)
		: Ui::Telezap::FallbackTitle(_jid);
	p.drawText(
		QRect(panel.x(), photo.bottom() + 10 + st::infoNameFont->height + 4, panel.width(), st::normalFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		phone);
	p.fillRect(
		panel.x() + st::forwardPadding.left(),
		_dividerTop + st::infoDividerHeight / 2,
		std::max(panel.width() - st::forwardPadding.left() - st::forwardPadding.right(), 0),
		st::lineWidth,
		st::menuSeparatorFg);

	const auto fieldLeft = panel.x() + st::forwardPadding.left();
	const auto fieldRight = panel.right() + 1 - st::forwardPadding.right();
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(fieldLeft, _nameLabelTop + st::semiboldFont->ascent, u"Name"_q);
	p.drawText(fieldLeft, _aboutLabelTop + st::semiboldFont->ascent, u"Bio"_q);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto nameCount = u"%1 / 25"_q.arg(_nameField->getLastText().size());
	const auto aboutCount = u"%1 / 139"_q.arg(_aboutField->getLastText().size());
	p.drawText(fieldRight - st::normalFont->width(nameCount), _nameLabelTop + st::normalFont->ascent, nameCount);
	p.drawText(fieldRight - st::normalFont->width(aboutCount), _aboutLabelTop + st::normalFont->ascent, aboutCount);
	p.drawText(
		fieldLeft,
		_nameField->y() + _nameField->height() + 6 + st::normalFont->ascent,
		u"Your display name on WhatsApp."_q);
	p.drawText(
		fieldLeft,
		_aboutField->y() + _aboutField->height() + 6 + st::normalFont->ascent,
		u"Write a few words about yourself."_q);
}

void ProfileBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = photoRect().contains(e->pos());
	if (_photoOver != over) {
		_photoOver = over;
		update();
	}
	setCursor(over ? style::cur_pointer : style::cur_default);
}

void ProfileBox::leaveEventHook(QEvent *e) {
	if (_photoOver) {
		_photoOver = false;
		update();
	}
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
			ShowFeedbackToast(window(), u"Updating your photo…"_q);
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

bool ProfileBox::hasUnsavedChanges() const {
	if (!_loaded) {
		return false;
	}
	return _nameField->getLastText().trimmed() != _name
		|| _aboutField->getLastText().trimmed() != _about;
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
	{ u"Mute or unmute chat"_q, u"Ctrl+Alt+M"_q },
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

} // namespace Window
