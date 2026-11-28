// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/starred_box.h"

#include "ui/fade.h"
#include "dialogs/search_results.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {

StarredBox::StarredBox(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _scroll(this)
, _close(this, st::infoBoxClose) {
	_list = _scroll->setOwnedWidget(object_ptr<Dialogs::SearchResults>(_scroll.data(), core));
	_list->show(); // ElasticScroll shows only widgets it reparents.
	auto hits = core->starredMessages();
	const auto header = hits.empty()
		? u"No starred messages. Right-click a message and choose Star."_q
		: u"%1 starred"_q.arg(hits.size());
	_list->setHits(header, std::move(hits));
	_list->chosen() | rpl::on_next([=](Dialogs::SearchChosen chosen) {
		const auto target = std::make_pair(chosen.chat, chosen.messageId);
		close();
		_chosen.fire_copy(target);
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

rpl::producer<std::pair<QString, QString>> StarredBox::chosen() const {
	return _chosen.events();
}

QRect StarredBox::panelRect() const {
	const auto w = std::min(st::forwardWidth + 60, width() - 2 * st::forwardMargin);
	const auto h = std::min(st::forwardHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void StarredBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	_scroll->setGeometry(panel.x(), top, panel.width(), panel.bottom() + 1 - st::forwardRadius - top);
	_list->setMinHeight(_scroll->height());
	_list->resizeToWidth(panel.width());
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
}

void StarredBox::paintEvent(QPaintEvent *e) {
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
		u"Starred Messages"_q);
}

void StarredBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void StarredBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void StarredBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
