// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/poll_box.h"

#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxOptions = 12;

} // namespace

PollBox::PollBox(QWidget *parent)
: RpWidget(parent)
, _question(this, st::pollBoxField, Ui::InputField::Mode::SingleLine, rpl::single(u"Ask a question"_q))
, _multiple(this, u"Allow multiple answers"_q, false)
, _create(this, rpl::single(u"Create"_q), st::defaultActiveButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultLightButton) {
	addOption();
	addOption();
	_create->setClickedCallback([=] { submit(); });
	_cancel->setClickedCallback([=] { close(); });
	_question->submits() | rpl::on_next([=] { _options.front()->setFocus(); }, lifetime());
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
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
	layout();
	update();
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
		Ui::Toast::Show(parentWidget(), u"A poll needs at least two different options."_q);
		return;
	}
	close();
	_created.fire(std::move(poll));
}

QRect PollBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto h = std::min(_contentHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void PollBox::layout() {
	const auto &padding = st::forwardPadding;
	// Fields take their height from their width: size them first.
	const auto fieldWidth = std::min(st::forwardWidth, width() - 2 * st::forwardMargin) - padding.left() - padding.right();
	_question->resizeToWidth(fieldWidth);
	for (const auto &field : _options) {
		field->resizeToWidth(fieldWidth);
	}
	auto y = st::forwardTitleHeight;
	const auto skip = 8;
	auto placed = std::vector<std::pair<QWidget*, int>>();
	placed.push_back({ _question.data(), y });
	y += _question->height() + skip + st::settingsSectionHeight;
	for (const auto &field : _options) {
		placed.push_back({ field.data(), y });
		y += field->height() + skip;
	}
	y += skip;
	placed.push_back({ _multiple.data(), y });
	y += _multiple->heightNoMargins() + 2 * skip;
	const auto buttonsTop = y;
	y += _create->height() + padding.bottom() + skip;
	_contentHeight = y;

	const auto panel = panelRect();
	const auto inner = panel.width() - padding.left() - padding.right();
	for (const auto &[widget, top] : placed) {
		if (const auto field = dynamic_cast<Ui::InputField*>(widget)) {
			field->resizeToWidth(inner);
		}
		const auto margins = (widget == _multiple.data()) ? _multiple->getMargins() : QMargins();
		widget->move(panel.x() + padding.left() - margins.left(), panel.y() + top - margins.top());
	}
	_create->moveToLeft(panel.right() + 1 - padding.right() - _create->width(), panel.y() + buttonsTop);
	_cancel->moveToLeft(_create->x() - 8 - _cancel->width(), panel.y() + buttonsTop);
}

void PollBox::resizeEvent(QResizeEvent *e) {
	layout();
}

void PollBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	const auto &padding = st::forwardPadding;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"New Poll"_q);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	const auto optionsTop = _options.front()->y() - st::settingsSectionHeight;
	p.drawText(
		panel.x() + padding.left(),
		optionsTop + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
		u"Options"_q);
}

void PollBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void PollBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void PollBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
