// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "intro/category_preview.h"
#include "intro/menu_card.h"
#include "window/auto_download.h"
#include "intro/notification_preview.h"
#include "window/main_menu_items.h"
#include "intro/intro_layout.h"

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
#include "ui/toggle_row.h"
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

} // namespace

// The festive row's description: what it does, plus what's paused or
// coming next. Nothing here names a particular holiday.
[[nodiscard]] QString FestiveDescription(QDate today) {
	const auto prefs = Window::CurrentSeasonalPrefs();
	const auto base = u"Celebrate holidays with seasonal themes, icons and effects."_q;
	const auto active = Window::ResolveSeason(prefs, today);
	if (prefs.mode != Window::SeasonalMode::Disabled
		&& !prefs.seasonalThemes
		&& active != Window::Season::None) {
		// D3: a theme picked during the season paused the holiday one.
		return u"Holiday theme paused while you use the theme you picked. Switch on to resume it."_q;
	}
	if (Window::AutomaticSeason(today, prefs.birthday) != Window::Season::None) {
		return base;
	}
	const auto next = Window::NextAutomaticSeason(today, prefs.birthday);
	if (next.season == Window::Season::None) {
		return base;
	}
	return base
		+ u" Next: %1, %2."_q.arg(
			Window::SeasonName(next.season),
			QLocale(QLocale::English).toString(next.date, u"d MMM"_q));
}

// The season's own app icon while one is on (or chosen), else a neutral
// sparkle.
void PaintFestiveRowIcon(QPainter &p, QRect rect) {
	const auto prefs = Window::CurrentSeasonalPrefs();
	const auto today = QDate::currentDate();
	auto season = Window::ResolveSeason(prefs, today);
	if (season == Window::Season::None) {
		season = Window::AutomaticSeason(today, prefs.birthday);
	}
	if (season != Window::Season::None) {
		const auto icon = QIcon(Window::SeasonalIconResource(season));
		if (!icon.isNull() && !icon.availableSizes().isEmpty()) {
			icon.paint(&p, rect);
			return;
		}
	}
	auto hq = PainterHighQualityEnabler(p);
	const auto c = QRectF(rect).center();
	const auto r = rect.width() / 2.;
	const auto w = r * 0.28;
	auto path = QPainterPath();
	path.moveTo(c.x(), c.y() - r);
	path.quadTo(c.x() + w, c.y() - w, c.x() + r, c.y());
	path.quadTo(c.x() + w, c.y() + w, c.x(), c.y() + r);
	path.quadTo(c.x() - w, c.y() + w, c.x() - r, c.y());
	path.quadTo(c.x() - w, c.y() - w, c.x(), c.y() - r);
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowSubTextFg);
	p.drawPath(path);
}

