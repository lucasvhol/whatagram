// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/sound_pack_selector.h"

#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/painter.h"

#include <QtCore/QPointer>
#include <QtGui/QtEvents>
#include <QtWidgets/QToolTip>

#include <algorithm>
#include <utility>

namespace Window {

SoundPackSelector::SoundPackSelector(
	QWidget *parent,
	bool includeCustom,
	Fn<void()> onChanged)
: RpWidget(parent)
, _onChanged(std::move(onChanged)) {
	setMouseTracking(true);
	setFocusPolicy(Qt::TabFocus);
	setAccessibleName(u"Sound pack"_q);
	_items = {
		{ SoundPack::WhatagramDay, SoundPackName(SoundPack::WhatagramDay), true },
		{ SoundPack::WhatagramNight, SoundPackName(SoundPack::WhatagramNight), true },
		{ SoundPack::Telegram, SoundPackName(SoundPack::Telegram), true },
	};
	if (includeCustom) {
		_items.push_back({ SoundPack::Custom, SoundPackName(SoundPack::Custom), false });
	}
	resize(width(), naturalHeight());
}

SoundPackSelector::~SoundPackSelector() {
	StopSoundPreview();
}

int SoundPackSelector::naturalHeight() const {
	return int(_items.size()) * st::settingsRowHeight;
}

int SoundPackSelector::resizeGetHeight(int newWidth) {
	return naturalHeight();
}

QRect SoundPackSelector::rowRect(int index) const {
	return QRect(0, index * st::settingsRowHeight, width(), st::settingsRowHeight);
}

QRect SoundPackSelector::previewRect(int index) const {
	if (index < 0 || index >= int(_items.size()) || !_items[index].previewable) {
		return {};
	}
	const auto r = rowRect(index);
	const auto side = style::ConvertScale(34);
	return QRect(
		r.right() + 1 - st::settingsPadding.right() - side,
		r.y() + (r.height() - side) / 2,
		side,
		side);
}

int SoundPackSelector::rowAt(QPoint pos) const {
	for (auto i = 0; i != int(_items.size()); ++i) {
		if (rowRect(i).contains(pos)) {
			return i;
		}
	}
	return -1;
}

bool SoundPackSelector::overPreviewAt(int index, QPoint pos) const {
	const auto pr = previewRect(index);
	return !pr.isEmpty() && pr.contains(pos);
}

void SoundPackSelector::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto &padding = st::settingsPadding;
	const auto activePack = CurrentSoundPack();
	for (auto i = 0; i != int(_items.size()); ++i) {
		const auto &item = _items[i];
		const auto rr = rowRect(i);
		const auto rowHovered = (_overRow == i && !_overPreview);
		if (rowHovered) {
			p.fillRect(rr, st::windowBgOver);
		}
		const auto selected = (item.pack == activePack);
		auto hq = PainterHighQualityEnabler(p);
		const auto r = double(style::ConvertScale(9));
		const auto c = QPointF(padding.left() + r, rr.y() + rr.height() / 2.);
		p.setPen(QPen(selected ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 2.));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(c, r, r);
		if (selected) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(c, r * 5. / 9., r * 5. / 9.);
			if (hasFocus()) {
				const auto stroke = style::ConvertScale(2);
				p.setPen(QPen(st::windowBgActive, stroke));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(
					QRectF(rr).adjusted(stroke, stroke, -stroke, -stroke),
					st::toggleRowRadius,
					st::toggleRowRadius);
			}
		}
		const auto pr = previewRect(i);
		const auto textLeft = padding.left() + 2 * int(r) + style::ConvertScale(16);
		const auto textRight = pr.isEmpty() ? (width() - padding.right()) : (pr.left() - style::ConvertScale(8));
		p.setFont(st::settingsRowFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			QRect(textLeft, rr.y(), std::max(textRight - textLeft, 0), rr.height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::settingsRowFont->elided(item.title, std::max(textRight - textLeft, 0)));
		if (!pr.isEmpty()) {
			const auto isPreviewing = (_previewing && *_previewing == item.pack);
			const auto overBtn = (_overRow == i && _overPreview);
			const auto downBtn = (_pressedRow == i && _pressedPreview && overBtn);
			if (overBtn || downBtn || isPreviewing) {
				p.setPen(Qt::NoPen);
				auto bg = st::windowBgOver->c;
				if (downBtn) {
					bg = st::windowBgRipple->c;
				}
				p.setBrush(bg);
				p.drawEllipse(pr.adjusted(2, 2, -2, -2));
			}
			const auto fg = (isPreviewing || overBtn)
				? st::windowActiveTextFg->c
				: st::menuIconFg->c;
			p.setPen(Qt::NoPen);
			p.setBrush(fg);
			const auto pc = pr.center();
			if (isPreviewing) {
				p.drawRoundedRect(QRect(pc.x() - 5, pc.y() - 5, 10, 10), 1.5, 1.5);
			} else {
				p.drawPolygon(QPolygon({
					QPoint(pc.x() - 4, pc.y() - 6),
					QPoint(pc.x() + 6, pc.y()),
					QPoint(pc.x() - 4, pc.y() + 6),
				}));
			}
		}
	}
}

