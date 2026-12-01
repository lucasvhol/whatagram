// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "core/application.h"
#include "qrcodegen.hpp" // nayuki QR-Code-generator (MIT)
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "window/settings_box.h"
#include "window/sound.h"
#include "window/theme.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSettings>
#include <QtGui/QIcon>
#include <QtGui/QPainterPath>

namespace Intro {
namespace {

constexpr auto kOnboardingCompletedKey = "onboarding/completed";
constexpr auto kOnboardingStepKey = "onboarding/step";
constexpr auto kPrefsMaxWidth = 480;
constexpr auto kPrefsWideMaxWidth = 820;
constexpr auto kPrefsWideBreakpoint = 860;
constexpr auto kPrefsHeaderHeight = 80;
constexpr auto kFooterBarHeight = 66;

QSettings OnboardingSettings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

void SetIniBool(const QString &key, bool value) {
	auto s = OnboardingSettings();
	s.setValue(key, value);
	Window::NotifySettingsChanged();
}

} // namespace

bool OnboardingCompleted() {
	return OnboardingSettings().value(QLatin1String(kOnboardingCompletedKey), false).toBool();
}

void SetOnboardingCompleted(bool completed) {
	auto s = OnboardingSettings();
	s.setValue(QLatin1String(kOnboardingCompletedKey), completed);
	if (completed) {
		s.remove(QLatin1String(kOnboardingStepKey));
	}
}

Stage SavedOnboardingStage() {
	const auto raw = OnboardingSettings().value(QLatin1String(kOnboardingStepKey), 0).toInt();
	return Stage(std::clamp(raw, 0, int(Stage::Complete)));
}

void SetSavedOnboardingStage(Stage stage) {
	auto s = OnboardingSettings();
	s.setValue(QLatin1String(kOnboardingStepKey), int(stage));
}

Widget::Widget(QWidget *parent)
: RpWidget(parent)
, _spinner([=] { update(); }, st::introSpinner)
, _primaryButton(this, rpl::single(u"Start Messaging"_q), st::defaultActiveButton)
, _backButton(this, rpl::single(u"Back"_q), st::defaultBoxButton)
, _skipLink(this, u"Skip"_q, st::defaultLinkButton)
, _prefsScroll(this, st::defaultScrollArea) {
	setMouseTracking(true);

	_syncAdvanceTimer.setSingleShot(true);
	connect(&_syncAdvanceTimer, &QTimer::timeout, this, [=] {
		if (_stage == Stage::Sync && _syncPercent >= 100 && _authError.isEmpty()) {
			setStage(Stage::Preferences);
		}
	});

	buildPreferencesScroll();

	_primaryButton->setClickedCallback([=] {
		switch (_stage) {
		case Stage::Welcome:
			setStage(Stage::Auth);
			break;
		case Stage::Auth:
			if (!_authError.isEmpty()) {
				_authError.clear();
				_status = u"Reconnecting..."_q;
				_retryClicks.fire({});
				updateControlsVisibility();
				update();
			}
			break;
		case Stage::Sync:
			_syncAdvanceTimer.stop();
			if (!_authError.isEmpty()) {
				_authError.clear();
				_retryClicks.fire({});
			}
			setStage(Stage::Preferences);
			break;
		case Stage::Preferences:
			setStage(Stage::Complete);
			break;
		case Stage::Complete:
			SetOnboardingCompleted(true);
			_completed.fire({});
			break;
		}
	});

	_backButton->setClickedCallback([=] {
		_syncAdvanceTimer.stop();
		if (_stage == Stage::Auth) {
			setStage(Stage::Welcome);
		} else if (_stage == Stage::Preferences) {
			setStage(Stage::Sync);
		} else if (_stage == Stage::Complete) {
			setStage(Stage::Preferences);
		}
	});

	_skipLink->setClickedCallback([=] {
		_syncAdvanceTimer.stop();
		if (_stage == Stage::Sync || _stage == Stage::Preferences) {
			SetOnboardingCompleted(true);
			_completed.fire({});
		}
	});

	updateControlsVisibility();
	syncSpinner();
}

void Widget::buildPreferencesScroll() {
	auto inner = object_ptr<Ui::RpWidget>(_prefsScroll.data());
	_prefsInner = inner.data();

	_themeCards = Ui::CreateChild<Window::Theme::ThemeFamilyCards>(_prefsInner);
	_layoutCards = Ui::CreateChild<Ui::Telezap::MessageLayoutCards>(
		_prefsInner,
		[] { return Window::MessagesOnLeft(); },
		[](bool allLeft) { SetIniBool(u"chats/all_left"_q, allLeft); },
		Window::SettingsChanges());

	_packGroup = std::make_shared<Ui::RadiobuttonGroup>(int(Window::CurrentSoundPack()));
	_packTg = Ui::CreateChild<Ui::Radiobutton>(_prefsInner, _packGroup, int(Window::SoundPack::Telegram), u"Telegram"_q);
	_packDay = Ui::CreateChild<Ui::Radiobutton>(_prefsInner, _packGroup, int(Window::SoundPack::WhatagramDay), u"Whatagram Day"_q);
	_packNight = Ui::CreateChild<Ui::Radiobutton>(_prefsInner, _packGroup, int(Window::SoundPack::WhatagramNight), u"Whatagram Night"_q);

	const std::array<Window::SoundPack, 3> packs = {
		Window::SoundPack::Telegram,
		Window::SoundPack::WhatagramDay,
		Window::SoundPack::WhatagramNight,
	};
	for (const auto pack : packs) {
		auto btn = Ui::CreateChild<Ui::IconButton>(_prefsInner, st::historyTopBarMore);
		btn->setIconOverride(&st::menuIconSoundOn, &st::menuIconSoundOn);
		btn->setToolTip(u"Preview sound"_q);
		btn->setClickedCallback([pack] {
			Window::PlaySound(Window::PackSoundChoice(pack, Window::SoundCategory::IncomingMessage), true);
		});
		_packPreviews.push_back(btn);
	}

	_desktopNotify = Ui::CreateChild<Ui::Checkbox>(
		_prefsInner,
		u"Desktop notifications"_q,
		Window::DesktopNotifications(),
		st::defaultCheckbox);
	_soundNotify = Ui::CreateChild<Ui::Checkbox>(
		_prefsInner,
		u"Notification sounds"_q,
		Window::NotificationSound(),
		st::defaultCheckbox);

	_packGroup->setChangedCallback([](int val) {
		Window::SetCurrentSoundPack(Window::SoundPack(val));
		Window::NotifySettingsChanged();
	});
	_desktopNotify->checkedChanges() | rpl::on_next([](bool on) {
		SetIniBool(u"notifications/desktop"_q, on);
	}, lifetime());
	_soundNotify->checkedChanges() | rpl::on_next([=](bool on) {
		SetIniBool(u"notifications/sound"_q, on);
		for (const auto &btn : _packPreviews) {
			if (btn) {
				btn->setVisible(on);
			}
		}
	}, lifetime());

	_prefsInner->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_prefsInner);
		p.fillRect(_prefsInner->rect(), st::windowBg);
		const auto drawHeader = [&](int x, int y, const QString &text) {
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(x, y + st::semiboldFont->ascent, text);
		};
		if (_themeCards) {
			drawHeader(_themeCards->x(), _themeCards->y() - 24, u"Theme"_q);
		}
		if (_layoutCards) {
			drawHeader(_layoutCards->x(), _layoutCards->y() - 24, u"Message layout"_q);
		}
		if (_packTg) {
			drawHeader(_packTg->x(), _packTg->y() - 24, u"Sound pack"_q);
		}
		if (_desktopNotify) {
			drawHeader(_desktopNotify->x(), _desktopNotify->y() - 24, u"Notifications"_q);
		}
	}, _prefsInner->lifetime());

	_prefsScroll->setOwnedWidget(std::move(inner));
	_prefsInner->show();
}

