// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/account_boxes.h"
#include "window/photo_view.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "window/confirm_box.h"
#include "window/settings_box.h"
#include "window/theme.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "window/feedback.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QShortcut>
#include <QtGui/QTextDocument>
#include <QtGui/QtEvents>

#include <array>

namespace Window {
namespace {

constexpr auto kNameLimit = 25;
constexpr auto kAboutLimit = 139;
constexpr auto kRowHeight = 52;
const auto kProfileUnavailable = u"Try again when connected."_q;

std::optional<QColor> ProfileActionForeground() {
	const auto standard = std::min(
		Theme::ContrastRatio(st::activeButtonFg->c, st::activeButtonBg->c),
		Theme::ContrastRatio(st::activeButtonFgOver->c, st::activeButtonBgOver->c));
	const auto alternative = st::windowBoldFg->c;
	const auto alternativeContrast = std::min(
		Theme::ContrastRatio(alternative, st::activeButtonBg->c),
		Theme::ContrastRatio(alternative, st::activeButtonBgOver->c));
	return (standard < 4.5 && alternativeContrast > standard)
		? std::optional(alternative)
		: std::nullopt;
}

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
		u"Log out of WhatsApp on this computer? Your chats stay on your phone. Whatagram deletes its copy of your chats, media and account data here (your settings stay), and you will need to link it again."_q,
		u"Log out"_q,
		[=] {
			core->logout();
			ShowFeedbackToast(parent, u"Logging out…"_q, FeedbackCategory::Connection);
		});
}

// ---- ProfileBox

ProfileBox::ProfileBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	Fn<void()> back)
: RpWidget(parent)
, _core(core)
, _backCallback(std::move(back))
, _back(this, st::settingsBack)
, _scroll(this)
, _body(_scroll->setOwnedWidget(object_ptr<Ui::RpWidget>(_scroll.data())))
, _avatar(_body.data(), st::profileAvatar)
, _camera(_body.data(), st::profileCamera)
, _nameField(_body.data(), st::profileField, Ui::InputField::Mode::SingleLine, rpl::single(u"Name"_q))
, _aboutField(_body.data(), st::profileField, Ui::InputField::Mode::SingleLine, rpl::single(u"Bio"_q))
, _nameLimit(_nameField.data(), st::defaultInputFieldLimit)
, _aboutLimit(_aboutField.data(), st::defaultInputFieldLimit)
, _status(this, st::defaultSubTextLabel)
, _save(this, rpl::single(u"Save"_q), st::profileSave)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	setFocusPolicy(Qt::StrongFocus);
	_back->setAccessibleName(u"Back to Settings"_q);
	_camera->setAccessibleName(u"Profile photo options"_q);
	_camera->setToolTip(u"Profile photo options"_q);
	_nameField->setAccessibleName(u"Name"_q);
	_aboutField->setAccessibleName(u"Bio"_q);
	_nameField->setMaxLength(kNameLimit);
	_aboutField->setMaxLength(kAboutLimit);
	_nameLimit->setAttribute(Qt::WA_TransparentForMouseEvents);
	_aboutLimit->setAttribute(Qt::WA_TransparentForMouseEvents);
	for (const auto button : std::array<Ui::AbstractButton*, 4>{
			_back.data(), _camera.data(), _cancel.data(), _save.data() }) {
		button->setFocusPolicy(Qt::StrongFocus);
	}
	_back->setClickedCallback([=] { requestBack(); });
	_cancel->setClickedCallback([=] { requestBack(); });
	_save->setClickedCallback([=] { save(); });
	_avatar->setClickedCallback([=] { showPhotoMenu(); });
	_camera->setClickedCallback([=] { showPhotoMenu(); });
	for (const auto key : { Qt::Key_Escape, Qt::Key_Back }) {
		const auto shortcut = new QShortcut(QKeySequence(key), this);
		shortcut->setContext(Qt::WidgetWithChildrenShortcut);
		connect(shortcut, &QShortcut::activated, this, [=] { requestBack(); });
	}
	for (const auto field : { _nameField.data(), _aboutField.data() }) {
		field->focusedChanges() | rpl::on_next([=](bool focused) {
			if (focused) {
				_scroll->scrollToWidget(field);
			}
		}, lifetime());
	}
	_camera->events() | rpl::on_next([=](not_null<QEvent*> event) {
		if (event->type() == QEvent::FocusIn) {
			_scroll->scrollToWidget(_avatar.data());
		}
	}, lifetime());
	_body->paintRequest() | rpl::on_next([=] { paintBody(); }, lifetime());
	_core->profile() | rpl::on_next([=](const Bridge::Profile &profile) {
		applyProfile(profile);
	}, lifetime());
	_core->profileUpdates() | rpl::on_next([=](const Bridge::ProfileUpdate &result) {
		finishUpdate(result);
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		if (jid == _profile.jid) {
			_body->update();
		}
	}, lifetime());
	style::PaletteChanged() | rpl::on_next([=] { refreshActions(); }, lifetime());
	_nameField->submits() | rpl::on_next([=] { _aboutField->setFocus(); }, lifetime());
	_aboutField->submits() | rpl::on_next([=] { save(); }, lifetime());
	_nameField->changes() | rpl::on_next([=] { refreshActions(); }, lifetime());
	_aboutField->changes() | rpl::on_next([=] { refreshActions(); }, lifetime());
	const auto cached = _core->cachedProfile();
	if (!cached.name.isEmpty()) {
		applyProfile(cached);
	}
	_loadFailed = !_core->fetchProfile();
	setGeometry(parent->rect());
	Ui::Whatagram::BindOverlayGeometry(this);
	layout();
	refreshActions();
	show();
	raise();
	setFocus();
}

