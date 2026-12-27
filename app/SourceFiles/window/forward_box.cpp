// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/forward_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/text_match.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/style_layers.h"
#include "styles/palette.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QSet>
#include <QtGui/QtEvents>

namespace Window {

class ForwardList final : public Ui::RpWidget {
public:
	ForwardList(QWidget *parent, std::vector<Bridge::Chat> chats, bool numbers, bool multi = false)
	: RpWidget(parent)
	, _all(std::move(chats))
	, _numbers(numbers)
	, _multi(multi) {
		setMouseTracking(true);
		setFilter(QString());
	}

	void setFilter(const QString &query) {
		// New chat: a typed phone number gets its own row on top.
		static const auto phone = QRegularExpression(u"^\\+?[\\d\\s\\-().]+$"_q);
		auto digits = query;
		digits.remove(QRegularExpression(u"\\D"_q));
		// ...and so does a WhatsApp username typed as @name (ID-02).
		static const auto username = QRegularExpression(u"^@[A-Za-z0-9._]{3,35}$"_q);
		const auto number = !_numbers
			? QString()
			: (phone.match(query.trimmed()).hasMatch() && digits.size() >= 7)
			? digits
			: username.match(query.trimmed()).hasMatch()
			? query.trimmed()
			: QString();
		if (_number != number) {
			_number = number;
			_numberStatus.clear();
		}
		const auto words = Ui::Whatagram::SearchWords(query);
		_shown.clear();
		for (const auto &chat : _all) {
			if (words.matches(Title(chat), chat.id)) {
				_shown.push_back(&chat);
			}
		}
		_hover.reset();
		_ripple.reset();
		_pressed = -1;
		resizeToWidth(width());
		update();
	}

	[[nodiscard]] rpl::producer<QString> chosen() const {
		return _chosen.events();
	}

	[[nodiscard]] rpl::producer<QString> numberChosen() const {
		return _numberChosen.events();
	}

	// Several: rows toggle; the picked ones, in picking order.
	[[nodiscard]] const QStringList &selected() const {
		return _selected;
	}
	[[nodiscard]] rpl::producer<> selectionChanges() const {
		return _selectionChanges.events();
	}
	void toggle(const QString &id) {
		if (_selected.contains(id)) {
			_selected.removeAll(id);
		} else {
			_selected.push_back(id);
		}
		_selectionChanges.fire({});
		update();
	}

	void setNumberStatus(const QString &status) {
		_numberStatus = status;
		update(0, 0, width(), st::forwardRowHeight);
	}

