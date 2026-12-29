// SPDX-License-Identifier: GPL-3.0-or-later
//
// Every dialog's buttons: what it is for filled with the accent color (or
// with red, when something gets deleted), and the others in a quieter
// shape that still shows on any theme's box.
#pragma once

#include "base/object_ptr.h"

#include <vector>

namespace style {
struct RoundButton;
} // namespace style

namespace Ui {
class RoundButton;
} // namespace Ui

namespace Ui::Whatagram {

enum class BoxButton {
	Main,
	Danger, // the main one, of a box that deletes or leaves something
	Quiet, // Cancel, and whatever else the box offers
	QuietDanger, // the same, for deleting
};

// Its colors follow the theme. Disabled (by setDisabled or setEnabled), it
// looks it.
[[nodiscard]] object_ptr<Ui::RoundButton> MakeBoxButton(
	QWidget *parent,
	const QString &text,
	BoxButton type = BoxButton::Quiet);
[[nodiscard]] const style::RoundButton &BoxButtonStyle(BoxButton type);

// The buttons under a box's content: from the right, the main one first,
// and `apart` on the left. `left` and `width` are the content's. Returns
// the height they take, with the room above and under them.
int PlaceBoxButtons(
	int left,
	int top,
	int width,
	const std::vector<Ui::RoundButton*> &buttons,
	Ui::RoundButton *apart = nullptr);
[[nodiscard]] int BoxButtonsHeight();

} // namespace Ui::Whatagram
