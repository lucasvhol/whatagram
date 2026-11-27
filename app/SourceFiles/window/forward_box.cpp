// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/forward_box.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {

class ForwardList final : public Ui::RpWidget {
public:
	ForwardList(QWidget *parent, std::vector<Bridge::Chat> chats)
	: RpWidget(parent)
	, _all(std::move(chats)) {
		setMouseTracking(true);
		setFilter(QString());
	}

	void setFilter(const QString &query) {
		const auto words = query.trimmed().split(u' ', Qt::SkipEmptyParts);
		_shown.clear();
		for (const auto &chat : _all) {
			const auto title = Title(chat);
			const auto matches = ranges::all_of(words, [&](const QString &word) {
				return title.contains(word, Qt::CaseInsensitive)
					|| chat.id.contains(word, Qt::CaseInsensitive);
			});
			if (matches) {
				_shown.push_back(&chat);
			}
		}
		_over = -1;
		resizeToWidth(width());
		update();
	}

	[[nodiscard]] rpl::producer<QString> chosen() const {
		return _chosen.events();
	}

	// Enter in the search field picks the first match.
	void chooseFirst() {
		if (!_shown.empty()) {
			_chosen.fire_copy(_shown.front()->id);
		}
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return std::max(int(_shown.size()), 1) * st::forwardRowHeight;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto clip = e->rect();
		p.fillRect(clip, st::boxBg);
		if (_shown.empty()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect(), Qt::AlignCenter, u"No chats found"_q);
			return;
		}
		const auto h = st::forwardRowHeight;
		const auto from = std::max(clip.top() / h, 0);
		const auto till = std::min(clip.bottom() / h + 1, int(_shown.size()));
		for (auto i = from; i < till; ++i) {
			const auto &chat = *_shown[i];
			const auto top = i * h;
			if (i == _over) {
				p.fillRect(0, top, width(), h, st::windowBgOver);
			}
			const auto size = st::forwardPhotoSize;
			const auto title = Title(chat);
			Ui::Telezap::PaintInitialsUserpic(
				p,
				st::forwardPadding.left(),
				top + (h - size) / 2,
				size,
				chat.id,
				title);
			const auto left = st::forwardPadding.left() + size + st::forwardPadding.left();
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
		if (_over != index) {
			_over = index;
			setCursor(index >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			if (const auto index = indexAt(e->pos()); index >= 0) {
				_chosen.fire_copy(_shown[index]->id);
			}
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

private:
	static QString Title(const Bridge::Chat &chat) {
		return chat.title.isEmpty() ? Ui::Telezap::FallbackTitle(chat.id) : chat.title;
	}

	int indexAt(QPoint point) const {
		const auto index = point.y() / st::forwardRowHeight;
		return (point.y() >= 0 && index < int(_shown.size())) ? index : -1;
	}

	const std::vector<Bridge::Chat> _all;
	std::vector<const Bridge::Chat*> _shown;
	int _over = -1;
	rpl::event_stream<QString> _chosen;
};

ForwardBox::ForwardBox(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _search(
	this,
	st::forwardSearchField,
	Ui::InputField::Mode::SingleLine,
	rpl::single(u"Search"_q))
, _scroll(this) {
	auto chats = core->chats(false, 0, 100000);
	for (auto &chat : core->chats(true, 0, 100000)) {
		chats.push_back(std::move(chat));
	}
	_list = _scroll->setOwnedWidget(object_ptr<ForwardList>(_scroll.data(), std::move(chats)));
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

	setGeometry(parent->rect());
	show();
	raise();
	_search->setFocus();
}

rpl::producer<QString> ForwardBox::chosen() const {
	return _chosen.events();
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
	const auto searchTop = panel.y() + st::forwardTitleHeight;
	_search->resizeToWidth(panel.width() - padding.left() - padding.right());
	_search->moveToLeft(panel.x() + padding.left(), searchTop);
	const auto listTop = searchTop + _search->height() + padding.bottom();
	_scroll->setGeometry(panel.x(), listTop, panel.width(), panel.bottom() + 1 - listTop - st::forwardRadius);
	_list->resizeToWidth(panel.width());
}

void ForwardBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"Forward to..."_q);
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
	hide();
	_closed.fire({});
	deleteLater();
}

} // namespace Window
