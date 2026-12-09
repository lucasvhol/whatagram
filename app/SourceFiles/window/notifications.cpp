// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/notifications.h"
#include "ui/fade.h"
#include "window/settings_box.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QtEvents>
#include <QtWidgets/QGraphicsOpacityEffect>

namespace Window {
namespace {

// tdesktop: notifications fade and move over st::notifyFastAnim (150), linearly.
crl::time NotifyAnimDuration(crl::time ours) {
	return Ui::Whatagram::TelegramAnimationProfile() ? 150 : ours;
}

anim::transition NotifyAnimEase(anim::transition ours) {
	return Ui::Whatagram::TelegramAnimationProfile() ? anim::transition(anim::linear) : ours;
}


constexpr auto kShowFor = 5000; // ms
constexpr auto kNotifyRadius = 10;
constexpr auto kNotifyShadow = 10;
constexpr auto kSlideOffset = 18.;

} // namespace

Notifications::Notifications(Callbacks callbacks)
: _callbacks(std::move(callbacks)) {
}

Notifications::~Notifications() {
	clear();
}

void Notifications::show(const NotificationData &data) {
	// One popup per chat: a newer message replaces its text.
	for (const auto &popup : _popups) {
		if (popup && popup->chat() == data.chat) {
			popup->update(data);
			return;
		}
	}
	while (std::count_if(_popups.begin(), _popups.end(), [](const auto &p) { return p; }) >= NotifyMaxShown()) {
		for (const auto &popup : _popups) {
			if (popup) {
				// The oldest makes room.
				delete popup.data();
				break;
			}
		}
		std::erase_if(_popups, [](const auto &p) { return !p; });
	}
	_popups.push_back(new NotificationPopup(this, data));
	relayout();
}

void Notifications::refresh(const NotificationData &data) {
	for (const auto &popup : _popups) {
		if (popup && popup->chat() == data.chat) {
			popup->refresh(data);
			relayout();
			return;
		}
	}
}

QPixmap Notifications::grabNewest() const {
	for (auto i = _popups.rbegin(); i != _popups.rend(); ++i) {
		if (*i) {
			return (*i)->grab();
		}
	}
	return {};
}

void Notifications::clear() {
	for (const auto &popup : _popups) {
		delete popup.data();
	}
	_popups.clear();
}

void Notifications::closed(NotificationPopup *popup) {
	std::erase_if(_popups, [&](const auto &p) { return !p || p.data() == popup; });
	relayout();
}

void Notifications::relayout() {
	const auto screen = QGuiApplication::primaryScreen();
	if (!screen) {
		return;
	}
	const auto area = screen->availableGeometry();
	// tdesktop: the corner chosen in Settings; the newest nearest to it.
	const auto corner = NotifyCorner();
	const auto left = (corner == 1 || corner == 3);
	const auto top = (corner >= 2);
	auto y = top ? (area.y() + st::notifyMargin) : (area.bottom() + 1 - st::notifyMargin);
	for (auto i = int(_popups.size()); i != 0;) {
		const auto &popup = _popups[--i];
		if (!popup) {
			continue;
		}
		const auto x = left
			? (area.x() + st::notifyMargin + st::notifyWidth)
			: (area.right() + 1 - st::notifyMargin);
		const auto cardH = popup->cardHeight();
		popup->moveToSlot(QPoint(x, top ? (y + cardH) : y));
		y += (top ? 1 : -1) * (cardH + st::notifySkip);
	}
}

NotificationPopup::NotificationPopup(
	not_null<Notifications*> manager,
	const NotificationData &data)
: RpWidget(nullptr)
, _manager(manager)
, _data(data)
, _close(this, st::notifyClose)
, _replyButton(this, rpl::single(u"Reply"_q), st::notifyReplyButton) {
	setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::NoDropShadowWindowHint);
	setAttribute(Qt::WA_TranslucentBackground);
	setAttribute(Qt::WA_ShowWithoutActivating);
	setAttribute(Qt::WA_DeleteOnClose);
	setMouseTracking(true);
	_close->setClickedCallback([=] { fadeOut(); });
	_replyButton->setClickedCallback([=] { startReply(); });
	_replyOpacityEffect = new QGraphicsOpacityEffect(_replyButton.data());
	_replyOpacityEffect->setOpacity(0.);
	_replyButton->setGraphicsEffect(_replyOpacityEffect);
	_replyButton->hide();
	resize(st::notifyWidth + 2 * kNotifyShadow, st::notifyHeight + 2 * kNotifyShadow);
	_hide.setSingleShot(true);
	connect(&_hide, &QTimer::timeout, [=] { fadeOut(); });
	setWindowOpacity(anim::Disabled() ? 1. : 0.);
	show();
	startHideTimer();
}

