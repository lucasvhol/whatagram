// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/player_bar.h"

#include "media/audio_player.h"
#include "media/playback.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_widgets.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>
#include <QtWidgets/QToolTip>

namespace Media {
namespace {

constexpr auto kVolumeStep = 0.05;

// Sizes written for 100% interface scale.
int Px(int value) {
	return style::ConvertScale(value);
}

} // namespace

PlayerBar::PlayerBar(QWidget *parent, not_null<AudioPlayer*> player)
: RpWidget(parent)
, _player(player)
, _play(this, st::playerBarPlay)
, _close(this, st::playerBarClose) {
	setMouseTracking(true);
	resize(width(), st::playerBarHeight);
	_play->setClickedCallback([=] { _player->toggle(); });
	_close->setClickedCallback([=] { _player->stop(); });
	_player->updates() | rpl::on_next([=] {
		_play->setIconOverride(
			_player->playing() ? &st::playerBarPauseIcon : nullptr,
			_player->playing() ? &st::playerBarPauseIcon : nullptr);
		update();
	}, lifetime());
}

rpl::producer<std::pair<QString, QString>> PlayerBar::showRequests() const {
	return _showRequests.events();
}

rpl::producer<int> PlayerBar::stepRequests() const {
	return _stepRequests.events();
}

void PlayerBar::showSpeedMenu() {
	if (!_player->track()) {
		return;
	}
	_speedMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	FillSpeedMenu(_speedMenu.get(), _player->speed(), [=](double speed) {
		_player->setSpeed(speed);
	});
	// Under the button, its right edge on the button's: clear of close.
	const auto r = speedRect();
	_speedMenu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	_speedMenu->popup(mapToGlobal(QPoint(r.right(), r.bottom() + 1)));
}

QRect PlayerBar::prevRect() const {
	const auto h = height() - st::playerBarProgress;
	return QRect(st::playerBarPadding, (h - Px(28)) / 2, Px(24), Px(28));
}

QRect PlayerBar::nextRect() const {
	const auto h = height() - st::playerBarProgress;
	return QRect(_play->x() + _play->width() + Px(2), (h - Px(28)) / 2, Px(24), Px(28));
}

QRect PlayerBar::speedRect() const {
	const auto w = st::semiboldFont->width(FormatSpeed(1.75)) + Px(12);
	// A gap before the close button, so the two never meet.
	return QRect(_close->x() - w - Px(10), 0, w, height() - st::playerBarProgress);
}

QRect PlayerBar::volumeSliderRect() const {
	const auto h = height() - st::playerBarProgress;
	const auto w = Px(54);
	return QRect(speedRect().x() - w - Px(8), (h - Px(16)) / 2, w, Px(16));
}

QRect PlayerBar::muteRect() const {
	const auto h = height() - st::playerBarProgress;
	return QRect(volumeSliderRect().x() - Px(26), (h - Px(24)) / 2, Px(22), Px(24));
}

QRect PlayerBar::titleRect() const {
	const auto left = nextRect().right() + Px(8);
	return QRect(left, 0, std::max(muteRect().x() - left - Px(8), 0), height() - st::playerBarProgress);
}

void PlayerBar::resizeEvent(QResizeEvent *e) {
	const auto h = height() - st::playerBarProgress;
	_play->moveToLeft(st::playerBarPadding + Px(26), (h - _play->height()) / 2);
	_close->moveToRight(st::playerBarPadding / 2, (h - _close->height()) / 2);
}

void PlayerBar::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);
	const auto &track = _player->track();
	if (!track) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);

	// Prev / Next step buttons.
	const auto paintStep = [&](QRect r, bool next, bool over) {
		if (over) {
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawEllipse(r.center(), Px(12), Px(12));
		}
		p.setPen(Qt::NoPen);
		p.setBrush(over ? st::windowActiveTextFg : st::menuIconFg);
		const auto c = QPointF(r.center());
		const auto one = Px(100) / 100.;
		const auto dir = next ? one : -one;
		p.drawPolygon(QPolygonF({
			c + QPointF(-4 * dir, -5 * one),
			c + QPointF(-4 * dir, 5 * one),
			c + QPointF(3 * dir, 0),
		}));
		p.fillRect(
			QRectF(c.x() + (next ? 3.5 : -5.5) * one, c.y() - 5. * one, 2. * one, 10. * one),
			over ? st::windowActiveTextFg : st::menuIconFg);
	};
	paintStep(prevRect(), false, _overPrev);
	paintStep(nextRect(), true, _overNext);

	// Cover art (when audio has embedded art) + two-line title/artist metadata + elapsed time.
	const auto title = titleRect();
	auto textLeft = title.x();
	if (!track->coverArt.isNull() && title.width() > Px(60)) {
		const auto artSize = Px(32);
		const auto art = QRect(textLeft, (title.height() - artSize) / 2, artSize, artSize);
		auto clip = QPainterPath();
		clip.addRoundedRect(art, Px(6), Px(6));
		p.save();
		p.setClipPath(clip);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		p.drawImage(art, track->coverArt, Ui::Whatagram::CoverSourceRect(track->coverArt.size(), art.size()));
		p.restore();
		textLeft += artSize + Px(8);
	}
	const auto primaryTitle = !track->trackTitle.isEmpty() ? track->trackTitle : track->title;
	const auto time = _player->buffering()
		? u"Buffering\u2026"_q
		: (FormatDuration(_player->positionMs()) + u" / "_q + FormatDuration(_player->durationMs()));
	const auto timeW = st::normalFont->width(time) + Px(10);
	const auto textAvail = std::max(title.right() + 1 - textLeft - timeW, 0);
	const auto top = (title.height() - st::semiboldFont->height - st::normalFont->height) / 2;

	p.setFont(st::semiboldFont);
	p.setPen(_overTitle ? st::windowActiveTextFg : st::windowBoldFg);
	p.drawText(textLeft, top + st::semiboldFont->ascent, st::semiboldFont->elided(primaryTitle, textAvail));

	QString subtitle;
	if (!track->trackArtist.isEmpty()) {
		subtitle = track->trackArtist;
		if (!track->trackAlbum.isEmpty()) {
			subtitle += u" \u00B7 "_q + track->trackAlbum;
		}
	} else {
		const auto date = QDateTime::fromSecsSinceEpoch(track->ts);
		subtitle = Ui::Whatagram::MessageTime(track->ts) + u", "_q + QLocale().toString(date.date(), QLocale::ShortFormat);
	}
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(textLeft, top + st::semiboldFont->height + st::normalFont->ascent, st::normalFont->elided(subtitle, textAvail));
	p.drawText(
		QRect(title.right() + 1 - timeW, title.y(), timeW, title.height()),
		Qt::AlignVCenter | Qt::AlignRight,
		time);

	// Mute speaker glyph.
	const auto mr = muteRect();
	const auto &volIcon = _player->muted() ? st::mediaViewVolumeOffIcon : st::mediaViewVolume.icon;
	if (mr.width() > 0) {
		const auto color = (_overMute ? st::windowActiveTextFg : st::menuIconFg)->c;
		p.save();
		p.translate(mr.center());
		p.scale(0.6, 0.6);
		volIcon.paint(p, -volIcon.width() / 2, -volIcon.height() / 2, width(), color);
		p.restore();
	}

	// Volume slider.
	const auto vol = volumeSliderRect();
	if (vol.width() > 12) {
		const auto ratio = _player->muted() ? 0. : std::clamp(_player->volume(), 0., 1.);
		const auto thick = Px(3);
		const auto vline = QRectF(vol.x(), vol.y() + (vol.height() - thick) / 2., vol.width(), thick);
		const auto filled = vline.width() * ratio;
		p.setPen(Qt::NoPen);
		p.setBrush(st::shadowFg);
		p.drawRoundedRect(vline, thick / 2., thick / 2.);
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(vline.x(), vline.y(), filled, thick), thick / 2., thick / 2.);
		p.drawEllipse(QPointF(vline.x() + filled, vline.center().y()), Px(4), Px(4));
	}

	// Speed: highlighted when not 1x.
	const auto speed = speedRect();
	p.setFont(st::semiboldFont);
	p.setPen((_player->speed() != 1.)
		? st::windowActiveTextFg
		: _overSpeed ? st::windowBoldFg : st::windowSubTextFg);
	p.drawText(speed, Qt::AlignCenter, FormatSpeed(_player->speed()));

	// Scrubber progress along the bottom edge (thickens and shows knob on hover/seek).
	const auto barH = (_overProgress || _seeking) ? Px(5) : int(st::playerBarProgress);
	const auto line = QRect(0, height() - barH, width(), barH);
	p.fillRect(line, st::shadowFg);
	const auto fillW = int(line.width() * _player->progress());
	p.fillRect(QRect(line.x(), line.y(), fillW, line.height()), st::windowActiveTextFg);
	if (_overProgress || _seeking) {
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		const auto knob = Px(5);
		p.drawEllipse(QPoint(std::clamp(fillW, knob, std::max(width() - knob, knob)), height() - barH / 2), knob, knob);
	}
}

