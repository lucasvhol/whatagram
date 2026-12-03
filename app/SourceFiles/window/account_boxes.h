// SPDX-License-Identifier: GPL-3.0-or-later
//
// Our account (tdesktop's Settings > My Account and Privacy): name, About
// and photo, with Log out; and who sees what.
#pragma once

#include "window/group_boxes.h"
#include "base/unique_qptr.h"

namespace Ui {
class ElasticScroll;
class FlatLabel;
class IconButton;
class PopupMenu;
} // namespace Ui

namespace Window {

void ConfirmLogout(QWidget *parent, not_null<Bridge::Core*> core);

class ConfirmBox;

class ProfileBox final : public Ui::RpWidget {
public:
	ProfileBox(QWidget *parent, not_null<Bridge::Core*> core, Fn<void()> back);
	[[nodiscard]] QRect panelRect() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	[[nodiscard]] bool hasUnsavedChanges() const;
	[[nodiscard]] bool saving() const;
	void layout();
	void paintBody();
	void applyProfile(const Bridge::Profile &profile);
	void refreshActions();
	void showPhotoMenu();
	void updatePhoto(const QByteArray &jpeg);
	void requestBack();
	void returnToSettings();
	void save();
	void finishUpdate(const Bridge::ProfileUpdate &result);

	const not_null<Bridge::Core*> _core;
	Fn<void()> _backCallback;
	Bridge::Profile _profile;
	QString _initialName;
	QString _initialAbout;
	bool _loaded = false;
	bool _loadFailed = false;
	bool _savingName = false;
	bool _savingAbout = false;
	bool _updatingPhoto = false;
	bool _closing = false;
	QString _saveError;
	QPointer<ConfirmBox> _discard;
	object_ptr<Ui::IconButton> _back;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<Ui::RpWidget> _body;
	object_ptr<Ui::IconButton> _avatar;
	object_ptr<Ui::IconButton> _camera;
	object_ptr<Ui::InputField> _nameField;
	object_ptr<Ui::InputField> _aboutField;
	object_ptr<Ui::FlatLabel> _nameLimit;
	object_ptr<Ui::FlatLabel> _aboutLimit;
	object_ptr<Ui::FlatLabel> _status;
	object_ptr<Ui::RoundButton> _save;
	object_ptr<Ui::RoundButton> _cancel;
	base::unique_qptr<Ui::PopupMenu> _menu;
	int _dividerTop = 0;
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