QRect ProfileBox::panelRect() const {
	// My Account slides in from Settings, so under the Telegram style it
	// takes the Settings layer's place: same width, pinned at the same top
	// (Info::LayerWidget) instead of centered, or the card jumps when the
	// slide ends.
	const auto telegram = Ui::Whatagram::TelegramAnimationProfile();
	const auto wanted = telegram ? SettingsLayerWidth() : st::profileWidth;
	const auto w = std::max(0, std::min(wanted, width() - 2 * st::forwardMargin));
	const auto margin = telegram ? TelegramLayerTop(height()) : st::profileVerticalMargin;
	const auto h = std::max(0, std::min(
		st::forwardTitleHeight + _body->height() + st::profileFooterHeight,
		height() - 2 * margin));
	const auto top = telegram ? margin : (height() - h) / 2;
	return QRect((width() - w) / 2, top, w, h);
}

void ProfileBox::layout() {
	const auto padding = st::profilePadding;
	const auto w = panelRect().width();
	const auto innerWidth = std::max(w - padding.left() - padding.right(), 0);
	_avatar->moveToLeft((w - _avatar->width()) / 2, padding.top());
	_camera->moveToLeft(
		_avatar->x() + _avatar->width() - _camera->width() + st::profilePhotoOffset,
		_avatar->y() + _avatar->height() - _camera->height() + st::profilePhotoOffset);
	_dividerTop = padding.top() + st::profilePhotoSize + st::profileNameSkip
		+ st::profileNameFont->height + st::profilePhoneSkip + st::normalFont->height
		+ st::profileSectionSkip;

	_nameField->resizeToWidth(innerWidth);
	_nameField->moveToLeft(padding.left(), _dividerTop + st::lineWidth + st::profileFieldSkip);
	_aboutField->resizeToWidth(innerWidth);
	_aboutField->moveToLeft(padding.left(), _nameField->y() + _nameField->height() + st::profileFieldSkip);
	_body->resize(w, _aboutField->y() + _aboutField->height() + padding.bottom());
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	const auto footer = panel.bottom() + 1 - st::profileFooterHeight;
	_back->moveToLeft(panel.x(), panel.y());
	_scroll->setGeometry(panel.x(), top, w, std::max(footer - top, 0));

	const auto right = panel.right() + 1 - padding.right();
	_save->moveToLeft(right - _save->width(), footer + (st::profileFooterHeight - _save->height()) / 2);
	_cancel->moveToLeft(_save->x() - st::profileButtonSkip - _cancel->width(),
		footer + (st::profileFooterHeight - _cancel->height()) / 2);
	const auto statusLeft = panel.x() + padding.left();
	_status->resizeToWidth(std::max(_cancel->x() - st::profileButtonSkip - statusLeft, 0));
}

void ProfileBox::resizeEvent(QResizeEvent *e) {
	layout();
	refreshActions();
}

void ProfileBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	SettingsBox::PaintPageSurface(p, this, panel);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + _back->width(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"My Profile"_q);
	p.fillRect(
		panel.x(),
		panel.bottom() + 1 - st::profileFooterHeight,
		panel.width(),
		st::lineWidth,
		st::shadowFg);
}

