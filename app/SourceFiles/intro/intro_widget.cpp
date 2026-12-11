// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "core/application.h"
#include "dialogs/category_editor.h"
#include "ui/fade.h"
#include "ui/ui_utility.h"
#include "window/seasonal.h"
#include "window/window_slide_animation.h"
#include "qrcodegen.hpp" // nayuki QR-Code-generator (MIT)
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "window/background.h"
#include "window/settings_box.h"
#include "window/sound.h"
#include "window/theme.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSettings>
#include <QtGui/QIcon>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

#include <algorithm>
#include <map>
#include <array>

namespace Intro {
namespace {

constexpr auto kOnboardingCompletedKey = "onboarding/completed";
constexpr auto kOnboardingStepKey = "onboarding/step";
constexpr auto kQrExpirySecs = 60;
constexpr auto kSlideDuration = crl::time(240);
// "Step N of 4" counts the steps between Sync and Complete.
constexpr auto kPersonalizationSteps = 4;
// The stage saved since the Layout step (5) was added; "onboarding/step"
// holds one saved before.
constexpr auto kOnboardingStageKey = "onboarding/stage";

// The side menu's optional entries, as Settings > Main menu lists them.
const auto kMenuItems = std::array{
	std::pair{ "new_group", "New Group" },
	std::pair{ "new_channel", "New Channel" },
	std::pair{ "join", "Join Group or Channel" },
	std::pair{ "status", "Status" },
	std::pair{ "communities", "Communities" },
	std::pair{ "starred", "Favorites" },
	std::pair{ "locked", "Locked Chats" },
	std::pair{ "shortcuts", "Keyboard Shortcuts" },
};

// A small copy of the side menu showing the entries chosen beside it:
// rows come and go (folding, 150ms) as they're switched.
class MenuPreview final : public Ui::RpWidget {
public:
	explicit MenuPreview(QWidget *parent) : RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		for (const auto &[key, text] : kMenuItems) {
			const auto id = QString::fromLatin1(key);
			_shown[id] = Window::MainMenuItemShown(id) ? 1. : 0.;
		}
		Window::SettingsChanges() | rpl::on_next([=] {
			for (auto &[id, value] : _shown) {
				const auto now = Window::MainMenuItemShown(id) ? 1. : 0.;
				if (_animations[id].animating() || value != now) {
					const auto from = _animations[id].value(value);
					value = now;
					_animations[id].start([=] { update(); }, from, now, 150, anim::easeOutCirc);
				}
			}
			update();
		}, lifetime());
		resize(st::introPrefsMenuPreviewWidth, naturalHeight());
	}

	[[nodiscard]] static int naturalHeight() {
		return st::introPrefsMenuPreviewCover
			+ (int(kMenuItems.size()) + 3) * st::introPrefsMenuPreviewRow
			+ style::ConvertScale(12);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = style::ConvertScale(12);
		const auto card = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		auto clip = QPainterPath();
		clip.addRoundedRect(card, radius, radius);
		p.setClipPath(clip);
		p.fillRect(rect(), st::windowBg);
		// The cover: a photo and two lines (name, number).
		const auto coverH = st::introPrefsMenuPreviewCover;
		const auto rowH = st::introPrefsMenuPreviewRow;
		p.fillRect(QRect(0, 0, width(), coverH), st::windowBgOver);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgActive);
		p.drawEllipse(QRectF(
			style::ConvertScale(16),
			style::ConvertScale(14),
			style::ConvertScale(36),
			style::ConvertScale(36)));
		p.setBrush(st::windowSubTextFg);
		p.setOpacity(0.35);
		p.drawRoundedRect(
			QRectF(
				style::ConvertScale(16),
				style::ConvertScale(58),
				style::ConvertScale(96),
				style::ConvertScale(7)),
			3.5,
			3.5);
		p.drawRoundedRect(
			QRectF(
				style::ConvertScale(16),
				style::ConvertScale(70),
				style::ConvertScale(64),
				style::ConvertScale(6)),
			3,
			3);
		p.setOpacity(1.);
		auto y = double(coverH + style::ConvertScale(6));
		const auto row = [&](const style::icon &icon, const QString &text, double shown) {
			if (shown <= 0.) {
				return;
			}
			const auto h = rowH * shown;
			p.save();
			p.setClipRect(QRectF(0, y, width(), h), Qt::IntersectClip);
			p.setOpacity(shown);
			const auto top = int(y + (h - rowH) / 2.);
			icon.paint(p, style::ConvertScale(12), top + (rowH - icon.height()) / 2, width());
			p.setFont(st::normalFont);
			p.setPen(st::windowFg);
			p.drawText(
				QRect(style::ConvertScale(52), top, width() - style::ConvertScale(60), rowH),
				Qt::AlignVCenter | Qt::AlignLeft,
				text);
			p.restore();
			y += h;
		};
		row(st::menuIconProfile, u"My Profile"_q, 1.);
		row(st::menuIconNewChat, u"New Chat"_q, Window::MainMenuItemShown(u"new_chat"_q) ? 1. : 0.);
		for (const auto &[key, text] : kMenuItems) {
			const auto id = QString::fromLatin1(key);
			row(IconFor(id), QString::fromLatin1(text), _animations[id].value(_shown[id]));
		}
		row(st::menuIconSettings, u"Settings"_q, 1.);
		p.setClipping(false);
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(st::shadowFg->c, 1.));
		p.drawRoundedRect(card, radius, radius);
	}

private:

	[[nodiscard]] static const style::icon &IconFor(const QString &id) {
		if (id == u"new_channel"_q) return st::menuIconChannel;
		if (id == u"join"_q) return st::menuIconLink;
		if (id == u"status"_q) return st::menuIconStatus;
		if (id == u"starred"_q) return st::menuIconStar;
		if (id == u"locked"_q) return st::menuIconLock;
		if (id == u"shortcuts"_q) return st::menuIconShortcuts;
		return st::menuIconGroups; // new_group, communities
	}

	std::map<QString, double> _shown;
	std::map<QString, Ui::Animations::Simple> _animations;
};