void PlayerBar::setVolumeAt(int x) {
	const auto vol = volumeSliderRect();
	_player->setVolume(double(x - vol.x()) / std::max(vol.width(), 1));
}

void PlayerBar::mouseMoveEvent(QMouseEvent *e) {
	if (_seeking) {
		const auto frac = std::clamp(double(e->pos().x()) / std::max(width(), 1), 0., 1.);
		_player->seek(frac);
		if (_player->durationMs() > 0) {
			QToolTip::showText(e->globalPosition().toPoint(), FormatDuration(qint64(frac * _player->durationMs())), this);
		}
		return;
	} else if (_adjustingVolume) {
		setVolumeAt(e->pos().x());
		return;
	}
	const auto overSpeed = speedRect().contains(e->pos());
	const auto overTitle = titleRect().contains(e->pos());
	const auto overVolume = volumeSliderRect().contains(e->pos());
	const auto overMute = muteRect().contains(e->pos());
	const auto overPrev = prevRect().contains(e->pos());
	const auto overNext = nextRect().contains(e->pos());
	const auto overProgress = e->pos().y() >= height() - st::playerBarSeekArea;
	if (overProgress && _player->durationMs() > 0) {
		const auto frac = std::clamp(double(e->pos().x()) / std::max(width(), 1), 0., 1.);
		QToolTip::showText(e->globalPosition().toPoint(), FormatDuration(qint64(frac * _player->durationMs())), this);
	} else {
		QToolTip::hideText();
	}
	if (overSpeed) {
		QToolTip::showText(e->globalPosition().toPoint(), u"Speed (right-click for all)"_q, this);
	}
	if (_overSpeed != overSpeed || _overTitle != overTitle
		|| _overPrev != overPrev || _overNext != overNext
		|| _overMute != overMute || _overProgress != overProgress) {
		_overSpeed = overSpeed;
		_overTitle = overTitle;
		_overPrev = overPrev;
		_overNext = overNext;
		_overMute = overMute;
		_overProgress = overProgress;
		update();
	}
	setCursor((overSpeed || overTitle || overVolume || overMute || overPrev || overNext || overProgress)
		? style::cur_pointer
		: style::cur_default);
}

