// SPDX-License-Identifier: GPL-3.0-or-later
//
// A question with Cancel and a confirm button (tdesktop's ConfirmBox);
// destructive confirmations use the red attention style.
#pragma once

#include "ui/rp_widget.h"
#include "ui/text/text.h"
#include "base/object_ptr.h"

namespace Ui {
class RoundButton;
class Checkbox;
} // namespace Ui

namespace Window {

class ConfirmBox final : public Ui::RpWidget {
public:
	ConfirmBox(
		QWidget *parent,
		const QString &title,
		const QString &text,
		const QString &confirm,
		Fn<void()> confirmed,
		bool attention = true);
	// With a checkbox under the text; `confirmed` gets its state.
	ConfirmBox(
		QWidget *parent,
		const QString &title,
		const QString &text,
		const QString &checkbox,
		bool checked,
		const QString &confirm,
		Fn<void(bool checked)> confirmed,
		bool attention = true);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] int textWidth() const;
	[[nodiscard]] int checkboxHeight() const;
	void close();

	QString _title;
	Ui::Text::String _text;
	Fn<void()> _confirmed;
	Ui::Checkbox *_checkbox = nullptr;
	object_ptr<Ui::RoundButton> _confirm;
	object_ptr<Ui::RoundButton> _cancel;
};

} // namespace Window
