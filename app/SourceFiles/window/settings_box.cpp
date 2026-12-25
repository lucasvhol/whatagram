// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "core/application.h"
#include "window/theme.h"
#include "window/background.h"
#include "window/confirm_box.h"
#include "window/feedback.h"
#include "window/sound.h"
#include "window/window_slide_animation.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/qt_object_factory.h"
#include "ui/effects/slide_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QProcess>
#include <QtCore/QScopedValueRollback>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QDesktopServices>
#include <QtGui/QtEvents>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QGraphicsEffect>

namespace Window {
namespace {

using SettingsInternal::RepaintAll;
using SettingsInternal::Settings;
using SettingsInternal::SettingsPanelWidth;
using SettingsInternal::TelegramLook;

constexpr auto kSlideDuration = crl::time(240);

[[nodiscard]] int SearchBarHeight() {
	return style::ConvertScale(40);
}

QWidget *CapturingSettingsPage = nullptr;

class SettingsSlide final : public Ui::RpWidget {
public:
	SettingsSlide(QWidget *parent, QPixmap from, QPixmap to, bool forward, Fn<void()> done)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _forward(forward)
	, _done(std::move(done)) {
		setGeometry(parent->rect());
		setFocusPolicy(Qt::StrongFocus);
		parent->installEventFilter(this);
		style::PaletteChanged() | rpl::on_next([=] { finish(); }, lifetime());
		show();
		raise();
		setFocus();
		if (Ui::Whatagram::TelegramAnimationProfile()) {
			// Info::LayerWidget: the layer's height follows the new
			// section's over slideDuration (linear) while it slides.
			_height.start([=] { update(); }, 0., 1., kSlideDuration, anim::linear);
			_telegram = std::make_unique<Window::SlideAnimation>();
			_telegram->setDirection(forward ? Window::SlideDirection::FromRight : Window::SlideDirection::FromLeft);
			_telegram->setPixmaps(_from, _to);
			_telegram->setRepaintCallback([=] { update(); });
			_telegram->setFinishedCallback([=] { finish(); });
			_telegram->start();
			return;
		}
		_slide.setSnapshots(_from, _to);
		_slide.start(!forward, [=] {
			if (_slide.animating()) {
				update();
			} else {
				finish();
			}
		}, kSlideDuration);
	}

protected:
	bool eventFilter(QObject *object, QEvent *event) override {
		if (object == parentWidget()
			&& (event->type() == QEvent::Resize
				|| event->type() == QEvent::Hide
				|| event->type() == QEvent::DevicePixelRatioChange
				|| event->type() == QEvent::ScreenChangeInternal)) {
			finish();
		}
		return false;
	}

	void mousePressEvent(QMouseEvent *event) override { event->accept(); }
	void mouseReleaseEvent(QMouseEvent *event) override { event->accept(); }
	void wheelEvent(QWheelEvent *event) override { event->accept(); }
	void keyPressEvent(QKeyEvent *event) override { event->accept(); }

	void paintEvent(QPaintEvent *) override {
		const auto state = _slide.state();
		const auto progress = _telegram
			? _height.value(1.)
			: (_forward ? state.rightProgress : state.leftProgress);
		const auto from = _from.deviceIndependentSize();
		const auto to = _to.deviceIndependentSize();
		const auto w = anim::interpolate(qRound(from.width()), qRound(to.width()), progress);
		const auto h = anim::interpolate(qRound(from.height()), qRound(to.height()), progress);
		const auto panel = QRect(
			(width() - w) / 2,
			_telegram ? TelegramLayerTop(height()) : (height() - h) / 2,
			w,
			h);
		auto p = QPainter(this);
		Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
		p.setRenderHint(QPainter::SmoothPixmapTransform);
		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(panel), st::forwardRadius, st::forwardRadius);
		p.setClipPath(clip);
		if (_telegram) {
			// Telegram Desktop's own Window::SlideAnimation paints the pages.
			p.translate(panel.topLeft());
			_telegram->paintContents(p);
			return;
		}
		const auto direction = _forward ? 1 : -1;
		const auto entering = direction * qRound(w * (1. - progress));
		const auto departing = -direction * qRound(w * progress / 3.);
		const auto seam = panel.x() + (_forward ? entering : w + entering);
		const auto left = QRect(panel.x(), panel.y(), seam - panel.x(), h);
		const auto right = QRect(seam, panel.y(), panel.x() + w - seam, h);
		const auto paintPage = [&](const QPixmap &frame, int offset, QRect area) {
			p.save();
			p.setClipRect(area, Qt::IntersectClip);
			p.drawPixmap(
				QRect(panel.x() + offset, panel.y(), w, qRound(frame.deviceIndependentSize().height())),
				frame,
				frame.rect());
			p.restore();
		};
		paintPage(_from, departing, _forward ? left : right);
		paintPage(_to, entering, _forward ? right : left);
	}

private:
	void finish() {
		if (auto done = std::exchange(_done, {})) {
			parentWidget()->removeEventFilter(this);
			parentWidget()->update(); // no stale slide pixels left behind
			hide();
			deleteLater();
			done();
		}
	}