void ProfileBox::paintBody() {
	auto p = QPainter(_body.data());
	const auto photo = _avatar->geometry();
	const auto name = _nameField->getLastText().trimmed();
	const auto displayName = name.isEmpty() ? _profile.name : name;
	Ui::Whatagram::PaintInitialsUserpic(
		p,
		photo.x(),
		photo.y(),
		st::profilePhotoSize,
		_profile.jid.isEmpty() ? u"me"_q : _profile.jid,
		displayName.isEmpty() ? u"Me"_q : displayName);
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto camera = QRectF(_camera->geometry());
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawEllipse(camera.adjusted(-st::lineWidth, -st::lineWidth, st::lineWidth, st::lineWidth));
		p.setBrush(_camera->isEnabled() ? st::activeButtonBg : st::windowSubTextFg);
		p.drawEllipse(camera);
	}

	const auto left = st::profilePadding.left();
	const auto w = std::max(_body->width() - left - st::profilePadding.right(), 0);
	const auto nameTop = photo.bottom() + 1 + st::profileNameSkip;
	p.setFont(st::profileNameFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, nameTop, w, st::profileNameFont->height),
		Qt::AlignHCenter | Qt::AlignTop,
		st::profileNameFont->elided(displayName, w));
	if (_profile.jid.endsWith(u"@s.whatsapp.net"_q)) {
		const auto phone = u'+' + _profile.jid.section(u'@', 0, 0).section(u':', 0, 0);
		const auto top = nameTop + st::profileNameFont->height + st::profilePhoneSkip;
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(QRect(left, top, w, st::normalFont->height),
			Qt::AlignHCenter | Qt::AlignTop | Qt::TextForceLeftToRight,
			st::normalFont->elided(phone, w));
	}
	p.fillRect(left, _dividerTop, w, st::lineWidth, st::shadowFg);
}

void ProfileBox::applyProfile(const Bridge::Profile &profile) {
	const auto apply = [&](Ui::InputField *field, QString &initial, const QString &old, const QString &value) {
		const auto draft = field->getLastText().trimmed();
		if (!_loaded || draft == initial) {
			if (field->getLastText() != value) {
				field->setText(value);
			}
			initial = field->getLastText().trimmed();
		} else if (old != value) {
			initial = value.trimmed();
		}
	};
	// Only the write result can advance the baseline for a field being saved.
	if (!_savingName) {
		apply(_nameField.data(), _initialName, _profile.name, profile.name);
	}
	if (!_savingAbout) {
		apply(_aboutField.data(), _initialAbout, _profile.about, profile.about);
	}
	_loaded = true;
	_profile = profile;
	refreshActions();
}

bool ProfileBox::hasUnsavedChanges() const {
	return _loaded && (_nameField->getLastText().trimmed() != _initialName
		|| _aboutField->getLastText().trimmed() != _initialAbout);
}

bool ProfileBox::saving() const {
	return _savingName || _savingAbout;
}

void ProfileBox::refreshActions() {
	const auto editable = _loaded && !saving();
	const auto busy = saving() || _updatingPhoto;
	const auto photoEnabled = editable && !_updatingPhoto && _profile.jid.contains(u'@');
	const auto canSave = editable && !_updatingPhoto && hasUnsavedChanges();
	_nameField->setEnabled(editable);
	_aboutField->setEnabled(editable);
	_avatar->setEnabled(photoEnabled);
	_camera->setEnabled(photoEnabled);
	_back->setEnabled(!busy);
	_cancel->setEnabled(!busy);
	_save->setEnabled(canSave);
	const auto actionForeground = ProfileActionForeground();
	_camera->setIconColorOverride(photoEnabled ? actionForeground : std::nullopt);
	_save->setBrushOverride(canSave ? std::nullopt : std::optional(QBrush(st::windowBgOver)));
	_save->setTextFgOverride(canSave ? actionForeground : std::optional(st::windowSubTextFg->c));

	const auto updateLimit = [](Ui::InputField *field, Ui::FlatLabel *label, int limit, int threshold) {
		const auto remaining = std::max(0, limit - (field->document()->characterCount() - 1));
		label->setVisible(remaining <= threshold);
		if (remaining <= threshold) {
			label->setText(QString::number(remaining));
			label->resizeToWidth(label->textMaxWidth());
			label->moveToRight(st::profileButtonSkip,
				field->st().textMargins.top() + field->st().style.font->ascent
					- label->st().style.font->ascent);
		}
	};
	updateLimit(_nameField.data(), _nameLimit.data(), kNameLimit, 5);
	updateLimit(_aboutField.data(), _aboutLimit.data(), kAboutLimit, 9);

	_status->setText(saving()
		? u"Saving\u2026"_q
		: _updatingPhoto
		? u"Updating photo\u2026"_q
		: !_loaded
		? (_loadFailed ? u"Profile unavailable"_q : u"Loading profile\u2026"_q)
		: QString());
	const auto panel = panelRect();
	_status->moveToLeft(
		panel.x() + st::profilePadding.left(),
		panel.bottom() + 1 - (st::profileFooterHeight + _status->height()) / 2);
	_body->update();
}