	// Enter in the search field picks the first match.
	void chooseFirst() {
		if (!_number.isEmpty() && _shown.empty()) {
			_numberChosen.fire_copy(_number);
		} else if (!_shown.empty()) {
			if (_multi) {
				toggle(_shown.front()->id);
			} else {
				_chosen.fire_copy(_shown.front()->id);
			}
		}
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return std::max(int(_shown.size()) + skip(), 1) * st::forwardRowHeight;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto clip = e->rect();
		p.fillRect(clip, st::boxBg);
		const auto h = st::forwardRowHeight;
		if (skip()) {
			paintNumber(p);
		} else if (_shown.empty()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect(), Qt::AlignCenter, _numbers ? u"No contacts found"_q : u"No chats found"_q);
			return;
		}
		const auto from = std::max(clip.top() / h - skip(), 0);
		const auto till = std::min(clip.bottom() / h + 1 - skip(), int(_shown.size()));
		for (auto i = from; i < till; ++i) {
			const auto &chat = *_shown[i];
			const auto row = i + skip();
			const auto top = row * h;
			p.fillRect(0, top, width(), h, anim::color(st::boxBg, st::windowBgOver, _hover.value(row)));
			_ripple.paint(p, row, 0, top, width());
			const auto size = st::forwardPhotoSize;
			const auto title = Title(chat);
			Ui::Whatagram::PaintInitialsUserpic(
				p,
				st::forwardPadding.left(),
				top + (h - size) / 2,
				size,
				chat.id,
				title);
			if (_multi && _selected.contains(chat.id)) {
				// tdesktop's PeerListBox: a check badge on the photo.
				auto hq = PainterHighQualityEnabler(p);
				const auto badge = size * 2 / 5;
				const auto bx = st::forwardPadding.left() + size - badge + 2;
				const auto by = top + (h - size) / 2 + size - badge + 2;
				p.setPen(QPen(st::boxBg, 2));
				p.setBrush(st::activeButtonBg);
				p.drawEllipse(bx, by, badge, badge);
				auto pen = QPen(st::activeButtonFg, 2);
				pen.setCapStyle(Qt::RoundCap);
				pen.setJoinStyle(Qt::RoundJoin);
				p.setPen(pen);
				p.setBrush(Qt::NoBrush);
				const auto c = QPointF(bx + badge / 2., by + badge / 2.);
				const auto u = badge / 10.;
				p.drawPolyline(QPolygonF({ c + QPointF(-2.5 * u, 0), c + QPointF(-0.7 * u, 1.8 * u), c + QPointF(2.6 * u, -1.8 * u) }));
			}
			const auto left = st::forwardPadding.left() + size + st::forwardPhotoSkip;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				left,
				top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				st::semiboldFont->elided(title, width() - left - st::forwardPadding.right()));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto index = indexAt(e->pos());
		if (_hover.current().value_or(-1) != index) {
			_hover.setOver((index >= 0) ? std::optional{ index } : std::nullopt, [=] { update(); });
			setCursor(index >= 0 ? style::cur_pointer : style::cur_default);
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (const auto index = indexAt(e->pos()); index >= 0) {
			_pressed = index;
			const auto h = st::forwardRowHeight;
			_ripple.start(index, QSize(width(), h), e->pos() - QPoint(0, index * h), [=] { update(); });
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		_ripple.stop();
		const auto pressed = std::exchange(_pressed, -1);
		if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == indexAt(e->pos())) {
			if (pressed < skip()) {
				_numberChosen.fire_copy(_number);
			} else if (_multi) {
				toggle(_shown[pressed - skip()]->id);
			} else {
				_chosen.fire_copy(_shown[pressed - skip()]->id);
			}
		}
	}

	void leaveEventHook(QEvent *e) override {
		_hover.clear([=] { update(); });
	}

private:
	static QString Title(const Bridge::Chat &chat) {
		return chat.title.isEmpty() ? Ui::Whatagram::FallbackTitle(chat.id) : chat.title;
	}

	int indexAt(QPoint point) const {
		const auto index = point.y() / st::forwardRowHeight;
		return (point.y() >= 0 && index < int(_shown.size()) + skip()) ? index : -1;
	}

	[[nodiscard]] int skip() const {
		return _number.isEmpty() ? 0 : 1;
	}

	// "Message +5511..." with a round plus, as Telegram's "Add contact".
	void paintNumber(QPainter &p) {
		const auto h = st::forwardRowHeight;
		p.fillRect(0, 0, width(), h, anim::color(st::boxBg, st::windowBgOver, _hover.value(0)));
		_ripple.paint(p, 0, 0, 0, width());
		const auto size = st::forwardPhotoSize;
		const auto left = st::forwardPadding.left();
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::activeButtonBg);
			p.drawEllipse(left, (h - size) / 2, size, size);
		}
		st::newChatNumberIcon.paint(
			p,
			left + (size - st::newChatNumberIcon.width()) / 2,
			(h - st::newChatNumberIcon.height()) / 2,
			width());
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto available = width() - textLeft - st::forwardPadding.right();
		const auto title = _number.startsWith(u'@')
			? (u"Message "_q + _number)
			: (u"Message +"_q + _number);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		if (_numberStatus.isEmpty()) {
			p.drawText(textLeft, (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, st::semiboldFont->elided(title, available));
		} else {
			const auto top = (h - st::semiboldFont->height - st::normalFont->height - 2) / 2;
			p.drawText(textLeft, top + st::semiboldFont->ascent, st::semiboldFont->elided(title, available));
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(textLeft, top + st::semiboldFont->height + 2 + st::normalFont->ascent, st::normalFont->elided(_numberStatus, available));
		}
	}