class WallpaperPatternCards final : public Ui::RpWidget {
public:
	explicit WallpaperPatternCards(QWidget *parent)
	: RpWidget(parent) {
		setMouseTracking(true);
		setFocusPolicy(Qt::StrongFocus);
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
		const auto radius = double(st::introPrefsPatternRadius);
		// The small cards show the doodles stronger than the chat does,
		// so they can be told apart at a glance.
		const auto intensity = std::min(
			Window::Background::PatternIntensity() + kPreviewIntensityBoost,
			100);
		p.setFont(st::normalFont);
		for (int i = 0; i != 4; ++i) {
			const auto mode = modeAt(i);
			const auto selected = (current == mode);
			const auto over = _hover.value(i);
			const auto preview = previewRect(i);
			auto clip = QPainterPath();
			clip.addRoundedRect(QRectF(preview), radius, radius);
			p.save();
			p.setClipPath(clip);
			if (_pressed == i) {
				p.setOpacity(0.85);
			}
			Window::Background::PaintPatternPreview(p, preview, bgMode, mode, intensity);
			p.restore();

			const auto borderW = selected
				? st::introPrefsFocusRingWidth
				: st::lineWidth;
			p.setPen(QPen(
				selected
					? st::windowActiveTextFg->c
					: anim::color(st::menuSeparatorFg, st::windowSubTextFg, over),
				borderW));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(preview).adjusted(-0.5, -0.5, 0.5, 0.5), radius, radius);

			if (hasFocus() && _focused == i) {
				const auto gap = st::introPrefsFocusRingGap + borderW / 2.;
				p.setPen(QPen(st::windowActiveTextFg->c, st::introPrefsFocusRingWidth / 2.));
				p.drawRoundedRect(
					QRectF(preview).adjusted(gap, gap, -gap, -gap),
					std::max(radius - gap, 0.),
					std::max(radius - gap, 0.));
			}
			if (selected) {
				paintCheck(p, preview);
			}

			p.setFont(selected ? st::semiboldFont : st::normalFont);
			p.setPen(selected ? st::windowActiveTextFg : st::windowFg);
			p.drawText(
				QRect(
					preview.x(),
					preview.y() + preview.height() + st::introPrefsPatternPad,
					preview.width(),
					st::introPrefsPatternLabelHeight),
				Qt::AlignCenter,
				labelAt(i));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto hit = indexAt(e->pos());
		if (_hover.current().value_or(-1) != hit) {
			_hover.setOver(
				(hit >= 0) ? std::make_optional(hit) : std::nullopt,
				[=] { update(); });
			setCursor(hit >= 0 ? style::cur_pointer : style::cur_default);
		}
	}

	void leaveEventHook(QEvent *e) override {
		Q_UNUSED(e);
		_hover.clear([=] { update(); });
		setCursor(style::cur_default);
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		_pressed = indexAt(e->pos());
		update();
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto pressed = std::exchange(_pressed, -1);
		if (e->button() == Qt::LeftButton
			&& pressed >= 0
			&& pressed == indexAt(e->pos())) {
			_focused = pressed;
			choose(pressed);
		}
		update();
	}

	// Left and Right move the focus, Space and Enter pick the focused one.
	void keyPressEvent(QKeyEvent *e) override {
		const auto focused = (_focused >= 0) ? _focused : currentIndex();
		if (e->key() == Qt::Key_Right) {
			_focused = (focused + 1) % 4;
			update();
		} else if (e->key() == Qt::Key_Left) {
			_focused = (focused + 3) % 4;
			update();
		} else if (e->key() == Qt::Key_Space
			|| e->key() == Qt::Key_Return
			|| e->key() == Qt::Key_Enter) {
			_focused = focused;
			choose(focused);
		} else {
			RpWidget::keyPressEvent(e);
		}
	}

	void focusInEvent(QFocusEvent *e) override {
		RpWidget::focusInEvent(e);
		if (_focused < 0) {
			_focused = currentIndex();
		}
		update();
	}

	void focusOutEvent(QFocusEvent *e) override {
		RpWidget::focusOutEvent(e);
		update();
	}

private:
	static constexpr auto kPreviewIntensityBoost = 35;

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

	[[nodiscard]] static int currentIndex() {
		const auto current = Window::Background::CurrentPattern();
		for (int i = 0; i != 4; ++i) {
			if (modeAt(i) == current) {
				return i;
			}
		}
		return 0;
	}

	void choose(int index) {
		Window::Background::SetPattern(modeAt(index));
		Window::NotifySettingsChanged();
		update();
	}

