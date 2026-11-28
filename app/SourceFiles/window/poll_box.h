// SPDX-License-Identifier: GPL-3.0-or-later
//
// New poll (tdesktop's CreatePollBox, reduced): a question, 2 to 12
// options (a new empty one appears as the last is filled) and whether
// voters may pick several.
#pragma once

#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <vector>

namespace Ui {
class InputField;
class Checkbox;
class RoundButton;
} // namespace Ui

namespace Window {

struct NewPoll {
	QString question;
	QStringList options;
	bool multiple = false;
};

class PollBox final : public Ui::RpWidget {
public:
	explicit PollBox(QWidget *parent);

	[[nodiscard]] rpl::producer<NewPoll> created() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void addOption();
	void optionsChanged();
	void layout();
	void submit();
	void close();

	object_ptr<Ui::InputField> _question;
	std::vector<object_ptr<Ui::InputField>> _options;
	object_ptr<Ui::Checkbox> _multiple;
	object_ptr<Ui::RoundButton> _create;
	object_ptr<Ui::RoundButton> _cancel;
	int _contentHeight = 0;
	rpl::event_stream<NewPoll> _created;
};

} // namespace Window