	const std::vector<Bridge::Chat> _all;
	const bool _numbers = false;
	const bool _multi = false;
	QStringList _selected;
	rpl::event_stream<> _selectionChanges;
	QString _number;
	QString _numberStatus;
	rpl::event_stream<QString> _numberChosen;
	std::vector<const Bridge::Chat*> _shown;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Whatagram::RowRipple<int> _ripple;
	int _pressed = -1;
	rpl::event_stream<QString> _chosen;
};

namespace {

// New chat: our saved contacts (WhatsApp's list); other numbers can be
// typed. People seen only in groups are not listed.
std::vector<Bridge::Chat> NewChatEntries(not_null<Bridge::Core*> core) {
	auto result = std::vector<Bridge::Chat>();
	for (const auto &contact : core->contacts()) {
		result.push_back({ .id = contact.jid, .title = contact.name });
	}
	const auto title = [](const Bridge::Chat &chat) {
		return chat.title.isEmpty() ? Ui::Whatagram::FallbackTitle(chat.id) : chat.title;
	};
	std::sort(result.begin(), result.end(), [&](const Bridge::Chat &a, const Bridge::Chat &b) {
		return title(a).localeAwareCompare(title(b)) < 0;
	});
	return result;
}

} // namespace

ForwardBox::ForwardBox(QWidget *parent, not_null<Bridge::Core*> core, Mode mode)
: RpWidget(parent)
, _mode(mode)
, _close(this, st::infoBoxClose)
, _search(
	this,
	st::forwardSearchField,
	Ui::InputField::Mode::SingleLine,
	rpl::single((mode == Mode::NewChat) ? u"Search contacts or type a number"_q : u"Search"_q))
, _scroll(this) {
	auto chats = std::vector<Bridge::Chat>();
	if (mode == Mode::NewChat) {
		chats = NewChatEntries(core);
	} else {
		chats = core->chats(false, 0, 100000);
		for (auto &chat : core->chats(true, 0, 100000)) {
			chats.push_back(std::move(chat));
		}
	}
	init(core, std::move(chats));
}

ForwardBox::ForwardBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &title,
	const QString &confirm,
	const QStringList &exclude)
: RpWidget(parent)
, _mode(Mode::Members)
, _title(title)
, _close(this, st::infoBoxClose)
, _search(this, st::forwardSearchField, Ui::InputField::Mode::SingleLine, rpl::single(u"Search contacts"_q))
, _scroll(this)
, _confirm(this, rpl::single(confirm), st::defaultBoxButton) {
	auto chats = NewChatEntries(core);
	chats.erase(ranges::remove_if(chats, [&](const Bridge::Chat &chat) {
		return exclude.contains(chat.id);
	}), chats.end());
	_confirm->setClickedCallback([=] {
		if (!_list->selected().isEmpty()) {
			const auto picked = _list->selected();
			close();
			_chosenMany.fire_copy(picked);
		}
	});
	init(core, std::move(chats));
	const auto enableConfirm = [=](bool enabled) {
		_confirm->setDisabled(!enabled);
		// The button has no disabled style of its own.
		_confirm->setTextFgOverride(enabled
			? std::optional<QColor>()
			: anim::color(st::boxBg, st::windowSubTextFg, 0.6));
	};
	enableConfirm(false);
	_list->selectionChanges() | rpl::on_next([=] {
		enableConfirm(!_list->selected().isEmpty());
		update();
	}, lifetime());
}

rpl::producer<QStringList> ForwardBox::chosenMany() const {
	return _chosenMany.events();
}