void Widget::setStage(Stage stage) {
	if (_stage == stage) {
		return;
	}
	_syncAdvanceTimer.stop();
	_stage = stage;
	if (!OnboardingCompleted()) {
		SetSavedOnboardingStage(stage);
	}
	if (stage == Stage::Preferences) {
		refreshPreferencesUi();
	}
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	update();
}

void Widget::refreshPreferencesUi() {
	if (_themeCards) {
		_themeCards->update();
	}
	if (_layoutCards) {
		_layoutCards->update();
	}
	if (_packGroup) {
		_packGroup->setValue(int(Window::CurrentSoundPack()));
	}
	if (_desktopNotify) {
		_desktopNotify->setChecked(Window::DesktopNotifications(), Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	const auto soundOn = Window::NotificationSound();
	if (_soundNotify) {
		_soundNotify->setChecked(soundOn, Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	for (const auto &btn : _packPreviews) {
		if (btn) {
			btn->setVisible(soundOn);
		}
	}
}

void Widget::updateControlsVisibility() {
	const auto isWelcome = (_stage == Stage::Welcome);
	const auto isAuth = (_stage == Stage::Auth);
	const auto isSync = (_stage == Stage::Sync);
	const auto isPrefs = (_stage == Stage::Preferences);
	const auto isComplete = (_stage == Stage::Complete);

	_prefsScroll->setVisible(isPrefs);

	if (isWelcome) {
		_primaryButton->setText(rpl::single(u"Start Messaging"_q));
		_primaryButton->show();
	} else if (isAuth && !_authError.isEmpty()) {
		_primaryButton->setText(rpl::single(u"Retry Connection"_q));
		_primaryButton->show();
	} else if (isSync) {
		if (!_authError.isEmpty()) {
			_primaryButton->setText(rpl::single(u"Continue Anyway"_q));
			_primaryButton->show();
		} else if (_syncPercent >= 100) {
			_primaryButton->setText(rpl::single(u"Continue"_q));
			_primaryButton->show();
		} else if (_syncChatCount > 0) {
			_primaryButton->setText(rpl::single(u"Continue in Background"_q));
			_primaryButton->show();
		} else {
			_primaryButton->hide();
		}
	} else if (isPrefs) {
		_primaryButton->setText(rpl::single(u"Continue"_q));
		_primaryButton->show();
	} else if (isComplete) {
		_primaryButton->setText(rpl::single(u"Open Whatagram"_q));
		_primaryButton->show();
	} else {
		_primaryButton->hide();
	}

	// Never show redundant "Skip" once sync is already complete.
	const auto showSkip = (isSync && _syncPercent < 100) || isPrefs;
	_skipLink->setText(isSync ? u"Skip setup"_q : u"Skip"_q);
	_skipLink->setVisible(showSkip);

	const auto showBack = (isAuth && !OnboardingCompleted()) || isPrefs || isComplete;
	_backButton->setVisible(showBack);
}

void Widget::layoutControls() {
	const auto columnWidth = std::min(kPrefsMaxWidth, std::max(width() - 48, 280));

	if (_stage == Stage::Welcome) {
		const auto centerY = std::max(height() / 2 - 120, 48);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 190);
	} else if (_stage == Stage::Auth) {
		_backButton->resizeToWidth(92);
		_backButton->moveToLeft(24, height() - kFooterBarHeight + 16);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, height() - kFooterBarHeight - 54);
	} else if (_stage == Stage::Sync) {
		const auto centerY = std::max(height() / 2 - 114, 44);
		_primaryButton->resizeToWidth(std::min(240, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 198);
		const auto skipTop = _primaryButton->isHidden()
			? (centerY + 202)
			: (_primaryButton->y() + _primaryButton->height() + 14);
		_skipLink->moveToLeft((width() - _skipLink->width()) / 2, skipTop);
	} else if (_stage == Stage::Preferences) {
		const auto scrollTop = kPrefsHeaderHeight;
		const auto scrollH = std::max(height() - scrollTop - kFooterBarHeight, 120);
		_prefsScroll->setGeometry(0, scrollTop, width(), scrollH);

		const auto innerW = std::max(width() - 12, 320);
		const auto wide = (innerW >= kPrefsWideBreakpoint);
		const auto compactV = (scrollH < 520);
		const auto containerW = wide
			? std::min(kPrefsWideMaxWidth, innerW - 64)
			: std::min(kPrefsMaxWidth, std::max(innerW - 48, 280));
		const auto cLeft = (innerW - containerW) / 2;
		const auto topPad = compactV ? 16 : 28;
		const auto sectionGap = compactV ? 20 : 32;

		if (wide) {
			constexpr auto kColGap = 36;
			const auto leftW = (containerW - kColGap) / 2;
			const auto rightW = containerW - kColGap - leftW;
			const auto rightLeft = cLeft + leftW + kColGap;
			auto yLeft = topPad;
			auto yRight = topPad;

			if (_themeCards) {
				_themeCards->resizeToWidth(leftW);
				_themeCards->moveToLeft(cLeft, yLeft);
				yLeft += _themeCards->height() + 24;
			}
			if (_layoutCards) {
				_layoutCards->resizeToWidth(rightW);
				_layoutCards->moveToLeft(rightLeft, yRight);
				yRight += _layoutCards->height() + 34;
			}
			if (_packTg && _packDay && _packNight) {
				const Ui::Radiobutton *radios[3] = { _packTg.data(), _packDay.data(), _packNight.data() };
				for (int i = 0; i < 3; ++i) {
					auto *radio = const_cast<Ui::Radiobutton*>(radios[i]);
					const auto previewW = (i < int(_packPreviews.size()) && _packPreviews[i]) ? _packPreviews[i]->width() : 0;
					radio->resizeToWidth(std::max(rightW - previewW - 8, 160));
					radio->moveToLeft(rightLeft, yRight);
					if (i < int(_packPreviews.size()) && _packPreviews[i]) {
						auto *btn = _packPreviews[i].data();
						btn->moveToLeft(rightLeft + rightW - btn->width(), yRight + (radio->height() - btn->height()) / 2);
					}
					yRight += radio->height() + 6;
				}
				yRight += 28;
			}
			if (_desktopNotify && _soundNotify) {
				_desktopNotify->resizeToWidth(rightW);
				_desktopNotify->moveToLeft(rightLeft, yRight);
				yRight += _desktopNotify->height() + 8;
				_soundNotify->resizeToWidth(rightW);
				_soundNotify->moveToLeft(rightLeft, yRight);
				yRight += _soundNotify->height() + 20;
			}
			_prefsInner->resize(innerW, std::max(yLeft, yRight));
		} else {
			auto y = topPad;
			if (_themeCards) {
				_themeCards->resizeToWidth(containerW);
				_themeCards->moveToLeft(cLeft, y);
				y += _themeCards->height() + sectionGap;
			}
			if (_layoutCards) {
				_layoutCards->resizeToWidth(containerW);
				_layoutCards->moveToLeft(cLeft, y);
				y += _layoutCards->height() + sectionGap;
			}
			if (_packTg && _packDay && _packNight) {
				const Ui::Radiobutton *radios[3] = { _packTg.data(), _packDay.data(), _packNight.data() };
				for (int i = 0; i < 3; ++i) {
					auto *radio = const_cast<Ui::Radiobutton*>(radios[i]);
					const auto previewW = (i < int(_packPreviews.size()) && _packPreviews[i]) ? _packPreviews[i]->width() : 0;
					radio->resizeToWidth(std::max(containerW - previewW - 8, 160));
					radio->moveToLeft(cLeft, y);
					if (i < int(_packPreviews.size()) && _packPreviews[i]) {
						auto *btn = _packPreviews[i].data();
						btn->moveToLeft(cLeft + containerW - btn->width(), y + (radio->height() - btn->height()) / 2);
					}
					y += radio->height() + 8;
				}
				y += sectionGap - 8;
			}
			if (_desktopNotify && _soundNotify) {
				_desktopNotify->resizeToWidth(containerW);
				_desktopNotify->moveToLeft(cLeft, y);
				y += _desktopNotify->height() + 10;
				_soundNotify->resizeToWidth(containerW);
				_soundNotify->moveToLeft(cLeft, y);
				y += _soundNotify->height() + 20;
			}
			_prefsInner->resize(innerW, y);
		}

		// Pinned bottom navigation bar.
		const auto barLeft = cLeft;
		const auto barW = containerW;
		const auto barY = height() - kFooterBarHeight + (kFooterBarHeight - _primaryButton->height()) / 2;
		_backButton->resizeToWidth(96);
		_backButton->moveToLeft(barLeft, barY);
		_primaryButton->resizeToWidth(132);
		_primaryButton->moveToLeft(barLeft + barW - _primaryButton->width(), barY);
		_skipLink->moveToLeft(
			_primaryButton->x() - _skipLink->width() - 18,
			barY + (_primaryButton->height() - _skipLink->height()) / 2);
	} else if (_stage == Stage::Complete) {
		const auto centerY = std::max(height() / 2 - 110, 48);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 196);
		_backButton->resizeToWidth(96);
		_backButton->moveToLeft(24, height() - kFooterBarHeight + 16);
	}
}

void Widget::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	layoutControls();
}

void Widget::syncSpinner() {
	const auto want = (_stage == Stage::Auth && _qr.isNull() && _pairCode.isEmpty() && _status.isEmpty() && _authError.isEmpty())
		|| (_stage == Stage::Sync && _syncPercent < 100 && _authError.isEmpty());
	if (want && !anim::Disabled()) {
		if (!_spinner.animating()) {
			_spinner.start();
		}
	} else if (_spinner.animating()) {
		_spinner.stop(anim::type::instant);
	}
}

bool Widget::pairCodeShown() const {
	return !_pairCode.isEmpty();
}

void Widget::setQr(const QString &code) {
	using qrcodegen::QrCode;
	const auto qr = QrCode::encodeText(code.toUtf8().constData(), QrCode::Ecc::MEDIUM);
	const auto modules = qr.getSize();
	constexpr auto kQuiet = 4;
	const auto total = modules + 2 * kQuiet;
	const auto ratio = style::DevicePixelRatio();
	auto pixel = st::introQrPixel;
	while (pixel > 2 && total * pixel > st::introQrMaxSize) {
		--pixel;
	}
	const auto side = total * pixel * ratio;
	auto image = QImage(side, side, QImage::Format_RGB32);
	image.fill(st::windowBg->c);
	{
		auto p = QPainter(&image);
		const auto cell = pixel * ratio;
		for (auto y = 0; y != modules; ++y) {
			for (auto x = 0; x != modules; ++x) {
				if (qr.getModule(x, y)) {
					p.fillRect((x + kQuiet) * cell, (y + kQuiet) * cell, cell, cell, Qt::black);
				}
			}
		}
	}
	const auto hadQr = !_qr.isNull();
	_qr = std::move(image);
	_qr.setDevicePixelRatio(ratio);
	_status.clear();
	_authError.clear();
	updateControlsVisibility();
	syncSpinner();
	if (!hadQr && _pairCode.isEmpty() && !anim::Disabled() && isVisible()) {
		_fadingOutPair = false;
		_modeFade.start([=] { update(); }, 0., 1., 180, anim::easeOutCirc);
	}
	update();
}

void Widget::setPairCode(const QString &code) {
	const auto formatted = (code.size() == 8) ? (code.left(4) + u'-' + code.mid(4)) : code;
	const auto changed = _pairCode.isEmpty() && !formatted.isEmpty();
	_pairCode = formatted;
	_status.clear();
	_authError.clear();
	updateControlsVisibility();
	syncSpinner();
	if (changed && !anim::Disabled() && isVisible()) {
		_fadingOutPair = false;
		_fadePairCode.clear();
		_modeFade.start([=] { update(); }, 0., 1., 180, anim::easeOutCirc);
	}
	update();
}

void Widget::showQrMode() {
	const auto hadPair = !_pairCode.isEmpty();
	if (hadPair && !anim::Disabled() && isVisible()) {
		_fadePairCode = std::move(_pairCode);
		_pairCode.clear();
		_fadingOutPair = true;
		_modeFade.start([=] {
			if (!_modeFade.animating()) {
				_fadingOutPair = false;
				_fadePairCode.clear();
			}
			update();
		}, 0., 1., 180, anim::easeOutCirc);
	} else {
		_pairCode.clear();
		_fadingOutPair = false;
		_fadePairCode.clear();
	}
	syncSpinner();
	update();
}

rpl::producer<> Widget::phoneLinkClicks() const {
	return _phoneLinkClicks.events();
}

rpl::producer<> Widget::retryClicks() const {
	return _retryClicks.events();
}

rpl::producer<> Widget::completed() const {
	return _completed.events();
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	const auto over = (_stage == Stage::Auth) && _linkRect.contains(e->pos());
	setCursor(over ? style::cur_pointer : style::cur_default);
	if (_linkOver != over) {
		_linkOver = over;
		if (anim::Disabled()) {
			_linkHoverAnim.stop();
			update();
		} else {
			_linkHoverAnim.start([=] { update(); }, _linkHoverAnim.value(over ? 0. : 1.), over ? 1. : 0., 120, anim::easeOutCirc);
		}
	}
}

void Widget::leaveEventHook(QEvent *e) {
	if (_linkOver) {
		_linkOver = false;
		if (anim::Disabled()) {
			_linkHoverAnim.stop();
			update();
		} else {
			_linkHoverAnim.start([=] { update(); }, _linkHoverAnim.value(1.), 0., 120, anim::easeOutCirc);
		}
	}
}

void Widget::mousePressEvent(QMouseEvent *e) {
	if (_stage == Stage::Auth && _linkRect.contains(e->pos())) {
		_phoneLinkClicks.fire({});
	}
}

void Widget::setStatus(const QString &status) {
	_status = status;
	syncSpinner();
	update();
}

void Widget::setSyncProgress(int percent, int chatCount) {
	_syncPercent = std::clamp(percent, 0, 100);
	_syncChatCount = chatCount;
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	if (_stage == Stage::Sync && _syncPercent >= 100 && _authError.isEmpty() && !_syncAutoAdvanced) {
		_syncAutoAdvanced = true;
		_syncAdvanceTimer.start(900);
	}
	update();
}

void Widget::setAuthError(const QString &error) {
	_authError = error;
	_status = error;
	_syncAdvanceTimer.stop();
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	update();
}

void Widget::paintAuthTarget(
		QPainter &p,
		const QRect &box,
		bool showPair,
		const QString &pairCode) {
	if (showPair && !pairCode.isEmpty()) {
		auto font = st::introTitleFont->f;
		font.setPixelSize(st::introTitleFont->height * 2);
		font.setLetterSpacing(QFont::AbsoluteSpacing, 4.);
		p.setFont(font);
		p.setPen(st::windowBoldFg);
		p.drawText(QRect(0, box.y(), width(), box.height()), Qt::AlignCenter, pairCode);
	} else if (_qr.isNull()) {
		if (_status.isEmpty() && _authError.isEmpty() && !anim::Disabled()) {
			if (!_spinner.animating()) {
				_spinner.start();
			}
			const auto spinnerSize = st::introSpinner.size;
			const auto pos = QPoint(
				box.x() + (box.width() - spinnerSize.width()) / 2,
				box.y() + (box.height() - spinnerSize.height()) / 2);
			_spinner.draw(p, pos, width());
		} else {
			p.setPen(_authError.isEmpty() ? st::windowSubTextFg : st::attentionButtonFg);
			p.setFont(st::introTextFont);
			p.drawText(
				box,
				Qt::AlignCenter | Qt::TextWordWrap,
				_status.isEmpty() ? u"Loading..."_q : _status);
		}
	} else {
		p.drawImage(box.topLeft(), _qr);
	}
}

void Widget::paintWelcome(QPainter &p) {
	const auto columnWidth = std::min(kPrefsMaxWidth, width() - 48);
	const auto left = (width() - columnWidth) / 2;
	const auto centerY = std::max(height() / 2 - 120, 48);

	const auto icon = QIcon(u":/app/whatagram.ico"_q);
	const auto iconSize = 88;
	icon.paint(&p, QRect((width() - iconSize) / 2, centerY, iconSize, iconSize));

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, centerY + 104, columnWidth, st::introTitleFont->height), Qt::AlignCenter, u"Whatagram Desktop"_q);

	p.setFont(st::introTextFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(left, centerY + 138, columnWidth, 48),
		Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
		u"A fast, native WhatsApp desktop experience with Telegram's polish and keyboard-first design."_q);
}