	std::unique_ptr<Window::SlideAnimation> _telegram;
	Ui::Animations::Simple _height;
	QPixmap _from;
	QPixmap _to;
	bool _forward;
	Fn<void()> _done;
	Ui::SlideAnimation _slide;
};

// The right side of the wide window as another page comes in: a sub-page
// slides over it, another section shows through a short fade.
class SettingsPaneTransition final : public Ui::RpWidget {
public:
	SettingsPaneTransition(QWidget *parent, QRect pane, QPixmap from, QPixmap to, bool forward, Fn<void()> done)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _done(std::move(done)) {
		setGeometry(pane);
		style::PaletteChanged() | rpl::on_next([=] { finish(); }, lifetime());
		const auto step = [=] {
			if (_to.isNull() ? _fade.animating() : _slide.animating()) {
				update();
			} else {
				finish();
			}
		};
		if (_to.isNull()) {
			setAttribute(Qt::WA_TransparentForMouseEvents);
			_fade.start(step, 1., 0., 120, anim::easeOutCirc);
		} else if (Ui::Whatagram::TelegramAnimationProfile()) {
			_telegram = std::make_unique<Window::SlideAnimation>();
			_telegram->setDirection(forward ? Window::SlideDirection::FromRight : Window::SlideDirection::FromLeft);
			_telegram->setPixmaps(_from, _to);
			_telegram->setRepaintCallback([=] { update(); });
			_telegram->setFinishedCallback([=] { finish(); });
			_telegram->start();
		} else {
			_slide.setSnapshots(_from, _to);
			_slide.start(!forward, step, kSlideDuration);
			_forward = forward;
		}
		show();
		raise();
	}

	void finish() {
		if (std::exchange(_finished, true)) {
			return;
		}
		hide();
		deleteLater();
		if (const auto done = std::exchange(_done, {})) {
			done();
		}
	}

protected:
	void mousePressEvent(QMouseEvent *event) override { event->accept(); }
	void mouseReleaseEvent(QMouseEvent *event) override { event->accept(); }
	void wheelEvent(QWheelEvent *event) override { event->accept(); }

	void paintEvent(QPaintEvent *) override {
		if (_finished) {
			return;
		}
		auto p = QPainter(this);
		// Only the panel's own corners, on the right, are round.
		const auto radius = double(st::forwardRadius);
		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(rect()).adjusted(-2 * radius, 0., 0., 0.), radius, radius);
		p.setClipPath(clip);
		if (_to.isNull()) {
			p.setOpacity(_fade.value(0.));
			p.drawPixmap(0, 0, _from);
			return;
		} else if (_telegram) {
			_telegram->paintContents(p);
			return;
		}
		const auto state = _slide.state();
		const auto progress = _forward ? state.rightProgress : state.leftProgress;
		const auto direction = _forward ? 1 : -1;
		const auto entering = direction * qRound(width() * (1. - progress));
		const auto departing = -direction * qRound(width() * progress / 3.);
		p.drawPixmap(departing, 0, _from);
		p.drawPixmap(entering, 0, _to);
	}

private:
	QPixmap _from;
	QPixmap _to;
	Fn<void()> _done;
	Ui::Animations::Simple _fade;
	Ui::SlideAnimation _slide;
	std::unique_ptr<Window::SlideAnimation> _telegram;
	bool _forward = true;
	bool _finished = false;
};

// Telegram style: tdesktop's SlideWrap. When a page is rebuilt in place
// (a toggle shows or hides rows), the rows that changed open or close over
// slideWrapDuration (150ms, linear) and everything under them moves with
// them, the panel growing or shrinking to fit.
class SettingsReveal final : public Ui::RpWidget {
public:
	// The rows that open (or close) and everything under them, painted
	// over the page while the box's panel grows or shrinks; the rows
	// above stay live.
	SettingsReveal(
		QWidget *parent,
		QPixmap from,
		QPixmap to,
		Fn<QRect()> body,
		Fn<int()> scrollTop,
		Fn<float64()> progress)
	: RpWidget(parent)
	, _from(std::move(from))
	, _to(std::move(to))
	, _body(std::move(body))
	, _scrollTop(std::move(scrollTop))
	, _progress(std::move(progress)) {
		measure();
		setAttribute(Qt::WA_TransparentForMouseEvents);
		refresh();
		show();
		raise();
	}

	[[nodiscard]] bool changed() const {
		return _fromMiddle != _toMiddle;
	}

	void refresh() {
		const auto body = _body();
		const auto cut = body.y() + std::max(_top - _scrollTop(), 0);
		setGeometry(body.x(), cut, body.width(), std::max(body.y() + body.height() - cut, 0));
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override {
		const auto t = _progress();
		const auto middle = anim::interpolate(_fromMiddle, _toMiddle, t);
		auto p = QPainter(this);
		p.fillRect(rect(), st::boxBg);
		const auto y0 = (_body().y() - y()) - _scrollTop();
		const auto part = [&](const QPixmap &frame, int sourceY, int targetY, int height) {
			if (height > 0) {
				const auto r = frame.devicePixelRatio();
				p.drawPixmap(
					QRect(0, y0 + targetY, width(), height),
					frame,
					QRect(0, qRound(sourceY * r), frame.width(), qRound(height * r)));
			}
		};
		const auto &inner = (_toMiddle >= _fromMiddle) ? _to : _from;
		part(inner, _top, _top, middle);
		part(_to, _top + _toMiddle, _top + middle, _bottom);
	}

private:
	void measure() {
		const auto a = _from.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
		const auto b = _to.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
		const auto ratio = _to.devicePixelRatio();
		const auto fromH = qRound(a.height() / ratio);
		const auto toH = qRound(b.height() / ratio);
		if (a.width() != b.width() || a.isNull() || b.isNull()) {
			_fromMiddle = fromH;
			_toMiddle = toH;
			return;
		}
		const auto bytes = size_t(a.width()) * 4;
		const auto same = [&](int ya, int yb) {
			return !memcmp(a.constScanLine(ya), b.constScanLine(yb), bytes);
		};
		auto top = 0;
		const auto common = std::min(a.height(), b.height());
		const auto kSettle = int(8 * ratio);
		while (true) {
			while (top < common && same(top, top)) {
				++top;
			}
			if (top >= common) {
				break;
			}
			// A band that changed in place (the clicked row's switch)
			// with matching lines under it stays live, above the reveal.
			auto end = top;
			while (end < common && !same(end, end)) {
				++end;
			}
			auto settled = 0;
			while (end + settled < common
				&& settled < kSettle
				&& same(end + settled, end + settled)) {
				++settled;
			}
			if (settled < kSettle) {
				break;
			}
			top = end + settled;
		}
		auto bottom = 0;
		while (bottom < common - top
			&& same(a.height() - 1 - bottom, b.height() - 1 - bottom)) {
			++bottom;
		}
		_top = int(top / ratio);
		_bottom = int(bottom / ratio);
		_fromMiddle = std::max(fromH - _top - _bottom, 0);
		_toMiddle = std::max(toH - _top - _bottom, 0);
	}

	QPixmap _from;
	QPixmap _to;
	Fn<QRect()> _body;
	Fn<int()> _scrollTop;
	Fn<float64()> _progress;
	int _top = 0;
	int _bottom = 0;
	int _fromMiddle = 0;
	int _toMiddle = 0;
};

} // namespace

