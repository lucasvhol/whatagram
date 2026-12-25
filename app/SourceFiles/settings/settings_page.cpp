// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/settings_page.h"

#include "dialogs/category_editor.h"
#include "settings/widgets/camera_preview.h"
#include "settings/widgets/microphone_test.h"
#include "settings/widgets/sound_pack_selector.h"
#include "settings/widgets/storage_chart.h"
#include "settings/widgets/theme_preview.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/effects/festive_icons.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/widgets/checkbox.h"

#include <QtCore/QTimer>
#include <QtGui/QFontMetrics>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>
#include <QtWidgets/QToolTip>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace Window {

namespace {

// Icons of any size, centered in the menu icons' box.
void PaintRowIcon(QPainter &p, const style::icon &icon, int left, int top, int height, int outerw) {
	const auto box = st::menuIconSettings.width();
	icon.paint(p, left + (box - icon.width()) / 2, top + (height - icon.height()) / 2, outerw);
}

[[nodiscard]] double ToggleStrokeWidth() {
	return style::ConvertScale(150) / 100.;
}

} // namespace

QMargins ToggleOverhang() {
	const auto stroke = ToggleStrokeWidth();
	const auto pad = double(st::settingsToggleKnobPad);
	const auto knob = double(st::settingsToggleKnobSize);
	const auto horiz = int(std::ceil(pad + stroke / 2.));
	const auto vert = int(std::ceil(std::max(0., (knob + stroke - st::settingsToggleHeight) / 2.)));
	return QMargins(horiz, vert, horiz, vert);
}

QSize ToggleOuterSize() {
	const auto overhang = ToggleOverhang();
	return QSize(
		st::settingsToggleWidth + overhang.left() + overhang.right(),
		st::settingsToggleHeight + overhang.top() + overhang.bottom());
}

void PaintToggle(QPainter &p, QRectF track, double on) {
	auto hq = PainterHighQualityEnabler(p);
	auto color = anim::color(st::windowSubTextFg, st::windowActiveTextFg, on);
	color.setAlphaF(0.45);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawRoundedRect(track, track.height() / 2., track.height() / 2.);
	const auto knob = double(st::settingsToggleKnobSize);
	const auto pad = double(st::settingsToggleKnobPad);
	const auto x = track.x() - pad + (track.width() - knob + 2. * pad) * on;
	p.setBrush(anim::color(st::windowBg, st::windowActiveTextFg, on));
	p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), ToggleStrokeWidth()));
	p.drawEllipse(QRectF(x, track.center().y() - knob / 2., knob, knob));
}

namespace SettingsInternal {

bool TelegramLook() {
	return Ui::Whatagram::TelegramAnimationProfile();
}

int SettingsPanelWidth() {
	return TelegramLook() ? style::ConvertScale(392) : st::settingsWidth;
}

int SettingsRowHeight() {
	return TelegramLook() ? style::ConvertScale(40) : st::settingsRowHeight;
}

int SettingsCoverHeight() {
	// settingsPhotoTop + infoProfilePhotoSize + settingsPhotoBottom.
	return TelegramLook() ? style::ConvertScale(8 + 72 + 16) : st::settingsCoverHeight;
}

crl::time ToggleDuration() {
	return Ui::Whatagram::TelegramAnimationProfile() ? 120 : 150;
}

} // namespace SettingsInternal

using SettingsInternal::SettingsCoverHeight;
using SettingsInternal::SettingsRowHeight;
using SettingsInternal::TelegramLook;
using SettingsInternal::ToggleDuration;

SettingsFooterWidget::SettingsFooterWidget(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
	resize(340, 8 + Ui::Whatagram::AppFooterHeight() + 8);
}

void SettingsFooterWidget::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
	Ui::Whatagram::PaintAppFooter(p, bounds, st::boxBg->c, _hover, 1.);
}

void SettingsFooterWidget::mouseMoveEvent(QMouseEvent *e) {
	const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
	const auto over = Ui::Whatagram::AppFooterHitTest(bounds, e->pos());
	if (_hover != over) {
		_hover = over;
		setCursor(over != Ui::Whatagram::FooterLink::None ? style::cur_pointer : style::cur_default);
		update();
	}
}

void SettingsFooterWidget::leaveEventHook(QEvent *) {
	if (_hover != Ui::Whatagram::FooterLink::None) {
		_hover = Ui::Whatagram::FooterLink::None;
		update();
	}
}

void SettingsFooterWidget::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto bounds = QRect(0, 8, width(), Ui::Whatagram::AppFooterHeight());
	const auto hit = Ui::Whatagram::AppFooterHitTest(bounds, e->pos());
	Ui::Whatagram::OpenAppFooterLink(hit);
}

SettingsPage::SettingsPage(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
}

void SettingsPage::addCover(Fn<Bridge::Profile()> profile, Fn<QByteArray()> picture, Fn<void()> click) {
	_entries.push_back({ .type = Type::Cover, .click = std::move(click) });
	_profile = std::move(profile);
	_coverPicture = std::move(picture);
}

void SettingsPage::addNavigationCover(Fn<Bridge::Profile()> profile, Fn<QByteArray()> picture, Fn<void()> click) {
	addCover(std::move(profile), std::move(picture), std::move(click));
	_entries.back().navigation = true;
}

void SettingsPage::addNavigation(const style::icon *icon, const QString &text, Fn<bool()> selected, Fn<void()> click, const QString &where) {
	_entries.push_back({
		.type = Type::Row,
		.text = text,
		.icon = icon,
		.navigation = true,
		.where = where,
		.click = std::move(click),
		.checked = std::move(selected),
	});
}

void SettingsPage::addNavigationLine() {
	_entries.push_back({ .type = Type::Divider, .navigation = true });
}

void SettingsPage::addStretched(QWidget *widget) {
	addWidgets({ widget });
	_entries.back().stretched = true;
}

void SettingsPage::addHeader(const QString &text) {
	_entries.push_back({ .type = Type::Header, .text = text });
}

void SettingsPage::addRow(const style::icon *icon, const QString &text, Fn<QString()> value, Fn<void()> click) {
	_entries.push_back({
		.type = Type::Row,
		.text = text,
		.icon = icon,
		.value = std::move(value),
		.click = std::move(click),
	});
}