void Widget::paintAuth(QPainter &p) {
	const auto columnWidth = std::min(st::introWidth, width());
	const auto left = (width() - columnWidth) / 2;
	auto top = std::max(st::introQrTop, (height() - 480) / 2);

	const auto qrSize = _qr.isNull() ? st::introQrMaxSize : int(_qr.width() / _qr.devicePixelRatio());
	const auto targetBox = QRect((width() - qrSize) / 2, top, qrSize, qrSize);
	if (_modeFade.animating()) {
		const auto t = _modeFade.value(1.);
		if (_fadingOutPair) {
			p.setOpacity(1. - t);
			paintAuthTarget(p, targetBox, true, _fadePairCode);
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, false, {});
		} else if (!_pairCode.isEmpty()) {
			p.setOpacity(1. - t);
			paintAuthTarget(p, targetBox, false, {});
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, true, _pairCode);
		} else {
			p.setOpacity(t);
			paintAuthTarget(p, targetBox, false, {});
		}
		p.setOpacity(1.);
	} else {
		paintAuthTarget(p, targetBox, !_pairCode.isEmpty(), _pairCode);
	}
	top += qrSize + st::introStepSkip * 3;

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, top, columnWidth, st::introTitleFont->height), Qt::AlignHCenter, u"Link Whatagram to WhatsApp"_q);
	top += st::introTitleFont->height + st::introStepSkip * 2;

	const auto code = !_pairCode.isEmpty();
	const QString steps[] = {
		u"1. Open WhatsApp on your phone"_q,
		u"2. Go to Settings > Linked devices"_q,
		code
			? u"3. Tap Link a device > Link with phone number instead"_q
			: u"3. Tap Link a device and scan this code"_q,
	};
	p.setFont(st::introTextFont);
	p.setPen(st::windowFg);
	for (const auto &step : steps) {
		p.drawText(left, top + st::introTextFont->ascent, step);
		top += st::introTextFont->height + st::introStepSkip;
	}
	if (code) {
		p.drawText(left, top + st::introTextFont->ascent, u"4. Enter this code"_q);
		top += st::introTextFont->height + st::introStepSkip;
	}
	{
		top += st::introStepSkip;
		const auto text = code ? u"Link with a QR code instead"_q : u"Link with phone number instead"_q;
		const auto w = st::introTextFont->width(text);
		_linkRect = QRect((width() - w) / 2, top, w, st::introTextFont->height);
		const auto linkHover = anim::Disabled()
			? (_linkOver ? 1. : 0.)
			: _linkHoverAnim.value(_linkOver ? 1. : 0.);
		auto linkColor = anim::color(st::windowActiveTextFg->c, st::windowBoldFg->c, 0.14 * linkHover);
		p.setPen(linkColor);
		p.drawText(_linkRect.x(), top + st::introTextFont->ascent, text);
		if (linkHover > 0.) {
			auto underlineColor = linkColor;
			underlineColor.setAlphaF(underlineColor.alphaF() * linkHover);
			p.fillRect(
				_linkRect.x(),
				top + st::introTextFont->ascent + 2,
				w,
				1,
				underlineColor);
		}
		top += st::introTextFont->height + st::introStepSkip;
	}
	if (!_qr.isNull() && !_status.isEmpty()) {
		top += st::introStepSkip;
		p.setPen(_authError.isEmpty() ? st::windowActiveTextFg : st::attentionButtonFg);
		p.drawText(QRect(left, top, columnWidth, st::introTextFont->height), Qt::AlignHCenter, _status);
	}
}

