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
	// `slid`: it came in from Settings, and an arrow leads back there;
	// otherwise it stands on its own, with an X.
	ProfileBox(QWidget *parent, not_null<Bridge::Core*> core, Fn<void()> back, bool slid);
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
	const bool _slid = false;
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

// The keyboard shortcuts, as a cheat sheet: grouped by what they act on,
// each key drawn as a keycap. Two columns when the window is wide enough.
class ShortcutsBox final : public LayerPanel {
public:
	explicit ShortcutsBox(QWidget *parent);

	// One way to press a shortcut: its keys, in order ({ "Ctrl", "N" }).
	using Combo = std::vector<QString>;
	struct Shortcut {
		QString label;
		std::vector<Combo> combos; // alternatives, shown with "or"
		QString note; // muted, before the keys ("in an empty box")
	};
	struct Section {
		QString title;
		std::vector<Shortcut> items;
	};

private:
	int preferredWidth() const override;
	int layoutContent(int left, int top, int width) override;
	void paintContent(QPainter &p, QRect panel) override;
	[[nodiscard]] int columnHeight(const std::vector<Section> &column) const;
	void paintColumn(QPainter &p, const std::vector<Section> &column, int left, int top, int width) const;
	[[nodiscard]] int keysWidth(const Shortcut &shortcut) const;
	void paintKeys(QPainter &p, const Shortcut &shortcut, int right, int centerY) const;

	std::vector<std::vector<Section>> _columns;
	bool _twoColumns = true;
	int _listTop = 0;
	int _listLeft = 0;
	int _listWidth = 0;
};

} // namespace Window