void SettingsPage::addFeaturedRow(Fn<void(QPainter&, QRect)> paintIcon, const QString &text, Fn<QString()> value, Fn<void()> click) {
	_entries.push_back({
		.type = Type::Row,
		.text = text,
		.paintIcon = std::move(paintIcon),
		.bold = true,
		.value = std::move(value),
		.click = std::move(click),
	});
}

void SettingsPage::addWidgets(std::vector<QWidget*> widgets, int columnWidth, int indent) {
	auto entry = Entry{ .type = Type::Widgets, .columnWidth = columnWidth, .indent = indent };
	for (const auto widget : widgets) {
		entry.widgets.push_back(widget);
		widget->show();
	}
	_entries.push_back(std::move(entry));
}

void SettingsPage::addDivider() {
	_entries.push_back({ .type = Type::Divider });
}

void SettingsPage::addToggle(const style::icon *icon, const QString &text, Fn<bool()> value, Fn<void(bool)> set, bool enabled) {
	auto entry = Entry{
		.type = Type::Toggle,
		.text = text,
		.icon = icon,
		.checked = std::move(value),
		.toggled = std::move(set),
		.enabled = enabled,
	};
	entry.animation = std::make_shared<Ui::Animations::Simple>();
	_entries.push_back(std::move(entry));
}

void SettingsPage::addRadio(const QString &text, Fn<bool()> checked, Fn<void()> choose) {
	auto entry = Entry{ .type = Type::Radio, .text = text, .click = std::move(choose), .checked = std::move(checked) };
	entry.animation = std::make_shared<Ui::Animations::Simple>();
	_entries.push_back(std::move(entry));
}

void SettingsPage::addButton(const style::icon *icon, const QString &text, Fn<void()> click, bool attention) {
	auto entry = Entry{ .type = Type::Button, .text = text, .icon = icon, .click = std::move(click) };
	entry.attention = attention;
	_entries.push_back(std::move(entry));
}

void SettingsPage::addDescription(const QString &text) {
	_entries.push_back({ .type = Type::Description, .text = text });
}

void SettingsPage::addSlider(std::vector<int> values, Fn<int()> current, Fn<void(int)> set, bool percent) {
	_entries.push_back({
		.type = Type::Slider,
		.enabled = percent, // labels in percent
		.values = std::move(values),
		.sliderValue = std::move(current),
		.sliderSet = std::move(set),
	});
	_entries.back().animation = std::make_shared<Ui::Animations::Simple>();
}

void SettingsPage::addCorners(Fn<int()> current, Fn<void(int)> set) {
	_entries.push_back({
		.type = Type::Corners,
		.sliderValue = std::move(current),
		.sliderSet = std::move(set),
	});
}

void SettingsPage::addTiles(std::vector<Tile> tiles) {
	_entries.push_back({ .type = Type::Tiles, .tiles = std::move(tiles) });
}

void SettingsPage::addFooter(const QString &text) {
	_entries.push_back({ .type = Type::Footer, .text = text });
}

void SettingsPage::relayout() {
	resizeToWidth(width());
	update();
}

void SettingsPage::setRevealCallback(Fn<void(int top, int bottom)> callback) {
	_revealCallback = std::move(callback);
}

void SettingsPage::setLastFestiveIcon(const QString &resource) {
	if (!_entries.empty()) {
		_entries.back().festiveIcon = resource;
	}
}

void SettingsPage::setLastEntryId(const QString &id) {
	if (!_entries.empty()) {
		_entries.back().id = id;
	}
}

std::optional<QRect> SettingsPage::entryRectById(const QString &id) const {
	if (id.isEmpty()) {
		return std::nullopt;
	}
	for (const auto &entry : _entries) {
		if (entry.id == id) {
			return QRect(0, entry.top, width(), entry.height);
		}
	}
	return std::nullopt;
}

void SettingsPage::highlightId(const QString &id) {
	if (id.isEmpty()) {
		return;
	}
	for (auto i = 0; i != int(_entries.size()); ++i) {
		if (_entries[i].id == id) {
			if (isInteractive(i)) {
				_focused = i;
			}
			_highlightId = id;
			_highlightAnim.start([=] {
				if (!_highlightAnim.animating()) {
					_highlightId.clear();
				}
				update();
			}, 1., 0., 1100, anim::easeOutCirc);
			update();
			return;
		}
	}
}

void SettingsPage::clearKeyboardFocus() {
	if (_focused != -1) {
		_focused = -1;
		update();
	}
}

bool SettingsPage::isInteractive(int index) const {
	if (index < 0 || index >= int(_entries.size())) {
		return false;
	}
	const auto &entry = _entries[index];
	return (entry.type == Type::Row)
		|| (entry.type == Type::Cover)
		|| (entry.type == Type::Radio)
		|| (entry.type == Type::Button)
		|| (entry.type == Type::Slider)
		|| (entry.type == Type::Toggle && entry.enabled);
}

void SettingsPage::stepSlider(int index, int delta) {
	if (index < 0 || index >= int(_entries.size())) {
		return;
	}
	const auto &entry = _entries[index];
	if (entry.type != Type::Slider || entry.values.size() < 2) {
		return;
	}
	const auto current = entry.sliderValue();
	auto pos = 0;
	for (auto i = 0; i != int(entry.values.size()); ++i) {
		if (entry.values[i] == current) {
			pos = i;
			break;
		}
	}
	const auto next = std::clamp(pos + delta, 0, int(entry.values.size()) - 1);
	if (next != pos) {
		const auto from = (entry.animation && entry.animation->animating())
			? entry.animation->value(double(next))
			: double(pos);
		entry.sliderSet(entry.values[next]);
		if (entry.animation && !anim::Disabled()) {
			entry.animation->start([=] { update(); }, from, double(next), 140, anim::easeOutCirc);
		}
		update();
	}
}