const QString &NotificationPopup::chat() const {
	return _data.chat;
}

QRect NotificationPopup::cardRect() const {
	return rect().marginsRemoved({ kNotifyShadow, kNotifyShadow, kNotifyShadow, kNotifyShadow });
}

int NotificationPopup::cardHeight() const {
	return std::max(height() - 2 * kNotifyShadow, 0);
}

void NotificationPopup::refresh(const NotificationData &data) {
	_data = data;
	layoutHeight();
	RpWidget::update();
}

void NotificationPopup::update(const NotificationData &data) {
	_data = data;
	if (!_replying) {
		startHideTimer();
	}
	if (!_fadingIn) {
		// Revive a popup that had started fading.
		_fadingIn = true;
		if (anim::Disabled()) {
			_fadeAnimation.stop();
			setWindowOpacity(1.);
		} else {
			const auto from = _fadeAnimation.value(0.);
			_fadeAnimation.start([=] {
				setWindowOpacity(_fadeAnimation.value(1.));
			}, from, 1., NotifyAnimDuration(180), NotifyAnimEase(anim::easeOutCirc));
		}
	}
	RpWidget::update();
}

void NotificationPopup::applyPosition() {
	const auto moveT = _moveAnimation.animating() ? _moveAnimation.value(1.) : 1.;
	const auto baseX = _moveAnimation.animating()
		? anim::interpolate(_moveFrom.x(), _targetPos.x(), moveT)
		: _targetPos.x();
	const auto baseY = _moveAnimation.animating()
		? anim::interpolate(_moveFrom.y(), _targetPos.y(), moveT)
		: _targetPos.y();
	const auto slideT = _fadingIn ? (1. - _fadeAnimation.value(1.)) : 0.;
	move(baseX + int(std::lround(_slideX * slideT)), baseY);
}

void NotificationPopup::moveToSlot(QPoint bottomRight) {
	const auto target = QPoint(
		bottomRight.x() - st::notifyWidth - kNotifyShadow,
		bottomRight.y() - cardHeight() - kNotifyShadow);
	if (!_positioned) {
		_positioned = true;
		_targetPos = target;
		const auto corner = NotifyCorner();
		const auto left = (corner == 1 || corner == 3);
		// Telegram profile: tdesktop fades notifications in place.
		_slideX = Ui::Whatagram::TelegramAnimationProfile() ? 0. : (left ? -kSlideOffset : kSlideOffset);
		if (anim::Disabled()) {
			_slideX = 0.;
			move(_targetPos);
			setWindowOpacity(1.);
			return;
		}
		applyPosition();
		_fadeAnimation.start([=] {
			setWindowOpacity(_fadeAnimation.value(1.));
			applyPosition();
		}, 0., 1., NotifyAnimDuration(200), NotifyAnimEase(anim::easeOutCirc));
		return;
	}
	if (_targetPos == target) {
		return;
	}
	if (anim::Disabled()) {
		_moveAnimation.stop();
		_targetPos = target;
		applyPosition();
		return;
	}
	const auto slidePx = _fadingIn ? int(std::lround(_slideX * (1. - _fadeAnimation.value(1.)))) : 0;
	_moveFrom = pos() - QPoint(slidePx, 0);
	_targetPos = target;
	_moveAnimation.start([=] { applyPosition(); }, 0., 1., NotifyAnimDuration(160), NotifyAnimEase(anim::easeOutCirc));
}

void NotificationPopup::startHideTimer() {
	if (!underMouse()) {
		_hide.start(kShowFor);
	}
}

