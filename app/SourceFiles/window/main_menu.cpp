// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_menu.h"
#include "window/status_box.h"

#include "window/theme.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kShowDuration = crl::time(200);

} // namespace

MainMenu::MainMenu(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	std::vector<Action> actions,
	Fn<void()> showProfile)
: RpWidget(parent)
, _core(core)
, _actions(std::move(actions))
, _showProfile(std::move(showProfile))
, _profile(_core->cachedProfile()) {
	if (!_profile.jid.isEmpty()) {
		_core->fetchFullPicture(_profile.jid);
	}
	const auto refreshStatus = [=] { _statusUnseen = HasUnseenStatuses(_core); update(); };
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &changed) {
		if (changed.chat == u"status@broadcast"_q) {
			refreshStatus();
		}
	}, lifetime());
	_core->statusSeenChanged() | rpl::on_next(refreshStatus, lifetime());
	_core->chatsChanged() | rpl::on_next(refreshStatus, lifetime());
	refreshStatus();
	setMouseTracking(true);
	setGeometry(parent->rect());
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		_profile = profile;
		update();
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] { update(); }, lifetime());
	_core->fetchProfile();
	show();
	raise();
	setFocus();
	_shown.start([=] { update(); }, 0., 1., kShowDuration, anim::easeOutCirc);
}

int MainMenu::panelWidth() const {
	return std::min(st::mainMenuWidth, width() - 40);
}

int MainMenu::panelLeft() const {
	const auto shown = _shown.value(_hiding ? 0. : 1.);
	return int(std::round(-panelWidth() * (1. - shown)));
}

QRect MainMenu::footerRect(int index) const {
	const auto left = panelLeft();
	const auto w = panelWidth();
	const auto padding = st::mainMenuCoverPadding;
	const auto rowH = st::normalFont->height + 4;
	const auto y = (index == 0)
		? (height() - padding.bottom() - 2 * rowH - 2)
		: (height() - padding.bottom() - rowH);
	return QRect(left + padding.left(), y, std::max(w - padding.left() - padding.right(), 0), rowH);
}

QRect MainMenu::rowRect(int row) const {
	const auto left = panelLeft();
	if (row == -1) {
		return QRect(left, 0, panelWidth(), st::mainMenuCoverHeight);
	}
	if (row > int(_actions.size())) {
		return footerRect(row - int(_actions.size()) - 1);
	}
	const auto top = st::mainMenuCoverHeight + st::mainMenuSkip + row * st::mainMenuRowHeight;
	return QRect(left, top, panelWidth(), st::mainMenuRowHeight);
}

int MainMenu::rowAt(QPoint point) const {
	for (auto row = -1; row <= int(_actions.size()) + 2; ++row) {
		if (rowRect(row).contains(point)) {
			return row;
		}
	}
	return -2;
}