void SettingsPage::activateEntry(int index) {
	if (index < 0 || index >= int(_entries.size())) {
		return;
	}
	auto &entry = _entries[index];
	if (entry.type == Type::Toggle && entry.enabled) {
		const auto on = !entry.checked();
		entry.animation->start([=] { update(); }, on ? 0. : 1., on ? 1. : 0., ToggleDuration());
		entry.toggled(on);
		return;
	} else if (entry.type == Type::Radio) {
		const auto fade = [&](int i) {
			auto &other = _entries[i];
			if (other.checked()) {
				other.animation->start([=] { update(); }, 1., 0., ToggleDuration());
			}
		};
		for (auto i = index - 1; i >= 0 && _entries[i].type == Type::Radio; --i) {
			fade(i);
		}
		for (auto i = index + 1; i < int(_entries.size()) && _entries[i].type == Type::Radio; ++i) {
			fade(i);
		}
		entry.animation->start([=] { update(); }, 0., 1., ToggleDuration());
	}
	if (const auto click = entry.click) {
		const auto weak = QPointer<SettingsPage>(this);
		QTimer::singleShot(0, this, [=] {
			click();
			if (weak) {
				weak->update();
			}
		});
	}
}

bool SettingsPage::handleKeyPress(QKeyEvent *e) {
	const auto key = e->key();
	if (key == Qt::Key_Up || key == Qt::Key_Down) {
		const auto dir = (key == Qt::Key_Down) ? 1 : -1;
		auto next = _focused;
		if (next < 0) {
			next = (dir > 0) ? -1 : int(_entries.size());
		}
		for (auto step = 0; step < int(_entries.size()); ++step) {
			next += dir;
			if (next < 0 || next >= int(_entries.size())) {
				break;
			}
			if (isInteractive(next)) {
				_focused = next;
				if (_revealCallback) {
					_revealCallback(_entries[next].top, _entries[next].top + _entries[next].height);
				}
				update();
				return true;
			}
		}
		return false;
	}
	if (key == Qt::Key_Home || key == Qt::Key_End) {
		const auto forward = (key == Qt::Key_Home);
		for (auto i = forward ? 0 : int(_entries.size()) - 1;
				forward ? (i < int(_entries.size())) : (i >= 0);
				i += forward ? 1 : -1) {
			if (isInteractive(i)) {
				_focused = i;
				if (_revealCallback) {
					_revealCallback(_entries[i].top, _entries[i].top + _entries[i].height);
				}
				update();
				return true;
			}
		}
		return false;
	}
	if ((key == Qt::Key_Left || key == Qt::Key_Right) && _focused >= 0) {
		if (_entries[_focused].type == Type::Slider) {
			stepSlider(_focused, (key == Qt::Key_Right) ? 1 : -1);
			return true;
		}
	}
	if ((key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) && _focused >= 0) {
		activateEntry(_focused);
		return true;
	}
	return false;
}

int SettingsPage::resizeGetHeight(int newWidth) {
	const auto &padding = st::settingsPadding;
	auto y = 0;
	for (auto &entry : _entries) {
		entry.top = y;
		switch (entry.type) {
		case Type::Cover: entry.height = entry.navigation ? st::settingsNavigationCover : SettingsCoverHeight(); break;
		case Type::Corners: entry.height = st::settingsCornersHeight; break;
		case Type::Header: entry.height = st::settingsSectionHeight + 4; break;
		case Type::Row:
			entry.height = !entry.navigation
				? SettingsRowHeight()
				: entry.where.isEmpty()
				? st::settingsNavigationRow
				: st::settingsNavigationResult;
			break;
		case Type::Divider: entry.height = entry.navigation ? (2 * 6 + st::lineWidth) : (st::infoDividerHeight + 2 * 6); break;
		case Type::Footer: entry.height = 44; break;
		case Type::Toggle:
		case Type::Radio:
		case Type::Button: entry.height = SettingsRowHeight(); break;
		case Type::Description: {
			const auto w = newWidth - padding.left() - padding.right();
			entry.height = QFontMetrics(st::normalFont->f).boundingRect(
				QRect(0, 0, std::max(w, 1), 10000),
				Qt::TextWordWrap,
				entry.text).height() + 8 + 14;
		} break;
		case Type::Slider: entry.height = st::settingsSliderHeight; break;
		case Type::Tiles: {
			const auto grid = TileGrid(int(entry.tiles.size()), newWidth);
			const auto rows = (int(entry.tiles.size()) + grid.cols - 1) / grid.cols;
			entry.height = rows * (grid.size + 32) + 8;
		} break;
		case Type::Widgets: {
			auto x = padding.left() + entry.indent;
			auto height = 0;
			auto fullWidthEntry = false;
			for (const auto &widget : entry.widgets) {
				if (!widget || widget->isHidden()) {
					continue;
				}
				if (entry.stretched) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					widget->resize(w, widget->height());
					widget->move(padding.left(), y + 4);
					entry.height = widget->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto preview = dynamic_cast<Ui::SeasonalPreview*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					preview->resize(w, preview->height());
					preview->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = preview->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto footer = dynamic_cast<SettingsFooterWidget*>(widget.data())) {
					footer->resize(std::max(newWidth, 1), footer->height());
					footer->moveToLeft(0, y, newWidth);
					entry.height = footer->height();
					fullWidthEntry = true;
					break;
				}
				if (const auto cards = dynamic_cast<Ui::Whatagram::MessageLayoutCards*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					cards->resize(w, cards->height());
					cards->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = cards->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto preview = dynamic_cast<Ui::Whatagram::GroupSenderPreview*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					preview->resize(w, preview->height());
					preview->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = preview->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto editor = dynamic_cast<Dialogs::CategoryEditor*>(widget.data())) {
					editor->resizeToWidth(newWidth);
					editor->moveToLeft(0, y, newWidth);
					entry.height = editor->height();
					fullWidthEntry = true;
					break;
				}
				if (const auto packs = dynamic_cast<SoundPackSelector*>(widget.data())) {
					packs->resizeToWidth(newWidth);
					packs->moveToLeft(0, y, newWidth);
					entry.height = packs->height();
					fullWidthEntry = true;
					break;
				}
				if (const auto themes = dynamic_cast<ThemePreviewWidget*>(widget.data())) {
					themes->resizeToWidth(newWidth);
					themes->moveToLeft(0, y, newWidth);
					entry.height = themes->height();
					fullWidthEntry = true;
					break;
				}
				if (const auto mic = dynamic_cast<MicTestWidget*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					mic->resizeToWidth(w);
					mic->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = mic->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto cam = dynamic_cast<CameraPreviewWidget*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					cam->resizeToWidth(w);
					cam->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = cam->height() + 14;
					fullWidthEntry = true;
					break;
				}
				if (const auto chart = dynamic_cast<StorageChartWidget*>(widget.data())) {
					const auto w = std::max(newWidth - padding.left() - padding.right(), 1);
					chart->resizeToWidth(w);
					chart->moveToLeft(padding.left(), y + 4, newWidth);
					entry.height = chart->height() + 14;
					fullWidthEntry = true;
					break;
				}
				const auto rp = static_cast<Ui::RpWidget*>(widget.data());
				if (const auto checkbox = dynamic_cast<Ui::Checkbox*>(widget.data()); checkbox && !entry.columnWidth) {
					checkbox->resizeToNaturalWidth(newWidth - padding.left() - padding.right());
				}
				const auto margins = rp->getMargins();
				rp->moveToLeft(x, y + 4, newWidth);
				height = std::max(height, rp->heightNoMargins());
				x += entry.columnWidth ? entry.columnWidth : (rp->width() - margins.left() - margins.right() + 16);
			}
			if (!fullWidthEntry) {
				entry.height = height ? (height + 14) : 0;
			}
		} break;
		}
		y += entry.height;
	}
	return y + 6;
}