void NotificationPopup::fadeOut() {
	_hide.stop();
	if (!_fadingIn) {
		return;
	}
	_fadingIn = false;
	if (anim::Disabled()) {
		_fadeAnimation.stop();
		hide();
		_manager->closed(this);
		deleteLater();
		return;
	}
	const auto from = _fadeAnimation.value(1.);
	_fadeAnimation.start([=] {
		const auto v = _fadeAnimation.value(0.);
		setWindowOpacity(v);
		if (!_fadeAnimation.animating()) {
			hide();
			_manager->closed(this);
			deleteLater();
		}
	}, from, 0., NotifyAnimDuration(160), NotifyAnimEase(anim::easeInCubic));
}

void NotificationPopup::startReply() {
	if (_replying) {
		return;
	}
	_replying = true;
	_hide.stop();
	_replyButton->hide();
	_field.create(
		this,
		st::notifyReplyField,
		Ui::InputField::Mode::MultiLine,
		rpl::single(u"Reply..."_q));
	_field->setSubmitSettings(Ui::InputField::SubmitSettings::Enter);
	_field->submits() | rpl::on_next([=] { sendReply(); }, _field->lifetime());
	_field->cancelled() | rpl::on_next([=] { fadeOut(); }, _field->lifetime());
	_field->heightChanges() | rpl::on_next([=] { layoutHeight(); }, _field->lifetime());
	_field->show();
	layoutHeight();
	// The field needs keyboard focus, so this popup activates.
	activateWindow();
	_field->setFocus();
}

void NotificationPopup::sendReply() {
	const auto text = _field ? _field->getLastText().trimmed() : QString();
	if (text.isEmpty()) {
		return;
	}
	if (_manager->_callbacks.reply) {
		_manager->_callbacks.reply(_data.chat, text);
	}
	fadeOut();
}

void NotificationPopup::layoutHeight() {
	auto h = st::notifyHeight;
	if (_field) {
		h += _field->height() + st::notifyPadding.bottom();
	}
	resize(st::notifyWidth + 2 * kNotifyShadow, h + 2 * kNotifyShadow);
	_manager->relayout();
}

void NotificationPopup::resizeEvent(QResizeEvent *e) {
	_close->moveToRight(kNotifyShadow, kNotifyShadow);
	_replyButton->moveToRight(
		kNotifyShadow + st::notifyPadding.right(),
		kNotifyShadow + st::notifyHeight - st::notifyPadding.bottom() - _replyButton->height());
	if (_field) {
		const auto &padding = st::notifyPadding;
		_field->resizeToWidth(st::notifyWidth - padding.left() - padding.right());
		_field->moveToLeft(kNotifyShadow + padding.left(), kNotifyShadow + st::notifyHeight);
	}
}