	void paintCheck(QPainter &p, QRect preview) const {
		const auto size = st::introPrefsThemeBadgeSize;
		const auto inset = st::introPrefsThemeBadgeInset;
		const auto badge = QRectF(
			preview.x() + preview.width() - inset - size,
			preview.y() + inset,
			size,
			size);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowActiveTextFg);
		p.drawEllipse(badge);
		const auto u = size / 13.;
		p.setPen(QPen(st::activeButtonFg->c, 1.8 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawLine(
			QPointF(badge.x() + 3 * u, badge.y() + 7 * u),
			QPointF(badge.x() + 5 * u, badge.y() + 9 * u));
		p.drawLine(
			QPointF(badge.x() + 5 * u, badge.y() + 9 * u),
			QPointF(badge.x() + 10 * u, badge.y() + 4 * u));
	}

	[[nodiscard]] QRect cardRect(int index) const {
		const auto gap = st::introPrefsPatternGap;
		const auto w = std::max((width() - 3 * gap) / 4, st::introPrefsPatternMinWidth);
		return QRect(index * (w + gap), 0, w, height());
	}

	// The card minus its label below, inset for the selection ring.
	[[nodiscard]] QRect previewRect(int index) const {
		const auto pad = st::introPrefsPatternPad;
		return cardRect(index).adjusted(
			pad,
			pad,
			-pad,
			-(pad + st::introPrefsPatternLabelHeight + pad));
	}

	[[nodiscard]] int indexAt(QPoint pos) const {
		for (int i = 0; i != 4; ++i) {
			if (cardRect(i).contains(pos)) {
				return i;
			}
		}
		return -1;
	}

	Ui::Whatagram::HoverAnimator<int> _hover;
	int _pressed = -1;
	int _focused = -1;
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
	_seasonal = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Festive themes & effects"_q,
		Window::FestiveEnabled(),
		FestiveDescription(QDate::currentDate()));
	_seasonal->setIcon(PaintFestiveRowIcon);