QRect SettingsPage::rowSurface(const Entry &entry) const {
	const auto full = QRect(0, entry.top, width(), entry.height);
	const auto inset = st::settingsNavigationInset;
	return entry.navigation ? full.adjusted(inset, 1, -inset, -1) : full;
}

void SettingsPage::paintNavigation(QPainter &p, const Entry &entry) {
	const auto surface = rowSurface(entry);
	const auto selected = entry.checked && entry.checked();
	const auto left = surface.x() + st::settingsNavigationInset;
	const auto right = surface.right() + 1 - st::settingsNavigationInset;
	if (entry.icon) {
		const auto box = st::menuIconSettings.width();
		const auto x = left + (box - entry.icon->width()) / 2;
		const auto y = entry.top + (entry.height - entry.icon->height()) / 2;
		const auto festive = QRect(left, entry.top + (entry.height - box) / 2, box, box);
		const auto &fg = selected ? st::windowActiveTextFg : st::menuIconFg;
		if (Ui::PaintFestiveIcon(p, entry.festiveIcon, festive, fg->c)) {
			// Painted.
		} else if (selected) {
			entry.icon->paint(p, x, y, width(), st::windowActiveTextFg->c);
		} else {
			entry.icon->paint(p, x, y, width());
		}
	}
	const auto textLeft = left + st::settingsRowTextLeft;
	const auto available = std::max(right - textLeft, 0);
	const auto &font = selected ? st::settingsRowBoldFont : st::settingsRowFont;
	const auto lines = font->height + (entry.where.isEmpty() ? 0 : st::normalFont->height);
	const auto top = entry.top + (entry.height - lines) / 2;
	p.setFont(font);
	p.setPen(st::windowBoldFg);
	p.drawText(textLeft, top + font->ascent, font->elided(entry.text, available));
	if (!entry.where.isEmpty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(textLeft, top + font->height + st::normalFont->ascent, st::normalFont->elided(entry.where, available));
	}
}

