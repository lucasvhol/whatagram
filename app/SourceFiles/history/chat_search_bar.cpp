// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/chat_search_bar.h"

#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kDebounceMs = 300;

} // namespace

ChatSearchBar::ChatSearchBar(QWidget *parent)
: RpWidget(parent)
, _field(this, st::chatSearchField, Ui::InputField::Mode::SingleLine, rpl::single(u"Search in this chat"_q))
, _up(this, st::chatSearchUp)
, _down(this, st::chatSearchDown)
, _close(this, st::chatSearchClose) {
	_debounce.setSingleShot(true);
	_debounce.callOnTimeout([=] {
		_queries.fire(_field->getLastText().trimmed());
	});
	_field->changes() | rpl::on_next([=] {
		_debounce.start(kDebounceMs);
	}, lifetime());
	// Enter: the next older match (tdesktop).
	_field->submits() | rpl::on_next([=] {
		if (_debounce.isActive()) {
			_debounce.stop();
			_queries.fire(_field->getLastText().trimmed());
		} else {
			step(1);
		}
	}, lifetime());
	_field->cancelled() | rpl::on_next([=] { _closes.fire({}); }, lifetime());
	_up->setClickedCallback([=] { step(1); });
	_down->setClickedCallback([=] { step(-1); });
	_close->setClickedCallback([=] { _closes.fire({}); });
	setResults({});
}

void ChatSearchBar::activate() {
	_field->setFocus();
	_field->selectAll();
}

void ChatSearchBar::showAnimated() {
	_shown = true;
	_targetGeometry = geometry();
	if (anim::Disabled()) {
		_shownAnimation.stop();
		show();
		raise();
		activate();
		return;
	}
	show();
	raise();
	const auto from = _shownAnimation.value(0.);
	_shownAnimation.start([=] {
		const auto t = _shownAnimation.value(1.);
		const auto offset = int(std::round((1. - t) * -height()));
		setGeometry(_targetGeometry.translated(0, offset));
		update();
	}, from, 1., 160, anim::easeOutCirc);
	activate();
}

void ChatSearchBar::hideAnimated() {
	_shown = false;
	if (isHidden()) {
		return;
	}
	if (anim::Disabled()) {
		_shownAnimation.stop();
		hide();
		return;
	}
	_targetGeometry = QRect(x(), 0, width(), height());
	const auto from = _shownAnimation.value(1.);
	_shownAnimation.start([=] {
		const auto t = _shownAnimation.value(0.);
		const auto offset = int(std::round((1. - t) * -height()));
		setGeometry(_targetGeometry.translated(0, offset));
		if (!_shownAnimation.animating() && !_shown) {
			hide();
			setGeometry(_targetGeometry);
		}
	}, from, 0., 140, anim::easeInCubic);
}

void ChatSearchBar::setQuery(const QString &query) {
	_field->setText(query);
	_debounce.stop();
	_queries.fire_copy(query);
}

void ChatSearchBar::setResults(std::vector<QString> ids) {
	_results = std::move(ids);
	_searched = !_field->getLastText().trimmed().isEmpty();
	_current = _results.empty() ? -1 : 0;
	_up->setDisabled(_results.size() < 2);
	_down->setDisabled(true);
	if (_current >= 0) {
		_jumps.fire_copy(_results[_current]);
	}
	update();
}

void ChatSearchBar::step(int delta) {
	if (_results.empty()) {
		return;
	}
	const auto next = std::clamp(_current + delta, 0, int(_results.size()) - 1);
	if (next == _current) {
		return;
	}
	_current = next;
	_up->setDisabled(_current + 1 >= int(_results.size()));
	_down->setDisabled(_current == 0);
	_jumps.fire_copy(_results[_current]);
	update();
}

rpl::producer<QString> ChatSearchBar::queries() const {
	return _queries.events();
}

rpl::producer<QString> ChatSearchBar::jumps() const {
	return _jumps.events();
}

rpl::producer<> ChatSearchBar::closes() const {
	return _closes.events();
}

void ChatSearchBar::resizeEvent(QResizeEvent *e) {
	const auto &padding = st::historyTopBarPadding;
	_close->moveToRight(st::historyTopBarRight, (height() - _close->height()) / 2);
	_down->moveToRight(st::historyTopBarRight + _close->width(), (height() - _down->height()) / 2);
	_up->moveToRight(st::historyTopBarRight + _close->width() + _down->width(), (height() - _up->height()) / 2);
	const auto counter = st::normalFont->width(u"000 of 000"_q) + 12;
	const auto fieldWidth = _up->x() - counter - padding.left();
	_field->resizeToWidth(std::max(fieldWidth, 50));
	_field->moveToLeft(padding.left(), (height() - _field->height()) / 2);
}

void ChatSearchBar::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	if (_searched && !_debounce.isActive()) {
		const auto text = _results.empty()
			? u"No results"_q
			: u"%1 of %2"_q.arg(_current + 1).arg(_results.size());
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto right = _up->x() - 6;
		p.drawText(
			right - st::normalFont->width(text),
			(height() - st::normalFont->height) / 2 + st::normalFont->ascent,
			text);
	}
}

void ChatSearchBar::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		_closes.fire({});
	}
}

} // namespace History