void SoundPackSelector::mouseMoveEvent(QMouseEvent *e) {
	const auto idx = rowAt(e->pos());
	const auto overBtn = (idx >= 0) && overPreviewAt(idx, e->pos());
	if (_overRow != idx || _overPreview != overBtn) {
		_overRow = idx;
		_overPreview = overBtn;
		setCursor((idx >= 0) ? style::cur_pointer : style::cur_default);
		if (overBtn) {
			QToolTip::showText(e->globalPosition().toPoint(), u"Preview sound"_q, this);
		} else {
			QToolTip::hideText();
		}
		update();
	}
}

void SoundPackSelector::leaveEventHook(QEvent *e) {
	_overRow = -1;
	_overPreview = false;
	setCursor(style::cur_default);
	QToolTip::hideText();
	update();
}

void SoundPackSelector::hideEvent(QHideEvent *e) {
	if (_previewing) {
		_previewing.reset();
		StopSoundPreview();
		update();
	}
	RpWidget::hideEvent(e);
}

void SoundPackSelector::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	_pressedRow = rowAt(e->pos());
	_pressedPreview = (_pressedRow >= 0) && overPreviewAt(_pressedRow, e->pos());
	update();
}

void SoundPackSelector::mouseReleaseEvent(QMouseEvent *e) {
	const auto row = std::exchange(_pressedRow, -1);
	const auto btn = std::exchange(_pressedPreview, false);
	if (e->button() != Qt::LeftButton || row < 0 || row >= int(_items.size()) || row != _overRow || btn != _overPreview) {
		update();
		return;
	}
	if (btn && _items[row].previewable) {
		togglePreview(_items[row].pack);
	} else {
		choose(_items[row].pack);
	}
}

void SoundPackSelector::togglePreview(SoundPack pack) {
	if (_previewing && *_previewing == pack) {
		_previewing.reset();
		StopSoundPreview();
	} else {
		_previewing = pack;
		const auto guard = QPointer<SoundPackSelector>(this);
		PreviewSound(PackSoundChoice(pack, SoundCategory::IncomingMessage), [guard, pack] {
			if (guard && guard->_previewing && *guard->_previewing == pack) {
				guard->_previewing.reset();
				guard->update();
			}
		});
	}
	update();
}

// Up and Down move the choice, Space plays it.
void SoundPackSelector::keyPressEvent(QKeyEvent *e) {
	auto current = 0;
	for (auto i = 0; i != int(_items.size()); ++i) {
		if (_items[i].pack == CurrentSoundPack()) {
			current = i;
		}
	}
	if (e->key() == Qt::Key_Down && current + 1 < int(_items.size())) {
		choose(_items[current + 1].pack);
	} else if (e->key() == Qt::Key_Up && current > 0) {
		choose(_items[current - 1].pack);
	} else if (e->key() == Qt::Key_Space && _items[current].previewable) {
		togglePreview(_items[current].pack);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void SoundPackSelector::focusInEvent(QFocusEvent *e) {
	RpWidget::focusInEvent(e);
	update();
}

void SoundPackSelector::focusOutEvent(QFocusEvent *e) {
	RpWidget::focusOutEvent(e);
	update();
}

void SoundPackSelector::choose(SoundPack pack) {
	if (CurrentSoundPack() != pack) {
		SetCurrentSoundPack(pack);
		NotifySettingsChanged();
		if (_onChanged) {
			_onChanged();
		}
	}
	update();
}

} // namespace Window