void SettingsPage::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(e->rect(), st::boxBg);
	const auto &padding = st::settingsPadding;
	for (auto i = 0; i != int(_entries.size()); ++i) {
		const auto &entry = _entries[i];
		const auto rect = QRect(0, entry.top, width(), entry.height);
		if (!rect.intersects(e->rect())) {
			continue;
		}
		const auto clickable = (entry.type == Type::Row)
			|| (entry.type == Type::Cover)
			|| (entry.type == Type::Radio)
			|| (entry.type == Type::Button)
			|| (entry.type == Type::Toggle && entry.enabled);
		const auto keyboardFocused = (i == _focused) && isInteractive(i);
		if (clickable || keyboardFocused) {
			const auto over = clickable ? _hover.value(i) : 0.;
			const auto highlight = keyboardFocused ? std::max(over, 1.) : over;
			if (entry.navigation) {
				const auto selected = entry.checked && entry.checked();
				if (selected || highlight > 0.) {
					auto hq = PainterHighQualityEnabler(p);
					auto bg = anim::color(st::boxBg, st::windowBgOver, highlight);
					if (selected) {
						bg = anim::color(st::boxBg, st::windowActiveTextFg, 0.14 + 0.04 * highlight);
					}
					p.setPen(Qt::NoPen);
					p.setBrush(bg);
					p.drawRoundedRect(rowSurface(entry), st::settingsNavigationRadius, st::settingsNavigationRadius);
				}
			} else if (highlight > 0.) {
				p.fillRect(rect, anim::color(st::boxBg, st::windowBgOver, highlight));
			}
			if (keyboardFocused) {
				p.fillRect(QRect(entry.navigation ? style::ConvertScale(3) : 0, entry.top + 4, style::ConvertScale(3), std::max(entry.height - 8, 1)), st::windowActiveTextFg);
			}
		}
		if (!_highlightId.isEmpty() && entry.id == _highlightId) {
			const auto alpha = _highlightAnim.value(0.);
			if (alpha > 0.) {
				auto hl = st::windowActiveTextFg->c;
				hl.setAlphaF(0.16 * alpha);
				p.fillRect(rect, hl);
			}
		}
		if (clickable && _ripple && i == _rippleIndex) {
			_ripple->paint(p, rowSurface(entry).x(), rowSurface(entry).y(), width());
			if (_ripple->empty()) {
				_ripple.reset();
			}
		}
		switch (entry.type) {
		case Type::Cover: {
			const auto profile = _profile ? _profile() : Bridge::Profile();
			const auto small = entry.navigation;
			const auto telegram = !small && TelegramLook();
			const auto size = small
				? st::settingsNavigationPhoto
				: telegram
				? style::ConvertScale(72)
				: st::settingsCoverPhoto;
			const auto top = entry.top + (small
				? ((entry.height - size) / 2)
				: telegram
				? style::ConvertScale(8)
				: st::settingsCoverPhotoTop);
			const auto x = small
				? (2 * st::settingsNavigationInset)
				: telegram
				? style::ConvertScale(22)
				: (width() - size) / 2;
			const auto name = profile.name.isEmpty() ? u"My profile"_q : profile.name;
			const auto picBytes = _coverPicture ? _coverPicture() : QByteArray();
			auto pic = QImage();
			if (!picBytes.isEmpty()) {
				pic.loadFromData(picBytes);
			}
			if (!pic.isNull()) {
				auto clip = QPainterPath();
				clip.addEllipse(QRectF(x, top, size, size));
				p.save();
				p.setClipPath(clip);
				auto hq = PainterHighQualityEnabler(p);
				p.drawImage(QRect(x, top, size, size), pic);
				p.restore();
			} else {
				Ui::Whatagram::PaintInitialsUserpic(
					p,
					x,
					top,
					size,
					profile.jid.isEmpty() ? u"me"_q : profile.jid,
					name);
			}
			if (small) {
				const auto left = x + size + style::ConvertScale(12);
				const auto available = std::max(width() - left - 2 * st::settingsNavigationInset, 1);
				const auto phone = profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(profile.jid);
				const auto textTop = entry.top + (entry.height - st::semiboldFont->height - st::normalFont->height - 2) / 2;
				p.setFont(st::semiboldFont);
				p.setPen(st::windowBoldFg);
				p.drawText(left, textTop + st::semiboldFont->ascent, st::semiboldFont->elided(name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(left, textTop + st::semiboldFont->height + 2 + st::normalFont->ascent, st::normalFont->elided(phone, available));
				break;
			}
			if (telegram) {
				const auto left = style::ConvertScale(112);
				const auto available = std::max(width() - left - padding.right(), 1);
				const auto &nameFont = st::settingsTelegramCoverNameFont;
				p.setFont(nameFont);
				p.setPen(st::windowBoldFg);
				p.drawText(left, entry.top + style::ConvertScale(12) + nameFont->ascent, nameFont->elided(name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowFg);
				const auto phone = profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(profile.jid);
				p.drawText(left, entry.top + style::ConvertScale(37) + st::normalFont->ascent, st::normalFont->elided(phone, available));
				p.setPen(st::windowSubTextFg);
				const auto about = profile.about.isEmpty() ? u"Add about"_q : profile.about;
				p.drawText(left, entry.top + style::ConvertScale(58) + st::normalFont->ascent, st::normalFont->elided(about, available));
				break;
			}
			const auto available = width() - padding.left() - padding.right();
			const auto nameTop = top + size + st::settingsCoverNameSkip;
			p.setFont(st::settingsCoverNameFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				QRect(padding.left(), nameTop, available, st::settingsCoverNameFont->height),
				Qt::AlignHCenter | Qt::AlignTop,
				st::settingsCoverNameFont->elided(name, available));
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			const auto phone = profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(profile.jid);
			p.drawText(
				QRect(padding.left(), nameTop + st::settingsCoverNameFont->height + 2, available, st::normalFont->height),
				Qt::AlignHCenter | Qt::AlignTop,
				phone);
		} break;
		case Type::Corners: paintCorners(p, entry); break;
		case Type::Header:
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(
				padding.left(),
				entry.top + entry.height - 6 - st::semiboldFont->descent,
				entry.text);
			break;
		case Type::Row: {
			if (entry.navigation) {
				paintNavigation(p, entry);
				break;
			}
			const auto box = st::menuIconSettings.width();
			const auto festive = QRect(padding.left() - 2, entry.top + (entry.height - box) / 2, box, box);
			if (Ui::PaintFestiveIcon(p, entry.festiveIcon, festive, st::menuIconFg->c)) {
				// Painted.
			} else if (entry.icon) {
				PaintRowIcon(p, *entry.icon, padding.left() - 2, entry.top, entry.height, width());
			} else if (entry.paintIcon) {
				// The same box as the menu icons, the same left edge.
				const auto size = st::menuIconSettings.width();
				entry.paintIcon(p, QRect(padding.left() - 2, entry.top + (entry.height - size) / 2, size, size));
			}
			const auto hasIcon = entry.icon || entry.paintIcon;
			const auto left = padding.left() + (hasIcon ? st::settingsRowTextLeft : 0);
			const auto rawValue = entry.value ? entry.value() : QString();
			const auto maxValueWidth = std::max((width() - left - padding.right()) / 2, style::ConvertScale(40));
			const auto value = rawValue.isEmpty()
				? QString()
				: st::normalFont->elided(rawValue, maxValueWidth);
			const auto valueWidth = st::normalFont->width(value);
			p.setFont(st::normalFont);
			p.setPen(st::windowActiveTextFg);
			const auto baseline = entry.top + (entry.height - st::normalFont->height) / 2 + st::normalFont->ascent;
			p.drawText(width() - padding.right() - valueWidth, baseline, value);
			p.setPen(st::windowBoldFg);
			const auto titleFont = entry.bold ? st::settingsRowBoldFont : st::settingsRowFont;
			p.setFont(titleFont);
			const auto titleWidth = std::max(width() - left - padding.right() - valueWidth - (valueWidth > 0 ? 12 : 0), 0);
			p.drawText(
				left,
				entry.top + (entry.height - titleFont->height) / 2 + titleFont->ascent,
				titleFont->elided(entry.text, titleWidth));
		} break;
		case Type::Divider: {
			if (entry.navigation) {
				const auto inset = 2 * st::settingsNavigationInset;
				p.fillRect(inset, entry.top + 6, std::max(width() - 2 * inset, 0), st::lineWidth, st::shadowFg);
				break;
			}
			const auto bandTop = entry.top + 6;
			const auto bandH = std::max(entry.height - 12, st::infoDividerHeight);
			p.fillRect(0, bandTop, width(), bandH, st::boxDividerBg);
			p.fillRect(0, bandTop, width(), st::lineWidth, st::shadowFg);
			p.fillRect(0, bandTop + bandH - st::lineWidth, width(), st::lineWidth, st::shadowFg);
		} break;
		case Type::Toggle: {
			const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
			auto left = padding.left();
			if (entry.icon) {
				PaintRowIcon(p, *entry.icon, padding.left() - 2, entry.top, entry.height, width());
				left += st::settingsRowTextLeft;
			}
			p.setOpacity(entry.enabled ? 1. : 0.5);
			p.setFont(st::settingsRowFont);
			p.setPen(st::windowBoldFg);
			const auto switchLeft = width() - padding.right() - st::settingsToggleWidth - ToggleOverhang().right();
			const auto textWidth = std::max(switchLeft - 12 - left, 0);
			p.drawText(
				QRect(left, entry.top, textWidth, entry.height),
				Qt::AlignVCenter | Qt::AlignLeft,
				st::settingsRowFont->elided(entry.text, textWidth));
			const auto trackH = double(st::settingsToggleHeight);
			PaintToggle(p, QRectF(switchLeft, entry.top + (entry.height - trackH) / 2., st::settingsToggleWidth, trackH), on);
			p.setOpacity(1.);
		} break;
		case Type::Radio: {
			const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
			auto hq = PainterHighQualityEnabler(p);
			const auto r = double(style::ConvertScale(9));
			const auto dot = double(style::ConvertScale(5));
			const auto c = QPointF(padding.left() + r, entry.top + entry.height / 2.);
			p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 2.));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(c, r, r);
			if (on > 0.) {
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowActiveTextFg);
				p.drawEllipse(c, dot * on, dot * on);
			}
			const auto left = padding.left() + int(2 * r) + style::ConvertScale(16);
			const auto textWidth = std::max(width() - left - padding.right(), 0);
			p.setFont(st::settingsRowFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				QRect(left, entry.top, textWidth, entry.height),
				Qt::AlignVCenter | Qt::AlignLeft,
				st::settingsRowFont->elided(entry.text, textWidth));
		} break;
		case Type::Button: {
			auto left = padding.left();
			if (entry.icon) {
				PaintRowIcon(p, *entry.icon, padding.left() - 2, entry.top, entry.height, width());
				left += st::settingsRowTextLeft;
			}
			const auto textWidth = std::max(width() - left - padding.right(), 0);
			p.setFont(st::settingsRowFont);
			p.setPen(entry.attention ? st::attentionButtonFg : st::windowActiveTextFg);
			p.drawText(
				QRect(left, entry.top, textWidth, entry.height),
				Qt::AlignVCenter | Qt::AlignLeft,
				st::settingsRowFont->elided(entry.text, textWidth));
		} break;
		case Type::Description: {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				QRect(padding.left(), entry.top + 8, width() - padding.left() - padding.right(), entry.height - 8),
				Qt::TextWordWrap,
				entry.text);
		} break;
		case Type::Slider: paintSlider(p, entry); break;
		case Type::Tiles: paintTiles(p, entry); break;
		case Type::Footer:
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(rect, Qt::AlignCenter, entry.text);
			break;
		case Type::Widgets:
			break;
		}
	}
}

