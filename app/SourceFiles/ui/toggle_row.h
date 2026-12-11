// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/box_chrome.h"
#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

#include <QtCore/QString>

#include <rpl/event_stream.h>
#include <rpl/producer.h>

namespace Ui {

// A full-width clickable row with a title, optional wrapping description,
// and a right-aligned Whatagram toggle switch.
class ToggleRow final : public RpWidget {
public:
	ToggleRow(
		QWidget *parent,
		const QString &title,
		bool checked = false,
		const QString &description = {});

	[[nodiscard]] bool checked() const {
		return _checked;
	}
	void setChecked(bool checked, anim::type animated = anim::type::normal);

	void setTitle(const QString &title);
	void setDescription(const QString &description);

	[[nodiscard]] rpl::producer<bool> checkedChanges() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;

private:
	void toggle();
	[[nodiscard]] int textWidthFor(int totalWidth) const;

	QString _title;
	QString _description;
	bool _checked = false;
	bool _pressed = false;
	Ui::Animations::Simple _toggleAnim;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	rpl::event_stream<bool> _checkedChanges;
};

} // namespace Ui
