// SPDX-License-Identifier: GPL-3.0-or-later
//
// tdesktop's main menu: a panel sliding in from the left over a dimmed
// window, our photo, name and number on top, then the actions, a night
// mode switch and the version at the bottom.
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/style/style_core_icon.h"

namespace Ui {
class PopupMenu;
class SeasonalEffect;
class PanelAnimation;
} // namespace Ui

namespace Window {

class MainMenu final : public Ui::RpWidget {
public:
	struct Action {
		QString text;
		const style::icon *icon = nullptr;
		Fn<void()> callback;
		bool status = false;
		int group = 0; // a line where it changes
		// Settings key (menu/show_<key>); empty: always shown.
		QString key;
		// Stable action id for the festive icon manifest (FestiveMenuIconName):
		// never the text or the row, which change with accounts, translations
		// and the user's customization. Defaults to `key`.
		QString id;
		// Resolved by the menu: the festive icon resource, or empty.
		QString festiveIcon;
	};
	MainMenu(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		std::vector<Action> actions,
		Fn<void()> showProfile);

	void hideAnimated();
	// Right-click on a row: hide that row, or open the menu's settings.
	void setCustomize(Fn<void(QString key)> hideItem, Fn<void()> customize);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;

private:
	// Rows scroll between the cover and the footer when they don't fit.
	[[nodiscard]] int rowsTop() const;
	[[nodiscard]] int rowsBottom() const;
	[[nodiscard]] int maxScroll() const;
	// Rows: -1 cover, 0..n-1 actions, n night mode, n+1 author, n+2 github.
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect rowRect(int row) const;
	// Below the first row's top, with the lines between groups.
	[[nodiscard]] int rowOffset(int row) const;
	[[nodiscard]] bool startsGroup(int row) const;
	[[nodiscard]] QRect footerRect(int index) const;
	[[nodiscard]] int panelWidth() const;
	[[nodiscard]] int panelLeft() const;
	void activate(int row);
	// The cover (photo, name, number), its left edge at `left`.
	void paintCover(QPainter &p, int left);
	void paintRows(QPainter &p, int left, int w, const style::margins &padding);
	// Phase 10G: the season's particles over the cover.
	void setupSeasonal();
	void updateSeasonalGeometry();

	const not_null<Bridge::Core*> _core;
	std::vector<Action> _actions;
	Fn<void()> _showProfile;
	Fn<void(QString)> _hideItem;
	Fn<void()> _customize;
	base::unique_qptr<Ui::PopupMenu> _contextMenu;
	Bridge::Profile _profile;
	Ui::Animations::Simple _shown;
	Ui::Animations::Simple _nightToggle;
	bool _hiding = false;
	bool _statusUnseen = false;
	Ui::Whatagram::HoverAnimator<int> _hover;
	int _pressed = -2;
	int _scroll = 0;
	Ui::Whatagram::RowRipple<int> _ripple;
	Ui::SeasonalEffect *_seasonal = nullptr; // a child, gone with the menu
	// The cover as the seasonal layer's background, drawn once per change
	// (profile, photo, palette, size) instead of once per particle frame.
	QImage _coverCache;
	// Snow (or the season's effect) over the whole side menu: then the
	// layer covers the panel, and _coverCache holds all of it while idle.
	bool _fullSnow = false;
	// Telegram animation style: tdesktop's main menu slide (layer_widget.cpp)
	// from a cached image of the panel.
	[[nodiscard]] QImage renderPanel();
	Ui::Animations::Simple _dim; // Telegram style: the background dim
	QImage _panelImage; // what slides while animating
	// Festive icons: the pack's resource for each row (in Action) and for
	// the night mode switch, resolved when the menu opens and again when
	// the theme or the seasonal preferences change; empty for standard.
	void refreshFestiveIcons();
	void paintRowIcon(QPainter &p, const style::icon &icon, const QString &festive, int x, int y, int outerw);
	QString _nightFestiveIcon;
	[[nodiscard]] bool panelIdle() const;
	void paintPanel(QPainter &p);
};

} // namespace Window
