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
	};
	MainMenu(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		std::vector<Action> actions,
		Fn<void()> showProfile);

	void hideAnimated();

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	// Rows: -1 cover, 0..n-1 actions, n night mode, n+1 author, n+2 github.
	[[nodiscard]] int rowAt(QPoint point) const;
	[[nodiscard]] QRect rowRect(int row) const;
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
	Bridge::Profile _profile;
	Ui::Animations::Simple _shown;
	Ui::Animations::Simple _nightToggle;
	bool _hiding = false;
	bool _statusUnseen = false;
	Ui::Telezap::HoverAnimator<int> _hover;
	int _pressed = -2;
	Ui::Telezap::RowRipple<int> _ripple;
	Ui::SeasonalEffect *_seasonal = nullptr; // a child, gone with the menu
	// The cover as the seasonal layer's background, drawn once per change
	// (profile, photo, palette, size) instead of once per particle frame.
	QImage _coverCache;
	// Christmas options: snow over the whole side menu (then the layer
	// covers the panel, and _coverCache holds all of it while idle), and
	// snow-capped icons on the rows.
	bool _fullSnow = false;
	// Telegram animation style: the menu expands out of the ☰ corner like
	// Telegram's pop-up menus (lib_ui PanelAnimation) and fades out.
	[[nodiscard]] QImage renderPanel();
	std::unique_ptr<Ui::PanelAnimation> _expand;
	QImage _panelImage; // what fades out when closing
	bool _festiveIcons = false;
	[[nodiscard]] bool panelIdle() const;
	void paintPanel(QPainter &p);
};

} // namespace Window
