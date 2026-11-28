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

class ProfileBox final : public LayerPanel {
public:
	ProfileBox(QWidget *parent, not_null<Bridge::Core*> core);

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;

private:
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	[[nodiscard]] QRect photoRect() const;
	void save();
	void confirmLogout();

	const not_null<Bridge::Core*> _core;
	QString _jid;
	QString _name;
	QString _about;
	bool _loaded = false;
	object_ptr<Ui::InputField> _nameField;
	object_ptr<Ui::InputField> _aboutField;
	object_ptr<Ui::RoundButton> _logout;
	object_ptr<Ui::RoundButton> _save;
	object_ptr<Ui::RoundButton> _cancel;
	base::unique_qptr<Ui::PopupMenu> _menu;
	int _photoTop = 0;
};

class PrivacyBox final : public LayerPanel {
public:
	PrivacyBox(QWidget *parent, not_null<Bridge::Core*> core, Fn<void()> showBlocked);

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		QString category; // wire name; empty: not a setting
		QString title;
	};
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QString valueText(const Row &row) const;
	void choose(int index);

	const not_null<Bridge::Core*> _core;
	const Fn<void()> _showBlocked;
	std::vector<Row> _rows;
	std::map<QString, QString> _values;
	bool _loaded = false;
	object_ptr<Ui::RoundButton> _done;
	base::unique_qptr<Ui::PopupMenu> _menu;
	int _listTop = 0;
	int _over = -1;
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