SettingsBox::SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks)
: RpWidget(parent)
, _core(core)
, _callbacks(std::move(callbacks))
, _navigationScroll(this)
, _scroll(this)
, _search(this, st::settingsSearchField, Ui::InputField::Mode::SingleLine, rpl::single(u"Search settings\u2026"_q))
, _searchClear(this, st::dialogsSearchClear)
, _back(this, st::settingsBack)
, _searchToggle(this, st::settingsSearch)
, _close(this, st::infoBoxClose)
, _more(this, st::settingsMore)
, _scaleGroup(std::make_shared<Ui::RadiobuttonGroup>(SavedScale() ? SavedScale() : 100))
, _backgroundGroup(std::make_shared<Ui::RadiobuttonGroup>(int(Background::CurrentMode()))) {
	_searchToggle->setAccessibleName(u"Search settings"_q);
	_searchToggle->setToolTip(u"Search settings (Ctrl+F)"_q);
	_searchToggle->setClickedCallback([=] {
		setSearchExpanded(!_searchExpanded);
	});
	_searchClear->setAccessibleName(u"Clear search"_q);
	_searchClear->setClickedCallback([=] {
		_search->setText(QString());
		_search->setFocus();
	});
	_searchClear->hide();
	_search->hide();
	// Its surface follows the pointer and the caret (120ms, as tdesktop's
	// fields).
	_search->installEventFilter(this);
	_search->focusedChanges() | rpl::on_next([=](bool focused) {
		if (_searchFocused != focused) {
			_searchFocused = focused;
			_searchFocusAnimation.start(
				[=] { update(_searchBand); },
				focused ? 0. : 1.,
				focused ? 1. : 0.,
				120,
				anim::easeOutCirc);
		}
	}, lifetime());
	_search->changes() | rpl::on_next([=] {
		_searchClear->setVisible((_wide || _searchExpanded) && !_search->getLastText().isEmpty());
		if (_wide) {
			refreshNavigation();
			layout();
		} else if (_page == Page::Main) {
			rebuild();
		}
	}, lifetime());
	_search->submits() | rpl::on_next([=] {
		// Enter never leaves the field: it opens the result picked with
		// the arrows, or else the first one.
		const auto list = _wide ? _navigation.data() : _content.data();
		if (!list || _search->getLastText().trimmed().isEmpty()) {
			return;
		}
		auto enter = QKeyEvent(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
		if (!list->handleKeyPress(&enter)) {
			auto down = QKeyEvent(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
			if (list->handleKeyPress(&down)) {
				list->handleKeyPress(&enter);
			}
		}
	}, lifetime());
	_scaleAtStart = _scaleGroup->current();
	_back->setClickedCallback([=] { showPage(parentPage(), false); });
	_core->privacy() | rpl::on_next([=](std::map<QString, QString> values) {
		const auto timer = _privacy[u"timer"_q];
		_privacy = std::move(values);
		if (!timer.isEmpty()) {
			_privacy[u"timer"_q] = timer;
		}
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	_more->setClickedCallback([=] { showMoreMenu(); });
	_scaleGroup->setChangedCallback([=](int scale) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, scale);
		NotifySettingsChanged();
		// lib_ui scales once at start (as tdesktop asks to restart).
		if (_content) {
			rebuild();
		}
	});
	const auto chooseImage = [=] {
		// The file dialog is modal: open it after the click finishes.
		QTimer::singleShot(0, this, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				RepaintAll();
			}
			_backgroundGroup->setValue(int(Background::CurrentMode()));
		});
	};
	_backgroundGroup->setChangedCallback([=](int value) {
		const auto mode = Background::Mode(value);
		if (mode == Background::CurrentMode()) {
			return;
		} else if (mode == Background::Mode::Image) {
			chooseImage();
		} else {
			Background::SetMode(mode);
			RepaintAll();
		}
	});
	_profile = _core->cachedProfile();
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		_profile = profile;
		for (const auto page : { _content.data(), _navigation.data() }) {
			if (page) {
				page->update();
			}
		}
	}, lifetime());
	rpl::merge(
		style::PaletteChanged() | rpl::to_empty,
		SeasonalChanges()
	) | rpl::on_next([=] { refreshFestiveIcons(); }, lifetime());
	_festivePack = Theme::CurrentSettingsIconPack();
	_core->pictureChanged() | rpl::on_next([=] {
		for (const auto page : { _content.data(), _navigation.data() }) {
			if (page) {
				page->update();
			}
		}
	}, lifetime());
	_core->fetchProfile();

	setGeometry(parent->rect());
	_navigationScroll->hide();
	updateWide();
	showPage(Page::Main, true);
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

