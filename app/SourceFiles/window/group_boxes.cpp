// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/group_boxes.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "window/confirm_box.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/style_layers.h"
#include "window/feedback.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QClipboard>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTextEdit>
#include <QtGui/QGuiApplication>
#include <QtCore/QBuffer>
#include <QtGui/QImageReader>
#include <QtGui/QtEvents>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

// tdesktop's box: room above the buttons, and under them.
constexpr auto kButtonsSkip = 22;
constexpr auto kButtonsBottom = 10;
constexpr auto kFieldSkip = 8;

// Matches tz_core::account::group_setting.
constexpr auto kLocked = 1;
constexpr auto kAnnounce = 2;
constexpr auto kApproval = 4;
constexpr auto kAllAdd = 8;

} // namespace

QByteArray ChooseSquarePhoto(QWidget *parent) {
	const auto path = QFileDialog::getOpenFileName(
		parent,
		u"Choose a photo"_q,
		QString(),
		u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
	if (path.isEmpty()) {
		return QByteArray();
	}
	auto reader = QImageReader(path);
	reader.setAutoTransform(true);
	auto image = reader.read();
	if (image.isNull()) {
		ShowFeedbackToast(parent, u"Could not open that image."_q, FeedbackCategory::Storage, FeedbackSeverity::Warning);
		return QByteArray();
	}
	const auto side = std::min(image.width(), image.height());
	image = image.copy((image.width() - side) / 2, (image.height() - side) / 2, side, side)
		.scaled(640, 640, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
		.convertToFormat(QImage::Format_RGB32);
	auto jpeg = QByteArray();
	auto buffer = QBuffer(&jpeg);
	buffer.open(QIODevice::WriteOnly);
	image.save(&buffer, "JPG", 87);
	return jpeg;
}

LayerPanel::LayerPanel(QWidget *parent, const QString &title)
: RpWidget(parent)
, _title(title)
, _closeButton(this, st::infoBoxClose) {
	_closeButton->setAccessibleName(u"Close"_q);
	_closeButton->setClickedCallback([=] { close(); });
	setGeometry(parent->rect());
}

void LayerPanel::setCloseShown(bool shown) {
	_closeButton->setVisible(shown);
}

int LayerPanel::BottomSkip() {
	return st::forwardRadius;
}

int LayerPanel::placeButtons(
		int left,
		int top,
		int width,
		const std::vector<Ui::RoundButton*> &buttons,
		Ui::RoundButton *apart) {
	auto height = 0;
	auto right = left + width + st::forwardPadding.right() - 10;
	for (const auto button : buttons) {
		right -= button->width();
		button->moveToLeft(right, top + kButtonsSkip);
		height = std::max(height, button->height());
	}
	if (apart) {
		apart->moveToLeft(left - st::forwardPadding.left() + 10, top + kButtonsSkip);
		height = std::max(height, apart->height());
	}
	return kButtonsSkip + height + kButtonsBottom;
}

int LayerPanel::preferredWidth() const {
	return st::forwardWidth;
}

int LayerPanel::titleHeight() const {
	return st::forwardTitleHeight;
}

void LayerPanel::setTitle(const QString &title) {
	if (_title != title) {
		_title = title;
		update();
	}
}

int LayerPanel::innerWidth() const {
	return std::min(preferredWidth(), width() - 2 * st::forwardMargin)
		- st::forwardPadding.left()
		- st::forwardPadding.right();
}

QRect LayerPanel::panelRect() const {
	const auto w = std::min(preferredWidth(), width() - 2 * st::forwardMargin);
	const auto h = std::min(titleHeight() + _contentHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void LayerPanel::relayout() {
	// The height depends on the width (wrapping fields), and the panel's
	// corner on the height: measure, then place.
	_contentHeight = layoutContent(0, 0, innerWidth());
	const auto panel = panelRect();
	_contentHeight = layoutContent(
		panel.x() + st::forwardPadding.left(),
		panel.y() + titleHeight(),
		innerWidth());
	_closeButton->moveToLeft(
		panel.right() + 1 - _closeButton->width(),
		panel.y() + (titleHeight() - _closeButton->height()) / 2);
	update();
}

void LayerPanel::resizeEvent(QResizeEvent *e) {
	relayout();
}

void LayerPanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	const auto headerHeight = titleHeight();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, headerHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	const auto titleRight = _closeButton->isHidden() ? st::forwardPadding.right() : _closeButton->width();
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (headerHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		st::forwardTitleFont->elided(_title, std::max(panel.width() - st::forwardPadding.left() - titleRight, 0)));
	paintContent(p, panel);
}

void LayerPanel::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void LayerPanel::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void LayerPanel::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

// ---- InputBox

InputBox::InputBox(
	QWidget *parent,
	const QString &title,
	const QString &placeholder,
	const QString &initial,
	const QString &confirm,
	Fn<void(QString)> submitted)
: LayerPanel(parent, title)
, _submitted(std::move(submitted))
, _field(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(placeholder), initial)
, _confirm(this, rpl::single(confirm), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	_field->submits() | rpl::on_next([=] { submit(); }, lifetime());
	_field->cancelled() | rpl::on_next([=] { close(); }, lifetime());
	_confirm->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_field->setFocus();
	_field->selectAll();
}

int InputBox::layoutContent(int left, int top, int width) {
	_field->resizeToWidth(width);
	_field->moveToLeft(left, top + kFieldSkip);
	const auto fields = kFieldSkip + _field->height();
	return fields + placeButtons(left, top + fields, width, { _confirm.data(), _cancel.data() });
}

void InputBox::submit() {
	const auto text = _field->getLastText().trimmed();
	if (text.isEmpty()) {
		_field->showError();
		return;
	}
	const auto callback = _submitted;
	close();
	if (callback) {
		callback(text);
	}
}

// ---- ChannelBox

ChannelBox::ChannelBox(
	QWidget *parent,
	const QString &title,
	const QString &name,
	const QString &description,
	const QString &confirm,
	Fn<void(QString, QString)> submitted)
: LayerPanel(parent, title)
, _submitted(std::move(submitted))
, _name(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Channel name"_q), name)
, _description(this, st::pollBoxField, Ui::InputField::Mode::MultiLine, rpl::single(u"Description (optional)"_q), description)
, _confirm(this, rpl::single(confirm), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	_name->submits() | rpl::on_next([=] { _description->setFocus(); }, lifetime());
	_name->cancelled() | rpl::on_next([=] { close(); }, lifetime());
	_description->heightChanges() | rpl::on_next([=] { relayout(); }, lifetime());
	_confirm->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_name->setFocus();
	_name->selectAll();
}

int ChannelBox::layoutContent(int left, int top, int width) {
	_name->resizeToWidth(width);
	_name->moveToLeft(left, top + kFieldSkip);
	_description->resizeToWidth(width);
	_description->moveToLeft(left, _name->y() + _name->height() + kFieldSkip);
	const auto fields = kFieldSkip + _name->height() + kFieldSkip + _description->height();
	return fields + placeButtons(left, top + fields, width, { _confirm.data(), _cancel.data() });
}

void ChannelBox::submit() {
	const auto name = _name->getLastText().trimmed();
	if (name.isEmpty()) {
		_name->showError();
		return;
	}
	const auto description = _description->getLastText().trimmed();
	const auto callback = _submitted;
	close();
	if (callback) {
		callback(name, description);
	}
}

// ---- ContactBox

ContactBox::ContactBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &jid,
	const QString &suggested)
: LayerPanel(parent, core->contactSaved(jid) ? u"Edit contact"_q : u"New contact"_q)
, _core(core)
, _jid(jid)
, _saved(core->contactSaved(jid))
, _first(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"First name"_q))
, _last(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Last name (optional)"_q))
, _onPhone(this, u"Also save it on my phone"_q, true)
, _confirm(this, rpl::single(u"Save"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	auto [full, first] = _core->contactSavedNames(jid);
	if (!_saved) {
		full = suggested.trimmed();
	}
	if (full.isEmpty()) {
		full = first;
	}
	if (first.isEmpty() || !full.startsWith(first)) {
		first = full.section(u' ', 0, 0);
	}
	_first->setText(first);
	_last->setText(full.mid(first.size()).trimmed());
	_first->submits() | rpl::on_next([=] { _last->setFocus(); }, lifetime());
	_last->submits() | rpl::on_next([=] { submit(); }, lifetime());
	_first->cancelled() | rpl::on_next([=] { close(); }, lifetime());
	_last->cancelled() | rpl::on_next([=] { close(); }, lifetime());
	_confirm->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	if (_saved) {
		_remove.create(this, rpl::single(u"Delete"_q), st::attentionBoxButton);
		_remove->setClickedCallback([=] { remove(); });
	}
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_first->setFocus();
	_first->selectAll();
}

int ContactBox::layoutContent(int left, int top, int width) {
	auto y = top + kFieldSkip;
	for (const auto field : { _first.data(), _last.data() }) {
		field->resizeToWidth(width);
		field->moveToLeft(left, y);
		y += field->height() + kFieldSkip;
	}
	y += kFieldSkip;
	_onPhone->moveToLeft(left, y);
	y += _onPhone->heightNoMargins();
	y += placeButtons(left, y, width, { _confirm.data(), _cancel.data() }, _remove.data());
	return y - top;
}

void ContactBox::submit() {
	const auto first = _first->getLastText().trimmed();
	if (first.isEmpty()) {
		_first->showError();
		return;
	}
	const auto full = (first + u' ' + _last->getLastText().trimmed()).trimmed();
	_core->saveContact(_jid, full, first, _onPhone->checked());
	close();
}

void ContactBox::remove() {
	const auto core = _core;
	const auto jid = _jid;
	const auto parent = parentWidget();
	close();
	Ui::CreateChild<ConfirmBox>(
		parent,
		u"Delete contact"_q,
		u"Delete %1 from your WhatsApp contacts? The chat stays."_q.arg(core->chatTitle(jid)),
		u"Delete"_q,
		[=] { core->saveContact(jid, QString(), QString(), true); });
}

// ---- EditGroupBox

EditGroupBox::EditGroupBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	const QString &name,
	const QString &description,
	int settings,
	bool admin)
: LayerPanel(parent, u"Edit group"_q)
, _core(core)
, _chat(chat)
, _name(name)
, _description(description)
, _settings(settings)
, _nameField(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Group name"_q), name)
, _descriptionField(
	this,
	st::groupDescriptionField,
	Ui::InputField::Mode::MultiLine,
	rpl::single(u"Description (optional)"_q),
	description)
, _save(this, rpl::single(u"Save"_q), st::defaultBoxButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
	_nameField->setMaxLength(100);
	_descriptionField->setMaxLength(2048);
	if (admin) {
		// WhatsApp's group permissions, as on and off switches.
		for (const auto &[bit, text, on] : {
			std::tuple{ kAnnounce, u"Only admins can send messages"_q, (settings & kAnnounce) != 0 },
			std::tuple{ kLocked, u"Only admins can edit group info"_q, (settings & kLocked) != 0 },
			std::tuple{ kAllAdd, u"All members can add others"_q, (settings & kAllAdd) != 0 },
			std::tuple{ kApproval, u"Approve new members"_q, (settings & kApproval) != 0 },
		}) {
			_toggles.push_back({ bit, object_ptr<Ui::Checkbox>(this, text, on) });
			_toggles.back().second->show();
		}
	}
	_nameField->submits() | rpl::on_next([=] { _descriptionField->setFocus(); }, lifetime());
	_descriptionField->heightChanges() | rpl::on_next([=] { relayout(); }, lifetime());
	_save->setClickedCallback([=] { save(); });
	_cancel->setClickedCallback([=] { close(); });
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	// The description grows with its text (once laid out and shown).
	_descriptionField->setMinHeight(st::groupDescriptionField.heightMin);
	_descriptionField->setMaxHeight(st::groupDescriptionField.heightMax);
	_descriptionField->forceProcessContentsChanges();
	relayout();
	_descriptionField->setCursorPosition(0);
	_descriptionField->rawTextEdit()->verticalScrollBar()->setValue(0);
	_nameField->setFocus();
}

int EditGroupBox::layoutContent(int left, int top, int width) {
	auto y = top + kFieldSkip;
	_nameField->resizeToWidth(width);
	_nameField->moveToLeft(left, y);
	y += _nameField->height() + kFieldSkip;
	_descriptionField->resizeToWidth(width);
	_descriptionField->moveToLeft(left, y);
	y += _descriptionField->height() + kFieldSkip;
	if (!_toggles.empty()) {
		_settingsTop = y;
		y += st::settingsSectionHeight + 4;
		for (const auto &[bit, toggle] : _toggles) {
			toggle->moveToLeft(left, y);
			y += toggle->heightNoMargins() + 2 * kFieldSkip;
		}
	}
	y -= kFieldSkip;
	y += placeButtons(left, y, width, { _save.data(), _cancel.data() });
	return y - top;
}

void EditGroupBox::paintContent(QPainter &p, QRect panel) {
	if (_toggles.empty()) {
		return;
	}
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		_settingsTop + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
		u"Permissions"_q);
}

void EditGroupBox::save() {
	const auto name = _nameField->getLastText().trimmed();
	if (name.isEmpty()) {
		_nameField->showError();
		return;
	}
	const auto description = _descriptionField->getLastText().trimmed();
	if (name != _name) {
		_core->setGroupSubject(_chat, name);
	}
	if (description != _description.trimmed()) {
		_core->setGroupDescription(_chat, description);
	}
	for (const auto &[bit, toggle] : _toggles) {
		if (toggle->checked() != ((_settings & bit) != 0)) {
			_core->setGroupSetting(_chat, bit, toggle->checked());
		}
	}
	close();
}

// ---- InviteLinkBox

InviteLinkBox::InviteLinkBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	bool admin)
: LayerPanel(parent, u"Invite link"_q)
, _core(core)
, _chat(chat)
, _copy(this, rpl::single(u"Copy link"_q), st::defaultBoxButton)
, _reset(this, rpl::single(u"Reset link"_q), st::attentionBoxButton) {
	_reset->setVisible(admin);
	_copy->setDisabled(true);
	_copy->setClickedCallback([=] {
		if (!_link.isEmpty()) {
			QGuiApplication::clipboard()->setText(_link);
			ShowFeedbackToast(parentWidget(), u"Link copied to clipboard."_q, FeedbackCategory::Clipboard);
			close();
		}
	});
	_reset->setClickedCallback([=] {
		const auto parent = parentWidget();
		Ui::CreateChild<ConfirmBox>(
			parent,
			u"Reset link"_q,
			u"The current link will stop working. Anyone who has it will no longer be able to join."_q,
			u"Reset"_q,
			[=] {
				_link.clear();
				_copy->setDisabled(true);
				update();
				_core->groupInviteLink(_chat, true);
				raise();
			});
	});
	_core->inviteLinks() | rpl::on_next([=](Bridge::InviteLink link) {
		if (link.chat == _chat) {
			_link = link.link;
			_copy->setDisabled(false);
			update();
		}
	}, lifetime());
	_core->groupInviteLink(_chat, false);
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

int InviteLinkBox::layoutContent(int left, int top, int width) {
	auto y = top;
	_linkTop = y;
	y += st::normalFont->height * 2 + kFieldSkip;
	y += st::normalFont->height * 3; // the explanation
	y += placeButtons(left, y, width, { _copy.data() }, _reset.data());
	return y - top;
}

void InviteLinkBox::paintContent(QPainter &p, QRect panel) {
	const auto left = panel.x() + st::forwardPadding.left();
	const auto width = innerWidth();
	p.setFont(st::semiboldFont);
	p.setPen(_link.isEmpty() ? st::windowSubTextFg : st::windowActiveTextFg);
	p.drawText(
		QRect(left, _linkTop, width, st::normalFont->height * 2),
		Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWrapAnywhere,
		_link.isEmpty() ? u"Getting the link…"_q : _link);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(left, _linkTop + st::normalFont->height * 2 + kFieldSkip, width, st::normalFont->height * 3),
		Qt::TextWordWrap,
		u"Anyone with WhatsApp can follow this link to join this group. Only share it with people you trust."_q);
}

} // namespace Window
