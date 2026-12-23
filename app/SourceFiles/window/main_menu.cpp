// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/main_menu.h"
#include "window/status_box.h"

#include "window/theme.h"
#include "window/seasonal.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/effects/festive_icons.h"
#include "ui/fade.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/shadow.h"
#include "ui/effects/panel_animation.h"
#include "styles/style_layers.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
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
	const auto refreshStatus = [=] {
		_statusUnseen = HasUnseenStatuses(_core);
		_coverCache = QImage(); // the whole-menu cache shows the dot
		update();
	};
	_core->statusesChanged() | rpl::on_next(refreshStatus, lifetime());
	refreshStatus();
	setMouseTracking(true);
	setGeometry(parent->rect());
	Ui::Whatagram::BindOverlayGeometry(this);
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		_profile = profile;
		_coverCache = QImage();
		update();
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		_coverCache = QImage();
		update();
	}, lifetime());
	style::PaletteChanged() | rpl::on_next([=] {
		// A theme switch can bring or take away a festive pack.
		refreshFestiveIcons();
	}, lifetime());
	SeasonalChanges() | rpl::on_next([=] {
		refreshFestiveIcons();
	}, lifetime());
	refreshFestiveIcons();
	_core->fetchProfile();
	show();
	raise();
	setFocus();
	setupSeasonal();
	const auto telegram = Ui::Whatagram::TelegramAnimationProfile() && !anim::Disabled();
	if (telegram) {
		// LayerStackWidget::BackgroundWidget: the cached menu slides in
		// from the left (_a_mainMenuShown, boxDuration, easeOutCirc) while
		// the background dims (_a_shown, easeOutCirc in, linear out).
		_panelImage = renderPanel();
		_dim.start([=] { update(); }, 0., 1., st::boxDuration, anim::easeOutCirc);
		if (_seasonal) {
			_seasonal->hide(); // shown once the menu is open
		}
	}
	_shown.start([=] {
		update();
		updateSeasonalGeometry();
		if (!_shown.animating()) {
			_panelImage = QImage();
			if (_seasonal) {
				// Like tdesktop's snow: still while the panel comes in.
				_seasonal->show();
				_seasonal->setPaused(false);
				_seasonal->update();
			}
		}
	}, 0., 1., telegram ? st::boxDuration : kShowDuration, anim::easeOutCirc);
}

QImage MainMenu::renderPanel() {
	const auto ratio = style::DevicePixelRatio();
	auto result = QImage(QSize(panelWidth(), height()) * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::transparent);
	auto q = QPainter(&result);
	q.translate(-panelLeft(), 0);
	paintPanel(q);
	q.end();
	return result;
}