void ForwardBox::init(not_null<Bridge::Core*> core, std::vector<Bridge::Chat> chats) {
	const auto mode = _mode;
	_close->setAccessibleName(u"Close"_q);
	_close->setClickedCallback([=] { close(); });
	_list = _scroll->setOwnedWidget(object_ptr<ForwardList>(
		_scroll.data(),
		std::move(chats),
		mode == Mode::NewChat,
		mode == Mode::Members));
	_list->numberChosen() | rpl::on_next([=](QString digits) {
		// Ask WhatsApp whether the number has an account.
		_pendingNumber = digits;
		_list->setNumberStatus(u"Checking\u2026"_q);
		core->checkNumber(digits);
	}, lifetime());
	core->numberChecked() | rpl::on_next([=](Bridge::NumberCheck check) {
		if (check.query != _pendingNumber || _pendingNumber.isEmpty()) {
			return;
		}
		_pendingNumber.clear();
		if (check.jid.isEmpty()) {
			_list->setNumberStatus(check.query.startsWith(u'@')
				? u"No one can be reached by this username (or you are offline)"_q
				: u"This number is not on WhatsApp (or you are offline)"_q);
		} else {
			_chosen.fire_copy(check.jid);
			close();
		}
	}, lifetime());
	_list->show(); // ElasticScroll shows only widgets it reparents.
	_list->chosen() | rpl::on_next([=](QString chat) {
		_chosen.fire_copy(chat);
		close();
	}, lifetime());
	_search->changes() | rpl::on_next([=] {
		_list->setFilter(_search->getLastText());
		_scroll->scrollToY(0);
	}, lifetime());
	_search->submits() | rpl::on_next([=] { _list->chooseFirst(); }, lifetime());
	_search->cancelled() | rpl::on_next([=] { close(); }, lifetime());

	setGeometry(parentWidget()->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	_search->setFocus();
}

rpl::producer<QString> ForwardBox::chosen() const {
	return _chosen.events();
}

void ForwardBox::setQuery(const QString &query) {
	_search->setText(query);
	_list->setFilter(query);
}

rpl::producer<> ForwardBox::closed() const {
	return _closed.events();
}

QRect ForwardBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto h = std::min(st::forwardHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void ForwardBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto &padding = st::forwardPadding;
	_close->moveToLeft(
		panel.right() + 1 - _close->width(),
		panel.y() + (st::forwardTitleHeight - _close->height()) / 2);
	const auto searchTop = panel.y() + st::forwardTitleHeight + padding.bottom();
	_search->resizeToWidth(panel.width() - padding.left() - padding.right());
	_search->moveToLeft(panel.x() + padding.left(), searchTop);
	const auto listTop = searchTop + _search->height() + padding.bottom();
	auto listBottom = panel.bottom() + 1 - st::forwardRadius;
	if (_confirm) {
		// tdesktop's box buttons under the list.
		const auto buttonsTop = panel.bottom() + 1 - 10 - _confirm->height();
		_confirm->moveToLeft(panel.right() + 1 - 10 - _confirm->width(), buttonsTop);
		listBottom = buttonsTop - 10;
	}
	_scroll->setGeometry(panel.x(), listTop, panel.width(), listBottom - listTop);
	_list->resizeToWidth(panel.width());
}

void ForwardBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		(_mode == Mode::Members)
			? _title
			: (_mode == Mode::NewChat)
			? u"New chat"_q
			: u"Forward to\u2026"_q);
	if (_mode == Mode::Members && _confirm) {
		// "2 selected" on the left of the button.
		const auto count = _list ? _list->selected().size() : 0;
		if (count > 0) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				panel.x() + st::forwardPadding.left(),
				_confirm->y() + (_confirm->height() - st::normalFont->height) / 2 + st::normalFont->ascent,
				u"%1 selected"_q.arg(count));
		}
	}
}

void ForwardBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void ForwardBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void ForwardBox::close() {
	_closed.fire({});
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
