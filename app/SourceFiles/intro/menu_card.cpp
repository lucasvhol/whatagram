// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/menu_card.h"

#include "settings/settings_preferences.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/toggle_row.h"
#include "window/main_menu_items.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QPainterPath>

namespace Intro {
namespace {

void PaintItemIcon(QPainter &p, const style::icon &icon, QRect rect) {
	icon.paint(
		p,
		rect.x() + (rect.width() - icon.width()) / 2,
		rect.y() + (rect.height() - icon.height()) / 2,
		rect.x() + rect.width());
}

} // namespace

MenuCard::MenuCard(QWidget *parent)
: RpWidget(parent) {
	const auto &items = Window::MainMenuItems();
	for (auto i = 0; i != int(items.size()); ++i) {
		const auto &item = items[i];
		if (item.key.isEmpty()) {
			_fixed.push_back({ .index = i });
			continue;
		}
		const auto row = Ui::CreateChild<Ui::ToggleRow>(
			this,
			item.settingsLabel,
			Window::MainMenuItemShown(item.key),
			Window::MainMenuConditionHint(item.condition));
		const auto icon = item.icon;
		row->setIcon([=](QPainter &p, QRect rect) {
			PaintItemIcon(p, *icon, rect);
		});
		row->setDimmedWhenOff(true);
		const auto key = item.key;
		row->checkedChanges() | rpl::on_next([=](bool on) {
			Window::SetMainMenuItemShown(key, on);
		}, row->lifetime());
		_rows.push_back(row);
	}
	Window::SettingsChanges() | rpl::on_next([=] {
		refresh();
	}, lifetime());
}

void MenuCard::refresh() {
	auto index = 0;
	for (const auto &item : Window::CustomizableMainMenuItems()) {
		_rows[index++]->setChecked(
			Window::MainMenuItemShown(item.key),
			anim::type::normal,
			Ui::ToggleRow::Notify::No);
	}
}

int MenuCard::resizeGetHeight(int newWidth) {
	const auto inset = st::introPrefsMenuCardInset;
	const auto rowW = std::max(newWidth - 2 * inset, 0);
	auto y = st::introPrefsMenuPreviewCover + st::introPrefsMenuPreviewSkip;
	auto row = _rows.begin();
	auto fixed = _fixed.begin();
	const auto &items = Window::MainMenuItems();
	for (auto i = 0; i != int(items.size()); ++i) {
		if (items[i].key.isEmpty()) {
			fixed->rect = QRect(inset, y, rowW, st::settingsRowHeight);
			y += fixed->rect.height();
			++fixed;
		} else {
			(*row)->resizeToWidth(rowW);
			(*row)->moveToLeft(inset, y);
			y += (*row)->height();
			++row;
		}
	}
	return y + st::introPrefsMenuPreviewSkip;
}

void MenuCard::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto radius = st::introPrefsMenuPreviewRadius;
	const auto card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
	auto clip = QPainterPath();
	clip.addRoundedRect(card, radius, radius);
	p.setClipPath(clip);
	p.fillRect(rect(), st::windowBg);

	// The cover: a photo and two lines (name, number).
	const auto coverH = st::introPrefsMenuPreviewCover;
	const auto inset = st::introPrefsMenuPreviewInset;
	p.fillRect(QRect(0, 0, width(), coverH), st::windowBgOver);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgActive);
	const auto photo = st::introPrefsMenuPreviewPhoto;
	p.drawEllipse(QRectF(inset, inset, photo, photo));
	p.setBrush(st::windowSubTextFg);
	p.setOpacity(0.35);
	const auto line = coverH / 12.;
	p.drawRoundedRect(QRectF(inset, inset + photo + line, width() * 0.4, line), line / 2., line / 2.);
	p.drawRoundedRect(QRectF(inset, inset + photo + line * 2.6, width() * 0.26, line * 0.85), line / 2., line / 2.);
	p.setOpacity(1.);

	// The entries that are always there, laid out like the toggle rows.
	const auto &items = Window::MainMenuItems();
	const auto pad = st::toggleRowPadding.left();
	const auto iconSize = st::toggleRowIconSize;
	for (const auto &fixed : _fixed) {
		const auto &item = items[fixed.index];
		const auto r = fixed.rect;
		const auto archived = (item.condition != Window::MainMenuCondition::None);
		PaintItemIcon(p, *item.icon, QRect(r.x() + pad, r.y() + (r.height() - iconSize) / 2, iconSize, iconSize));
		const auto left = r.x() + pad + iconSize + st::toggleRowIconSkip;
		const auto right = r.x() + r.width() - pad;
		p.setFont(st::settingsRowFont);
		p.setPen(st::windowBoldFg);
		const auto title = st::settingsRowFont->width(item.settingsLabel);
		p.drawText(QRect(left, r.y(), right - left, r.height()), Qt::AlignVCenter | Qt::AlignLeft, item.settingsLabel);
		// What controls it instead of a switch.
		const auto note = archived
			? u"With archived chats"_q
			: u"Always shown"_q;
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto noteLeft = left + title + st::toggleRowToggleSkip;
		if (noteLeft < right) {
			p.drawText(
				QRect(noteLeft, r.y(), right - noteLeft, r.height()),
				Qt::AlignVCenter | Qt::AlignRight,
				st::normalFont->elided(note, right - noteLeft));
		}
	}

	p.setClipping(false);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(st::shadowFg->c, 1.));
	p.drawRoundedRect(card, radius, radius);
}

} // namespace Intro