void ProfileBox::showPhotoMenu() {
	if (!_camera->isEnabled()) {
		return;
	}
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	const auto hasPhoto = !_core->pictureBytes(_profile.jid).isEmpty();
	if (hasPhoto) {
		_menu->addAction(u"View photo"_q, [=] {
			Ui::CreateChild<PhotoView>(parentWidget(), _core, _profile.jid, u"My photo"_q);
		}, &st::menuIconPhoto);
	}
	_menu->addAction(u"Set new photo"_q, [=] {
		const auto jpeg = ChooseSquarePhoto(parentWidget());
		if (!jpeg.isEmpty()) {
			updatePhoto(jpeg);
		}
	}, &st::menuIconPhotoSet);
	if (hasPhoto) {
		Ui::Menu::CreateAddActionCallback(_menu)({
			.text = u"Remove photo"_q,
			.handler = [=] { updatePhoto(QByteArray()); },
			.icon = &st::menuIconDeleteAttention,
			.isAttention = true,
		});
	}
	_menu->popup(_camera->mapToGlobal(QPoint(_camera->width(), _camera->height())));
}

void ProfileBox::updatePhoto(const QByteArray &jpeg) {
	if (!_camera->isEnabled()) {
		return;
	}
	_updatingPhoto = true;
	refreshActions();
	if (!_core->setProfilePhoto(jpeg)) {
		finishUpdate({ Bridge::ProfileField::Photo, QString(), kProfileUnavailable });
	}
}

void ProfileBox::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton && !panelRect().contains(e->pos())) {
		requestBack();
	}
}

void ProfileBox::requestBack() {
	if (_closing || saving() || _updatingPhoto || _discard) {
		return;
	}
	if (!hasUnsavedChanges()) {
		returnToSettings();
		return;
	}
	const auto focus = QPointer<QWidget>(focusWidget());
	_discard = Ui::CreateChild<ConfirmBox>(
		parentWidget(),
		u"Discard changes?"_q,
		u"You have unsaved changes to your profile. Discard them?"_q,
		u"Discard"_q,
		[=, weak = QPointer<ProfileBox>(this)] {
			if (weak) {
				returnToSettings();
			}
		});
	connect(_discard.data(), &QObject::destroyed, this, [=] {
		if (!_closing) {
			(focus ? focus.data() : this)->setFocus();
		}
	});
}

void ProfileBox::returnToSettings() {
	_closing = true;
	_backCallback();
}

void ProfileBox::save() {
	if (!_save->isEnabled()) {
		return;
	}
	const auto name = _nameField->getLastText().trimmed();
	const auto about = _aboutField->getLastText().trimmed();
	if (name.isEmpty()) {
		_nameField->showError();
		_scroll->scrollToWidget(_nameField.data());
		return;
	}
	_saveError.clear();
	_savingName = name != _initialName;
	_savingAbout = about != _initialAbout;
	refreshActions();
	if (_savingName && !_core->setProfileName(name)) {
		finishUpdate({ Bridge::ProfileField::Name, QString(), kProfileUnavailable });
	}
	if (_savingAbout && !_core->setAbout(about)) {
		finishUpdate({ Bridge::ProfileField::About, QString(), kProfileUnavailable });
	}
}

void ProfileBox::finishUpdate(const Bridge::ProfileUpdate &result) {
	using Field = Bridge::ProfileField;
	if (result.field == Field::Photo) {
		if (_updatingPhoto) {
			_updatingPhoto = false;
			refreshActions();
			ShowFeedbackToast(
				this,
				result.error.isEmpty() ? u"Profile photo updated."_q : u"Could not update your profile photo. %1"_q.arg(result.error),
				FeedbackCategory::Action,
				result.error.isEmpty() ? FeedbackSeverity::RoutineInfo : FeedbackSeverity::Warning);
		}
		return;
	}
	auto &pending = (result.field == Field::Name) ? _savingName : _savingAbout;
	if (!pending) {
		return;
	}
	pending = false;
	if (result.error.isEmpty()) {
		auto &initial = (result.field == Field::Name) ? _initialName : _initialAbout;
		initial = result.value;
	} else if (_saveError.isEmpty()) {
		_saveError = result.error;
	}
	refreshActions();
	if (saving()) {
		return;
	}
	if (_saveError.isEmpty()) {
		ShowFeedbackToast(this, u"Profile saved."_q);
		returnToSettings();
	} else {
		const auto nameChanged = _nameField->getLastText().trimmed() != _initialName;
		const auto aboutChanged = _aboutField->getLastText().trimmed() != _initialAbout;
		const auto message = (nameChanged && aboutChanged)
			? u"Could not save your profile. %1"_q
			: nameChanged ? u"Could not save your name. %1"_q : u"Could not save your bio. %1"_q;
		ShowFeedbackToast(
			this,
			message.arg(_saveError),
			FeedbackCategory::Action,
			FeedbackSeverity::Warning);
		setFocus();
	}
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
	Ui::Whatagram::FadeInLayer(this);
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