QString SettingsBox::PageTitle(Page page) {
	switch (page) {
	case Page::Main: return u"Settings"_q;
	case Page::Notifications: return u"Notifications and sounds"_q;
	case Page::Chats: return u"Chats"_q;
	case Page::ChatList: return u"Chat list and menu"_q;
	case Page::Data: return u"Data and storage"_q;
	case Page::Advanced: return u"Advanced"_q;
	case Page::Privacy: return u"Privacy and security"_q;
	case Page::PrivacyChoice: return QString();
	case Page::SoundChoice: return QString();
	case Page::SpeakersAndCamera: return u"Calls and devices"_q;
	case Page::BatteryAndAnimations: return u"Battery and animations"_q;
	case Page::MainMenu: return u"Main menu"_q;
	case Page::Categories: return u"Chat categories"_q;
	case Page::Appearance: return u"Appearance"_q;
	case Page::Themes: return u"Themes"_q;
	case Page::Background: return u"Chat background"_q;
	case Page::Seasonal: return u"Seasonal customization"_q;
	case Page::Sounds: return u"Sounds"_q;
	case Page::StorageUsage: return u"Storage usage"_q;
	case Page::About: return u"About Whatagram"_q;
	case Page::SenderNames: return u"Names in group chats"_q;
	case Page::Messaging: return u"Writing and translation"_q;
	case Page::Status: return u"Status"_q;
	case Page::Activity: return u"Online, typing and receipts"_q;
	case Page::ScreenPrivacy: return u"Screen privacy"_q;
	case Page::LinkPreviews: return u"Link previews"_q;
	case Page::DeletedMessages: return u"Deleted messages"_q;
	}
	return QString();
}

object_ptr<SettingsPage> SettingsBox::buildPage(Page page) {
	auto result = object_ptr<SettingsPage>(_scroll.data());
	const auto raw = result.data();
	switch (page) {
	case Page::Main: buildMainPage(raw); break;
	case Page::Appearance: buildAppearancePage(raw); break;
	case Page::Themes: buildThemesPage(raw); break;
	case Page::Background: buildBackgroundPage(raw); break;
	case Page::Seasonal: buildSeasonalPage(raw); break;
	case Page::Notifications: buildNotificationsPage(raw); break;
	case Page::Sounds: buildSoundsPage(raw); break;
	case Page::Chats: buildChatsPage(raw); break;
	case Page::ChatList: buildChatListPage(raw); break;
	case Page::Data: buildDataPage(raw); break;
	case Page::StorageUsage: buildStorageUsagePage(raw); break;
	case Page::Advanced: buildAdvancedPage(raw); break;
	case Page::Privacy: buildPrivacyPage(raw); break;
	case Page::SoundChoice: buildSoundChoicePage(raw); break;
	case Page::PrivacyChoice: buildPrivacyChoicePage(raw); break;
	case Page::Categories: buildCategoriesPage(raw); break;
	case Page::MainMenu: buildMainMenuPage(raw); break;
	case Page::SpeakersAndCamera: buildDevicesPage(raw); break;
	case Page::BatteryAndAnimations: buildPerformancePage(raw); break;
	case Page::About: buildAboutPage(raw); break;
	case Page::SenderNames: buildSenderNamesPage(raw); break;
	case Page::Messaging: buildMessagingPage(raw); break;
	case Page::Status: buildStatusPage(raw); break;
	case Page::Activity: buildActivityPage(raw); break;
	case Page::ScreenPrivacy: buildScreenPrivacyPage(raw); break;
	case Page::LinkPreviews: buildLinkPreviewsPage(raw); break;
	case Page::DeletedMessages: buildDeletedMessagesPage(raw); break;
	}
	return result;
}

void SettingsBox::startReveal(QPixmap fromContent, int fromHeight) {
	auto to = Ui::GrabWidget(_content, QRect(QPoint(), _content->size()), st::boxBg->c);
	const auto overlay = Ui::CreateChild<SettingsReveal>(
		this,
		std::move(fromContent),
		std::move(to),
		[=] { return _scroll->geometry(); },
		[=] { return _scroll->scrollTop(); },
		[=] { return _reveal.value(1.); });
	if (!overlay->changed()) {
		delete overlay;
		return;
	}
	_revealOverlay = overlay;
	_revealFrom = fromHeight;
	_revealTo = panelHeight();
	// tdesktop's SlideWrap: slideWrapDuration (150ms), linear.
	_reveal.start([=] {
		layout();
		update();
		if (const auto raw = _revealOverlay.data()) {
			static_cast<SettingsReveal*>(raw)->refresh();
			if (!_reveal.animating()) {
				delete raw;
			}
		}
	}, 0., 1., 150, anim::linear);
	layout();
	overlay->refresh();
}

int SettingsBox::panelHeight() const {
	if (_reveal.animating()) {
		return anim::interpolate(_revealFrom, _revealTo, _reveal.value(1.));
	}
	const auto searchH = (_page == Page::Main) ? SearchBarHeight() : 0;
	const auto content = _content ? _content->height() : 0;
	const auto margin = TelegramLook() ? TelegramLayerTop(height()) : st::forwardMargin;
	return std::max(
		std::min(st::forwardTitleHeight + searchH + content + st::forwardRadius, height() - 2 * margin),
		st::forwardTitleHeight);
}

bool SettingsBox::wantsWide() const {
	return (width() - 2 * st::forwardMargin >= st::settingsWideMin)
		&& (height() - 2 * st::forwardMargin >= style::ConvertScale(380));
}

void SettingsBox::updateWide() {
	const auto wide = wantsWide();
	if (_wide == wide) {
		return;
	}
	_wide = wide;
	_history.clear();
	delete _revealOverlay.data();
	_reveal.stop();
	if (wide) {
		_navigationKeys = true;
		refreshNavigation();
	} else {
		if (!_searchExpanded && !_search->getLastText().isEmpty()) {
			_search->setText(QString());
		}
		_navigationScroll->hide();
	}
	if (_content) {
		// The page stays open; the main one becomes the left column.
		setContent((wide && _page == Page::Main) ? Page::Appearance : _page);
	}
}

