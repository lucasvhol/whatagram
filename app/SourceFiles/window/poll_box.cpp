// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/poll_box.h"

#include "ui/box_button.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "window/feedback.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_layers.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxOptions = 12;

} // namespace

PollBox::PollBox(QWidget *parent)
: LayerPanel(parent, u"New poll"_q)
, _question(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Ask a question"_q))
, _multiple(this, u"Allow multiple answers"_q, false)
, _create(Ui::Whatagram::MakeBoxButton(this, u"Create"_q, Ui::Whatagram::BoxButton::Main))
, _cancel(Ui::Whatagram::MakeBoxButton(this, u"Cancel"_q)) {
	addOption();
	addOption();
	_create->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	_question->submits() | rpl::on_next([=] { _options.front()->setFocus(); }, lifetime());
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_question->setFocus();
}

rpl::producer<NewPoll> PollBox::created() const {
	return _created.events();
}

void PollBox::addOption() {
	const auto index = int(_options.size());
	auto field = object_ptr<Ui::InputField>(
		this,
		st::pollBoxField,
		Ui::InputField::Mode::SingleLine,
		rpl::single(u"Option %1"_q.arg(index + 1)));
	field->show();
	field->changes() | rpl::on_next([=] { optionsChanged(); }, lifetime());
	field->submits() | rpl::on_next([=] {
		if (index + 1 < int(_options.size())) {
			_options[index + 1]->setFocus();
		} else {
			submit();
		}
	}, lifetime());
	_options.push_back(std::move(field));
	relayout();
}

void PollBox::optionsChanged() {
	// tdesktop: a new empty option appears once the last one is filled.
	if (!_options.back()->getLastText().trimmed().isEmpty() && int(_options.size()) < kMaxOptions) {
		addOption();
	}
}

void PollBox::submit() {
	auto poll = NewPoll{ .question = _question->getLastText().trimmed(), .multiple = _multiple->checked() };
	for (const auto &field : _options) {
		const auto text = field->getLastText().trimmed();
		if (!text.isEmpty() && !poll.options.contains(text)) {
			poll.options.push_back(text);
		}
	}
	if (poll.question.isEmpty()) {
		_question->showError();
		return;
	} else if (poll.options.size() < 2) {
		ShowFeedbackToast(parentWidget(), u"A poll needs at least two different options."_q, FeedbackCategory::Action, FeedbackSeverity::Warning);
		return;
	}
	close();
	_created.fire(std::move(poll));
}

int PollBox::layoutContent(int left, int top, int width) {
	const auto skip = 8;
	auto y = top + skip;
	const auto place = [&](Ui::InputField *field) {
		field->resizeToWidth(width);
		field->moveToLeft(left, y);
		y += field->height() + skip;
	};
	place(_question.data());
	_optionsTop = y;
	y += st::settingsSectionHeight;
	for (const auto &field : _options) {
		place(field.data());
	}
	y += skip;
	_multiple->moveToLeft(left, y);
	y += _multiple->heightNoMargins();
	y += placeButtons(left, y, width, { _create.data(), _cancel.data() });
	return y - top;
}

void PollBox::paintContent(QPainter &p, QRect panel) {
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		_optionsTop + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
		u"Options"_q);
}

} // namespace Window
