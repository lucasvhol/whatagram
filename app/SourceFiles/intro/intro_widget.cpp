// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_widget.h"

#include "intro/category_preview.h"
#include "intro/menu_card.h"
#include "window/auto_download.h"
#include "intro/notification_preview.h"
#include "window/main_menu_items.h"
#include "intro/intro_layout.h"
#include "intro/phone_number.h"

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
#include <QtGui/QPixmap>
#include <QtGui/QShortcut>
#include <QtGui/QtEvents>
#include <QtWidgets/QApplication>

#include <algorithm>
#include <map>
#include <array>

namespace Intro {
namespace {

constexpr auto kOnboardingCompletedKey = "onboarding/completed";
constexpr auto kOnboardingStepKey = "onboarding/step";
constexpr auto kQrExpirySecs = 60;
constexpr auto kSlideDuration = crl::time(240);
constexpr auto kQrFadeDuration = crl::time(180);
constexpr auto kQrQuiet = 2; // white modules around the code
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

// Over the bottom of the steps while there is more below. The arrow says
// so where the page happens to be blank just there.
class ScrollFade final : public Ui::RpWidget {
public:
	explicit ScrollFade(QWidget *parent) : RpWidget(parent) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		Q_UNUSED(e);
		auto p = QPainter(this);
		auto clear = st::windowBg->c;
		clear.setAlpha(0);
		auto gradient = QLinearGradient(0, 0, 0, height());
		gradient.setColorAt(0., clear);
		gradient.setColorAt(1., st::windowBg->c);
		p.fillRect(rect(), gradient);