QRect SettingsBox::navigationRect() const {
	const auto panel = panelRect();
	return QRect(panel.x(), panel.y(), st::settingsNavigationWidth, panel.height());
}

QRect SettingsBox::paneRect() const {
	const auto panel = panelRect();
	const auto left = st::settingsNavigationWidth + st::lineWidth;
	return QRect(panel.x() + left, panel.y(), std::max(panel.width() - left, 0), panel.height());
}

int SettingsBox::pageWidth() const {
	return _wide
		? paneRect().width()
		: std::max(0, std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin));
}

QRect SettingsBox::panelRect() const {
	if (_wide) {
		// One size for every section, so nothing jumps between them.
		const auto w = std::min(st::settingsWideWidth, width() - 2 * st::forwardMargin);
		const auto h = std::min(st::settingsWideHeight, height() - 2 * st::forwardMargin);
		return QRect((width() - w) / 2, (height() - h) / 2, w, h);
	}
	const auto w = std::max(std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin), 0);
	const auto h = panelHeight();
	// Telegram style: Info::LayerWidget sits at a fixed top and grows down.
	const auto top = TelegramLook() ? TelegramLayerTop(height()) : (height() - h) / 2;
	return QRect((width() - w) / 2, top, w, h);
}

QPixmap SettingsBox::CapturePage(QWidget *page, QRect panel) {
	if (panel.isEmpty()) {
		return {};
	}
	// Capture only this page, ignoring its initial layer fade and outside dimmer.
	const auto effect = page->graphicsEffect();
	const auto enabled = effect && effect->isEnabled();
	if (enabled) {
		effect->setEnabled(false);
	}
	Ui::SendPendingMoveResizeEvents(page);
	const auto ratio = page->devicePixelRatioF();
	auto frame = QPixmap(QSize(
		int(std::ceil(panel.width() * ratio)),
		int(std::ceil(panel.height() * ratio))));
	frame.setDevicePixelRatio(ratio);
	frame.fill(st::boxBg->c);
	{
		auto p = QPainter(&frame);
		auto capture = QScopedValueRollback(CapturingSettingsPage, page);
		Ui::RenderWidget(p, page, QPoint(), panel);
	}
	if (enabled) {
		effect->setEnabled(true);
	}
	return frame;
}