void PlayerBar::leaveEventHook(QEvent *e) {
	_overSpeed = _overTitle = _overPrev = _overNext = _overMute = _overProgress = false;
	QToolTip::hideText();
	update();
}

void PlayerBar::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || !_player->track()) {
		return;
	}
	if (e->pos().y() >= height() - st::playerBarSeekArea) {
		_seeking = true;
		_player->seek(double(e->pos().x()) / std::max(width(), 1));
	} else if (prevRect().contains(e->pos())) {
		_stepRequests.fire(-1);
	} else if (nextRect().contains(e->pos())) {
		_stepRequests.fire(1);
	} else if (muteRect().contains(e->pos())) {
		_player->setMuted(!_player->muted());
	} else if (volumeSliderRect().contains(e->pos())) {
		_adjustingVolume = true;
		setVolumeAt(e->pos().x());
	} else if (speedRect().contains(e->pos())) {
		_player->cycleSpeed();
	} else if (titleRect().contains(e->pos())) {
		const auto &track = *_player->track();
		_showRequests.fire({ track.chat, track.id });
	}
}

void PlayerBar::mouseReleaseEvent(QMouseEvent *e) {
	_seeking = false;
	if (std::exchange(_adjustingVolume, false)) {
		_player->saveVolume();
	}
	update();
}

void PlayerBar::contextMenuEvent(QContextMenuEvent *e) {
	if (speedRect().contains(e->pos())) {
		showSpeedMenu();
	}
}

void PlayerBar::wheelEvent(QWheelEvent *e) {
	const auto over = muteRect().united(volumeSliderRect());
	if (!over.contains(e->position().toPoint()) || !e->angleDelta().y()) {
		e->ignore();
		return;
	}
	const auto now = _player->muted() ? 0. : _player->volume();
	_player->setVolume(now + kVolumeStep * e->angleDelta().y() / 120.);
	_player->saveVolume();
}

} // namespace Media