void SettingsPage::mouseMoveEvent(QMouseEvent *e) {
	if (_sliding >= 0) {
		slideTo(_sliding, e->pos().x());
		return;
	}
	if (tileAt(e->pos()).first >= 0) {
		setCursor(style::cur_pointer);
		if (_over != -1) {
			_over = -1;
			update();
		}
		return;
	}
	if (sliderAt(e->pos()) >= 0 || cornerAt(e->pos()).first >= 0) {
		setCursor(style::cur_pointer);
		return;
	}
	const auto over = entryAt(e->pos());
	if (_over != over) {
		_over = over;
		clearKeyboardFocus();
		_hover.setOver((over >= 0) ? std::optional{ over } : std::nullopt, [=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		if (const auto tip = tooltipAt(over); !tip.isEmpty()) {
			QToolTip::showText(e->globalPosition().toPoint(), tip, this);
		} else {
			QToolTip::hideText();
		}
		update();
	}
}

QString SettingsPage::tooltipAt(int index) const {
	if (index < 0 || index >= int(_entries.size())) {
		return QString();
	}
	const auto &entry = _entries[index];
	const auto &padding = st::settingsPadding;
	if (entry.navigation) {
		return QString();
	} else if (entry.type == Type::Row) {
		const auto left = padding.left() + ((entry.icon || entry.paintIcon) ? st::settingsRowTextLeft : 0);
		const auto rawValue = entry.value ? entry.value() : QString();
		const auto maxValueWidth = std::max((width() - left - padding.right()) / 2, style::ConvertScale(40));
		const auto valueWidth = std::min(st::normalFont->width(rawValue), maxValueWidth);
		const auto titleWidth = std::max(width() - left - padding.right() - valueWidth - (valueWidth > 0 ? 12 : 0), 0);
		const auto titleElided = st::settingsRowFont->width(entry.text) > titleWidth;
		const auto valueElided = !rawValue.isEmpty() && st::normalFont->width(rawValue) > maxValueWidth;
		if (titleElided && valueElided) {
			return entry.text + u": "_q + rawValue;
		} else if (titleElided) {
			return entry.text;
		} else if (valueElided) {
			return rawValue;
		}
	} else if (entry.type == Type::Radio) {
		const auto r = double(style::ConvertScale(9));
		const auto left = padding.left() + int(2 * r) + style::ConvertScale(16);
		const auto textWidth = std::max(width() - left - padding.right(), 0);
		if (st::settingsRowFont->width(entry.text) > textWidth) {
			return entry.text;
		}
	} else if (entry.type == Type::Toggle) {
		const auto left = padding.left() + (entry.icon ? st::settingsRowTextLeft : 0);
		const auto switchLeft = width() - padding.right() - st::settingsToggleWidth - ToggleOverhang().right();
		const auto textWidth = std::max(switchLeft - 12 - left, 0);
		if (st::settingsRowFont->width(entry.text) > textWidth) {
			return entry.text;
		}
	} else if (entry.type == Type::Button) {
		const auto left = padding.left() + (entry.icon ? st::settingsRowTextLeft : 0);
		const auto textWidth = std::max(width() - left - padding.right(), 0);
		if (st::settingsRowFont->width(entry.text) > textWidth) {
			return entry.text;
		}
	}
	return QString();
}

void SettingsPage::leaveEventHook(QEvent *e) {
	_over = -1;
	_hover.clear([=] { update(); });
	QToolTip::hideText();
}

void SettingsPage::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto slider = sliderAt(e->pos()); slider >= 0) {
		_sliding = slider;
		slideTo(slider, e->pos().x(), true);
		return;
	}
	if (const auto [entry, corner] = cornerAt(e->pos()); entry >= 0) {
		const auto prev = _entries[entry].sliderValue();
		if (prev != corner) {
			_cornerFrom = prev;
			_entries[entry].sliderSet(corner);
			_cornerAnim.start([=] { update(); }, 0., 1., 140, anim::easeOutCirc);
			update();
		}
		return;
	}
	if (const auto [entry, tile] = tileAt(e->pos()); entry >= 0) {
		_pressedTile = { entry, tile };
		return;
	}
	const auto index = entryAt(e->pos());
	if (index < 0) {
		return;
	}
	const auto &entry = _entries[index];
	_rippleIndex = index;
	_ripple = std::make_unique<Ui::RippleAnimation>(
		st::defaultRippleAnimation,
		entry.navigation
			? Ui::RippleAnimation::RoundRectMask(rowSurface(entry).size(), st::settingsNavigationRadius)
			: Ui::RippleAnimation::RectMask(QSize(width(), entry.height)),
		[=] { update(); });
	_ripple->add(e->pos() - rowSurface(entry).topLeft());
	_pressed = index;
}