	// Step 2: Chat your way (Layout + Enter).
	_layoutCards = Ui::CreateChild<Ui::Whatagram::MessageLayoutCards>(
		_prefsInner,
		[] { return Window::MessagesOnLeft(); },
		[](bool allLeft) { Window::SetMessagesOnLeft(allLeft); },
		Window::SettingsChanges());
	_sendWithEnter = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Send messages with Enter"_q,
		Window::SendWithEnter(),
		u"Shift+Enter starts a new line. When off, Ctrl+Enter sends."_q);
	_capitalize = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Capitalize first letter"_q,
		Window::CapitalizeFirstLetter(),
		u"Start each message with a capital letter as you type."_q);
	// Media: one simple choice over Settings > Data and Storage's switches.
	{
		using Preset = Window::AutoDownload::Preset;
		const auto current = Window::AutoDownload::CurrentPreset();
		_downloadGroup = current
			? std::make_shared<Ui::RadiobuttonGroup>(int(*current))
			: std::make_shared<Ui::RadiobuttonGroup>();
		for (const auto &[preset, text] : {
				std::pair{ Preset::PhotosAndVoice, u"Photos and voice messages (recommended)"_q },
				std::pair{ Preset::PrivateEverything, u"Everything up to 16 MB in private chats"_q },
				std::pair{ Preset::Nothing, u"Nothing \u2014 ask each time"_q } }) {
			const auto button = Ui::CreateChild<Ui::Radiobutton>(
				_prefsInner,
				_downloadGroup,
				int(preset),
				text,
				st::defaultCheckbox);
			button->setFocusPolicy(Qt::StrongFocus);
			_downloadOptions.push_back(button);
		}
		_downloadGroup->setChangedCallback([](int value) {
			Window::AutoDownload::ApplyPreset(Preset(value));
		});
	}

	// Step 3: Layout (the side menu's items, the chat categories).
	_menuCard = Ui::CreateChild<MenuCard>(_prefsInner);
	_categoryPreview = Ui::CreateChild<CategoryPreview>(_prefsInner);
	_categoryBar = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Category tabs"_q,
		Window::CategoryBarShown(),
		u"Tabs over the chat list sort your chats by type."_q);
	// The phone's own lists aren't known yet: they join later, at the end.
	_categoryEditor = Ui::CreateChild<Dialogs::CategoryEditor>(
		_prefsInner,
		[] { return Window::Categories({}, true); },
		QMargins(6, 0, 0, 0)); // the handles line up with the checkboxes

	// Step 4: Stay connected (SoundPackSelector + Alerts).
	_soundSelector = Ui::CreateChild<Window::SoundPackSelector>(_prefsInner, false, [=] {
		update();
	});
	_desktopNotify = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Desktop notifications"_q,
		Window::DesktopNotifications(),
		u"Show a popup when a message arrives."_q);
	_soundNotify = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Notification sounds"_q,
		Window::NotificationSound(),
		u"Play the sound pack's alert for new messages."_q);
	_showText = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Show message text"_q,
		Window::NotificationPreview(),
		u"When off, notifications only say \u201cNew message\u201d."_q);
	_taskbarBadge = Ui::CreateChild<Ui::ToggleRow>(
		_prefsInner,
		u"Show unread count on the taskbar"_q,
		Window::TaskbarCounter(),
		u"A badge on Whatagram's taskbar icon with your unread chats."_q);
	_notificationPreview = Ui::CreateChild<NotificationPreview>(_prefsInner);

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
		Window::SetCategoryBarShown(on);
		if (_categoryEditor) {
			_categoryEditor->setVisible(on && _stage == Stage::Layout);
		}
		layoutControls();
	}, lifetime());
	_sendWithEnter->checkedChanges() | rpl::on_next([](bool on) {
		Window::SetSendWithEnter(on);
	}, lifetime());
	_capitalize->checkedChanges() | rpl::on_next([](bool on) {
		Window::SetCapitalizeFirstLetter(on);
	}, lifetime());
	// Settings changed elsewhere (or by another step) show here too.
	Window::SettingsChanges() | rpl::on_next([=] {
		refreshPreferencesUi();
	}, lifetime());
	_desktopNotify->checkedChanges() | rpl::on_next([](bool on) {
		Window::SetDesktopNotifications(on);
	}, lifetime());
	_showText->checkedChanges() | rpl::on_next([](bool on) {
		Window::SetNotificationPreview(on);
	}, lifetime());
	_taskbarBadge->checkedChanges() | rpl::on_next([](bool on) {
		Window::SetTaskbarCounter(on);
	}, lifetime());
	_soundNotify->checkedChanges() | rpl::on_next([=](bool on) {
		Window::SetNotificationSound(on);
		if (!on) {
			Window::StopSoundPreview();
		}
	}, lifetime());

	_prefsInner->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(_prefsInner);
		p.fillRect(_prefsInner->rect(), st::windowBg);
		for (const auto &header : _sectionHeaders) {
			PaintSectionHeader(p, header.rect, header.title, header.description);
		}
		if (!_categoryHint.isEmpty()
			&& _categoryEditor
			&& _categoryEditor->isVisible()) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				_categoryHint,
				Qt::AlignLeft | Qt::AlignVCenter,
				st::normalFont->elided(
					u"Switch tabs on or off; drag a handle to reorder them."_q,
					_categoryHint.width()));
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
			anim::type::normal,
			Ui::ToggleRow::Notify::No);
		_seasonal->setDescription(FestiveDescription(QDate::currentDate()));
	}
	if (_categoryEditor) {
		_categoryEditor->refresh();
	}
	if (_categoryBar) {
		_categoryBar->setChecked(Window::CategoryBarShown(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_sendWithEnter) {
		_sendWithEnter->setChecked(Window::SendWithEnter(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_capitalize) {
		_capitalize->setChecked(Window::CapitalizeFirstLetter(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_desktopNotify) {
		_desktopNotify->setChecked(Window::DesktopNotifications(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_soundNotify) {
		_soundNotify->setChecked(Window::NotificationSound(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_showText) {
		_showText->setChecked(Window::NotificationPreview(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_taskbarBadge) {
		_taskbarBadge->setChecked(Window::TaskbarCounter(), anim::type::normal, Ui::ToggleRow::Notify::No);
	}
	if (_downloadGroup) {
		// Changed in Settings: follow it (no choice when it matches none).
		const auto preset = Window::AutoDownload::CurrentPreset();
		if (preset && (!_downloadGroup->hasValue() || _downloadGroup->current() != int(*preset))) {
			_downloadGroup->setValue(int(*preset));
		}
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
	if (_menuCard) _menuCard->setVisible(_stage == Stage::Layout);
	if (_categoryBar) _categoryBar->setVisible(_stage == Stage::Layout);
	if (_categoryPreview) _categoryPreview->setVisible(_stage == Stage::Layout);
	if (_categoryEditor) {
		_categoryEditor->setVisible(_stage == Stage::Layout && Window::CategoryBarShown());
	}
	if (_sendWithEnter) _sendWithEnter->setVisible(_stage == Stage::ChatYourWay);
	if (_capitalize) _capitalize->setVisible(_stage == Stage::ChatYourWay);
	for (const auto &option : _downloadOptions) {
		if (option) option->setVisible(_stage == Stage::ChatYourWay);
	}
	if (_taskbarBadge) _taskbarBadge->setVisible(_stage == Stage::StayConnected);
	if (_soundSelector) _soundSelector->setVisible(_stage == Stage::StayConnected);
	if (_desktopNotify) _desktopNotify->setVisible(_stage == Stage::StayConnected);
	if (_soundNotify) _soundNotify->setVisible(_stage == Stage::StayConnected);
	if (_showText) _showText->setVisible(_stage == Stage::StayConnected);
	if (_notificationPreview) _notificationPreview->setVisible(_stage == Stage::StayConnected);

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
		layoutPreferences();
	} else if (_stage == Stage::Complete) {
		const auto centerY = std::max(height() / 2 - 110, 48);
		_primaryButton->resizeToWidth(std::min(220, columnWidth));
		_primaryButton->moveToLeft((width() - _primaryButton->width()) / 2, centerY + 196);
		_backButton->resizeToWidth(92);
		_backButton->moveToLeft(24, height() - st::introPrefsFooterHeight + 16);
	}
}

void Widget::layoutPreferences() {
	const auto chrome = ComputePrefsChrome(size());
	_prefsScroll->setGeometry(chrome.viewport);

	const auto contentW = PrefsContentWidth(_stage, chrome);
	const auto contentLeft = chrome.column.x()
		+ (chrome.column.width() - contentW) / 2;
	const auto viewportH = chrome.viewport.height();
	// Lay the step out once to measure it, then again where it belongs:
	// centred (a little high) when it fits, else from the top, scrolling.
	// The inner widget is never shorter than the viewport, so content
	// that fits has nothing to scroll or overscroll.
	const auto natural = layoutPreferencesStage(contentLeft, contentW, 0);
	const auto top = BalancedContentTop(natural, viewportH);
	layoutPreferencesStage(contentLeft, contentW, top);
	_prefsInner->resize(
		chrome.viewport.width(),
		BalancedContentHeight(natural, viewportH));
	_prefsContent = QRect(
		contentLeft,
		chrome.viewport.y() + top,
		contentW,
		natural);

	_backButton->resizeToWidth(
		_backButton->contentWidth() + 2 * st::introPrefsBackPadding);
	_primaryButton->resizeToWidth(st::introPrefsPrimaryWidth);
	const auto footer = ComputePrefsFooter(
		chrome.footer,
		_backButton->size(),
		st::introPrefsBackPadding,
		_skipLink->size(),
		_primaryButton->size());
	_backButton->moveToLeft(footer.back.x(), footer.back.y());
	_skipLink->moveToLeft(footer.skip.x(), footer.skip.y());
	_primaryButton->moveToLeft(footer.primary.x(), footer.primary.y());
}

int Widget::layoutPreferencesStage(int left, int width, int top) {
	_sectionHeaders.clear();
	_categoryHint = QRect();
	auto y = top;
	auto first = true;
	// Each section: its header (with an optional description), then its
	// controls; introPrefsSectionSkip apart, header included.
	const auto section = [&](const QString &title, const QString &description = QString()) {
		if (!first) {
			y += st::introPrefsSectionSkip - st::introPrefsHeaderSkip;
		}
		first = false;
		const auto height = SectionHeaderHeight(width, description);
		_sectionHeaders.push_back({
			.rect = QRect(left, y, width, height),
			.title = title,
			.description = description,
		});
		y += height;
	};
	const auto place = [&](Ui::RpWidget *widget) {
		widget->resizeToWidth(width);
		widget->moveToLeft(left, y);
		y += widget->height();
	};
	// Toggle rows put their text on the column's edge: their hover and
	// ripple background reaches into the margin by their own padding.
	const auto placeRow = [&](Ui::ToggleRow *row) {
		const auto pad = st::toggleRowPadding.left();
		row->resizeToWidth(width + 2 * pad);
		row->moveToLeft(left - pad, y);
		y += row->height();
	};

	if (_stage == Stage::MakeItYours) {
		section(u"Theme"_q);
		place(_themeCards);
		section(u"Wallpaper pattern"_q);
		place(_patternCards);
		section(u"Holidays"_q);
		placeRow(_seasonal);
	} else if (_stage == Stage::ChatYourWay) {
		section(u"Message layout"_q);
		place(_layoutCards);
		section(u"Sending"_q);
		placeRow(_sendWithEnter);
		placeRow(_capitalize);
		section(
			u"Media"_q,
			u"Download automatically. Larger files and other chats wait for a click; change it any time in Data and Storage."_q);
		for (const auto &option : _downloadOptions) {
			option->resizeToWidth(width);
			option->moveToLeft(left, y);
			y += option->height() + st::introPrefsRowSkip;
		}
		y -= st::introPrefsRowSkip;
	} else if (_stage == Stage::Layout) {
		// Two equal cards side by side, the side menu and the chat
		// categories, each under its header; one under the other when
		// the column is too narrow for both.
		const auto gap = st::introPrefsGroupGap;
		const auto sideBySide = (width >= 2 * st::introPrefsCategoryMinWidth + gap);
		const auto groupW = sideBySide ? (width - gap) / 2 : width;
		const auto groupTop = y;
		const auto header = [&](int x, int w, const QString &title, const QString &description) {
			if (!first) {
				y += st::introPrefsSectionSkip - st::introPrefsHeaderSkip;
			}
			first = false;
			const auto height = SectionHeaderHeight(w, description);
			_sectionHeaders.push_back({
				.rect = QRect(x, y, w, height),
				.title = title,
				.description = description,
			});
			y += height;
		};
		const auto menuDescription = u"Switch off what you don't use; the menu keeps this order."_q;
		const auto categoriesDescription = u"Choose and order the tabs over your chats."_q;
		// Both descriptions take the same height, so the cards line up.
		const auto descriptionH = std::max(
			SectionHeaderHeight(groupW, menuDescription),
			SectionHeaderHeight(groupW, categoriesDescription));

		header(left, groupW, u"Side menu"_q, menuDescription);
		y = groupTop + descriptionH;
		_menuCard->resizeToWidth(groupW);
		_menuCard->moveToLeft(left, y);
		const auto menuBottom = y + _menuCard->height();

		const auto catLeft = sideBySide ? (left + groupW + gap) : left;
		if (sideBySide) {
			y = groupTop;
			first = true;
		} else {
			y = menuBottom;
		}
		const auto categoriesTop = y;
		header(catLeft, groupW, u"Chat categories"_q, categoriesDescription);
		if (sideBySide) {
			y = categoriesTop + descriptionH;
		}
		_categoryPreview->resizeToWidth(groupW);
		_categoryPreview->moveToLeft(catLeft, y);
		y += _categoryPreview->height() + st::introPrefsRowSkip;
		{
			const auto pad = st::toggleRowPadding.left();
			_categoryBar->resizeToWidth(groupW + 2 * pad);
			_categoryBar->moveToLeft(catLeft - pad, y);
			y += _categoryBar->height();
		}
		if (Window::CategoryBarShown()) {
			// Its hint, painted above the editor.
			y += st::introPrefsRowSkip;
			_categoryHint = QRect(catLeft, y, groupW, st::normalFont->height);
			y += _categoryHint.height() + st::introPrefsHintSkip;
			_categoryEditor->resizeToWidth(groupW);
			_categoryEditor->moveToLeft(catLeft, y);
			y += _categoryEditor->height();
		}
		y = std::max(y, sideBySide ? menuBottom : y);
	} else if (_stage == Stage::StayConnected) {
		section(u"Sound pack"_q);
		place(_soundSelector);
		section(u"Notifications"_q);
		placeRow(_desktopNotify);
		placeRow(_soundNotify);
		placeRow(_showText);
		placeRow(_taskbarBadge);
		y += st::introPrefsRowSkip;
		{
			// The card on the column's edge, its shadow in the margin.
			const auto shadow = st::introPrefsNotificationPreviewShadow;
			_notificationPreview->resizeToWidth(width + 2 * shadow);
			_notificationPreview->moveToLeft(left - shadow, y - shadow);
			y += _notificationPreview->height() - 2 * shadow;
		}
	}
	return y - top;
}

Widget::PrefsGeometry Widget::prefsGeometry() const {
	const auto chrome = ComputePrefsChrome(size());
	return {
		.header = chrome.header,
		.footer = chrome.footer,
		.back = _backButton->geometry(),
		.skip = _skipLink->geometry(),
		.primary = _primaryButton->geometry(),
		.viewport = _prefsScroll->geometry(),
		.content = _prefsContent,
	};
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
		{
			// The frame the code will fill, so the screen does not jump.
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(QPen(st::menuSeparatorFg, 1.));
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(box.adjusted(-10, -10, 10, 10), 12, 12);
		}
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
		// The app icon inside a turning ring: one centred mark, clear of
		// the title below it.
		const auto ringSize = 84;
		const auto iconSize = 60;
		const auto ring = QRectF((width() - ringSize) / 2., centerY - 2, ringSize, ringSize);
		const auto icon = QIcon(u":/app/whatagram.ico"_q);
		icon.paint(&p, QRect(
			(width() - iconSize) / 2,
			int(ring.y()) + (ringSize - iconSize) / 2,
			iconSize,
			iconSize));
		const auto inner = ring.adjusted(1.5, 1.5, -1.5, -1.5);
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(st::windowBgOver->c, 3., Qt::SolidLine, Qt::RoundCap));
		p.drawEllipse(inner);
		p.setPen(QPen(st::windowActiveTextFg->c, 3., Qt::SolidLine, Qt::RoundCap));
		if (anim::Disabled()) {
			p.drawArc(inner, 90 * 16, -90 * 16);
		} else {
			if (!_spinner.animating()) {
				_spinner.start(); // drives the repaints
			}
			const auto turn = (crl::now() % 1400) / 1400.;
			p.drawArc(inner, int((90. - 360. * turn) * 16), -100 * 16);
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
			// Nothing counted yet: a segment travels along the bar.
			const auto pulseW = barW / 3;
			const auto t = anim::Disabled() ? 0.5 : ((crl::now() % 1600) / 1600.);
			const auto x = barRect.x() + int((barW - pulseW) * (0.5 - 0.5 * std::cos(t * 2. * 3.14159265358979)));
			p.setBrush(st::windowBgActive);
			p.drawRoundedRect(QRect(x, barRect.y(), pulseW, barH), barH / 2., barH / 2.);
		}
	}
}

void Widget::paintPersonalizationChrome(QPainter &p) {
	const auto chrome = ComputePrefsChrome(size());
	const auto step = int(_stage) - int(Stage::MakeItYours);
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

	PaintStepProgress(p, chrome.progress, step, kPersonalizationSteps);

	p.setFont(st::introTitleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(
		chrome.title,
		Qt::AlignLeft | Qt::AlignVCenter,
		st::introTitleFont->elided(title, chrome.title.width()));

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		chrome.subtitle,
		Qt::AlignLeft | Qt::AlignVCenter,
		st::normalFont->elided(subtitle, chrome.subtitle.width()));

	p.fillRect(0, chrome.header.bottom(), width(), st::lineWidth, st::shadowFg);
	p.fillRect(0, chrome.footer.top(), width(), st::lineWidth, st::shadowFg);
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