// One page sliding over to the next, over the part of the wizard that
// changes. Telegram style: tdesktop's Window::SlideAnimation, with a fade
// (as its intro steps); otherwise Whatagram's: the new page comes in a
// third of the way while fading in, the old one drifting the other way.
class StageSlide final : public Ui::RpWidget {
public:
	StageSlide(QWidget *parent, QRect area, QPixmap from, QPixmap to, bool forward)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _forward(forward) {
		setGeometry(area);
		setAttribute(Qt::WA_TransparentForMouseEvents);
		if (Ui::Whatagram::TelegramAnimationProfile()) {
			_telegram = std::make_unique<Window::SlideAnimation>();
			_telegram->setDirection(forward
				? Window::SlideDirection::FromRight
				: Window::SlideDirection::FromLeft);
			_telegram->setPixmaps(_from, _to);
			_telegram->setWithFade(true);
			_telegram->setRepaintCallback([=] { update(); });
			_telegram->setFinishedCallback([=] { finish(); });
			_telegram->start();
		} else {
			_progress.start([=] {
				update();
				if (!_progress.animating()) {
					finish();
				}
			}, 0., 1., kSlideDuration, anim::easeOutCirc);
		}
		show();
		raise();
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (_telegram) {
			_telegram->paintContents(p);
			return;
		}
		const auto t = _progress.value(1.);
		const auto direction = _forward ? 1 : -1;
		const auto shift = width() / 3.;
		p.fillRect(rect(), st::windowBg);
		p.setOpacity(1. - t);
		p.drawPixmap(QPointF(-direction * shift * t / 2., 0.), _from);
		p.setOpacity(t);
		p.drawPixmap(QPointF(direction * shift * (1. - t), 0.), _to);
	}

private:
	void finish() {
		hide();
		deleteLater();
	}

	QPixmap _from;
	QPixmap _to;
	bool _forward = true;
	std::unique_ptr<Window::SlideAnimation> _telegram;
	Ui::Animations::Simple _progress;
};

QSettings OnboardingSettings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

void SetIniBool(const QString &key, bool value) {
	auto s = OnboardingSettings();
	s.setValue(key, value);
	Window::NotifySettingsChanged();
}

} // namespace

class WallpaperPatternCards final : public Ui::RpWidget {
public:
	explicit WallpaperPatternCards(QWidget *parent)
	: RpWidget(parent) {
		setMouseTracking(true);
		style::PaletteChanged() | rpl::on_next([=] {
			update();
		}, lifetime());
	}

protected:
	int resizeGetHeight(int newWidth) override {
		Q_UNUSED(newWidth);
		return st::introPrefsPatternHeight;
	}

