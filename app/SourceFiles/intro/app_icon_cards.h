// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "settings/settings_preferences.h"
#include "ui/box_chrome.h"
#include "ui/rp_widget.h"

#include <QtGui/QIcon>

#include <array>

namespace Intro {

// The app's icons side by side, to pick one: a click, or the arrows and
// Space. The choice is the one of Settings > Appearance.
class AppIconCards final : public Ui::RpWidget {
public:
	explicit AppIconCards(QWidget *parent);

	// Where the card of `style` is (for tests).
	[[nodiscard]] QRect cardRect(Window::AppIconStyle style) const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;

private:
	struct Card {
		Window::AppIconStyle style = Window::AppIconStyle::Standard;
		QString label;
		QIcon icon;
	};

	[[nodiscard]] QRect cardRect(int index) const;
	[[nodiscard]] int indexAt(QPoint pos) const;
	[[nodiscard]] int currentIndex() const;
	void choose(int index);

	std::array<Card, 2> _cards;
	Ui::Whatagram::HoverAnimator<int> _hover;
	int _pressed = -1;
	int _focused = -1;
};

} // namespace Intro