void SettingsBox::PaintPageSurface(QPainter &p, QWidget *page, QRect panel) {
	if (page == CapturingSettingsPage) {
		p.fillRect(panel, st::boxBg);
		p.fillRect(panel.x(), panel.y() + st::forwardTitleHeight - st::lineWidth,
			panel.width(), st::lineWidth, st::shadowFg);
	} else {
		Ui::Whatagram::PaintBoxSurface(p, page->rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	}
}

void SettingsBox::SlidePages(QWidget *parent, QPixmap from, QPixmap to, bool forward, Fn<void()> done) {
	if (anim::Disabled() || from.isNull() || to.isNull()) {
		done();
		return;
	}
	new SettingsSlide(parent, std::move(from), std::move(to), forward, std::move(done));
}

void SettingsBox::openPrivacy() {
	showPage(Page::Privacy, true);
}

void SettingsBox::openProfile() {
	if (_wide) {
		openOver(_callbacks.showProfile);
	} else {
		_callbacks.showProfile(); // slides in from here
	}
}

void SettingsBox::openShortcuts() {
	openOver(_callbacks.showShortcuts);
}

void SettingsBox::openOver(Fn<void()> callback) {
	if (!_wide) {
		closeAnd(std::move(callback));
		return;
	}
	callback();
	// A new dialog raises itself: it is the last of the siblings.
	const auto &siblings = parentWidget()->children();
	if (!siblings.isEmpty() && siblings.back() != this) {
		keepFocusAfter(qobject_cast<QWidget*>(siblings.back()));
	}
}

void SettingsBox::keepFocusAfter(QWidget *dialog) {
	if (dialog) {
		// Escape and the arrows work here again once it is gone. Through
		// a member: this box deletes its own dialogs as it goes, when it
		// can't take the focus any more.
		connect(dialog, &QObject::destroyed, _scroll.data(), [=] { setFocus(); });
	}
}

void SettingsBox::navigateToSetting(Page page, const QString &targetId) {
	_pendingTargetId = targetId;
	if (_page == page) {
		revealAndHighlightTarget(std::exchange(_pendingTargetId, QString()));
		return;
	}
	showPage(page, true);
}

void SettingsBox::revealAndHighlightTarget(const QString &targetId) {
	if (targetId.isEmpty() || !_content) {
		return;
	}
	if (const auto rect = _content->entryRectById(targetId)) {
		const auto viewHeight = _scroll->height();
		const auto targetY = std::max(rect->center().y() - viewHeight / 2, 0);
		_scroll->scrollToY(targetY);
		_content->highlightId(targetId);
	}
}

void SettingsBox::setContent(Page page) {
	_page = page;
	_content = _scroll->setOwnedWidget(buildPage(page));
	_content->setRevealCallback([=](int top, int bottom) {
		const auto scrollTop = _scroll->scrollTop();
		const auto viewHeight = _scroll->height();
		if (top < scrollTop) {
			_scroll->scrollToY(std::max(top - 12, 0));
		} else if (bottom > scrollTop + viewHeight) {
			_scroll->scrollToY(std::max(bottom - viewHeight + 12, 0));
		}
	});
	_content->show();
	if (_navigation) {
		_navigation->update(); // the open section's mark
	}
}

void SettingsBox::refreshNavigation() {
	auto page = object_ptr<SettingsPage>(_navigationScroll.data());
	buildNavigation(page.data());
	_navigation = _navigationScroll->setOwnedWidget(std::move(page));
	_navigation->setRevealCallback([=](int top, int bottom) {
		const auto scrollTop = _navigationScroll->scrollTop();
		const auto viewHeight = _navigationScroll->height();
		if (top < scrollTop) {
			_navigationScroll->scrollToY(std::max(top - 12, 0));
		} else if (bottom > scrollTop + viewHeight) {
			_navigationScroll->scrollToY(std::max(bottom - viewHeight + 12, 0));
		}
	});
	_navigation->show();
	_navigationScroll->show();
	_navigationScroll->scrollToY(0);
}

void SettingsBox::refreshFestiveIcons() {
	const auto pack = Theme::CurrentSettingsIconPack();
	if (_festivePack == pack) {
		return;
	}
	_festivePack = pack;
	if (_wide) {
		const auto top = _navigationScroll->scrollTop();
		refreshNavigation();
		layout();
		_navigationScroll->scrollToY(top);
	} else if (_page == Page::Main && _content) {
		rebuild();
	}
}

void SettingsBox::showPage(Page page, bool forward) {
	if (_sliding) {
		return;
	}
	if (_wide && page == Page::Main) {
		// The main page is the left column: its first section.
		page = _content ? SectionOf(_page) : Page::Appearance;
	}
	// On the way in only: coming back from a choice just made, the answer
	// could still carry the old value.
	if (SectionOf(page) == Page::Privacy
		&& (!_content || SectionOf(_page) != Page::Privacy)) {
		_core->fetchPrivacy();
	}
	const auto from = (_content && isVisible() && !anim::Disabled())
		? CapturePage(this, _wide ? paneRect() : panelRect())
		: QPixmap();
	const auto sameSection = _content && (SectionOf(page) == SectionOf(_page));
	if (_wide || page == Page::Main) {
		_history.clear();
	} else if (forward && _content && page != _page) {
		_history.push_back(_page);
	} else if (!forward && !_history.empty() && _history.back() == page) {
		_history.pop_back();
	}
	setContent(page);
	layout();
	_scroll->scrollToY(0);
	update();
	if (from.isNull()) {
		revealAndHighlightTarget(std::exchange(_pendingTargetId, QString()));
		return;
	} else if (_wide) {
		slidePane(from, sameSection, forward);
		return;
	}
	const auto to = CapturePage(this, panelRect());
	_sliding = true;
	hide();
	SlidePages(parentWidget(), from, to, forward, [guard = QPointer(this)] {
		if (guard) {
			guard->_sliding = false;
			guard->show();
			guard->revealAndHighlightTarget(std::exchange(guard->_pendingTargetId, QString()));
			guard->setFocus();
		}
	});
}

void SettingsBox::slidePane(QPixmap from, bool slide, bool forward) {
	const auto reveal = [=] {
		revealAndHighlightTarget(std::exchange(_pendingTargetId, QString()));
	};
	if (!slide) {
		if (!TelegramLook()) {
			new SettingsPaneTransition(this, paneRect(), std::move(from), QPixmap(), true, nullptr);
		}
		reveal();
		return;
	}
	const auto to = CapturePage(this, paneRect());
	_sliding = true;
	new SettingsPaneTransition(this, paneRect(), std::move(from), to, forward, [=] {
		_sliding = false;
		reveal();
	});
}

void SettingsBox::rebuild() {
	if (!_content) {
		return;
	}
	// After the click that asked for it has finished.
	QTimer::singleShot(0, this, [=] {
		const auto top = _scroll->scrollTop();
		const auto reveal = TelegramLook() && !anim::Disabled() && !_sliding && isVisible();
		auto from = reveal
			? Ui::GrabWidget(_content, QRect(QPoint(), _content->size()), st::boxBg->c)
			: QPixmap();
		const auto fromHeight = panelHeight();
		delete _revealOverlay.data();
		_reveal.stop();
		setContent(_page);
		_content->resizeToWidth(pageWidth());
		layout();
		_scroll->scrollToY(top);
		update();
		if (!from.isNull()) {
			startReveal(std::move(from), fromHeight);
		}
	});
}

void SettingsBox::showMoreMenu() {
	// tdesktop's settings menu: edit the profile, or log out.
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	_menu->addAction(u"Edit profile"_q, [=] {
		_menu->hideMenu(true);
		openProfile();
	}, &st::menuIconEdit);
	_menu->addAction(u"Log out"_q, [=] {
		closeAnd(_callbacks.showLogout);
	}, &st::menuIconLeaveAttention);
	_menu->popup(_more->mapToGlobal(QPoint(_more->width(), _more->height())));
}

void SettingsBox::checkForUpdates() {
	if (_callbacks.checkForUpdates) {
		_callbacks.checkForUpdates(this);
	}
}

SettingsBox::Page SettingsBox::ParentOf(Page page) {
	switch (page) {
	case Page::PrivacyChoice:
	case Page::Activity:
	case Page::ScreenPrivacy:
	case Page::LinkPreviews:
	case Page::DeletedMessages: return Page::Privacy;
	case Page::SoundChoice: return Page::Sounds;
	case Page::Sounds: return Page::Notifications;
	case Page::SenderNames: return Page::Chats;
	case Page::Themes:
	case Page::Background:
	case Page::Seasonal: return Page::Appearance;
	case Page::StorageUsage: return Page::Data;
	case Page::MainMenu:
	case Page::Categories: return Page::ChatList;
	default: return Page::Main;
	}
}

SettingsBox::Page SettingsBox::SectionOf(Page page) {
	for (auto parent = ParentOf(page); parent != Page::Main; parent = ParentOf(page)) {
		page = parent;
	}
	return page;
}

SettingsBox::Page SettingsBox::parentPage() const {
	return (!_wide && !_history.empty()) ? _history.back() : ParentOf(_page);
}

bool SettingsBox::backShown() const {
	return _wide ? (ParentOf(_page) != Page::Main) : (_page != Page::Main);
}

QString SettingsBox::pageTitle() const {
	if (_page == Page::SoundChoice) {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return u"Incoming call"_q;
		case SoundTarget::CallRingback: return u"Call ringback"_q;
		case SoundTarget::CallBusy: return u"Call busy"_q;
		case SoundTarget::CallConnected: return u"Call connected"_q;
		case SoundTarget::CallEnded: return u"Call ended"_q;
		default: return u"Incoming message"_q;
		}
	} else if (_page != Page::PrivacyChoice) {
		return PageTitle(_page);
	}
	const auto &c = _privacyCategory;
	return (c == u"last"_q) ? u"Last seen"_q
		: (c == u"online"_q) ? u"Online"_q
		: (c == u"profile"_q) ? u"Profile photo"_q
		: (c == u"status"_q) ? u"About"_q
		: (c == u"groupadd"_q) ? u"Groups"_q
		: (c == u"readreceipts"_q) ? u"Read receipts"_q
		: (c == u"calladd"_q) ? u"Calls"_q
		: u"Auto-delete messages"_q;
}