void Widget::paintSync(QPainter &p) {
	const auto columnWidth = std::min(kPrefsMaxWidth, std::max(width() - 48, 280));
	const auto left = (width() - columnWidth) / 2;
	const auto centerY = std::max(height() / 2 - 114, 44);
	auto hq = PainterHighQualityEnabler(p);

	if (!_authError.isEmpty()) {
		const auto badge = QRect((width() - 56) / 2, centerY, 56, 56);
		p.setPen(Qt::NoPen);
		p.setBrush(st::attentionButtonFg);
		p.drawEllipse(badge);
		p.setFont(st::introTitleFont);
		p.setPen(st::activeButtonFg);
		p.drawText(badge, Qt::AlignCenter, u"!"_q);
	} else if (_syncPercent >= 100) {
		const auto badge = QRect((width() - 56) / 2, centerY, 56, 56);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		p.drawEllipse(badge);
		p.setPen(QPen(st::activeButtonFg->c, 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawLine(badge.x() + 17, badge.y() + 29, badge.x() + 25, badge.y() + 37);
		p.drawLine(badge.x() + 25, badge.y() + 37, badge.x() + 39, badge.y() + 21);
	} else {
		const auto icon = QIcon(u":/app/whatagram.ico"_q);
		const auto iconSize = 52;
		icon.paint(&p, QRect((width() - iconSize) / 2, centerY + 2, iconSize, iconSize));
		if (!anim::Disabled()) {
			if (!_spinner.animating()) {
				_spinner.start();
			}
			const auto s = st::introSpinner.size;
			_spinner.draw(p, QPoint((width() - s.width()) / 2, centerY + 62), width());
		}
	}

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	const auto title = !_authError.isEmpty()
		? u"Synchronization Interrupted"_q
		: (_syncPercent >= 100)
		? u"Synchronization Complete"_q
		: u"Syncing Your Account"_q;
	p.drawText(QRect(left, centerY + 96, columnWidth, st::introTitleFont->height), Qt::AlignCenter, title);

	p.setFont(st::introTextFont);
	p.setPen(_authError.isEmpty() ? st::windowSubTextFg : st::attentionButtonFg);
	const auto sub = !_authError.isEmpty()
		? _authError
		: (_syncPercent >= 100)
		? u"%1 conversations restored. Moving to personalization…"_q.arg(_syncChatCount)
		: (_syncChatCount > 0)
		? u"%1 conversations loaded (%2%). Remaining history continues syncing in the background."_q
			.arg(_syncChatCount)
			.arg(_syncPercent)
		: u"Restoring your conversations, pinned chats, and contacts (%1%)…"_q.arg(_syncPercent);
	p.drawText(QRect(left, centerY + 130, columnWidth, 44), Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, sub);

	// Show progress bar only while sync is actively in progress.
	if (_authError.isEmpty() && _syncPercent < 100) {
		const auto barW = std::min(300, columnWidth);
		const auto barH = 7;
		const auto barRect = QRect((width() - barW) / 2, centerY + 178, barW, barH);
		p.setPen(QPen(st::menuSeparatorFg, 1.));
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(barRect, barH / 2., barH / 2.);
		p.setPen(Qt::NoPen);
		if (_syncPercent > 0) {
			const auto fillW = std::max(barH, (barW * _syncPercent) / 100);
			p.setBrush(st::windowBgActive);
			p.drawRoundedRect(QRect(barRect.x(), barRect.y(), fillW, barH), barH / 2., barH / 2.);
		} else {
			// Indeterminate pulse bar before initial progress arrives.
			const auto pulseW = barW / 3;
			p.setBrush(st::windowBgActive);
			p.drawRoundedRect(QRect(barRect.x() + (barW - pulseW) / 2, barRect.y(), pulseW, barH), barH / 2., barH / 2.);
		}
	}
}

void Widget::paintPreferencesChrome(QPainter &p) {
	const auto columnWidth = std::min(kPrefsMaxWidth, std::max(width() - 48, 280));
	const auto left = (width() - columnWidth) / 2;

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, 20, columnWidth, st::introTitleFont->height), Qt::AlignCenter, u"Personalize Whatagram"_q);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(left, 20 + st::introTitleFont->height + 4, columnWidth, st::normalFont->height + 4),
		Qt::AlignCenter,
		u"Choose your theme, message layout, and notification sounds."_q);

	p.fillRect(0, kPrefsHeaderHeight - 1, width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, height() - kFooterBarHeight, width(), st::lineWidth, st::shadowFg);
}