void MainMenu::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto shown = _shown.value(_hiding ? 0. : 1.);
	// The window dims as the panel comes in.
	auto dim = st::layerBg->c;
	dim.setAlphaF(dim.alphaF() * shown);
	p.fillRect(rect(), dim);

	const auto left = panelLeft();
	const auto w = panelWidth();
	p.fillRect(QRect(left, 0, w, height()), st::windowBg);
	// A soft shadow on the right of the panel.
	Ui::Telezap::PaintEdgeShadow(p, QRect(left + w, 0, 10, height()), true);

	// Cover: photo, name, number; the night switch on its right.
	const auto &padding = st::mainMenuCoverPadding;
	const auto photo = st::mainMenuPhotoSize;
	const auto cover = rowRect(-1);
	if (const auto over = _hover.value(-1); over > 0.) {
		p.fillRect(cover, anim::color(st::windowBg, st::windowBgOver, over));
	}
	_ripple.paint(p, -1, cover.x(), cover.y(), w);
	Ui::Telezap::PaintInitialsUserpic(
		p,
		left + padding.left(),
		padding.top(),
		photo,
		_profile.jid.isEmpty() ? u"me"_q : _profile.jid,
		_profile.name);
	const auto textTop = padding.top() + photo + st::mainMenuNameSkip;
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		left + padding.left(),
		textTop + st::semiboldFont->ascent,
		st::semiboldFont->elided(_profile.name.isEmpty() ? u"My profile"_q : _profile.name, w - padding.left() - padding.right()));
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		left + padding.left(),
		textTop + st::semiboldFont->height + 2 + st::normalFont->ascent,
		_profile.jid.isEmpty() ? QString() : Ui::Telezap::FallbackTitle(_profile.jid));
	p.fillRect(QRect(left, st::mainMenuCoverHeight, w, st::lineWidth), st::shadowFg);

	// Actions, then the night mode switch.
	for (auto row = 0; row <= int(_actions.size()); ++row) {
		const auto r = rowRect(row);
		if (const auto over = _hover.value(row); over > 0.) {
			p.fillRect(r, anim::color(st::windowBg, st::windowBgOver, over));
		}
		_ripple.paint(p, row, r.x(), r.y(), w);
		const auto night = (row == int(_actions.size()));
		const auto &icon = night ? st::menuIconNight : *_actions[row].icon;
		icon.paint(p, r.x() + st::mainMenuIconLeft, r.y() + (r.height() - icon.height()) / 2, w);
		p.setFont(st::mainMenuFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			r.x() + st::mainMenuTextLeft,
			r.y() + (r.height() - st::mainMenuFont->height) / 2 + st::mainMenuFont->ascent,
			night ? u"Night Mode"_q : _actions[row].text);
		if (!night && _actions[row].status && _statusUnseen) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(QPointF(r.right() - 22., r.center().y()), 4., 4.);
		}
		if (night) {
			// tdesktop's toggle switch.
			const auto on = _nightToggle.value(Theme::NightMode() ? 1. : 0.);
			auto hq = PainterHighQualityEnabler(p);
			const auto tw = 34., th = 14.;
			const auto tr = QRectF(r.right() - padding.right() - tw, r.y() + (r.height() - th) / 2., tw, th);
			auto track = anim::color(st::windowSubTextFg, st::windowActiveTextFg, on);
			track.setAlphaF(0.45);
			p.setPen(Qt::NoPen);
			p.setBrush(track);
			p.drawRoundedRect(tr, th / 2., th / 2.);
			const auto knob = 20.;
			const auto x = tr.x() - 2 + (tr.width() - knob + 4) * on;
			p.setBrush(anim::color(st::windowBg, st::windowActiveTextFg, on));
			p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 1.5));
			p.drawEllipse(QRectF(x, tr.center().y() - knob / 2., knob, knob));
		}
	}
	// Centered version & attribution at the bottom.
	const auto versionText = u"Whatagram Desktop \u00B7 v"_q + QCoreApplication::applicationVersion();
	const auto authorText = u"Made by @lucasvhol"_q;
	const auto githubText = u"GitHub"_q;
	const auto rowH = st::normalFont->height + 4;
	const auto githubRect = footerRect(1);
	const auto authorRect = footerRect(0);
	const auto versionRect = QRect(left + padding.left(), authorRect.y() - rowH - 2, w - padding.left() - padding.right(), rowH);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(versionRect, Qt::AlignCenter, versionText);

	const auto authorOver = _hover.value(int(_actions.size()) + 1);
	auto authorFont = st::normalFont->f;
	authorFont.setUnderline(authorOver > 0.2);
	p.setFont(authorFont);
	p.setPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, std::max(0.4, authorOver)));
	p.drawText(authorRect, Qt::AlignCenter, authorText);

	const auto githubOver = _hover.value(int(_actions.size()) + 2);
	auto githubFont = st::semiboldFont->f;
	githubFont.setUnderline(githubOver > 0.2);
	p.setFont(githubFont);
	const auto githubColor = anim::color(st::windowSubTextFg, st::windowActiveTextFg, std::max(0.5, githubOver));
	p.setPen(githubColor);
	const auto iconSize = 14;
	const auto textW = QFontMetrics(githubFont).horizontalAdvance(githubText);
	const auto totalW = iconSize + 6 + textW;
	const auto startX = githubRect.x() + (githubRect.width() - totalW) / 2;
	const auto iconY = githubRect.y() + (githubRect.height() - iconSize) / 2;
	{
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		// Compact GitHub octocat silhouette scaled to 14x14.
		const auto sx = iconSize / 16.0;
		const auto sy = iconSize / 16.0;
		path.addEllipse(QRectF(startX + 1 * sx, iconY + 1 * sy, 14 * sx, 14 * sy));
		p.setPen(Qt::NoPen);
		p.setBrush(githubColor);
		p.drawPath(path);
		// Cutout inner mark for crisp octocat look.
		p.setBrush(st::windowBg);
		auto inner = QPainterPath();
		inner.moveTo(startX + 6.2 * sx, iconY + 13.8 * sy);
		inner.lineTo(startX + 6.2 * sx, iconY + 11.7 * sy);
		inner.cubicTo(startX + 4.3 * sx, iconY + 12.1 * sy, startX + 3.9 * sx, iconY + 10.8 * sy, startX + 3.9 * sx, iconY + 10.8 * sy);
		inner.cubicTo(startX + 3.6 * sx, iconY + 10.0 * sy, startX + 3.1 * sx, iconY + 9.8 * sy, startX + 3.1 * sx, iconY + 9.8 * sy);
		inner.cubicTo(startX + 2.5 * sx, iconY + 9.4 * sy, startX + 3.2 * sx, iconY + 9.4 * sy, startX + 3.2 * sx, iconY + 9.4 * sy);
		inner.cubicTo(startX + 3.9 * sx, iconY + 9.5 * sy, startX + 4.3 * sx, iconY + 10.1 * sy, startX + 4.3 * sx, iconY + 10.1 * sy);
		inner.cubicTo(startX + 4.9 * sx, iconY + 11.2 * sy, startX + 5.9 * sx, iconY + 10.9 * sy, startX + 6.3 * sx, iconY + 10.7 * sy);
		inner.cubicTo(startX + 6.4 * sx, iconY + 10.2 * sy, startX + 6.6 * sx, iconY + 9.9 * sy, startX + 6.8 * sx, iconY + 9.7 * sy);
		inner.cubicTo(startX + 5.2 * sx, iconY + 9.5 * sy, startX + 3.5 * sx, iconY + 8.9 * sy, startX + 3.5 * sx, iconY + 6.2 * sy);
		inner.cubicTo(startX + 3.5 * sx, iconY + 5.4 * sy, startX + 3.8 * sx, iconY + 4.8 * sy, startX + 4.3 * sx, iconY + 4.3 * sy);
		inner.cubicTo(startX + 4.2 * sx, iconY + 4.1 * sy, startX + 4.0 * sx, iconY + 3.3 * sy, startX + 4.4 * sx, iconY + 2.3 * sy);
		inner.cubicTo(startX + 4.4 * sx, iconY + 2.3 * sy, startX + 5.0 * sx, iconY + 2.1 * sy, startX + 6.4 * sx, iconY + 3.0 * sy);
		inner.cubicTo(startX + 7.0 * sx, iconY + 2.8 * sy, startX + 7.6 * sx, iconY + 2.7 * sy, startX + 8.2 * sx, iconY + 2.7 * sy);
		inner.cubicTo(startX + 8.8 * sx, iconY + 2.7 * sy, startX + 9.4 * sx, iconY + 2.8 * sy, startX + 10.0 * sx, iconY + 3.0 * sy);
		inner.cubicTo(startX + 11.4 * sx, iconY + 2.1 * sy, startX + 12.0 * sx, iconY + 2.3 * sy, startX + 12.0 * sx, iconY + 2.3 * sy);
		inner.cubicTo(startX + 12.4 * sx, iconY + 3.3 * sy, startX + 12.2 * sx, iconY + 4.1 * sy, startX + 12.1 * sx, iconY + 4.3 * sy);
		inner.cubicTo(startX + 12.6 * sx, iconY + 4.8 * sy, startX + 12.9 * sx, iconY + 5.4 * sy, startX + 12.9 * sx, iconY + 6.2 * sy);
		inner.cubicTo(startX + 12.9 * sx, iconY + 8.9 * sy, startX + 11.2 * sx, iconY + 9.5 * sy, startX + 9.6 * sx, iconY + 9.7 * sy);
		inner.cubicTo(startX + 9.9 * sx, iconY + 10.0 * sy, startX + 10.1 * sx, iconY + 10.4 * sy, startX + 10.1 * sx, iconY + 11.1 * sy);
		inner.lineTo(startX + 10.1 * sx, iconY + 13.8 * sy);
		inner.closeSubpath();
		p.drawPath(inner);
	}
	p.setPen(githubColor);
	p.drawText(
		startX + iconSize + 6,
		githubRect.y() + (githubRect.height() - QFontMetrics(githubFont).height()) / 2 + QFontMetrics(githubFont).ascent(),
		githubText);
}