void SettingsBox::debugClick(int y) {
	if (!_content) {
		return;
	}
	const auto point = QPointF(100, y);
	const auto global = QPointF(_content->mapToGlobal(point.toPoint()));
	auto press = QMouseEvent(QEvent::MouseButtonPress, point, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &press);
	auto release = QMouseEvent(QEvent::MouseButtonRelease, point, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &release);
}

void SettingsBox::openMainMenuSettings() {
	showPage(Page::MainMenu, true);
}

void SettingsBox::openCategorySettings() {
	showPage(Page::Categories, true);
}

void SettingsBox::debugPage(int page) {
	showPage(Page(std::clamp(page, 0, int(Page::DeletedMessages))), true);
}

void SettingsBox::debugEntry(Page page, const QString &targetId) {
	navigateToSetting(page, targetId);
}

void SettingsBox::setSearchExpanded(bool expanded) {
	if (_wide) {
		if (expanded) {
			_search->setFocus();
			_search->selectAll();
		} else {
			_search->setText(QString());
			setFocus();
		}
		return;
	}
	if (_searchExpanded == expanded) {
		if (expanded && _search) {
			_search->setFocus();
		}
		return;
	}
	_searchExpanded = expanded;
	if (!expanded && _search && !_search->getLastText().isEmpty()) {
		_search->setText(QString());
	}
	if (!expanded && _searchFocused) {
		// Keys go back to the box (Escape closes it, Ctrl+F reopens).
		setFocus();
	}
	_searchAnim.start(
		[=] { layout(); },
		expanded ? 0. : 1.,
		expanded ? 1. : 0.,
		st::fadeWrapDuration,
		anim::easeOutCirc);
	if (expanded && _search && _page == Page::Main) {
		_search->show();
		_search->setFocus();
	}
	layout();
	if (_page == Page::Main) {
		rebuild();
	}
}

void SettingsBox::placeSearch(QRect band, bool shown) {
	_searchBand = band;
	if (!shown) {
		_search->hide();
		_searchClear->hide();
		return;
	}
	const auto pad = _wide ? (2 * st::settingsNavigationInset) : st::settingsPadding.left();
	const auto w = std::max(band.width() - 2 * pad, 60);
	_search->resizeToWidth(w);
	_search->moveToLeft(band.x() + pad, band.y() + (band.height() - _search->height()) / 2);
	_search->show();
	_searchClear->moveToLeft(
		_search->x() + w - _searchClear->width(),
		_search->y() + (_search->height() - _searchClear->height()) / 2);
	_searchClear->setVisible((_wide || _searchExpanded) && !_search->getLastText().isEmpty());
	_searchClear->raise();
}

void SettingsBox::layoutWide() {
	const auto navigation = navigationRect();
	const auto pane = paneRect();
	const auto title = st::forwardTitleHeight;
	const auto bottom = navigation.bottom() + 1 - st::forwardRadius;
	if (_navigation) {
		_navigation->resizeToWidth(navigation.width());
	}
	if (_content) {
		_content->resizeToWidth(pane.width());
	}
	placeSearch(QRect(navigation.x(), navigation.y() + title, navigation.width(), SearchBarHeight()), true);
	const auto listTop = _searchBand.bottom() + 1 + 6;
	_navigationScroll->setGeometry(navigation.x(), listTop, navigation.width(), std::max(bottom - listTop, 0));
	_scroll->setGeometry(pane.x(), pane.y() + title, pane.width(), std::max(bottom - pane.y() - title, 0));
	_more->moveToLeft(navigation.right() + 1 - _more->width() - 6, navigation.y() + (title - _more->height()) / 2);
	_more->show();
	_searchToggle->hide();
	_close->moveToLeft(pane.right() + 1 - _close->width(), pane.y());
	_back->moveToLeft(pane.x(), pane.y() + (title - _back->height()) / 2);
	_back->setVisible(backShown());
}

void SettingsBox::layout() {
	if (_wide) {
		layoutWide();
		return;
	}
	if (_content) {
		_content->resizeToWidth(pageWidth());
	}
	const auto panel = panelRect();
	auto top = panel.y() + st::forwardTitleHeight;
	const auto searchProgress = (_page == Page::Main)
		? _searchAnim.value(_searchExpanded ? 1. : 0.)
		: 0.;
	const auto searchHeight = int(std::round(SearchBarHeight() * searchProgress));
	// While it opens the field stays shown, even on the first frame (no
	// height yet): hiding it would take away the focus it was just given,
	// and the first key typed would be lost.
	const auto searchShown = (_page == Page::Main) && (searchHeight > 0 || _searchExpanded);
	placeSearch(QRect(panel.x(), top, panel.width(), searchHeight), searchShown);
	if (searchShown) {
		top += searchHeight;
	}
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	_more->moveToLeft(panel.right() + 1 - _close->width() - _more->width() + 6, panel.y() + (st::forwardTitleHeight - _more->height()) / 2);
	_more->setVisible(_page == Page::Main);
	_searchToggle->moveToLeft(_more->x() - _searchToggle->width() + 4, panel.y() + (st::forwardTitleHeight - _searchToggle->height()) / 2);
	_searchToggle->setVisible(_page == Page::Main);
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	_back->setVisible(backShown());
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
	// A page on its way in would land in the old place.
	for (const auto child : children()) {
		if (const auto transition = dynamic_cast<SettingsPaneTransition*>(child)) {
			transition->finish();
		}
	}
	updateWide();
	layout();
}