void SettingsPage::mouseReleaseEvent(QMouseEvent *e) {
	if (std::exchange(_sliding, -1) >= 0) {
		return;
	}
	if (const auto pressed = std::exchange(_pressedTile, { -1, -1 }); pressed.first >= 0) {
		if (tileAt(e->pos()) == pressed) {
			const auto choose = _entries[pressed.first].tiles[pressed.second].choose;
			const auto weak = QPointer<SettingsPage>(this);
			QTimer::singleShot(0, this, [=] {
				choose();
				if (weak) {
					weak->update();
				}
			});
		}
		return;
	}
	if (_ripple) {
		_ripple->lastStop();
	}
	const auto pressed = std::exchange(_pressed, -1);
	if (pressed >= 0 && pressed == entryAt(e->pos())) {
		auto &entry = _entries[pressed];
		if (entry.type == Type::Toggle) {
			const auto on = !entry.checked();
			entry.animation->start([=] { update(); }, on ? 0. : 1., on ? 1. : 0., ToggleDuration());
			entry.toggled(on);
			return;
		} else if (entry.type == Type::Radio) {
			const auto fade = [&](int i) {
				auto &other = _entries[i];
				if (other.checked()) {
					other.animation->start([=] { update(); }, 1., 0., ToggleDuration());
				}
			};
			for (auto i = pressed - 1; i >= 0 && _entries[i].type == Type::Radio; --i) {
				fade(i);
			}
			for (auto i = pressed + 1; i < int(_entries.size()) && _entries[i].type == Type::Radio; ++i) {
				fade(i);
			}
			entry.animation->start([=] { update(); }, 0., 1., ToggleDuration());
		}
		const auto click = entry.click;
		if (click) {
			const auto weak = QPointer<SettingsPage>(this);
			QTimer::singleShot(0, this, [=] {
				click();
				if (weak) {
					weak->update();
				}
			});
		}
	}
}

QRect SettingsPage::sliderTrack(const Entry &entry) const {
	const auto &padding = st::settingsPadding;
	return QRect(padding.left() + 6, entry.top + st::settingsSliderHeight - 22, width() - padding.left() - padding.right() - 12, 4);
}

int SettingsPage::sliderAt(QPoint point) const {
	for (auto i = 0; i != int(_entries.size()); ++i) {
		const auto &entry = _entries[i];
		if (entry.type == Type::Slider
			&& sliderTrack(entry).adjusted(-10, -14, 10, 14).contains(point)) {
			return i;
		}
	}
	return -1;
}

void SettingsPage::slideTo(int index, int x, bool animated) {
	const auto &entry = _entries[index];
	const auto track = sliderTrack(entry);
	const auto count = int(entry.values.size());
	if (count < 2) {
		return;
	}
	const auto step = track.width() / double(count - 1);
	const auto k = std::clamp(int(std::round((x - track.x()) / step)), 0, count - 1);
	const auto current = entry.sliderValue();
	if (current != entry.values[k]) {
		auto oldIdx = 0;
		for (auto i = 0; i != count; ++i) {
			if (entry.values[i] == current) {
				oldIdx = i;
			}
		}
		const auto &animation = entry.animation;
		const auto from = animation->animating() ? animation->value(double(k)) : double(oldIdx);
		entry.sliderSet(entry.values[k]);
		if (animated && !anim::Disabled()) {
			animation->start([=] { update(); }, from, double(k), 140, anim::easeOutCirc);
		} else {
			animation->stop();
		}
		update();
	}
}

void SettingsPage::paintSlider(QPainter &p, const Entry &entry) {
	const auto track = sliderTrack(entry);
	const auto count = int(entry.values.size());
	const auto current = entry.sliderValue();
	auto index = 0;
	for (auto k = 0; k != count; ++k) {
		if (entry.values[k] == current) {
			index = k;
		}
	}
	const auto step = (count > 1) ? track.width() / double(count - 1) : 0.;
	const auto pos = (entry.animation && entry.animation->animating())
		? entry.animation->value(double(index))
		: double(index);
	const auto x = track.x() + step * pos;
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgOver);
	p.drawRoundedRect(track, 2, 2);
	p.setBrush(st::windowActiveTextFg);
	p.drawRoundedRect(QRectF(track.x(), track.y(), x - track.x(), track.height()), 2, 2);
	p.setFont(st::normalFont);
	for (auto k = 0; k != count; ++k) {
		const auto cx = track.x() + step * k;
		p.setPen(Qt::NoPen);
		p.setBrush(double(k) <= pos + 0.05 ? st::windowActiveTextFg : st::windowBgOver);
		p.drawEllipse(QPointF(cx, track.center().y() + 0.5), 4., 4.);
		const auto label = entry.enabled
			? u"%1%"_q.arg(entry.values[k])
			: QString::number(entry.values[k]);
		const auto w = st::normalFont->width(label);
		p.setPen(k == index ? st::windowActiveTextFg : st::windowSubTextFg);
		const auto lx = std::clamp(int(cx - w / 2.), 0, width() - w);
		p.drawText(lx, track.y() - 14, label);
	}
	p.setPen(QPen(st::windowActiveTextFg, 2.));
	p.setBrush(st::windowBg);
	p.drawEllipse(QPointF(x, track.center().y() + 0.5), 8., 8.);
}

QRect SettingsPage::screenRect(const Entry &entry) const {
	const auto w = st::settingsCornersScreen.width();
	const auto h = st::settingsCornersScreen.height();
	return QRect((width() - w) / 2, entry.top + (entry.height - h) / 2 - 6, w, h);
}

