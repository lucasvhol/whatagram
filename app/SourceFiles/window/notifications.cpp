// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/notifications.h"
#include "window/settings_box.h"

#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QGuiApplication>
#include <QtGui/QScreen>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kShowFor = 5000; // ms
constexpr auto kFadeStep = 16; // ms
constexpr auto kFadeDelta = 0.12;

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
			? (area.x() + st::notifyMargin + popup->width())
			: (area.right() + 1 - st::notifyMargin);
		popup->moveToSlot(QPoint(x, top ? (y + popup->height()) : y));
		y += (top ? 1 : -1) * (popup->height() + st::notifySkip);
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
	setAttribute(Qt::WA_ShowWithoutActivating);
	setAttribute(Qt::WA_DeleteOnClose);
	setMouseTracking(true);
	_close->setClickedCallback([=] { fadeOut(); });
	_replyButton->setClickedCallback([=] { startReply(); });
	_replyButton->hide();
	resize(st::notifyWidth, st::notifyHeight);
	_fade.setInterval(kFadeStep);
	connect(&_fade, &QTimer::timeout, [=] {
		_opacity += _fadingIn ? kFadeDelta : -kFadeDelta;
		if (_opacity >= 1.) {
			_opacity = 1.;
			_fade.stop();
		} else if (_opacity <= 0.) {
			_fade.stop();
			hide();
			_manager->closed(this);
			deleteLater();
			return;
		}
		setWindowOpacity(_opacity);
	});
	_hide.setSingleShot(true);
	connect(&_hide, &QTimer::timeout, [=] { fadeOut(); });
	setWindowOpacity(0.);
	show();
	_fade.start();
	startHideTimer();
}

const QString &NotificationPopup::chat() const {
	return _data.chat;
}

void NotificationPopup::update(const NotificationData &data) {
	_data = data;
	if (!_replying) {
		startHideTimer();
	}
	if (_fadingIn == false) {
		// Revive a popup that had started fading.
		_fadingIn = true;
		_fade.start();
	}
	RpWidget::update();
}

void NotificationPopup::moveToSlot(QPoint bottomRight) {
	move(bottomRight.x() - width(), bottomRight.y() - height());
}

void NotificationPopup::startHideTimer() {
	if (!underMouse()) {
		_hide.start(kShowFor);
	}
}

void NotificationPopup::fadeOut() {
	_hide.stop();
	_fadingIn = false;
	_fade.start();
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
	resize(width(), h);
	_manager->relayout();
}

void NotificationPopup::resizeEvent(QResizeEvent *e) {
	_close->moveToRight(0, 0);
	_replyButton->moveToRight(st::notifyPadding.right(), st::notifyHeight - st::notifyPadding.bottom() - _replyButton->height());
	if (_field) {
		const auto &padding = st::notifyPadding;
		_field->resizeToWidth(width() - padding.left() - padding.right());
		_field->moveToLeft(padding.left(), st::notifyHeight);
	}
}

void NotificationPopup::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::notificationBg);
	p.fillRect(0, 0, width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, 0, st::lineWidth, height(), st::shadowFg);
	p.fillRect(width() - st::lineWidth, 0, st::lineWidth, height(), st::shadowFg);
	const auto &padding = st::notifyPadding;
	const auto size = st::notifyPhotoSize;
	Ui::Telezap::PaintInitialsUserpic(p, padding.left(), padding.top(), size, _data.chat, _data.title);
	const auto left = padding.left() + size + padding.left();
	const auto right = width() - _close->width();
	p.setFont(st::semiboldFont);
	p.setPen(st::windowBoldFg);
	p.drawText(left, padding.top() + st::semiboldFont->ascent, st::semiboldFont->elided(_data.title, right - left));
	// Two lines of preview.
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto textTop = padding.top() + st::semiboldFont->height + 4;
	const auto lineWidth = width() - padding.right() - left;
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
		const auto replyRoom = _replyButton->isVisible() ? (_replyButton->width() + 8) : 0;
		p.drawText(
			left,
			textTop + st::normalFont->height + st::normalFont->ascent,
			st::normalFont->elided(rest, lineWidth - replyRoom));
	}
}

void NotificationPopup::enterEventHook(QEnterEvent *e) {
	_hide.stop();
	if (!_replying) {
		_replyButton->show();
	}
	if (!_fadingIn) {
		_fadingIn = true;
		_fade.start();
	}
}

void NotificationPopup::leaveEventHook(QEvent *e) {
	if (!_replying) {
		_replyButton->hide();
		startHideTimer();
		_hide.start(kShowFor);
	}
}

void NotificationPopup::mousePressEvent(QMouseEvent *e) {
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