void MainMenu::setupSeasonal() {
	const auto prefs = CurrentSeasonalPrefs();
	// Today's, or the festive theme's when its effect follows the theme.
	const auto season = Theme::CurrentEffectSeason();
	// (The festive icons are static: refreshFestiveIcons, animations or not.)
	if (season == Season::None || !prefs.animations || anim::Disabled()) {
		return;
	}
	// Any season's effect can fill the whole menu, not only the snow.
	_fullSnow = prefs.menuSnow;
	const auto coverOnly = [=](QPainter &p, QRect clip) {
		if (_hover.value(-1) > 0.) {
			// Hovered or pressed: live, with its ripple.
			p.fillRect(clip, st::windowBg);
			paintCover(p, 0);
			return;
		}
		const auto ratio = style::DevicePixelRatio();
		const auto size = QSize(panelWidth(), st::mainMenuCoverHeight);
		if (_coverCache.size() != size * ratio) {
			_coverCache = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
			_coverCache.setDevicePixelRatio(ratio);
			_coverCache.fill(st::windowBg->c);
			auto q = QPainter(&_coverCache);
			paintCover(q, 0);
		}
		p.drawImage(clip, _coverCache, QRect(clip.topLeft() * ratio, clip.size() * ratio));
	};
	const auto wholePanel = [=](QPainter &p, QRect clip) {
		if (!panelIdle()) {
			// Hover, press or the night switch moving: drawn live.
			p.save();
			p.translate(-panelLeft(), 0);
			paintPanel(p);
			p.restore();
			return;
		}
		const auto ratio = style::DevicePixelRatio();
		const auto size = QSize(panelWidth(), height());
		if (_coverCache.size() != size * ratio) {
			_coverCache = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
			_coverCache.setDevicePixelRatio(ratio);
			auto q = QPainter(&_coverCache);
			q.translate(-panelLeft(), 0);
			paintPanel(q);
		}
		p.drawImage(clip, _coverCache, QRect(clip.topLeft() * ratio, clip.size() * ratio));
	};
	_seasonal = Ui::CreateChild<Ui::SeasonalEffect>(this, Ui::SeasonalEffect::Args{
		.season = season,
		// Automatic celebrations are rate-limited; a chosen one plays each time.
		.celebrate = IsCelebration(season)
			&& (prefs.mode == SeasonalMode::Custom || TakeAutomaticCelebration(season)),
		.background = _fullSnow ? Fn<void(QPainter&, QRect)>(wholePanel) : Fn<void(QPainter&, QRect)>(coverOnly),
		// The same density as on the cover, about one band per two cover
		// heights (snow layers and drifting sprites alike).
		.snowLayers = _fullSnow ? std::max(1, height() / (2 * st::mainMenuCoverHeight)) : 1,
	});
	_seasonal->setPaused(true);
	if (!_fullSnow) {
		// The name and number stay clear of drifting sprites.
		const auto &padding = st::mainMenuCoverPadding;
		const auto top = padding.top() + st::mainMenuPhotoSize + st::mainMenuNameSkip;
		_seasonal->setExcluded(QRect(
			padding.left() - 4,
			top - 4,
			panelWidth() - padding.left() - padding.right() + 8,
			st::semiboldFont->height + 2 + st::normalFont->height + 8));
	}
	updateSeasonalGeometry();
	sizeValue() | rpl::on_next([=] { updateSeasonalGeometry(); }, _seasonal->lifetime());
	_seasonal->show();
}

void MainMenu::updateSeasonalGeometry() {
	if (_seasonal) {
		// The cover only, above its bottom line; or the whole side menu.
		_seasonal->setGeometry(
			panelLeft(),
			0,
			panelWidth(),
			_fullSnow ? height() : st::mainMenuCoverHeight);
	}
}

void MainMenu::refreshFestiveIcons() {
	const auto pack = Theme::CurrentMenuIconPack();
	const auto exists = [](const QString &path) { return QFile::exists(path); };
	for (auto &action : _actions) {
		const auto id = action.id.isEmpty() ? action.key : action.id;
		action.festiveIcon = FestiveMenuIconResource(pack, id, exists);
	}
	_nightFestiveIcon = FestiveMenuIconResource(pack, u"night"_q, exists);
	_coverCache = QImage(); // the whole-menu cache holds the rows
	update();
}

void MainMenu::paintRowIcon(QPainter &p, const style::icon &icon, const QString &festive, int x, int y, int outerw) {
	// Same box and color as the standard icon; the standard one if the
	// festive artwork can't be loaded.
	const auto box = QRect(x, y, icon.width(), icon.height());
	if (festive.isEmpty() || !Ui::PaintFestiveIcon(p, festive, box, st::menuIconFg->c)) {
		icon.paint(p, x, y, outerw);
	}
}

bool MainMenu::panelIdle() const {
	if (_nightToggle.animating()) {
		return false;
	}
	for (auto row = -1; row <= int(_actions.size()) + 3; ++row) {
		if (_hover.value(row) > 0.) {
			return false;
		}
	}
	return true;
}

void MainMenu::paintPanel(QPainter &p) {
	// The panel's own content, in this widget's coordinates.
	const auto left = panelLeft();
	const auto w = panelWidth();
	p.fillRect(QRect(left, 0, w, height()), st::windowBg);
	paintCover(p, left);
	const auto &padding = st::mainMenuCoverPadding;
	p.fillRect(QRect(left, st::mainMenuCoverHeight, w, st::lineWidth), st::shadowFg);
	paintRows(p, left, w, padding);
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
	const auto footerH = Ui::Whatagram::AppFooterHeight();
	const auto top = height() - padding.bottom() - footerH;
	if (index < 0) {
		return QRect(left + padding.left(), top, std::max(w - padding.left() - padding.right(), 0), footerH);
	}
	return QRect(left + padding.left(), top + index * (rowH + 2), std::max(w - padding.left() - padding.right(), 0), rowH);
}