QRect SettingsPage::cornerRect(const Entry &entry, int corner) const {
	const auto screen = screenRect(entry).marginsRemoved(QMargins(8, 8, 8, 8));
	const auto size = QSize(screen.width() * 2 / 5, screen.height() / 4);
	const auto left = (corner == 1 || corner == 3);
	const auto top = (corner >= 2);
	return QRect(
		left ? screen.x() : screen.right() + 1 - size.width(),
		top ? screen.y() : screen.bottom() + 1 - size.height(),
		size.width(),
		size.height());
}

std::pair<int, int> SettingsPage::cornerAt(QPoint point) const {
	for (auto i = 0; i != int(_entries.size()); ++i) {
		if (_entries[i].type != Type::Corners) {
			continue;
		}
		for (auto corner = 0; corner != 4; ++corner) {
			if (cornerRect(_entries[i], corner).adjusted(-6, -6, 6, 6).contains(point)) {
				return { i, corner };
			}
		}
	}
	return { -1, -1 };
}

void SettingsPage::paintCorners(QPainter &p, const Entry &entry) {
	auto hq = PainterHighQualityEnabler(p);
	const auto screen = screenRect(entry);
	p.setPen(QPen(st::windowSubTextFg, 2.));
	p.setBrush(st::windowBgOver);
	p.drawRoundedRect(QRectF(screen).adjusted(1, 1, -1, -1), 8, 8);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowSubTextFg);
	p.drawRoundedRect(QRectF(screen.center().x() - 24, screen.bottom() + 4, 48, 5), 2, 2);
	const auto current = entry.sliderValue();
	const auto anim = _cornerAnim.value(1.);
	for (auto corner = 0; corner != 4; ++corner) {
		const auto r = cornerRect(entry, corner);
		const auto t = (corner == current) ? anim : (corner == _cornerFrom) ? (1. - anim) : 0.;
		p.setBrush(anim::color(st::boxBg, st::windowActiveTextFg, t));
		if (t < 1.) {
			p.setPen(QPen(st::windowSubTextFg, 1.));
		} else {
			p.setPen(Qt::NoPen);
		}
		p.drawRoundedRect(QRectF(r), 4, 4);
		if (t > 0.05) {
			auto line = st::boxBg->c;
			line.setAlphaF(t);
			p.setBrush(line);
			p.setPen(Qt::NoPen);
			p.drawRoundedRect(QRectF(r.x() + 6, r.y() + r.height() / 3. - 1.5, r.width() * 0.6, 3), 1.5, 1.5);
			p.drawRoundedRect(QRectF(r.x() + 6, r.y() + r.height() * 2 / 3. - 1.5, r.width() * 0.4, 3), 1.5, 1.5);
		}
	}
}

SettingsPage::Grid SettingsPage::TileGrid(int count, int width) {
	const auto &padding = st::settingsPadding;
	const auto avail = std::max(width - padding.left() - padding.right(), 1);
	constexpr auto kMinGap = 12;
	const auto cols = (count == 4 || count == 5) ? count : std::clamp(count, 1, 3);
	const auto size = std::max(std::min(st::settingsTileSize, (avail - (cols - 1) * kMinGap) / cols), 1);
	// Spread over a narrow page, but not to the ends of a wide one.
	const auto step = (cols > 1)
		? std::min((avail - size) / float64(cols - 1), float64(size + style::ConvertScale(30)))
		: 0.;
	return { cols, size, step };
}

QRect SettingsPage::tileRect(const Entry &entry, int k) const {
	const auto grid = TileGrid(int(entry.tiles.size()), width());
	const auto row = k / grid.cols;
	const auto col = k % grid.cols;
	const auto x = st::settingsPadding.left() + int(std::round(col * grid.step));
	return QRect(x, entry.top + 6 + row * (grid.size + 32), grid.size, grid.size);
}

std::pair<int, int> SettingsPage::tileAt(QPoint point) const {
	for (auto i = 0; i != int(_entries.size()); ++i) {
		const auto &entry = _entries[i];
		if (entry.type != Type::Tiles) {
			continue;
		}
		for (auto k = 0; k != int(entry.tiles.size()); ++k) {
			if (tileRect(entry, k).adjusted(0, 0, 0, 24).contains(point)) {
				return { i, k };
			}
		}
	}
	return { -1, -1 };
}

void SettingsPage::paintTiles(QPainter &p, const Entry &entry) {
	auto hq = PainterHighQualityEnabler(p);
	for (auto k = 0; k != int(entry.tiles.size()); ++k) {
		const auto &tile = entry.tiles[k];
		const auto r = tileRect(entry, k);
		auto path = QPainterPath();
		path.addRoundedRect(QRectF(r), 10, 10);
		p.save();
		p.setClipPath(path);
		tile.paint(p, r);
		p.restore();
		if (tile.selected()) {
			p.setPen(QPen(st::windowActiveTextFg, 2.5));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(r).adjusted(1.25, 1.25, -1.25, -1.25), 9, 9);
			const auto badge = QRectF(r.right() - 20, r.top() + 6, 15, 15);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(badge);
			p.setPen(QPen(st::windowFgActive->c, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			const auto c = badge.center();
			p.drawLine(c + QPointF(-3.2, 0.2), c + QPointF(-0.8, 2.5));
			p.drawLine(c + QPointF(-0.8, 2.5), c + QPointF(3.4, -2.2));
		} else {
			p.setPen(QPen(st::shadowFg, 1.));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
		}
		p.setFont(st::normalFont);
		p.setPen(tile.selected() ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			QRect(r.x() - 6, r.bottom() + 6, r.width() + 12, st::normalFont->height),
			Qt::AlignHCenter | Qt::AlignVCenter,
			st::normalFont->elided(tile.label, r.width() + 10));
	}
}

int SettingsPage::entryAt(QPoint point) const {
	for (auto i = 0; i != int(_entries.size()); ++i) {
		const auto &entry = _entries[i];
		const auto clickable = (entry.type == Type::Row)
			|| (entry.type == Type::Cover)
			|| (entry.type == Type::Radio)
			|| (entry.type == Type::Button)
			|| (entry.type == Type::Toggle && entry.enabled);
		if (clickable && point.y() >= entry.top && point.y() < entry.top + entry.height) {
			return i;
		}
	}
	return -1;
}

} // namespace Window
