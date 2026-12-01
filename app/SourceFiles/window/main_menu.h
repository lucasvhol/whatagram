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
};

} // namespace Window