QRect MainMenu::rowRect(int row) const {
	const auto left = panelLeft();
	if (row == -1) {
		return QRect(left, 0, panelWidth(), st::mainMenuCoverHeight);
	}
	if (row > int(_actions.size())) {
		return footerRect(row - int(_actions.size()) - 1);
	}
	const auto top = rowsTop() + st::mainMenuSkip + rowOffset(row) - _scroll;
	return QRect(left, top, panelWidth(), st::mainMenuRowHeight);
}

bool MainMenu::startsGroup(int row) const {
	// Night mode, the last row, goes with Settings.
	return (row > 0)
		&& (row < int(_actions.size()))
		&& (_actions[row].group != _actions[row - 1].group);
}

int MainMenu::rowOffset(int row) const {
	auto result = row * st::mainMenuRowHeight;
	for (auto i = 1; i <= row; ++i) {
		if (startsGroup(i)) {
			result += st::mainMenuGroupSkip;
		}
	}
	return result;
}

int MainMenu::rowsTop() const {
	return st::mainMenuCoverHeight;
}

int MainMenu::rowsBottom() const {
	return footerRect(-1).y() - st::mainMenuSkip;
}

int MainMenu::maxScroll() const {
	const auto content = st::mainMenuSkip + rowOffset(int(_actions.size())) + st::mainMenuRowHeight;
	return std::max(content - (rowsBottom() - rowsTop()), 0);
}

void MainMenu::wheelEvent(QWheelEvent *e) {
	const auto scroll = std::clamp(_scroll - e->angleDelta().y() / 2, 0, maxScroll());
	if (_scroll != scroll) {
		_scroll = scroll;
		_hover = {};
		update();
	}
}

int MainMenu::rowAt(QPoint point) const {
	for (auto row = -1; row <= int(_actions.size()) + 3; ++row) {
		const auto list = (row >= 0 && row <= int(_actions.size()));
		if (list && (point.y() < rowsTop() || point.y() >= rowsBottom())) {
			continue;
		}
		if (rowRect(row).contains(point)) {
			return row;
		}
	}
	return -2;
}

void MainMenu::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto shown = _shown.value(_hiding ? 0. : 1.);
	const auto left = panelLeft();
	const auto w = panelWidth();
	if (Ui::Whatagram::TelegramAnimationProfile()) {
		p.setOpacity(_dim.value(_hiding ? 0. : 1.));
		p.fillRect(QRect(left + w, 0, width() - left - w, height()), st::layerBg);
		p.setOpacity(1.);
		Ui::Shadow::paint(p, QRect(left, 0, w, height()), width(), st::boxRoundShadow, RectPart::Right);
		if (!_panelImage.isNull()) {
			// The menu's cached image, as tdesktop's _mainMenuCache.
			p.drawImage(left, 0, _panelImage);
			return;
		}
	} else {
		// The window dims as the panel comes in.
		auto dim = st::layerBg->c;
		dim.setAlphaF(dim.alphaF() * shown);
		p.fillRect(rect(), dim);
		// A soft shadow on the right of the panel.
		Ui::Whatagram::PaintEdgeShadow(p, QRect(left + w, 0, 10, height()), true);
	}
	// Under the seasonal layer, if any.
	paintPanel(p);
}

void MainMenu::paintCover(QPainter &p, int left) {
	const auto w = panelWidth();
	const auto &padding = st::mainMenuCoverPadding;
	const auto photo = st::mainMenuPhotoSize;
	const auto cover = QRect(left, 0, w, st::mainMenuCoverHeight);
	if (const auto over = _hover.value(-1); over > 0.) {
		p.fillRect(cover, anim::color(st::windowBg, st::windowBgOver, over));
	}
	_ripple.paint(p, -1, cover.x(), cover.y(), w);
	Ui::Whatagram::PaintInitialsUserpic(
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
		_profile.jid.isEmpty() ? QString() : Ui::Whatagram::FallbackTitle(_profile.jid));
}

