// SPDX-License-Identifier: GPL-3.0-or-later
//
// Group boxes, as tdesktop's layers: a one-field InputBox (new group's
// name, join by link), EditGroupBox (name, description, admin settings)
// and InviteLinkBox (copy / reset the link).
#pragma once

#include "bridge/bridge.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <vector>

namespace Ui {
class InputField;
class Checkbox;
class IconButton;
class RoundButton;
} // namespace Ui

namespace Window {

// Asks for an image file; answers a centered 640 px square JPEG (empty if
// cancelled or unreadable), as WhatsApp's profile and group photos.
[[nodiscard]] QByteArray ChooseSquarePhoto(QWidget *parent);

// Every dialog's frame: a centered panel over a dimmed window, a title
// with a line under it and an X on its right. Esc or a click outside
// closes it too. Buttons under the content are for doing something (with
// Cancel beside them), never only for closing.
class LayerPanel : public Ui::RpWidget {
public:
	LayerPanel(QWidget *parent, const QString &title);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

	// Place the widgets for this panel width; returns the content height
	// (below the title). `left` and `top` are the panel's corner.
	virtual int layoutContent(int left, int top, int width) = 0;
	virtual void paintContent(QPainter &p, QRect panel) {
	}
	void relayout();
	void close();
	void setTitle(const QString &title);
	// Panels that draw their own header bring their own X.
	void setCloseShown(bool shown);
	// The buttons under the content: from the right, the main one first;
	// `apart` on the left. Returns the height they take.
	int placeButtons(
		int left,
		int top,
		int width,
		const std::vector<Ui::RoundButton*> &buttons,
		Ui::RoundButton *apart = nullptr);
	// Under content that has no buttons.
	[[nodiscard]] static int BottomSkip();
	[[nodiscard]] virtual int preferredWidth() const;
	[[nodiscard]] virtual int titleHeight() const;
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] int innerWidth() const;

private:
	QString _title;
	object_ptr<Ui::IconButton> _closeButton;
	int _contentHeight = 0;
};

class InputBox final : public LayerPanel {
public:
	InputBox(
		QWidget *parent,
		const QString &title,
		const QString &placeholder,
		const QString &initial,
		const QString &confirm,
		Fn<void(QString)> submitted);

private:
	int layoutContent(int left, int top, int width) override;
	void submit();

	Fn<void(QString)> _submitted;
	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::RoundButton> _confirm;
	object_ptr<Ui::RoundButton> _cancel;
};

// CH-02: a channel's name and description (new, or edited).
class ChannelBox final : public LayerPanel {
public:
	ChannelBox(
		QWidget *parent,
		const QString &title,
		const QString &name,
		const QString &description,
		const QString &confirm,
		Fn<void(QString name, QString description)> submitted);

private:
	int layoutContent(int left, int top, int width) override;
	void submit();

	Fn<void(QString, QString)> _submitted;
	object_ptr<Ui::InputField> _name;
	object_ptr<Ui::InputField> _description;
	object_ptr<Ui::RoundButton> _confirm;
	object_ptr<Ui::RoundButton> _cancel;
};

// Saving someone as a contact, or changing how they are saved.
class ContactBox final : public LayerPanel {
public:
	ContactBox(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &jid,
		const QString &suggested); // their own profile name

private:
	int layoutContent(int left, int top, int width) override;
	void submit();
	void remove();

	const not_null<Bridge::Core*> _core;
	const QString _jid;
	const bool _saved = false;
	object_ptr<Ui::InputField> _first;
	object_ptr<Ui::InputField> _last;
	object_ptr<Ui::Checkbox> _onPhone;
	object_ptr<Ui::RoundButton> _confirm;
	object_ptr<Ui::RoundButton> _cancel;
	object_ptr<Ui::RoundButton> _remove = { nullptr };
};

class EditGroupBox final : public LayerPanel {
public:
	EditGroupBox(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &chat,
		const QString &name,
		const QString &description,
		int settings,
		bool admin);

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	void save();

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	const QString _name;
	const QString _description;
	const int _settings = 0;
	object_ptr<Ui::InputField> _nameField;
	object_ptr<Ui::InputField> _descriptionField;
	std::vector<std::pair<int, object_ptr<Ui::Checkbox>>> _toggles;
	object_ptr<Ui::RoundButton> _save;
	object_ptr<Ui::RoundButton> _cancel;
	int _settingsTop = 0;
};

class InviteLinkBox final : public LayerPanel {
public:
	InviteLinkBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, bool admin);

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;

	const not_null<Bridge::Core*> _core;
	const QString _chat;
	QString _link;
	int _linkTop = 0;
	object_ptr<Ui::RoundButton> _copy;
	object_ptr<Ui::RoundButton> _reset;
};

} // namespace Window