		auto hq = PainterHighQualityEnabler(p);
		const auto half = style::ConvertScale(6);
		const auto middle = width() / 2.;
		const auto tip = height() - style::ConvertScale(6.);
		p.setPen(QPen(
			st::windowSubTextFg->c,
			style::ConvertScale(150) / 100.,
			Qt::SolidLine,
			Qt::RoundCap,
			Qt::RoundJoin));
		p.setBrush(Qt::NoBrush);
		p.drawPolyline(QPolygonF({
			QPointF(middle - half, tip - half),
			QPointF(middle, tip),
			QPointF(middle + half, tip - half),
		}));
	}
};

[[nodiscard]] int TextHeight(const style::font &font, int width, const QString &text) {
	return QFontMetrics(font->f).boundingRect(
		QRect(0, 0, std::max(width, 1), 100000),
		Qt::TextWordWrap | Qt::AlignHCenter | Qt::AlignTop,
		text).height();
}

void PaintCentered(QPainter &p, const style::font &font, const style::color &color, QRect rect, const QString &text) {
	p.setFont(font);
	p.setPen(color);
	p.drawText(rect, Qt::TextWordWrap | Qt::AlignHCenter | Qt::AlignTop, text);
}

[[nodiscard]] QString WelcomeText() {
	return u"A fast, native WhatsApp desktop experience with Telegram's polish and keyboard-first design."_q;
}

[[nodiscard]] QString PhoneText() {
	return u"You get a code here to type into WhatsApp on your phone."_q;
}

[[nodiscard]] QString CompleteText() {
	return u"You can adjust any of these preferences anytime in Settings."_q;
}

Core::SettingsFile OnboardingSettings() {
	return Core::SettingsFile();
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
		case 0: return u"Follow theme"_q;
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
, _spinner([=] { repaintAnimated(); }, st::introSpinner)
, _countryCode(this, st::introPhoneField, rpl::single(u"+1"_q))
, _phoneNumber(this, st::introPhoneField, rpl::single(u"Phone number"_q))
, _primaryButton(this, rpl::single(u"Start messaging"_q), st::defaultActiveButton)
, _backButton(this, rpl::single(u"Back"_q), st::introBackButton)
, _skipLink(this, u"Skip"_q, st::defaultLinkButton)
, _phoneLink(this, QString(), st::introLink)
, _refreshLink(this, u"Refresh QR"_q, st::defaultLinkButton)
, _prefsScroll(this, st::defaultScrollArea) {
	// The computer's country is a good guess, and can be typed over.
	_countryCode->setText(u"+"_q + CallingCode(SystemRegion()));
	_countryCode->setMaxLength(5);
	_countryCode->setAccessibleName(u"Country code"_q);
	_phoneNumber->setAccessibleName(u"Phone number"_q);

	_qrExpiryTimer.setInterval(1000);
	connect(&_qrExpiryTimer, &QTimer::timeout, this, [=] {
		if (_stage == Stage::Auth && !_qr.isNull() && !_phoneEntryMode && _pairCode.isEmpty()) {
			if (_qrRemainingSecs > 0) {
				--_qrRemainingSecs;
			} else {
				_qrExpiryTimer.stop();
			}
			layoutControls();
			update(_page.status);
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

	_countryCode->submits() | rpl::on_next([=](Qt::KeyboardModifiers) {
		_phoneNumber->setFocus();
	}, lifetime());
	_phoneNumber->submits() | rpl::on_next([=](Qt::KeyboardModifiers) {
		submitInlinePhone();
	}, lifetime());

	buildPreferencesScroll();

	_scrollFade = Ui::CreateChild<ScrollFade>(this);
	_prefsScroll->scrolls() | rpl::on_next([=] {
		updateScrollFade();
	}, lifetime());

	// Tab goes through the page's own controls, then these.
	for (const auto button : std::initializer_list<Ui::AbstractButton*>{
			_phoneLink.data(),
			_refreshLink.data(),
			_backButton.data(),
			_skipLink.data(),
			_primaryButton.data() }) {
		button->setFocusPolicy(Qt::TabFocus);
	}
	setTabOrder(_taskbarBadge, _phoneLink);
	setTabOrder(_phoneLink, _refreshLink);
	setTabOrder(_refreshLink, _backButton);
	setTabOrder(_backButton, _skipLink);
	setTabOrder(_skipLink, _primaryButton);
	for (const auto key : { Qt::Key_Return, Qt::Key_Enter }) {
		const auto enter = new QShortcut(QKeySequence(key), this);
		enter->setContext(Qt::WidgetWithChildrenShortcut);
		enter->setAutoRepeat(false);
		connect(enter, &QShortcut::activated, this, [=] { submitByKey(); });
	}
	connect(qApp, &QApplication::focusChanged, this, [=](QWidget*, QWidget *now) {
		if (now && _prefsInner && _prefsInner->isAncestorOf(now)) {
			_prefsScroll->scrollToWidget(now);
		}
		update(); // the ring around the focused button
	});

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
				_status = u"Reconnecting…"_q;
				_retryClicks.fire({});
				updateControlsVisibility();
				layoutControls();
				syncSpinner();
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

	_phoneLink->setClickedCallback([=] {
		if (phoneFormShown() || !_pairCode.isEmpty()) {
			showQrMode();
			_phonePairingCancelled.fire({});
		} else {
			showPhoneEntryMode();
		}
	});
	_refreshLink->setClickedCallback([=] {
		_qr = QImage();
		_qrRemainingSecs = 0;
		_qrExpiryTimer.stop();
		_authError.clear();
		_status = u"Refreshing QR code…"_q;
		_retryClicks.fire({});
		updateControlsVisibility();
		layoutControls();
		syncSpinner();
		update();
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
	_layoutCards->setPreviewRatio(0.46); // the whole step fits the window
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
	rpl::merge(
		Window::SeasonalChanges(),
		style::PaletteChanged()
	) | rpl::on_next([=] {
		refreshPreferencesUi();
		if (_stage == Stage::MakeItYours) {
			layoutControls(); // the note about a holiday's theme
			_prefsInner->update();
		}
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
	slide(slideArea(_stage, stage), int(stage) > int(_stage), [=] {
		applyStage(stage);
	});
}

void Widget::applyStage(Stage stage) {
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
	_prefsScroll->scrollToY(0);
	syncSpinner();
	focusPage();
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

void Widget::slide(QRect area, bool forward, Fn<void()> change) {
	if (_slide == this
		|| !isVisible()
		|| anim::Disabled()
		|| area.isEmpty()) {
		change();
		return;
	} else if (_slide) {
		delete _slide.data(); // a quick next click starts from its page
	}
	auto from = Ui::GrabWidget(this, area, st::windowBg->c);
	_slide = this; // marks the changes below as instant
	change();
	_slide = nullptr;
	if (from.isNull()) {
		return;
	}
	auto to = Ui::GrabWidget(this, area, st::windowBg->c);
	_slide = Ui::CreateChild<StageSlide>(this, area, std::move(from), std::move(to), forward);
}

void Widget::focusPage() {
	const auto now = QApplication::focusWidget();
	if (!isVisible() || (now && now != this && !isAncestorOf(now) && now != window())) {
		return; // a box over the wizard keeps it
	} else if (phoneFormShown()) {
		const auto known = (_countryCode->getLastText().trimmed().size() > 1);
		(known ? _phoneNumber : _countryCode)->setFocus();
	} else {
		setFocus();
	}
}

void Widget::submitByKey() {
	const auto focused = QApplication::focusWidget();
	for (const auto button : std::initializer_list<Ui::AbstractButton*>{
			_backButton.data(),
			_skipLink.data(),
			_phoneLink.data(),
			_refreshLink.data() }) {
		if (focused == button) {
			button->clicked({}, Qt::LeftButton);
			return;
		}
	}
	if (_primaryButton->isVisible()) {
		_primaryButton->clicked({}, Qt::LeftButton);
	}
}

void Widget::updateScrollFade() {
	const auto shown = isPersonalizationStage()
		&& (_prefsScroll->scrollTop() < _prefsScroll->scrollTopMax());
	if (shown) {
		const auto area = _prefsScroll->geometry();
		const auto height = int(st::introScrollFade);
		_scrollFade->setGeometry(
			area.x(),
			area.y() + area.height() - height,
			area.width() - st::defaultScrollArea.width,
			height);
		_scrollFade->raise();
		if (_slide && _slide != this) {
			_slide->raise();
		}
	}
	_scrollFade->setVisible(shown);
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

bool Widget::phoneFormShown() const {
	return (_stage == Stage::Auth) && _phoneEntryMode && _pairCode.isEmpty();
}

void Widget::submitInlinePhone() {
	const auto phone = ParsePhoneNumber(
		_countryCode->getLastText(),
		_phoneNumber->getLastText());
	if (phone.problem != PhoneProblem::None) {
		const auto noCode = (phone.problem == PhoneProblem::NoCountryCode);
		setAuthError(noCode
			? u"Add your country code first, like +55."_q
			: u"Enter your phone number to get a code."_q);
		(noCode ? _countryCode : _phoneNumber)->setFocus();
		return;
	}
	_authError.clear();
	_status = u"Requesting a code…"_q;
	_phonePairingSubmits.fire_copy(phone.full);
	updateControlsVisibility();
	layoutControls();
	update();
}

void Widget::updateControlsVisibility() {
	const auto isWelcome = (_stage == Stage::Welcome);
	const auto isAuth = (_stage == Stage::Auth);
	const auto isSync = (_stage == Stage::Sync);
	const auto isPrefs = isPersonalizationStage();
	const auto isComplete = (_stage == Stage::Complete);

	_prefsScroll->setVisible(isPrefs);
	const auto showInlinePhone = phoneFormShown();
	_countryCode->setVisible(showInlinePhone);
	_phoneNumber->setVisible(showInlinePhone);

	_phoneLink->setVisible(isAuth);
	_phoneLink->setText((showInlinePhone || !_pairCode.isEmpty())
		? u"Link with a QR code instead"_q
		: u"Link with phone number instead"_q);
	_refreshLink->setVisible(isAuth
		&& !showInlinePhone
		&& _pairCode.isEmpty()
		&& !_qr.isNull()
		&& _authError.isEmpty()
		&& _status.isEmpty());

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
		_primaryButton->setText(rpl::single(u"Start messaging"_q));
		_primaryButton->show();
	} else if (isAuth && showInlinePhone) {
		_primaryButton->setText(rpl::single(u"Get code"_q));
		_primaryButton->show();
	} else if (isAuth && !_authError.isEmpty()) {
		_primaryButton->setText(rpl::single(u"Retry connection"_q));
		_primaryButton->show();
	} else if (isSync) {
		if (!_authError.isEmpty()) {
			_primaryButton->setText(rpl::single(u"Continue anyway"_q));
			_primaryButton->show();
		} else if (_syncPercent >= 100) {
			_primaryButton->setText(rpl::single(u"Continue"_q));
			_primaryButton->show();
		} else if (_syncChatCount > 0) {
			_primaryButton->setText(rpl::single(u"Continue in background"_q));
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

Widget::Page Widget::computePage() const {
	const auto margin = int(st::introPageMargin);
	const auto column = std::max(
		std::min(width() - 2 * margin, int(st::introPageWidth)),
		0);
	struct Item {
		QRect Page::*rect = nullptr;
		int width = 0;
		PageRow row;
	};
	auto items = std::vector<Item>();
	const auto add = [&](QRect Page::*rect, int skip, int width, int height) {
		items.push_back({ rect, std::min(width, column), { height, skip } });
	};
	const auto addText = [&](QRect Page::*rect, int skip, const style::font &font, const QString &text, int lines = 1) {
		add(rect, skip, column, std::max(TextHeight(font, column, text), lines * font->height));
	};
	const auto px = [](int value) { return style::ConvertScale(value); };
	const auto button = _primaryButton->height();
	const auto line = st::introTextFont->height;
	const auto stepSkip = int(st::introStepSkip);

	if (_stage == Stage::Welcome) {
		add(&Page::mark, 0, st::introWelcomeIcon, st::introWelcomeIcon);
		add(&Page::title, px(16), column, st::introTitleFont->height);
		addText(&Page::text, px(8), st::introTextFont, WelcomeText());
		add(&Page::primary, px(26), st::introPageButtonWidth, button);
	} else if (phoneFormShown()) {
		add(&Page::title, 0, column, st::introTitleFont->height);
		addText(&Page::text, px(8), st::introTextFont, PhoneText());
		add(&Page::fields, px(22), st::introPhoneWidth, _phoneNumber->height());
		// Its place is kept: an error does not push the button away.
		addText(&Page::status, px(8), st::normalFont, _status);
		add(&Page::primary, px(10), st::introPageButtonWidth, button);
		add(&Page::link, px(20), column, _phoneLink->height());
	} else if (_stage == Stage::Auth) {
		const auto steps = int(authSteps().size());
		add(&Page::mark, 0, 0, 0);
		add(&Page::title, px(20), column, st::introTitleFont->height);
		add(&Page::steps, px(16), column, steps * (line + stepSkip) - stepSkip);
		add(&Page::link, px(18), column, _phoneLink->height());
		add(&Page::status, px(10), column, st::normalFont->height);
		if (_pairCode.isEmpty()) {
			auto others = std::vector<PageRow>();
			for (auto i = items.begin() + 1; i != items.end(); ++i) {
				others.push_back(i->row);
			}
			const auto side = QrCardSide(
				height(),
				margin,
				others,
				st::introQrCardMin,
				st::introQrCardMax);
			items.front().width = items.front().row.height = side;
		} else {
			items.front().width = column;
			items.front().row.height = st::introPairCodeHeight;
		}
	} else if (_stage == Stage::Sync) {
		add(&Page::mark, 0, st::introSyncRing, st::introSyncRing);
		add(&Page::title, px(14), column, st::introTitleFont->height);
		addText(&Page::text, px(8), st::introTextFont, syncText(), 2);
		add(&Page::bar, px(12), st::introSyncBarWidth, st::introSyncBarHeight);
		add(&Page::primary, px(24), st::introPageButtonWidth, button);
		add(&Page::link, px(14), column, _skipLink->height());
	} else if (_stage == Stage::Complete) {
		add(&Page::mark, 0, st::introCompleteIcon, st::introCompleteIcon);
		add(&Page::title, px(16), column, st::introTitleFont->height);
		addText(&Page::status, px(10), st::semiboldFont, completeSummary());
		addText(&Page::text, px(6), st::normalFont, CompleteText());
		add(&Page::primary, px(26), st::introPageButtonWidth, button);
	} else {
		return Page();
	}

	auto rows = std::vector<PageRow>();
	for (const auto &item : items) {
		rows.push_back(item.row);
	}
	const auto tops = StackPageRows(height(), margin, rows);
	auto result = Page();
	for (auto i = 0; i != int(items.size()); ++i) {
		const auto &item = items[i];
		result.*item.rect = QRect(
			(width() - item.width) / 2,
			tops[i],
			item.width,
			item.row.height);
	}
	if (_stage == Stage::Auth && !phoneFormShown()) {
		// Retry, in the card under what went wrong.
		const auto pad = int(st::introQrPadding);
		const auto &card = result.mark;
		const auto w = std::min(card.width() - 2 * pad, int(st::introPageButtonWidth));
		result.primary = QRect(
			card.x() + (card.width() - w) / 2,
			card.y() + card.height() - pad - button,
			w,
			button);
	}
	return result;
}

void Widget::layoutControls() {
	if (isPersonalizationStage()) {
		layoutPreferences();
		return;
	}
	_scrollFade->hide();
	_page = computePage();

	const auto centered = [&](Ui::RpWidget *widget, QRect rect) {
		widget->moveToLeft(rect.x() + (rect.width() - widget->width()) / 2, rect.y());
	};
	_primaryButton->resizeToWidth(_page.primary.width());
	centered(_primaryButton.data(), _page.primary);

	const auto footer = int(st::introPrefsFooterHeight);
	_backButton->resizeToWidth(st::introPageBackWidth);
	_backButton->moveToLeft(
		st::introPageBackLeft,
		height() - footer + (footer - _backButton->height()) / 2);

	if (_stage == Stage::Auth) {
		centered(_phoneLink.data(), _page.link);
		const auto full = st::normalFont->width(expiryText()) + _refreshLink->width();
		_refreshLink->moveToLeft(
			(width() + full) / 2 - _refreshLink->width(),
			_page.status.y());
		if (phoneFormShown()) {
			const auto &fields = _page.fields;
			const auto code = int(st::introPhoneCodeWidth);
			const auto rest = code + st::introPhoneGap;
			_countryCode->resizeToWidth(code);
			_countryCode->moveToLeft(fields.x(), fields.y());
			_phoneNumber->resizeToWidth(fields.width() - rest);
			_phoneNumber->moveToLeft(fields.x() + rest, fields.y());
		}
	} else if (_stage == Stage::Sync) {
		// Skip takes the button's place until there is one.
		centered(
			_skipLink.data(),
			_primaryButton->isHidden() ? _page.primary : _page.link);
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
	updateScrollFade();
}

int Widget::layoutPreferencesStage(int left, int width, int top) {
	_sectionHeaders.clear();
	_categoryHint = QRect();
	auto y = top;
	auto first = true;
	// Two groups side by side, each taking half of the column; one under
	// the other when it is too narrow for both.
	const auto pair = [&](const auto &one, const auto &two) {
		const auto gap = int(st::introPrefsGroupGap);
		if (width < 2 * st::introPrefsCategoryMinWidth + gap) {
			one();
			two();
			return;
		}
		const auto fullLeft = left;
		const auto fullWidth = width;
		const auto pairTop = y;
		const auto wasFirst = first;
		width = (fullWidth - gap) / 2;
		one();
		const auto bottom = std::exchange(y, pairTop);
		first = wasFirst;
		left = fullLeft + fullWidth - width;
		two();
		y = std::max(y, bottom);
		left = fullLeft;
		width = fullWidth;
	};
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
		// A holiday's theme covers the chosen one: say so.
		const auto shown = Window::Theme::Current();
		const auto covered = Window::Theme::IsFestive(shown)
			&& Window::Theme::SeasonalKind().has_value();
		section(u"Theme"_q, covered
			? u"%1 is on now and covers your outlined theme. Pick any theme to use it instead."_q
				.arg(Window::Theme::ThemeName(shown))
			: QString());
		place(_themeCards);
		section(u"Wallpaper pattern"_q);
		place(_patternCards);
		section(u"Holidays"_q);
		placeRow(_seasonal);
	} else if (_stage == Stage::ChatYourWay) {
		section(u"Message layout"_q);
		place(_layoutCards);
		pair([&] {
			section(u"Sending"_q);
			placeRow(_sendWithEnter);
			placeRow(_capitalize);
		}, [&] {
			section(
				u"Media"_q,
				u"Download automatically. The rest waits for a click; change it any time in Data and storage."_q);
			y += st::introPrefsRowSkip;
			for (const auto &option : _downloadOptions) {
				option->resizeToWidth(width);
				option->moveToLeft(left, y);
				y += option->height() + st::introPrefsRowSkip;
			}
			y -= st::introPrefsRowSkip;
		});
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
		pair([&] {
			section(u"Sound pack"_q);
			// As the toggle rows: the circles on the column's edge, the
			// play buttons over the switches below, the hover around both.
			const auto &pad = st::settingsPadding;
			_soundSelector->resizeToWidth(width + pad.left() + pad.right());
			_soundSelector->moveToLeft(left - pad.left(), y);
			y += _soundSelector->height();
		}, [&] {
			section(u"Preview"_q);
			y += st::introPrefsRowSkip;
			// The card on the column's edge, its shadow in the margin.
			const auto shadow = st::introPrefsNotificationPreviewShadow;
			_notificationPreview->resizeToWidth(width + 2 * shadow);
			_notificationPreview->moveToLeft(left - shadow, y - shadow);
			y += _notificationPreview->height() - 2 * shadow;
		});
		section(u"Notifications"_q);
		placeRow(_desktopNotify);
		placeRow(_soundNotify);
		placeRow(_showText);
		placeRow(_taskbarBadge);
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

void Widget::showEvent(QShowEvent *e) {
	RpWidget::showEvent(e);
	syncSpinner();
	focusPage();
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
		// At once: nothing paints its last turn, so it would tick on, and
		// not start again for a code asked for in that time.
		_spinner.stop(anim::type::instant);
	}
}

// Only what moves: the rest of the page is still.
void Widget::repaintAnimated() {
	if (_stage == Stage::Auth || _stage == Stage::Sync) {
		update(_page.mark);
	}
	if (_stage == Stage::Sync) {
		update(_page.bar);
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
	const auto modules = qr.getSize();
	auto image = QImage(modules, modules, QImage::Format_RGB32);
	image.fill(Qt::white);
	for (auto y = 0; y != modules; ++y) {
		for (auto x = 0; x != modules; ++x) {
			if (qr.getModule(x, y)) {
				image.setPixel(x, y, qRgb(0, 0, 0));
			}
		}
	}
	const auto hadQr = !_qr.isNull();
	_qr = std::move(image);
	_qrRemainingSecs = kQrExpirySecs;
	_qrExpiryTimer.start();
	_phoneEntryMode = false;
	_status.clear();
	_authError.clear();
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	if (!hadQr && _pairCode.isEmpty() && !anim::Disabled() && isVisible()) {
		_qrFade.start([=] { update(_page.mark); }, 0., 1., kQrFadeDuration, anim::easeOutCirc);
	}
	update();
}

void Widget::setPairCode(const QString &code) {
	const auto formatted = (code.size() == 8) ? (code.left(4) + u'-' + code.mid(4)) : code;
	const auto apply = [=] {
		_pairCode = formatted;
		_phoneEntryMode = false;
		_qrExpiryTimer.stop();
		_status.clear();
		_authError.clear();
		updateControlsVisibility();
		layoutControls();
		syncSpinner();
		focusPage();
		update();
	};
	if (_stage == Stage::Auth && _pairCode.isEmpty() && !formatted.isEmpty()) {
		slide(rect(), true, apply);
	} else {
		apply();
	}
}

void Widget::showQrMode() {
	const auto apply = [=] {
		_phoneEntryMode = false;
		_pairCode.clear();
		_authError.clear();
		_status.clear();
		if (!_qr.isNull()) {
			_qrExpiryTimer.start();
		}
		updateControlsVisibility();
		layoutControls();
		syncSpinner();
		focusPage();
		update();
	};
	if (_stage == Stage::Auth && (_phoneEntryMode || !_pairCode.isEmpty())) {
		slide(rect(), false, apply);
	} else {
		apply();
	}
}

void Widget::showPhoneEntryMode() {
	const auto back = !_pairCode.isEmpty();
	const auto apply = [=] {
		_phoneEntryMode = true;
		_pairCode.clear();
		_authError.clear();
		_status.clear();
		_qrExpiryTimer.stop();
		updateControlsVisibility();
		layoutControls();
		syncSpinner();
		focusPage();
		update();
	};
	if (_stage == Stage::Auth && !phoneFormShown()) {
		slide(rect(), !back, apply);
	} else {
		apply();
	}
}

bool Widget::pairCodeShown() const {
	return !_pairCode.isEmpty();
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

void Widget::setStatus(const QString &status) {
	_status = status;
	updateControlsVisibility();
	layoutControls();
	syncSpinner();
	update();
}

void Widget::setSyncProgress(int percent, int chatCount) {
	const auto was = std::exchange(_syncPercent, std::clamp(percent, 0, 100));
	_syncChatCount = chatCount;
	if (_syncPercent != was && _stage == Stage::Sync && isVisible() && !anim::Disabled()) {
		_syncShown.start(
			[=] { update(_page.bar); },
			_syncShown.value(was),
			_syncPercent,
			kSlideDuration,
			anim::easeOutCirc);
	}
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

void Widget::paintAppIcon(QPainter &p, QRect rect) {
	const auto ratio = devicePixelRatioF();
	const auto size = rect.size() * ratio;
	if (_appIcon.size() != size) {
		_appIcon = QPixmap(size);
		_appIcon.setDevicePixelRatio(ratio);
		_appIcon.fill(Qt::transparent);
		auto q = QPainter(&_appIcon);
		QIcon(u":/app/whatagram.ico"_q).paint(&q, QRect(QPoint(), rect.size()));
	}
	p.drawPixmap(rect.topLeft(), _appIcon);
}

QStringList Widget::authSteps() const {
	const auto code = !_pairCode.isEmpty();
	auto result = QStringList{
		u"1. Open WhatsApp on your phone"_q,
		u"2. Go to Settings > Linked devices"_q,
		(code
			? u"3. Tap Link a device > Link with phone number instead"_q
			: u"3. Tap Link a device and scan this code"_q),
	};
	if (code) {
		result.push_back(u"4. Enter this code"_q);
	}
	return result;
}

QString Widget::expiryText() const {
	return (_qrRemainingSecs > 0)
		? u"Expires in %1s · "_q.arg(_qrRemainingSecs)
		: u"QR expired · "_q;
}

QString Widget::syncTitle() const {
	return !_authError.isEmpty()
		? u"Synchronization interrupted"_q
		: (_syncPercent >= 100)
		? u"Synchronization complete"_q
		: u"Syncing your account"_q;
}

QString Widget::syncText() const {
	return !_authError.isEmpty()
		? _authError
		: (_syncPercent >= 100)
		? u"%1 conversations restored. Moving to personalization…"_q.arg(_syncChatCount)
		: (_syncChatCount > 0)
		? u"%1 conversations loaded (%2%). Remaining history continues syncing in the background."_q
			.arg(_syncChatCount)
			.arg(_syncPercent)
		: u"Restoring your conversations, pinned chats, and contacts (%1%)…"_q.arg(_syncPercent);
}

QString Widget::completeSummary() const {
	const auto packName = [&] {
		switch (Window::CurrentSoundPack()) {
		case Window::SoundPack::Telegram: return u"Telegram"_q;
		case Window::SoundPack::WhatagramDay: return u"Ocean"_q;
		case Window::SoundPack::WhatagramNight: return u"Ethereal"_q;
		case Window::SoundPack::Custom: return u"Custom"_q;
		}
		return u"Telegram"_q;
	}();
	return u"%1  ·  %2 layout  ·  %3 sounds"_q
		.arg(Window::Theme::ThemeName(Window::Theme::Current()))
		.arg(Window::MessagesOnLeft() ? u"Telegram"_q : u"WhatsApp"_q)
		.arg(packName);
}

// The QR code, or what is there instead: loading, the code to type on the
// phone, or what went wrong. The card keeps its size when the code comes.
void Widget::paintAuthCard(QPainter &p) {
	auto hq = PainterHighQualityEnabler(p);
	const auto pad = int(st::introQrPadding);
	const auto &card = _page.mark;
	const auto frame = [&](QRect rect) {
		p.setPen(QPen(st::menuSeparatorFg, st::lineWidth));
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(rect, st::introQrRadius, st::introQrRadius);
	};
	if (!_pairCode.isEmpty()) {
		auto font = st::introTitleFont->f;
		font.setPixelSize(st::introTitleFont->height * 2);
		font.setLetterSpacing(QFont::AbsoluteSpacing, style::ConvertScale(4));
		const auto width = std::min(
			QFontMetrics(font).horizontalAdvance(_pairCode) + 6 * pad,
			card.width());
		frame(QRect(card.x() + (card.width() - width) / 2, card.y(), width, card.height()));
		p.setFont(font);
		p.setPen(st::windowBoldFg);
		p.drawText(card, Qt::AlignCenter, _pairCode);
		return;
	}
	const auto inner = card.marginsRemoved({ pad, pad, pad, pad });
	const auto fade = _qr.isNull() ? 0. : _qrFade.value(1.);
	if (fade < 1. || !_authError.isEmpty()) {
		frame(card);
	}
	if (!_authError.isEmpty()) {
		PaintCentered(
			p,
			st::introTextFont,
			st::attentionButtonFg,
			[&] {
				const auto room = QRect(inner.topLeft(), QPoint(inner.right(), _page.primary.y() - pad));
				const auto height = std::min(
					TextHeight(st::introTextFont, room.width(), _authError),
					room.height());
				return QRect(room.x(), room.y() + (room.height() - height) / 2, room.width(), height);
			}(),
			_authError);
		return;
	}
	if (_qr.isNull()) {
		const auto size = st::introSpinner.size;
		const auto skip = style::ConvertScale(12);
		const auto text = _status.isEmpty()
			? 0
			: (skip + TextHeight(st::introTextFont, inner.width(), _status));
		const auto top = inner.y() + (inner.height() - size.height() - text) / 2;
		_spinner.draw(p, QPoint(card.x() + (card.width() - size.width()) / 2, top), width());
		if (text) {
			PaintCentered(
				p,
				st::introTextFont,
				st::windowSubTextFg,
				QRect(inner.x(), top + size.height() + skip, inner.width(), text - skip),
				_status);
		}
		return;
	}
	p.setOpacity(fade);
	// High-contrast white backing in every theme (REQ-OB-02).
	p.setPen(QPen(st::menuSeparatorFg, st::lineWidth));
	p.setBrush(Qt::white);
	p.drawRoundedRect(card, st::introQrRadius, st::introQrRadius);

	// Whole device pixels for each module, so its edges stay sharp.
	const auto ratio = devicePixelRatioF();
	const auto modules = _qr.width();
	const auto module = std::max(
		int(inner.width() * ratio) / (modules + 2 * kQrQuiet),
		1);
	const auto side = module * modules / ratio;
	const auto aligned = [&](int from, int full) {
		return std::round((from + (full - side) / 2.) * ratio) / ratio;
	};
	p.setRenderHint(QPainter::SmoothPixmapTransform, false);
	p.setRenderHint(QPainter::Antialiasing, false);
	p.drawImage(
		QRectF(
			aligned(card.x(), card.width()),
			aligned(card.y(), card.height()),
			side,
			side),
		_qr);
	p.setOpacity(1.);
}

void Widget::paintWelcome(QPainter &p) {
	paintAppIcon(p, _page.mark);
	PaintCentered(p, st::introTitleFont, st::windowBoldFg, _page.title, u"Whatagram Desktop"_q);
	PaintCentered(p, st::introTextFont, st::windowSubTextFg, _page.text, WelcomeText());
}

void Widget::paintAuth(QPainter &p) {
	const auto &statusFg = _authError.isEmpty()
		? st::windowSubTextFg
		: st::attentionButtonFg;
	if (phoneFormShown()) {
		PaintCentered(p, st::introTitleFont, st::windowBoldFg, _page.title, u"Enter your phone number"_q);
		PaintCentered(p, st::introTextFont, st::windowSubTextFg, _page.text, PhoneText());
		PaintCentered(p, st::normalFont, statusFg, _page.status, _status);
		return;
	}
	paintAuthCard(p);
	PaintCentered(p, st::introTitleFont, st::windowBoldFg, _page.title, u"Link Whatagram to WhatsApp"_q);

	// The steps start on one line, the block of them is centred.
	const auto steps = authSteps();
	p.setFont(st::introTextFont);
	p.setPen(st::windowFg);
	auto widest = 0;
	for (const auto &step : steps) {
		widest = std::max(widest, st::introTextFont->width(step));
	}
	auto top = _page.steps.y();
	for (const auto &step : steps) {
		p.drawText((width() - widest) / 2, top + st::introTextFont->ascent, step);
		top += st::introTextFont->height + st::introStepSkip;
	}

	if (_pairCode.isEmpty() && !_qr.isNull() && _authError.isEmpty()) {
		if (!_status.isEmpty()) {
			PaintCentered(p, st::normalFont, st::windowActiveTextFg, _page.status, _status);
			return;
		}
		p.setFont(st::normalFont);
		p.setPen((_qrRemainingSecs > 0) ? st::windowSubTextFg : st::attentionButtonFg);
		p.drawText(
			_refreshLink->x() - st::normalFont->width(expiryText()),
			_page.status.y() + st::normalFont->ascent,
			expiryText());
	}
}

void Widget::paintSync(QPainter &p) {
	auto hq = PainterHighQualityEnabler(p);
	const auto &mark = _page.mark;
	const auto stroke = style::ConvertScale(3);
	const auto done = _authError.isEmpty() && (_syncPercent >= 100);

	if (!_authError.isEmpty() || done) {
		const auto size = style::ConvertScale(56);
		const auto badge = QRect(
			mark.x() + (mark.width() - size) / 2,
			mark.y() + (mark.height() - size) / 2,
			size,
			size);
		p.setPen(Qt::NoPen);
		p.setBrush(done ? st::windowActiveTextFg : st::attentionButtonFg);
		p.drawEllipse(badge);
		if (done) {
			const auto at = [&](int x, int y) {
				return QPointF(badge.x() + size * x / 56., badge.y() + size * y / 56.);
			};
			p.setPen(QPen(st::activeButtonFg->c, stroke, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawLine(at(17, 29), at(25, 37));
			p.drawLine(at(25, 37), at(39, 21));
		} else {
			p.setFont(st::introTitleFont);
			p.setPen(st::activeButtonFg);
			p.drawText(badge, Qt::AlignCenter, u"!"_q);
		}
	} else {
		// The app icon inside a turning ring.
		const auto icon = int(st::introSyncIcon);
		paintAppIcon(p, QRect(
			mark.x() + (mark.width() - icon) / 2,
			mark.y() + (mark.height() - icon) / 2,
			icon,
			icon));
		const auto half = stroke / 2.;
		const auto inner = QRectF(mark).adjusted(half, half, -half, -half);
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(st::windowBgOver->c, stroke, Qt::SolidLine, Qt::RoundCap));
		p.drawEllipse(inner);
		p.setPen(QPen(st::windowActiveTextFg->c, stroke, Qt::SolidLine, Qt::RoundCap));
		if (anim::Disabled()) {
			p.drawArc(inner, 90 * 16, -90 * 16);
		} else {
			const auto turn = (crl::now() % 1400) / 1400.;
			p.drawArc(inner, int((90. - 360. * turn) * 16), -100 * 16);
		}
	}

	PaintCentered(p, st::introTitleFont, st::windowBoldFg, _page.title, syncTitle());
	PaintCentered(
		p,
		st::introTextFont,
		_authError.isEmpty() ? st::windowSubTextFg : st::attentionButtonFg,
		_page.text,
		syncText());

	if (_authError.isEmpty()) {
		const auto &bar = _page.bar;
		const auto radius = bar.height() / 2.;
		p.setPen(QPen(st::menuSeparatorFg, st::lineWidth));
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(bar, radius, radius);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgActive);
		const auto shown = _syncShown.value(_syncPercent);
		if (shown > 0.) {
			const auto fill = std::max(double(bar.height()), bar.width() * shown / 100.);
			p.drawRoundedRect(QRectF(bar.x(), bar.y(), fill, bar.height()), radius, radius);
		} else {
			// Nothing counted yet: a segment travels along the bar.
			const auto pulse = bar.width() / 3.;
			const auto t = anim::Disabled() ? 0.5 : ((crl::now() % 1600) / 1600.);
			const auto x = bar.x() + (bar.width() - pulse) * (0.5 - 0.5 * std::cos(t * 2. * 3.14159265358979));
			p.drawRoundedRect(QRectF(x, bar.y(), pulse, bar.height()), radius, radius);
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
	paintAppIcon(p, _page.mark);
	PaintCentered(p, st::introTitleFont, st::windowBoldFg, _page.title, u"You're all set"_q);
	PaintCentered(p, st::semiboldFont, st::windowActiveTextFg, _page.status, completeSummary());
	PaintCentered(p, st::normalFont, st::windowSubTextFg, _page.text, CompleteText());
}

// The buttons have no focus look of their own.
void Widget::paintFocus(QPainter &p) {
	const auto focused = QApplication::focusWidget();
	for (const auto button : std::initializer_list<Ui::AbstractButton*>{
			_backButton.data(),
			_skipLink.data(),
			_phoneLink.data(),
			_refreshLink.data(),
			_primaryButton.data() }) {
		if (button != focused || !button->isVisible()) {
			continue;
		}
		auto hq = PainterHighQualityEnabler(p);
		const auto stroke = int(st::introPrefsFocusRingWidth);
		const auto out = int(st::introPrefsFocusRingGap);
		p.setPen(QPen(st::windowActiveTextFg->c, stroke));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(
			QRectF(button->geometry()).adjusted(-out, -out, out, out),
			st::toggleRowRadius,
			st::toggleRowRadius);
	}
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
	paintFocus(p);
}

} // namespace Intro