void NotificationPopup::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto card = cardRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		struct ShadowLayer {
			int spread;
			int offsetY;
			int alpha;
		};
		constexpr ShadowLayer kShadows[] = {
			{ 8, 2, 10 },
			{ 5, 2, 16 },
			{ 2, 1, 22 },
		};
		for (const auto &s : kShadows) {
			p.setBrush(QColor(0, 0, 0, s.alpha));
			p.drawRoundedRect(
				QRectF(card).adjusted(-s.spread, -s.spread + s.offsetY, s.spread, s.spread + s.offsetY),
				kNotifyRadius + s.spread * 0.5,
				kNotifyRadius + s.spread * 0.5);
		}
		p.setBrush(st::notificationBg);
		p.setPen(QPen(st::shadowFg->c, st::lineWidth));
		p.drawRoundedRect(QRectF(card).adjusted(0.5, 0.5, -0.5, -0.5), kNotifyRadius, kNotifyRadius);
	}
	const auto &padding = st::notifyPadding;
	const auto size = st::notifyPhotoSize;
	Ui::Whatagram::PaintInitialsUserpic(p, card.x() + padding.left(), card.y() + padding.top(), size, _data.chat, _data.title);
	const auto left = card.x() + padding.left() + size + padding.left();
	const auto right = card.x() + card.width() - _close->width();
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	p.drawText(left, card.y() + padding.top() + st::semiboldFont->ascent, st::semiboldFont->elided(_data.title, right - left));
	// Two lines of preview.
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto textTop = card.y() + padding.top() + st::semiboldFont->height + 4;
	const auto lineWidth = card.x() + card.width() - padding.right() - left;
	auto text = _data.text;
	text.replace(u'\n', u' ');
	const auto metrics = QFontMetrics(st::normalFont->f);
	auto first = text;
	auto rest = QString();
	if (metrics.horizontalAdvance(text) > lineWidth) {
		auto cut = text.size();
		while (cut > 0 && metrics.horizontalAdvance(text.left(cut)) > lineWidth) {
			--cut;
		}
		const auto space = text.lastIndexOf(u' ', cut);
		if (space > cut / 2) {
			cut = space;
		}
		first = text.left(cut);
		rest = text.mid(cut).trimmed();
	}
	p.drawText(left, textTop + st::normalFont->ascent, first);
	if (!rest.isEmpty()) {
		p.drawText(
			left,
			textTop + st::normalFont->height + st::normalFont->ascent,
			st::normalFont->elided(rest, lineWidth));
	}
	// tdesktop: the reply button sits on the card's own color, the text
	// fading out under it, instead of over the words.
	const auto shown = _replyOpacity.value(_replyShown ? 1. : 0.);
	if (shown > 0. && !_replying) {
		constexpr auto kFade = 36;
		const auto button = _replyButton->geometry();
		const auto area = QRect(
			button.x() - kFade,
			button.y() - 4,
			card.x() + card.width() - 1 - (button.x() - kFade),
			button.height() + 8).intersected(card.marginsRemoved({ 1, 1, 1, 1 }));
		auto gradient = QLinearGradient(area.x(), 0, button.x() - 4, 0);
		auto clear = st::notificationBg->c;
		clear.setAlpha(0);
		gradient.setColorAt(0., clear);
		gradient.setColorAt(1., st::notificationBg->c);
		p.setOpacity(shown);
		p.fillRect(area, gradient);
		p.setOpacity(1.);
	}
}

void NotificationPopup::enterEventHook(QEnterEvent *e) {
	_hide.stop();
	if (!_replying) {
		_replyShown = true;
		if (anim::Disabled()) {
			_replyOpacityEffect->setOpacity(1.);
			_replyButton->show();
			RpWidget::update();
		} else {
			_replyButton->show();
			const auto from = _replyOpacity.value(0.);
			_replyOpacity.start([=] {
				_replyOpacityEffect->setOpacity(_replyOpacity.value(1.));
				RpWidget::update();
			}, from, 1., 120, anim::easeOutCirc);
		}
	}
	if (!_fadingIn) {
		_fadingIn = true;
		if (anim::Disabled()) {
			_fadeAnimation.stop();
			setWindowOpacity(1.);
		} else {
			const auto from = _fadeAnimation.value(0.);
			_fadeAnimation.start([=] {
				setWindowOpacity(_fadeAnimation.value(1.));
			}, from, 1., NotifyAnimDuration(180), NotifyAnimEase(anim::easeOutCirc));
		}
	}
}

void NotificationPopup::leaveEventHook(QEvent *e) {
	if (!_replying) {
		_replyShown = false;
		if (anim::Disabled()) {
			_replyOpacity.stop();
			_replyOpacityEffect->setOpacity(0.);
			_replyButton->hide();
			RpWidget::update();
		} else {
			const auto from = _replyOpacity.value(1.);
			_replyOpacity.start([=] {
				const auto v = _replyOpacity.value(0.);
				_replyOpacityEffect->setOpacity(v);
				RpWidget::update();
				if (!_replyOpacity.animating()) {
					_replyButton->hide();
				}
			}, from, 0., 120, anim::easeOutCirc);
		}
		startHideTimer();
		_hide.start(kShowFor);
	}
}

void NotificationPopup::mousePressEvent(QMouseEvent *e) {
	if (!cardRect().contains(e->pos())) {
		return;
	}
	if (e->button() == Qt::LeftButton && !_replying) {
		if (_manager->_callbacks.open) {
			_manager->_callbacks.open(_data.chat);
		}
		fadeOut();
	} else if (e->button() == Qt::RightButton) {
		fadeOut();
	}
}

} // namespace Window
