// SPDX-License-Identifier: GPL-3.0-or-later
//
// The chat list's categories as settings rows: a switch shows or hides
// each tab, and dragging a row by its handle reorders the tabs (Settings >
// Chat Categories and the first-run wizard).
#pragma once

#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "window/settings_box.h"

#include <map>

namespace Dialogs {

class CategoryEditor final : public Ui::RpWidget {
public:
	// `source` gives the categories as they are now (with the phone's lists).
	CategoryEditor(
		QWidget *parent,
		Fn<std::vector<Window::CategoryInfo>()> source,
		QMargins padding);

	void refresh();

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Row {
		Window::CategoryInfo info;
		// Shift while another row is dragged past it (animated).
		double shift = 0.;
		double shiftFrom = 0.;
		double shiftTo = 0.;
	};

	[[nodiscard]] int rowHeight() const;
	[[nodiscard]] int rowAt(int y) const;
	[[nodiscard]] QRect handleRect(int index) const;
	[[nodiscard]] int dropIndex() const;
	void updateShifts();
	void finishDrag();
	void toggle(int index);

	const Fn<std::vector<Window::CategoryInfo>()> _source;
	const QMargins _padding;
	std::vector<Row> _rows;
	std::map<QString, Ui::Animations::Simple> _toggles;
	Ui::Animations::Simple _shiftAnimation;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	int _pressed = -1;
	int _dragging = -1;
	int _dragStartY = 0;
	int _dragY = 0;
	bool _dragMoved = false;
	bool _pressedOnHandle = false;

};

} // namespace Dialogs
