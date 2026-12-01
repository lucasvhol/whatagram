// SPDX-License-Identifier: GPL-3.0-or-later
//
// Our account (tdesktop's Settings > My Account and Privacy): name, About
// and photo, with Log out; and who sees what.
#pragma once

#include "window/group_boxes.h"
#include "base/unique_qptr.h"

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Window {

void ConfirmLogout(QWidget *parent, not_null<Bridge::Core*> core);

class ProfileBox final : public LayerPanel {
public:
	ProfileBox(QWidget *parent, not_null<Bridge::Core*> core);

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	[[nodiscard]] int preferredWidth() const override;
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	[[nodiscard]] QRect photoRect() const;
	[[nodiscard]] bool hasUnsavedChanges() const;
	void save();

	const not_null<Bridge::Core*> _core;
	QString _jid;
	QString _name;
	QString _about;
	bool _loaded = false;
	bool _photoOver = false;
	object_ptr<Ui::InputField> _nameField;
	object_ptr<Ui::InputField> _aboutField;
	object_ptr<Ui::RoundButton> _save;
	object_ptr<Ui::RoundButton> _cancel;
	base::unique_qptr<Ui::PopupMenu> _menu;
	int _photoTop = 0;
	int _dividerTop = 0;
	int _nameLabelTop = 0;
	int _aboutLabelTop = 0;
};

// The keyboard shortcuts, as a cheat sheet.
class ShortcutsBox final : public LayerPanel {
public:
	explicit ShortcutsBox(QWidget *parent);

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;

	std::vector<std::pair<QString, QString>> _rows;
	object_ptr<Ui::RoundButton> _done;
	int _listTop = 0;
};

} // namespace Window