void Widget::paintComplete(QPainter &p) {
	const auto columnWidth = std::min(kPrefsMaxWidth, width() - 48);
	const auto left = (width() - columnWidth) / 2;
	const auto centerY = std::max(height() / 2 - 110, 48);

	const auto icon = QIcon(u":/app/whatagram.ico"_q);
	const auto iconSize = 80;
	icon.paint(&p, QRect((width() - iconSize) / 2, centerY, iconSize, iconSize));

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, centerY + 96, columnWidth, st::introTitleFont->height), Qt::AlignCenter, u"You're All Set"_q);

	const auto packName = [&] {
		switch (Window::CurrentSoundPack()) {
		case Window::SoundPack::Telegram: return u"Telegram"_q;
		case Window::SoundPack::WhatagramDay: return u"Whatagram Day"_q;
		case Window::SoundPack::WhatagramNight: return u"Whatagram Night"_q;
		case Window::SoundPack::Custom: return u"Custom"_q;
		}
		return u"Telegram"_q;
	}();
	const auto summary = u"%1  ·  %2 layout  ·  %3 sounds"_q
		.arg(Window::Theme::ThemeName(Window::Theme::Current()))
		.arg(Window::MessagesOnLeft() ? u"Telegram"_q : u"WhatsApp"_q)
		.arg(packName);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(QRect(left, centerY + 130, columnWidth, st::semiboldFont->height + 4), Qt::AlignCenter, summary);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(left, centerY + 156, columnWidth, 32),
		Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
		u"You can adjust any of these preferences anytime in Settings."_q);
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);
	switch (_stage) {
	case Stage::Welcome: paintWelcome(p); break;
	case Stage::Auth: paintAuth(p); break;
	case Stage::Sync: paintSync(p); break;
	case Stage::Preferences: paintPreferencesChrome(p); break;
	case Stage::Complete: paintComplete(p); break;
	}
}

} // namespace Intro