bool SettingsBox::eventFilter(QObject *object, QEvent *event) {
	if (object == _search.data()) {
		if (event->type() == QEvent::Enter || event->type() == QEvent::Leave) {
			const auto over = (event->type() == QEvent::Enter);
			if (_searchOver != over) {
				_searchOver = over;
				_searchOverAnimation.start(
					[=] { update(_searchBand); },
					over ? 0. : 1.,
					over ? 1. : 0.,
					120,
					anim::easeOutCirc);
			}
		} else if (const auto list = _wide ? _navigation.data() : _content.data();
			list
				&& event->type() == QEvent::KeyPress
				&& (_wide || (_page == Page::Main && _searchExpanded))) {
			const auto key = static_cast<QKeyEvent*>(event)->key();
			if (key == Qt::Key_Up || key == Qt::Key_Down) {
				if (list->handleKeyPress(static_cast<QKeyEvent*>(event))) {
					return true;
				}
			}
		}
	}
	return RpWidget::eventFilter(object, event);
}

void SettingsBox::paintSearchSurface(QPainter &p) {
	if (!_search || _search->isHidden() || _searchBand.isEmpty()) {
		return;
	}
	const auto &colors = Theme::SettingsSearch();
	const auto over = _searchOverAnimation.value(_searchOver ? 1. : 0.);
	const auto focus = _searchFocusAnimation.value(_searchFocused ? 1. : 0.);
	const auto bg = anim::color(anim::color(colors.bg, colors.bgOver, over), colors.bgActive, focus);
	const auto border = anim::color(colors.border, colors.borderActive, focus);
	const auto rect = QRectF(_search->geometry()).adjusted(0.5, 0.5, -0.5, -0.5);
	const auto radius = rect.height() / 2.;
	p.save();
	p.setClipRect(_searchBand);
	// Fades in with the bar as it opens.
	p.setOpacity(std::clamp(_searchBand.height() / double(SearchBarHeight()), 0., 1.));
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(border, st::settingsSearchBorder));
	p.setBrush(bg);
	p.drawRoundedRect(rect, radius, radius);
	p.restore();
}

void SettingsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	if (_wide) {
		paintWide(p, panel);
		return;
	}
	PaintPageSurface(p, this, panel);
	paintSearchSurface(p);
	const auto titleBaseline = panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + (backShown() ? _back->width() : st::settingsPadding.left()),
		titleBaseline,
		pageTitle());
}

void SettingsBox::paintWide(QPainter &p, QRect panel) {
	const auto pane = paneRect();
	const auto title = st::forwardTitleHeight;
	if (CapturingSettingsPage == this) {
		p.fillRect(panel, st::boxBg);
	} else {
		Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
	}
	p.fillRect(pane.x() - st::lineWidth, panel.y(), st::lineWidth, panel.height(), st::shadowFg);
	p.fillRect(pane.x(), pane.y() + title - st::lineWidth, pane.width(), st::lineWidth, st::shadowFg);
	paintSearchSurface(p);
	const auto &font = st::forwardTitleFont;
	const auto baseline = panel.y() + (title - font->height) / 2 + font->ascent;
	p.setFont(font);
	p.setPen(st::boxTitleFg);
	p.drawText(panel.x() + 2 * st::settingsNavigationInset, baseline, PageTitle(Page::Main));
	const auto left = pane.x() + (backShown() ? _back->width() : st::settingsPadding.left());
	p.drawText(left, baseline, font->elided(pageTitle(), std::max(_close->x() - left, 0)));
}

void SettingsBox::restart() {
	// The new process waits for this one's single-instance lock.
	QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
	QCoreApplication::quit();
}

void SettingsBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void SettingsBox::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if ((e->modifiers() & Qt::ControlModifier) && key == Qt::Key_F && (_wide || _page == Page::Main)) {
		setSearchExpanded(true);
	} else if (key == Qt::Key_Escape) {
		if (_wide ? !_search->getLastText().isEmpty() : (_page == Page::Main && _searchExpanded)) {
			setSearchExpanded(false);
		} else if (backShown()) {
			showPage(parentPage(), false);
		} else {
			close();
		}
	} else if (key == Qt::Key_Backspace && backShown()) {
		showPage(parentPage(), false);
	} else if (_wide && _navigation) {
		// Left and right (or Enter) go between the sections and the page.
		const auto enter = (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space);
		if (_navigationKeys) {
			const auto handled = (key != Qt::Key_Right) && _navigation->handleKeyPress(e);
			if (key == Qt::Key_Right || (handled && enter)) {
				_navigationKeys = false;
				_navigation->clearKeyboardFocus();
			}
		} else if (_content && _content->handleKeyPress(e)) {
			return;
		} else if (key == Qt::Key_Left) {
			_navigationKeys = true;
			_content->clearKeyboardFocus();
		}
	} else if (_content && _content->handleKeyPress(e)) {
		return;
	}
}

void SettingsBox::close() {
	StopSoundPreview();
	Ui::Whatagram::FadeOutLayer(this);
}

void SettingsBox::closeAnd(Fn<void()> callback) {
	close();
	if (callback) {
		callback();
	}
}

} // namespace Window