void MainMenu::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	const auto key = (over >= -1) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(key ? style::cur_pointer : style::cur_default);
	}
}

void MainMenu::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void MainMenu::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto row = rowAt(e->pos());
	if (row < -1) {
		if (e->pos().x() > panelLeft() + panelWidth()) {
			hideAnimated(); // a click on the dimmed window
		}
		return;
	}
	_pressed = row;
	const auto r = rowRect(row);
	_ripple.start(row, r.size(), e->pos() - r.topLeft(), [=] { update(); });
}

void MainMenu::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -2);
	if (pressed >= -1 && pressed == rowAt(e->pos())) {
		activate(pressed);
	}
}

void MainMenu::activate(int row) {
	if (row == int(_actions.size())) {
		// The switch moves; the menu stays.
		const auto night = !Theme::NightMode();
		_nightToggle.start([=] { update(); }, night ? 0. : 1., night ? 1. : 0., 150);
		QTimer::singleShot(160, this, [=] { Theme::SetNightMode(night); update(); });
		return;
	}
	if (row == int(_actions.size()) + 1) {
		hideAnimated();
		QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol"_q));
		return;
	}
	if (row == int(_actions.size()) + 2) {
		hideAnimated();
		QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram"_q));
		return;
	}
	const auto callback = (row == -1) ? _showProfile : _actions[row].callback;
	hideAnimated();
	if (callback) {
		// After the panel starts going, as tdesktop.
		QTimer::singleShot(0, parentWidget(), [=] { callback(); });
	}
}

void MainMenu::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		hideAnimated();
	}
}

void MainMenu::hideAnimated() {
	if (_hiding) {
		return;
	}
	_hiding = true;
	setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto from = _shown.value(1.);
	_shown.start([=] {
		update();
		if (!_shown.animating()) {
			hide();
			deleteLater();
		}
	}, from, 0., 160, anim::easeOutCirc);
}

} // namespace Window
