// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/category_preview.h"

#include "dialogs/filter_tabs.h"
#include "settings/settings_preferences.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QPainterPath>

namespace Intro {

CategoryPreview::CategoryPreview(QWidget *parent)
: RpWidget(parent)
, _tabs(Ui::CreateChild<Dialogs::FilterTabs>(this)) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	_tabs->setAttribute(Qt::WA_TransparentForMouseEvents);
	// More tabs than fit: they run on under a fade (the "more" chip
	// would read as a clipped strip in a preview).
	_fade = Ui::CreateChild<Ui::RpWidget>(this);
	_fade->setAttribute(Qt::WA_TransparentForMouseEvents);
	_fade->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_fade);
		auto gradient = QLinearGradient(0, 0, _fade->width(), 0);
		auto clear = st::windowBg->c;
		clear.setAlpha(0);
		gradient.setColorAt(0., clear);
		gradient.setColorAt(1., st::windowBg->c);
		p.fillRect(_fade->rect(), gradient);
	}, _fade->lifetime());
	refresh();
	Window::SettingsChanges() | rpl::on_next([=] {
		refresh();
	}, lifetime());
}

void CategoryPreview::refresh() {
	auto tabs = std::vector<Dialogs::FilterTabs::Category>();
	// Labels from the phone aren't known yet: the built-in ones only.
	for (const auto &info : Window::Categories({}, true)) {
		if (info.shown && info.available) {
			tabs.push_back({ info.key, info.title });
		}
	}
	_tabs->setCategories(std::move(tabs));
	_shown = Window::CategoryBarShown();
	_tabs->setVisible(_shown);
	resizeToWidth(width());
	update();
}

int CategoryPreview::resizeGetHeight(int newWidth) {
	const auto pad = st::introPrefsCategoryPreviewPadding;
	const auto available = std::max(newWidth - 2 * pad, 0);
	const auto required = _tabs->requiredWidth();
	const auto overflow = (required > available);
	_tabs->setGeometry(
		pad,
		pad,
		overflow ? required : available,
		st::dialogsFiltersHeight);
	const auto fadeW = st::introPrefsCategoryPreviewFade;
	_fade->setGeometry(newWidth - pad - fadeW, pad, fadeW + pad - 1, st::dialogsFiltersHeight);
	_fade->setVisible(overflow && _shown);
	_fade->raise();
	return pad
		+ st::dialogsFiltersHeight
		+ 2 * st::introPrefsCategoryPreviewChat
		+ pad;
}

void CategoryPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = st::introPrefsCategoryPreviewRadius;
	const auto card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	p.setPen(QPen(st::shadowFg->c, 1.));
	p.setBrush(st::windowBg);
	p.drawRoundedRect(card, radius, radius);

	const auto pad = st::introPrefsCategoryPreviewPadding;
	auto y = pad + st::dialogsFiltersHeight;
	if (!_shown) {
		// No bar: the chats move up, a hint of where it would be.
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowSubTextFg);
		p.setOpacity(0.12);
		p.drawRoundedRect(
			QRectF(pad, pad, width() - 2 * pad, st::dialogsFiltersHeight),
			radius,
			radius);
		p.setOpacity(1.);
	}
	// Two placeholder chats: a photo, a name and a line of text.
	const auto chatH = st::introPrefsCategoryPreviewChat;
	const auto photo = chatH - 2 * pad;
	p.setPen(Qt::NoPen);
	for (auto i = 0; i != 2; ++i) {
		p.setBrush(st::windowBgActive);
		p.setOpacity(i ? 0.45 : 0.7);
		p.drawEllipse(QRectF(pad * 2, y + pad, photo, photo));
		p.setBrush(st::windowSubTextFg);
		p.setOpacity(0.3);
		const auto textLeft = pad * 3 + photo;
		const auto line = std::max(photo / 6, 3);
		const auto available = width() - textLeft - pad * 2;
		p.drawRoundedRect(
			QRectF(textLeft, y + pad + photo * 0.2, available * (i ? 0.4 : 0.55), line),
			line / 2.,
			line / 2.);
		p.drawRoundedRect(
			QRectF(textLeft, y + pad + photo * 0.62, available * (i ? 0.7 : 0.8), line),
			line / 2.,
			line / 2.);
		y += chatH;
	}
	p.setOpacity(1.);
}

} // namespace Intro