	void paintEvent(QPaintEvent *e) override {
		Q_UNUSED(e);
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto current = Window::Background::CurrentPattern();
		const auto bgMode = Window::Background::CurrentMode();
		const auto pad = style::ConvertScale(4);
		const auto bottomPad = style::ConvertScale(26);
		const auto radius = style::ConvertScale(8);
		const auto labelH = style::ConvertScale(20);
		p.setFont(st::normalFont);
		for (int i = 0; i != 4; ++i) {
			const auto r = cardRect(i);
			const auto mode = modeAt(i);
			const auto selected = (current == mode);
			const auto over = (_over == i);
			const auto preview = r.adjusted(pad, pad, -pad, -bottomPad);
			auto clip = QPainterPath();
			clip.addRoundedRect(preview, radius, radius);
			p.save();
			p.setClipPath(clip);
			Window::Background::PaintPatternPreview(p, preview, bgMode, mode);
			p.restore();

			p.setPen(QPen(
				selected ? st::windowBgActive : (over ? st::windowActiveTextFg : st::menuSeparatorFg),
				selected ? 2. : 1.));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(preview, radius, radius);

			p.setPen(selected ? st::windowActiveTextFg : st::windowFg);
			p.drawText(
				QRect(r.x(), preview.bottom() + pad, r.width(), labelH),
				Qt::AlignCenter,
				labelAt(i));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto hit = indexAt(e->pos());
		if (_over != hit) {
			_over = hit;
			setCursor(_over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		Q_UNUSED(e);
		if (_over >= 0) {
			_over = -1;
			setCursor(style::cur_default);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		const auto hit = indexAt(e->pos());
		if (hit >= 0) {
			Window::Background::SetPattern(modeAt(hit));
			Window::NotifySettingsChanged();
			update();
		}
	}

private:
	[[nodiscard]] static Window::Background::PatternMode modeAt(int index) {
		switch (index) {
		case 0: return Window::Background::PatternMode::FollowTheme;
		case 1: return Window::Background::PatternMode::None;
		case 2: return Window::Background::PatternMode::ForestDoodles;
		default: return Window::Background::PatternMode::OceanDoodles;
		}
	}

	[[nodiscard]] static QString labelAt(int index) {
		switch (index) {
		case 0: return u"Follow Theme"_q;
		case 1: return u"None"_q;
		case 2: return u"Forest"_q;
		default: return u"Ocean"_q;
		}
	}

	[[nodiscard]] QRect cardRect(int index) const {
		const auto gap = st::introPrefsPatternGap;
		const auto w = std::max((width() - 3 * gap) / 4, style::ConvertScale(48));
		return QRect(index * (w + gap), 0, w, height());
	}

	[[nodiscard]] int indexAt(QPoint pos) const {
		for (int i = 0; i != 4; ++i) {
			if (cardRect(i).contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	int _over = -1;
};

bool OnboardingCompleted() {
	return OnboardingSettings().value(QLatin1String(kOnboardingCompletedKey), false).toBool();
}

void SetOnboardingCompleted(bool completed) {
	auto s = OnboardingSettings();
	s.setValue(QLatin1String(kOnboardingCompletedKey), completed);
	if (completed) {
		s.remove(QLatin1String(kOnboardingStepKey));
		s.remove(QLatin1String(kOnboardingStageKey));
	}
}

Stage SavedOnboardingStage() {
	const auto s = OnboardingSettings();
	if (s.contains(QLatin1String(kOnboardingStageKey))) {
		const auto raw = s.value(QLatin1String(kOnboardingStageKey), 0).toInt();
		return Stage(std::clamp(raw, 0, int(Stage::Complete)));
	}
	// Saved before the Layout step: Stay connected was 5, Complete 6.
	auto raw = s.value(QLatin1String(kOnboardingStepKey), 0).toInt();
	if (raw >= int(Stage::Layout)) {
		++raw;
	}
	return Stage(std::clamp(raw, 0, int(Stage::Complete)));
}

void SetSavedOnboardingStage(Stage stage) {
	auto s = OnboardingSettings();
	s.setValue(QLatin1String(kOnboardingStageKey), int(stage));
	s.remove(QLatin1String(kOnboardingStepKey));
}

Widget::Widget(QWidget *parent)
: RpWidget(parent)
, _spinner([=] { update(); }, st::introSpinner)
, _countryCode(this, st::dialogsSearchField, rpl::single(u"+1"_q))
, _phoneNumber(this, st::dialogsSearchField, rpl::single(u"Phone number"_q))
, _primaryButton(this, rpl::single(u"Start Messaging"_q), st::defaultActiveButton)
, _backButton(this, rpl::single(u"Back"_q), st::defaultBoxButton)
, _skipLink(this, u"Skip"_q, st::defaultLinkButton)
, _prefsScroll(this, st::defaultScrollArea) {
	setMouseTracking(true);
	_countryCode->setText(u"+"_q);

	_qrExpiryTimer.setInterval(1000);
	connect(&_qrExpiryTimer, &QTimer::timeout, this, [=] {
		if (_stage == Stage::Auth && !_qr.isNull() && !_phoneEntryMode && _pairCode.isEmpty()) {
			if (_qrRemainingSecs > 0) {
				--_qrRemainingSecs;
				update();
			} else {
				_qrExpiryTimer.stop();
				update();
			}
		} else {
			_qrExpiryTimer.stop();
		}
	});

	_syncAdvanceTimer.setSingleShot(true);
	connect(&_syncAdvanceTimer, &QTimer::timeout, this, [=] {
		if (_stage == Stage::Sync && _syncPercent >= 100 && _authError.isEmpty()) {
			setStage(Stage::MakeItYours);
		}
	});

	_phoneNumber->submits() | rpl::on_next([=](Qt::KeyboardModifiers) {
		submitInlinePhone();
	}, lifetime());

	buildPreferencesScroll();

	_primaryButton->setClickedCallback([=] {
		switch (_stage) {
		case Stage::Welcome:
			setStage(Stage::Auth);
			break;
		case Stage::Auth:
			if (_phoneEntryMode) {
				submitInlinePhone();
			} else if (!_authError.isEmpty()) {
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
			setStage(Stage::MakeItYours);
			break;
		case Stage::MakeItYours:
			setStage(Stage::ChatYourWay);
			break;
		case Stage::ChatYourWay:
			setStage(Stage::Layout);
			break;
		case Stage::Layout:
			setStage(Stage::StayConnected);
			break;
		case Stage::StayConnected:
			Window::StopSoundPreview();
			setStage(Stage::Complete);
			break;
		case Stage::Complete:
			Window::StopSoundPreview();
			SetOnboardingCompleted(true);
			_completed.fire({});
			break;
		}
	});

	_backButton->setClickedCallback([=] {
		_syncAdvanceTimer.stop();
		Window::StopSoundPreview();
		if (_stage == Stage::Auth) {
			if (_phoneEntryMode || !_pairCode.isEmpty()) {
				showQrMode();
				_phonePairingCancelled.fire({});
			}
			setStage(Stage::Welcome);
		} else if (_stage == Stage::MakeItYours) {
			setStage(Stage::Sync);
		} else if (_stage == Stage::ChatYourWay) {
			setStage(Stage::MakeItYours);
		} else if (_stage == Stage::Layout) {
			setStage(Stage::ChatYourWay);
		} else if (_stage == Stage::StayConnected) {
			setStage(Stage::Layout);
		} else if (_stage == Stage::Complete) {
			setStage(Stage::StayConnected);
		}
	});

	_skipLink->setClickedCallback([=] {
		_syncAdvanceTimer.stop();
		Window::StopSoundPreview();
		if (_stage == Stage::Sync || isPersonalizationStage()) {
			SetOnboardingCompleted(true);
			_completed.fire({});
		}
	});

	updateControlsVisibility();
	syncSpinner();
}

Widget::~Widget() {
	Window::StopSoundPreview();
}

bool Widget::isPersonalizationStage() const {
	return _stage == Stage::MakeItYours
		|| _stage == Stage::ChatYourWay
		|| _stage == Stage::Layout
		|| _stage == Stage::StayConnected;
}

void Widget::buildPreferencesScroll() {
	auto inner = object_ptr<Ui::RpWidget>(_prefsScroll.data());
	_prefsInner = inner.data();

	// Step 1: Make it yours (Theme + Wallpaper Pattern).
	_themeCards = Ui::CreateChild<Window::Theme::ThemeFamilyCards>(_prefsInner);
	_patternCards = Ui::CreateChild<WallpaperPatternCards>(_prefsInner);
	_seasonal = Ui::CreateChild<Ui::Checkbox>(
		_prefsInner,
		u"Festive themes and effects around holidays"_q,
		Window::FestiveEnabled(),
		st::defaultCheckbox);

	// Step 2: Chat your way (Layout + Enter).
	_layoutCards = Ui::CreateChild<Ui::Whatagram::MessageLayoutCards>(
		_prefsInner,
		[] { return Window::MessagesOnLeft(); },
		[](bool allLeft) { SetIniBool(u"chats/all_left"_q, allLeft); },
		Window::SettingsChanges());
	_sendWithEnter = Ui::CreateChild<Ui::Checkbox>(
		_prefsInner,
		u"Send messages with Enter"_q,
		Window::SendWithEnter(),
		st::defaultCheckbox);

	// Step 3: Layout (the side menu's items, the chat categories).
	for (const auto &[key, text] : kMenuItems) {
		const auto id = QString::fromLatin1(key);
		const auto box = Ui::CreateChild<Ui::Checkbox>(
			_prefsInner,
			QString::fromLatin1(text),
			Window::MainMenuItemShown(id),
			st::defaultCheckbox);
		box->checkedChanges() | rpl::on_next([=](bool on) {
			Window::SetMainMenuItemShown(id, on);
		}, box->lifetime());
		_menuItems.emplace_back(id, box);
	}
	_menuPreview = Ui::CreateChild<MenuPreview>(_prefsInner);
	_categoryBar = Ui::CreateChild<Ui::Checkbox>(
		_prefsInner,
		u"Show the category tabs over the chat list"_q,
		Window::CategoryBarShown(),
		st::defaultCheckbox);
	// The phone's own lists aren't known yet: they join later, at the end.
	_categoryEditor = Ui::CreateChild<Dialogs::CategoryEditor>(
		_prefsInner,
		[] { return Window::Categories({}, true); },
		QMargins(6, 0, 0, 0)); // the handles line up with the checkboxes

	// Step 4: Stay connected (SoundPackSelector + Alerts).
	_soundSelector = Ui::CreateChild<Window::SoundPackSelector>(_prefsInner, false, [=] {
		update();
	});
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

	_seasonal->checkedChanges() | rpl::on_next([](bool on) {
		auto prefs = Window::CurrentSeasonalPrefs();
		prefs.mode = on ? Window::SeasonalMode::Automatic : Window::SeasonalMode::Disabled;
		prefs.seasonalThemes = on;
		Window::SetSeasonalPrefs(prefs);
	}, lifetime());
	Window::SeasonalChanges() | rpl::on_next([=] {
		refreshPreferencesUi();
	}, lifetime());
	_categoryBar->checkedChanges() | rpl::on_next([=](bool on) {
		SetIniBool(u"dialogs/category_bar"_q, on);
		if (_categoryEditor) {
			_categoryEditor->setVisible(on && _stage == Stage::Layout);
		}
		layoutControls();
	}, lifetime());
	_sendWithEnter->checkedChanges() | rpl::on_next([](bool on) {
		SetIniBool(u"chats/send_enter"_q, on);
	}, lifetime());
	_desktopNotify->checkedChanges() | rpl::on_next([](bool on) {
		SetIniBool(u"notifications/desktop"_q, on);
	}, lifetime());
	_soundNotify->checkedChanges() | rpl::on_next([=](bool on) {
		SetIniBool(u"notifications/sound"_q, on);
		if (!on) {
			Window::StopSoundPreview();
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
		if (_stage == Stage::MakeItYours) {
			if (_themeCards && _themeCards->isVisible()) {
				drawHeader(_themeCards->x(), _themeCards->y() - st::introPrefsHeaderSkip, u"Theme"_q);
			}
			if (_patternCards && _patternCards->isVisible()) {
				drawHeader(_patternCards->x(), _patternCards->y() - st::introPrefsHeaderSkip, u"Wallpaper pattern"_q);
			}
			if (_seasonal && _seasonal->isVisible()) {
				drawHeader(_seasonal->x(), _seasonal->y() - st::introPrefsHeaderSkip, u"Holidays"_q);
			}
		} else if (_stage == Stage::ChatYourWay) {
			if (_layoutCards && _layoutCards->isVisible()) {
				drawHeader(_layoutCards->x(), _layoutCards->y() - st::introPrefsHeaderSkip, u"Message layout"_q);
			}
			if (_sendWithEnter && _sendWithEnter->isVisible()) {
				drawHeader(_sendWithEnter->x(), _sendWithEnter->y() - st::introPrefsHeaderSkip, u"Sending"_q);
			}
		} else if (_stage == Stage::Layout) {
			if (!_menuItems.empty() && _menuItems.front().second) {
				const auto first = _menuItems.front().second;
				drawHeader(first->x(), first->y() - st::introPrefsHeaderSkip, u"Side menu"_q);
			}
			if (_categoryBar && _categoryBar->isVisible()) {
				drawHeader(_categoryBar->x(), _categoryBar->y() - st::introPrefsHeaderSkip, u"Chat categories"_q);
			}
			if (_categoryEditor && _categoryEditor->isVisible()) {
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					_categoryEditor->x(),
					_categoryEditor->y() - 8,
					u"Switch tabs on or off; drag a handle to reorder them."_q);
			}
		} else if (_stage == Stage::StayConnected) {
			if (_soundSelector && _soundSelector->isVisible()) {
				drawHeader(_soundSelector->x(), _soundSelector->y() - 24, u"Sound pack"_q);
			}
			if (_desktopNotify && _desktopNotify->isVisible()) {
				drawHeader(_desktopNotify->x(), _desktopNotify->y() - 24, u"Notifications"_q);
			}
		}
	}, _prefsInner->lifetime());

	_prefsScroll->setOwnedWidget(std::move(inner));
	_prefsInner->show();
}

void Widget::setStage(Stage stage) {
	if (_stage == stage) {
		return;
	}
	if (!_slide && isVisible() && !anim::Disabled() && !size().isEmpty()) {
		slideToStage(stage);
		return;
	}
	if (_stage == Stage::StayConnected) {
		Window::StopSoundPreview();
	}
	_syncAdvanceTimer.stop();
	_stage = stage;
	if (!OnboardingCompleted()) {
		SetSavedOnboardingStage(stage);
	}
	if (isPersonalizationStage()) {
		refreshPreferencesUi();
	}
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	update();
}

QRect Widget::slideArea(Stage from, Stage to) const {
	const auto personal = [](Stage stage) {
		return stage >= Stage::MakeItYours && stage <= Stage::StayConnected;
	};
	// Between the steps their footer (Back, Skip, Continue) stays put.
	return (personal(from) && personal(to))
		? QRect(0, 0, width(), height() - st::introPrefsFooterHeight)
		: rect();
}

void Widget::slideToStage(Stage stage) {
	const auto forward = (int(stage) > int(_stage));
	const auto area = slideArea(_stage, stage);
	auto from = Ui::GrabWidget(this, area, st::windowBg->c);
	_slide = this; // marks the switch below as instant
	setStage(stage);
	_slide = nullptr;
	if (from.isNull() || area.isEmpty()) {
		return;
	}
	auto to = Ui::GrabWidget(this, area, st::windowBg->c);
	_slide = Ui::CreateChild<StageSlide>(this, area, std::move(from), std::move(to), forward);
}

void Widget::refreshPreferencesUi() {
	if (_themeCards) _themeCards->update();
	if (_patternCards) _patternCards->update();
	if (_layoutCards) _layoutCards->update();
	if (_seasonal) {
		_seasonal->setChecked(
			Window::FestiveEnabled(),
			Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	for (const auto &[key, box] : _menuItems) {
		if (box) {
			box->setChecked(Window::MainMenuItemShown(key), Ui::Checkbox::NotifyAboutChange::DontNotify);
		}
	}
	if (_categoryEditor) {
		_categoryEditor->refresh();
	}
	if (_categoryBar) {
		_categoryBar->setChecked(Window::CategoryBarShown(), Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	if (_sendWithEnter) {
		_sendWithEnter->setChecked(Window::SendWithEnter(), Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	if (_desktopNotify) {
		_desktopNotify->setChecked(Window::DesktopNotifications(), Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
	if (_soundNotify) {
		_soundNotify->setChecked(Window::NotificationSound(), Ui::Checkbox::NotifyAboutChange::DontNotify);
	}
}

void Widget::submitInlinePhone() {
	const auto cc = _countryCode->getLastText().trimmed();
	const auto num = _phoneNumber->getLastText().trimmed();
	if (num.isEmpty()) {
		setAuthError(u"Enter your phone number to get a pairing code."_q);
		_phoneNumber->setFocus();
		return;
	}
	auto full = cc.startsWith(u'+') ? (cc + num) : (u"+"_q + cc + num);
	full.remove(u' ');
	_authError.clear();
	_status = u"Requesting pairing code..."_q;
	_phonePairingSubmits.fire_copy(full);
	updateControlsVisibility();
	update();
}

void Widget::updateControlsVisibility() {
	const auto isWelcome = (_stage == Stage::Welcome);
	const auto isAuth = (_stage == Stage::Auth);
	const auto isSync = (_stage == Stage::Sync);
	const auto isPrefs = isPersonalizationStage();
	const auto isComplete = (_stage == Stage::Complete);

	_prefsScroll->setVisible(isPrefs);
	const auto showInlinePhone = isAuth && _phoneEntryMode && _pairCode.isEmpty();
	_countryCode->setVisible(showInlinePhone);
	_phoneNumber->setVisible(showInlinePhone);

	if (_themeCards) _themeCards->setVisible(_stage == Stage::MakeItYours);
	if (_patternCards) _patternCards->setVisible(_stage == Stage::MakeItYours);
	if (_seasonal) _seasonal->setVisible(_stage == Stage::MakeItYours);
	if (_layoutCards) _layoutCards->setVisible(_stage == Stage::ChatYourWay);
	for (const auto &[key, box] : _menuItems) {
		if (box) box->setVisible(_stage == Stage::Layout);
	}
	if (_categoryBar) _categoryBar->setVisible(_stage == Stage::Layout);
	if (_menuPreview) _menuPreview->setVisible(_stage == Stage::Layout);
	if (_categoryEditor) {
		_categoryEditor->setVisible(_stage == Stage::Layout && Window::CategoryBarShown());
	}
	if (_sendWithEnter) _sendWithEnter->setVisible(_stage == Stage::ChatYourWay);
	if (_soundSelector) _soundSelector->setVisible(_stage == Stage::StayConnected);
	if (_desktopNotify) _desktopNotify->setVisible(_stage == Stage::StayConnected);
	if (_soundNotify) _soundNotify->setVisible(_stage == Stage::StayConnected);

	if (isWelcome) {
		_primaryButton->setText(rpl::single(u"Start Messaging"_q));
		_primaryButton->show();
	} else if (isAuth && showInlinePhone) {
		_primaryButton->setText(rpl::single(u"Get Pairing Code"_q));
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
		_primaryButton->setText(rpl::single((_stage == Stage::StayConnected) ? u"Finish"_q : u"Continue"_q));
		_primaryButton->show();
	} else if (isComplete) {
		_primaryButton->setText(rpl::single(u"Open Whatagram"_q));
		_primaryButton->show();
	} else {
		_primaryButton->hide();
	}

	const auto showSkip = (isSync && _syncPercent < 100) || isPrefs;
	_skipLink->setText(isSync ? u"Skip setup"_q : u"Skip"_q);
	_skipLink->setVisible(showSkip);

	const auto showBack = (isAuth && !OnboardingCompleted()) || isPrefs || isComplete;
	_backButton->setVisible(showBack);
}

void Widget::layoutControls() {
	const auto columnWidth = std::min(st::introPrefsMaxWidth, std::max(width() - style::ConvertScale(48), style::ConvertScale(280)));

	if (_stage == Stage::Welcome) {
		const auto centerY = std::max(height() / 2 - 120, 48);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 190);
	} else if (_stage == Stage::Auth) {
		_backButton->resizeToWidth(92);
		_backButton->moveToLeft(24, height() - st::introPrefsFooterHeight + 16);
		if (_phoneEntryMode && _pairCode.isEmpty()) {
			const auto rowW = std::min(320, width() - 48);
			const auto rowLeft = (width() - rowW) / 2;
			const auto top = std::max(st::introQrTop, (height() - 460) / 2) + 46;
			_countryCode->setGeometry(rowLeft, top, 74, 34);
			_phoneNumber->setGeometry(rowLeft + 84, top, rowW - 84, 34);
			_primaryButton->resizeToWidth(std::min(220, rowW));
			_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, top + 52);
		} else {
			_primaryButton->resizeToWidth(std::min(220, columnWidth));
			_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, height() - st::introPrefsFooterHeight - 54);
		}
	} else if (_stage == Stage::Sync) {
		const auto centerY = std::max(height() / 2 - 114, 44);
		_primaryButton->resizeToWidth(std::min(240, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 198);
		const auto skipTop = _primaryButton->isHidden()
			? (centerY + 202)
			: (_primaryButton->y() + _primaryButton->height() + 14);
		_skipLink->moveToLeft((width() - _skipLink->width()) / 2, skipTop);
	} else if (isPersonalizationStage()) {
		const auto scrollTop = st::introPrefsHeaderHeight;
		const auto scrollH = std::max(height() - scrollTop - st::introPrefsFooterHeight, style::ConvertScale(120));
		_prefsScroll->setGeometry(0, scrollTop, width(), scrollH);

		const auto innerW = std::max(width() - style::ConvertScale(12), style::ConvertScale(320));
		const auto containerW = std::min(
			(innerW >= st::introPrefsWideBreakpoint) ? st::introPrefsWideMaxWidth : st::introPrefsMaxWidth,
			std::max(innerW - style::ConvertScale(48), style::ConvertScale(280)));
		const auto cLeft = (innerW - containerW) / 2;
		auto y = (scrollH < style::ConvertScale(480)) ? style::ConvertScale(28) : style::ConvertScale(36);

		if (_stage == Stage::MakeItYours) {
			if (_themeCards) {
				_themeCards->resizeToWidth(containerW);
				_themeCards->moveToLeft(cLeft, y);
				y += _themeCards->height() + st::introPrefsSectionSkip;
			}
			if (_patternCards) {
				_patternCards->resizeToWidth(containerW);
				_patternCards->moveToLeft(cLeft, y);
				y += _patternCards->height() + st::introPrefsSectionSkip;
			}
			if (_seasonal) {
				_seasonal->resizeToWidth(containerW);
				_seasonal->moveToLeft(cLeft, y);
				y += _seasonal->height() + st::introPrefsHeaderSkip;
			}
		} else if (_stage == Stage::ChatYourWay) {
			if (_layoutCards) {
				_layoutCards->resizeToWidth(containerW);
				_layoutCards->moveToLeft(cLeft, y);
				y += _layoutCards->height() + st::introPrefsSectionSkip;
			}
			if (_sendWithEnter) {
				_sendWithEnter->resizeToWidth(containerW);
				_sendWithEnter->moveToLeft(cLeft, y);
				y += _sendWithEnter->height() + st::introPrefsHeaderSkip;
			}
		} else if (_stage == Stage::Layout) {
			// The side menu's entries, with a preview of the menu beside
			// them when there's room (then one column), else two columns.
			const auto preview = _menuPreview && (containerW >= style::ConvertScale(600));
			const auto listW = preview
				? (containerW - _menuPreview->width() - style::ConvertScale(32))
				: containerW;
			if (_menuPreview) {
				_menuPreview->setVisible(preview && _stage == Stage::Layout);
				if (preview) {
					_menuPreview->moveToLeft(cLeft + containerW - _menuPreview->width(), y);
				}
			}
			const auto columns = (!preview && listW >= style::ConvertScale(440)) ? 2 : 1;
			const auto colGap = st::introPrefsHeaderSkip;
			const auto columnW = (listW - (columns - 1) * colGap) / columns;
			auto rowTop = y;
			auto index = 0;
			for (const auto &[key, box] : _menuItems) {
				if (!box) {
					continue;
				}
				const auto column = index % columns;
				box->resizeToWidth(columnW);
				box->moveToLeft(cLeft + column * (columnW + colGap), rowTop);
				if (column == columns - 1 || index + 1 == int(_menuItems.size())) {
					rowTop += box->height() + st::introPrefsRowSkip;
				}
				++index;
			}
			y = rowTop - st::introPrefsRowSkip;
			if (preview) {
				y = std::max(y, _menuPreview->y() + _menuPreview->height());
			}
			y += st::introPrefsSectionSkip;
			if (_categoryBar) {
				_categoryBar->resizeToWidth(containerW);
				_categoryBar->moveToLeft(cLeft, y);
				y += _categoryBar->height() + st::introPrefsRowSkip;
			}
			if (_categoryEditor && Window::CategoryBarShown()) {
				y += st::normalFont->height + style::ConvertScale(4); // its hint, painted above it
				_categoryEditor->resizeToWidth(containerW);
				_categoryEditor->moveToLeft(cLeft, y);
				y += _categoryEditor->height();
			}
			y += st::introPrefsHeaderSkip;
		} else if (_stage == Stage::StayConnected) {
			if (_soundSelector) {
				_soundSelector->resizeToWidth(containerW);
				_soundSelector->moveToLeft(cLeft, y);
				y += _soundSelector->height() + style::ConvertScale(36);
			}
			if (_desktopNotify) {
				_desktopNotify->resizeToWidth(containerW);
				_desktopNotify->moveToLeft(cLeft, y);
				y += _desktopNotify->height() + st::introPrefsRowSkip;
			}
			if (_soundNotify) {
				_soundNotify->resizeToWidth(containerW);
				_soundNotify->moveToLeft(cLeft, y);
				y += _soundNotify->height() + st::introPrefsHeaderSkip;
			}
		}
		_prefsInner->resize(innerW, std::max(y, scrollH));

		// Footer: Back on the left; Skip and Continue on the right, all
		// centered in the bar on one line.
		const auto footerTop = height() - st::introPrefsFooterHeight;
		_backButton->resizeToWidth(style::ConvertScale(92));
		_backButton->moveToLeft(
			st::introPrefsHeaderSkip,
			footerTop + (st::introPrefsFooterHeight - _backButton->height()) / 2);
		_primaryButton->resizeToWidth(style::ConvertScale(148));
		_primaryButton->moveToRight(
			st::introPrefsHeaderSkip,
			footerTop + (st::introPrefsFooterHeight - _primaryButton->height()) / 2);
		_skipLink->moveToLeft(
			_primaryButton->x() - _skipLink->width() - style::ConvertScale(20),
			footerTop + (st::introPrefsFooterHeight - _skipLink->height()) / 2);
	} else if (_stage == Stage::Complete) {
		const auto centerY = std::max(height() / 2 - 110, 48);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 196);
		_backButton->resizeToWidth(92);
		_backButton->moveToLeft(24, height() - st::introPrefsFooterHeight + 16);
	}
}

void Widget::resizeEvent(QResizeEvent *e) {
	Q_UNUSED(e);
	if (_slide && _slide != this) {
		delete _slide.data(); // its snapshots no longer fit
	}
	layoutControls();
}

void Widget::syncSpinner() {
	const auto active = !anim::Disabled()
		&& isVisible()
		&& ((_stage == Stage::Auth && _qr.isNull() && _pairCode.isEmpty() && !_phoneEntryMode && _authError.isEmpty())
			|| (_stage == Stage::Sync && _syncPercent < 100 && _authError.isEmpty()));
	if (active) {
		if (!_spinner.animating()) {
			_spinner.start();
		}
	} else {
		_spinner.stop();
	}
}

void Widget::setQr(const QString &code) {
	if (code.isEmpty()) {
		_qr = QImage();
		_qrRemainingSecs = 0;
		_qrExpiryTimer.stop();
		syncSpinner();
		update();
		return;
	}
	const auto qr = qrcodegen::QrCode::encodeText(
		code.toUtf8().constData(),
		qrcodegen::QrCode::Ecc::LOW);
	constexpr auto kQuiet = 2;
	const auto modules = qr.getSize();
	const auto total = modules + kQuiet * 2;
	const auto ratio = devicePixelRatioF();
	auto pixel = std::max(1, st::introQrMaxSize / total);
	while (pixel > 1 && total * pixel > st::introQrMaxSize) {
		--pixel;
	}
	const auto side = total * pixel * ratio;
	auto image = QImage(side, side, QImage::Format_RGB32);
	// High-contrast white QR backing across all 6 themes (REQ-OB-02).
	image.fill(Qt::white);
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
	_qrRemainingSecs = kQrExpirySecs;
	_qrExpiryTimer.start();
	_phoneEntryMode = false;
	_status.clear();
	_authError.clear();
	updateControlsVisibility();
	layoutControls();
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
	_phoneEntryMode = false;
	_qrExpiryTimer.stop();
	_status.clear();
	_authError.clear();
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	if (changed && !anim::Disabled() && isVisible()) {
		_fadingOutPair = false;
		_fadePairCode.clear();
		_modeFade.start([=] { update(); }, 0., 1., 180, anim::easeOutCirc);
	}
	update();
}

void Widget::showQrMode() {
	_phoneEntryMode = false;
	_authError.clear();
	_status.clear();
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
	if (!_qr.isNull()) {
		_qrExpiryTimer.start();
	}
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	update();
}

void Widget::showPhoneEntryMode() {
	_phoneEntryMode = true;
	_pairCode.clear();
	_authError.clear();
	_status.clear();
	_qrExpiryTimer.stop();
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	_phoneNumber->setFocus();
	update();
}

bool Widget::pairCodeShown() const {
	return !_pairCode.isEmpty();
}

rpl::producer<> Widget::phoneLinkClicks() const {
	return _phoneLinkClicks.events();
}

rpl::producer<QString> Widget::phonePairingSubmits() const {
	return _phonePairingSubmits.events();
}

rpl::producer<> Widget::phonePairingCancelled() const {
	return _phonePairingCancelled.events();
}

rpl::producer<> Widget::retryClicks() const {
	return _retryClicks.events();
}

rpl::producer<> Widget::completed() const {
	return _completed.events();
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	const auto overLink = (_stage == Stage::Auth) && _linkRect.contains(e->pos());
	const auto overRefresh = (_stage == Stage::Auth) && !_refreshRect.isEmpty() && _refreshRect.contains(e->pos());
	setCursor((overLink || overRefresh) ? style::cur_pointer : style::cur_default);
	if (_linkOver != overLink || _refreshOver != overRefresh) {
		_linkOver = overLink;
		_refreshOver = overRefresh;
		if (anim::Disabled()) {
			_linkHoverAnim.stop();
			update();
		} else {
			_linkHoverAnim.start([=] { update(); }, _linkHoverAnim.value(overLink ? 0. : 1.), overLink ? 1. : 0., 120, anim::easeOutCirc);
		}
	}
}

void Widget::leaveEventHook(QEvent *e) {
	Q_UNUSED(e);
	if (_linkOver || _refreshOver) {
		_linkOver = false;
		_refreshOver = false;
		_linkHoverAnim.stop();
		update();
	}
}

void Widget::mousePressEvent(QMouseEvent *e) {
	if (_stage != Stage::Auth || e->button() != Qt::LeftButton) {
		return;
	}
	if (_linkRect.contains(e->pos())) {
		if (_phoneEntryMode || !_pairCode.isEmpty()) {
			showQrMode();
			_phonePairingCancelled.fire({});
		} else {
			showPhoneEntryMode();
		}
		_phoneLinkClicks.fire({});
	} else if (!_refreshRect.isEmpty() && _refreshRect.contains(e->pos())) {
		_qr = QImage();
		_qrRemainingSecs = 0;
		_qrExpiryTimer.stop();
		_authError.clear();
		_status = u"Refreshing QR code..."_q;
		_retryClicks.fire({});
		syncSpinner();
		update();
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
		auto hq = PainterHighQualityEnabler(p);
		const auto card = box.adjusted(-10, -10, 10, 10);
		p.setPen(QPen(st::menuSeparatorFg, 1.));
		p.setBrush(Qt::white);
		p.drawRoundedRect(card, 12, 12);
		p.drawImage(box.topLeft(), _qr);
	}
}

void Widget::paintWelcome(QPainter &p) {
	const auto columnWidth = std::min(st::introPrefsMaxWidth, width() - 48);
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
	_refreshRect = QRect();

	if (_phoneEntryMode && _pairCode.isEmpty()) {
		auto top = std::max(st::introQrTop, (height() - 460) / 2);
		p.setFont(st::introTitleFont);
		p.setPen(st::windowBoldFg);
		p.drawText(QRect(left, top, columnWidth, st::introTitleFont->height), Qt::AlignHCenter, u"Enter Your Phone Number"_q);
		top += 150;
		p.setFont(st::introTextFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(left, top, columnWidth, 44),
			Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
			u"Include your country code. WhatsApp will display an 8-character pairing code."_q);
		top += 54;
		if (!_status.isEmpty()) {
			p.setPen(_authError.isEmpty() ? st::windowActiveTextFg : st::attentionButtonFg);
			p.drawText(QRect(left, top, columnWidth, st::introTextFont->height), Qt::AlignHCenter, _status);
			top += st::introTextFont->height + 12;
		}
		const auto text = u"Link with a QR code instead"_q;
		const auto w = st::introTextFont->width(text);
		_linkRect = QRect((width() - w) / 2, top, w, st::introTextFont->height);
		p.setPen(st::windowActiveTextFg);
		p.drawText(_linkRect.x(), top + st::introTextFont->ascent, text);
		return;
	}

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
	if (!code && !_qr.isNull()) {
		const auto expiryText = (_qrRemainingSecs > 0)
			? u"Expires in %1s · "_q.arg(_qrRemainingSecs)
			: u"QR expired · "_q;
		const auto refreshText = u"Refresh QR"_q;
		const auto totalW = st::normalFont->width(expiryText) + st::normalFont->width(refreshText);
		const auto sx = (width() - totalW) / 2;
		p.setFont(st::normalFont);
		p.setPen(_qrRemainingSecs > 0 ? st::windowSubTextFg : st::attentionButtonFg);
		p.drawText(sx, top + st::normalFont->ascent, expiryText);
		const auto rx = sx + st::normalFont->width(expiryText);
		const auto rw = st::normalFont->width(refreshText);
		_refreshRect = QRect(rx, top, rw, st::normalFont->height + 4);
		p.setPen(st::windowActiveTextFg);
		p.drawText(rx, top + st::normalFont->ascent, refreshText);
		top += st::normalFont->height + st::introStepSkip;
	}
	if (!_qr.isNull() && !_status.isEmpty()) {
		top += st::introStepSkip;
		p.setPen(_authError.isEmpty() ? st::windowActiveTextFg : st::attentionButtonFg);
		p.drawText(QRect(left, top, columnWidth, st::introTextFont->height), Qt::AlignHCenter, _status);
	}
}

void Widget::paintSync(QPainter &p) {
	const auto columnWidth = std::min(st::introPrefsMaxWidth, std::max(width() - 48, 280));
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
			const auto pulseW = barW / 3;
			p.setBrush(st::windowBgActive);
			p.drawRoundedRect(QRect(barRect.x() + (barW - pulseW) / 2, barRect.y(), pulseW, barH), barH / 2., barH / 2.);
		}
	}
}

void Widget::paintPersonalizationChrome(QPainter &p) {
	const auto columnWidth = std::min(st::introPrefsMaxWidth, std::max(width() - style::ConvertScale(48), style::ConvertScale(280)));
	const auto left = (width() - columnWidth) / 2;

	const auto stepIndex = int(_stage) - int(Stage::MakeItYours) + 1;
	const auto title = (_stage == Stage::MakeItYours)
		? u"Make it yours"_q
		: (_stage == Stage::ChatYourWay)
		? u"Chat your way"_q
		: (_stage == Stage::Layout)
		? u"Your layout"_q
		: u"Stay connected"_q;
	const auto subtitle = (_stage == Stage::MakeItYours)
		? u"Choose a theme, a wallpaper pattern and holiday extras."_q
		: (_stage == Stage::ChatYourWay)
		? u"Pick your message layout and how messages are sent."_q
		: (_stage == Stage::Layout)
		? u"Choose what the side menu offers and which tabs sort your chats."_q
		: u"Select your notification sound pack and alert preferences."_q;

	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(QRect(left, 12, columnWidth, st::semiboldFont->height), Qt::AlignCenter, u"Step %1 of %2"_q.arg(stepIndex).arg(kPersonalizationSteps));

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(left, 32, columnWidth, st::introTitleFont->height), Qt::AlignCenter, title);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(left, 34 + st::introTitleFont->height, columnWidth, st::normalFont->height + 4),
		Qt::AlignCenter,
		subtitle);

	p.fillRect(0, st::introPrefsHeaderHeight - 1, width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, height() - st::introPrefsFooterHeight, width(), st::lineWidth, st::shadowFg);
}

void Widget::paintComplete(QPainter &p) {
	const auto columnWidth = std::min(st::introPrefsMaxWidth, width() - 48);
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
		case Window::SoundPack::WhatagramDay: return u"Ocean"_q;
		case Window::SoundPack::WhatagramNight: return u"Ethereal"_q;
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
	Q_UNUSED(e);
	auto p = QPainter(this);
	p.fillRect(rect(), st::windowBg);
	switch (_stage) {
	case Stage::Welcome: paintWelcome(p); break;
	case Stage::Auth: paintAuth(p); break;
	case Stage::Sync: paintSync(p); break;
	case Stage::MakeItYours:
	case Stage::ChatYourWay:
	case Stage::Layout:
	case Stage::StayConnected:
		paintPersonalizationChrome(p);
		break;
	case Stage::Complete: paintComplete(p); break;
	}
}

} // namespace Intro