void MainMenu::paintRows(QPainter &p, int left, int w, const style::margins &padding) {
	// Actions, then the night mode switch (clipped when scrolled).
	p.save();
	p.setClipRect(QRect(left, rowsTop(), w, rowsBottom() - rowsTop()));
	for (auto row = 0; row <= int(_actions.size()); ++row) {
		const auto r = rowRect(row);
		if (startsGroup(row)) {
			p.fillRect(r.x(), r.y() - st::mainMenuGroupSkip / 2 - st::lineWidth, w, st::lineWidth, st::shadowFg);
		}
		if (const auto over = _hover.value(row); over > 0.) {
			p.fillRect(r, anim::color(st::windowBg, st::windowBgOver, over));
		}
		_ripple.paint(p, row, r.x(), r.y(), w);
		const auto night = (row == int(_actions.size()));
		const auto &icon = night ? st::menuIconNight : *_actions[row].icon;
		const auto iconTop = r.y() + (r.height() - icon.height()) / 2;
		paintRowIcon(
			p,
			icon,
			night ? _nightFestiveIcon : _actions[row].festiveIcon,
			r.x() + st::mainMenuIconLeft,
			iconTop,
			w);
		p.setFont(st::mainMenuFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			r.x() + st::mainMenuTextLeft,
			r.y() + (r.height() - st::mainMenuFont->height) / 2 + st::mainMenuFont->ascent,
			night ? u"Night mode"_q : _actions[row].text);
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
	p.restore();
	// Shared version & attribution footer at the bottom.
	const auto footerBounds = footerRect(-1);
	const auto hoveredFooter = [&] {
		const auto base = int(_actions.size()) + 1;
		for (int i = 0; i < 3; ++i) {
			if (_hover.value(base + i) > 0.) {
				return std::pair{ Ui::Whatagram::FooterLink(i), _hover.value(base + i) };
			}
		}
		return std::pair{ Ui::Whatagram::FooterLink::None, 0. };
	}();
	Ui::Whatagram::PaintAppFooter(
		p,
		footerBounds,
		st::windowBg->c,
		hoveredFooter.first,
		hoveredFooter.second);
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

void MainMenu::setCustomize(Fn<void(QString key)> hideItem, Fn<void()> customize) {
	_hideItem = std::move(hideItem);
	_customize = std::move(customize);
}

void MainMenu::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::RightButton) {
		const auto row = rowAt(e->pos());
		if (row < 0 || row >= int(_actions.size()) || !_customize) {
			return;
		}
		const auto key = _actions[row].key;
		const auto text = _actions[row].text;
		_contextMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		if (!key.isEmpty() && _hideItem) {
			_contextMenu->addAction(u"Hide from menu"_q, [=] {
				_hideItem(key);
				// Every row with this key goes (accounts share one).
				_actions.erase(ranges::remove(_actions, key, &Action::key), _actions.end());
				_hover = {};
				_scroll = std::clamp(_scroll, 0, maxScroll());
				_coverCache = QImage();
				update();
			}, &st::menuIconHide);
		}
		_contextMenu->addAction(u"Customize menu…"_q, [=] {
			const auto customize = _customize;
			hideAnimated();
			customize();
		}, &st::menuIconCustomize);
		_contextMenu->popup(e->globalPosition().toPoint());
		return;
	}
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
	if (row >= int(_actions.size()) + 1 && row <= int(_actions.size()) + 3) {
		hideAnimated();
		Ui::Whatagram::OpenAppFooterLink(Ui::Whatagram::FooterLink(row - int(_actions.size()) - 1));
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
	if (_seasonal) {
		_seasonal->setPaused(true);
	}
	const auto from = _shown.value(1.);
	const auto telegram = Ui::Whatagram::TelegramAnimationProfile() && !anim::Disabled();
	if (telegram) {
		_panelImage = renderPanel();
		_dim.start([=] { update(); }, _dim.value(1.), 0., st::boxDuration, anim::linear);
		if (_seasonal) {
			_seasonal->hide();
		}
	}
	_shown.start([=] {
		update();
		updateSeasonalGeometry();
		if (!_shown.animating()) {
			hide();
			deleteLater();
		}
	}, from, 0., telegram ? st::boxDuration : 160, anim::easeOutCirc);
}

} // namespace Window
