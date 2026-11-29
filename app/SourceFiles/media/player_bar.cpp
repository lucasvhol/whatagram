// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/player_bar.h"

#include "media/audio_player.h"
#include "ui/helpers.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_widgets.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QPainter>
#include <QtGui/QtEvents>

namespace Media {
namespace {

QString FormatTime(qint64 ms) {
	const auto secs = int(ms / 1000);
	return u"%1:%2"_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'));
}

} // namespace

PlayerBar::PlayerBar(QWidget *parent, not_null<AudioPlayer*> player)
: RpWidget(parent)
, _player(player)
, _play(this, st::playerBarPlay)
, _close(this, st::playerBarClose) {
	setMouseTracking(true);
	resize(width(), st::playerBarHeight);
	_speedMenuTimer.setSingleShot(true);
	_speedMenuTimer.setInterval(250);
	connect(&_speedMenuTimer, &QTimer::timeout, [=] { showSpeedMenu(); });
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

QString PlayerBar::speedText() const {
	return QString::number(_player->speed()) + u"X"_q;
}

void PlayerBar::showSpeedMenu() {
	if ((_speedMenu && _speedMenu->isVisible()) || !_player->track()) {
		return;
	}
	_speedMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	for (const auto speed : AudioPlayer::Speeds()) {
		const auto label = QString::number(speed) + u"x"_q
			+ ((speed == _player->speed()) ? u"  ✓"_q : QString());
		_speedMenu->addAction(label, [=] { _player->setSpeed(speed); });
	}
	const auto r = speedRect();
	_speedMenu->popup(mapToGlobal(QPoint(r.x(), r.bottom() + 1)));
}

QRect PlayerBar::speedRect() const {
	const auto w = st::semiboldFont->width(u"1.75X"_q) + 12;
	return QRect(_close->x() - w, 0, w, height() - st::playerBarProgress);
}

QRect PlayerBar::titleRect() const {
	const auto left = _play->x() + _play->width();
	return QRect(left, 0, std::max(speedRect().x() - left - 8, 0), height() - st::playerBarProgress);
}

void PlayerBar::resizeEvent(QResizeEvent *e) {
	const auto h = height() - st::playerBarProgress;
	_play->moveToLeft(st::playerBarPadding, (h - _play->height()) / 2);
	_close->moveToRight(st::playerBarPadding / 2, (h - _close->height()) / 2);
}

void PlayerBar::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);
	const auto &track = _player->track();
	if (!track) {
		return;
	}
	// Who and when, then elapsed / total, as tdesktop's panel.
	const auto title = titleRect();
	const auto date = QDateTime::fromSecsSinceEpoch(track->ts);
	const auto when = Ui::Telezap::MessageTime(track->ts) + u", "_q + QLocale().toString(date.date(), QLocale::ShortFormat);
	const auto time = FormatTime(_player->positionMs()) + u" / "_q + FormatTime(_player->durationMs());
	p.setFont(st::semiboldFont);
	p.setPen(_overTitle ? st::windowActiveTextFg : st::windowBoldFg);
	const auto nameWidth = std::min(st::semiboldFont->width(track->title), title.width() / 2);
	const auto baseline = title.y() + (title.height() - st::semiboldFont->height) / 2 + st::semiboldFont->ascent;
	p.drawText(title.x(), baseline, st::semiboldFont->elided(track->title, nameWidth));
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto rest = title.width() - nameWidth - 8;
	p.drawText(title.x() + nameWidth + 8, baseline, st::normalFont->elided(when + u"  "_q + time, std::max(rest, 0)));

	// Speed: highlighted when not 1x.
	const auto speed = speedRect();
	p.setFont(st::semiboldFont);
	p.setPen((_player->speed() != 1.)
		? st::windowActiveTextFg
		: _overSpeed ? st::windowBoldFg : st::windowSubTextFg);
	p.drawText(speed, Qt::AlignCenter, speedText());

	// Progress along the bottom edge.
	const auto line = QRect(0, height() - st::playerBarProgress, width(), st::playerBarProgress);
	p.fillRect(line, st::shadowFg);
	p.fillRect(QRect(line.x(), line.y(), int(line.width() * _player->progress()), line.height()), st::windowActiveTextFg);
}

void PlayerBar::mouseMoveEvent(QMouseEvent *e) {
	const auto overSpeed = speedRect().contains(e->pos());
	const auto overTitle = titleRect().contains(e->pos());
	const auto overProgress = e->pos().y() >= height() - st::playerBarSeekArea;
	if (overSpeed && !_overSpeed) {
		_speedMenuTimer.start(); // hover a moment: the menu opens
	} else if (!overSpeed) {
		_speedMenuTimer.stop();
	}
	if (_overSpeed != overSpeed || _overTitle != overTitle) {
		_overSpeed = overSpeed;
		_overTitle = overTitle;
		update();
	}
	setCursor((overSpeed || overTitle || overProgress) ? style::cur_pointer : style::cur_default);
}

void PlayerBar::leaveEventHook(QEvent *e) {
	_speedMenuTimer.stop();
	_overSpeed = _overTitle = false;
	update();
}

void PlayerBar::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || !_player->track()) {
		return;
	}
	if (e->pos().y() >= height() - st::playerBarSeekArea) {
		_player->seek(double(e->pos().x()) / std::max(width(), 1));
	} else if (speedRect().contains(e->pos())) {
		_speedMenuTimer.stop();
		showSpeedMenu();
	} else if (titleRect().contains(e->pos())) {
		const auto &track = *_player->track();
		_showRequests.fire({ track.chat, track.id });
	}
}

} // namespace Media
