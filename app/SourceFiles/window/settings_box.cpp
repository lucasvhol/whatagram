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
constexpr auto kSearchBarHeight = 40;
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
		_searchClear->setVisible(_searchExpanded && !_search->getLastText().isEmpty());
		if (_page == Page::Main) {
			rebuild();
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
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->fetchProfile();

	setGeometry(parent->rect());
	showPage(Page::Main, true);
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

QString SettingsBox::PageTitle(Page page) {
	switch (page) {
	case Page::Main: return u"Settings"_q;
	case Page::Notifications: return u"Notifications and Sounds"_q;
	case Page::Chats: return u"Chat Settings"_q;
	case Page::Data: return u"Data and Storage"_q;
	case Page::Advanced: return u"Advanced"_q;
	case Page::Privacy: return u"Privacy and Security"_q;
	case Page::PrivacyChoice: return QString();
	case Page::SoundChoice: return QString();
	case Page::SpeakersAndCamera: return u"Calls and Devices"_q;
	case Page::BatteryAndAnimations: return u"Battery and Animations"_q;
	case Page::MainMenu: return u"Main Menu"_q;
	case Page::Categories: return u"Chat Categories"_q;
	case Page::Appearance: return u"Appearance"_q;
	case Page::Themes: return u"Themes"_q;
	case Page::Background: return u"Chat Background"_q;
	case Page::Seasonal: return u"Seasonal Customization"_q;
	case Page::Sounds: return u"Sounds"_q;
	case Page::StorageUsage: return u"Storage Usage"_q;
	case Page::About: return u"About Whatagram"_q;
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
	const auto searchH = (_page == Page::Main) ? kSearchBarHeight : 0;
	const auto content = _content ? _content->height() : 0;
	const auto margin = TelegramLook() ? TelegramLayerTop(height()) : st::forwardMargin;
	return std::max(
		std::min(st::forwardTitleHeight + searchH + content + st::forwardRadius, height() - 2 * margin),
		st::forwardTitleHeight);
}

QRect SettingsBox::panelRect() const {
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
	_core->fetchPrivacy();
	showPage(Page::Privacy, true);
}

void SettingsBox::openProfile() {
	_callbacks.showProfile();
}

void SettingsBox::openShortcuts() {
	closeAnd(_callbacks.showShortcuts);
}

void SettingsBox::navigateToSetting(Page page, const QString &targetId) {
	if (page == Page::Privacy) {
		_core->fetchPrivacy();
	}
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

void SettingsBox::showPage(Page page, bool forward) {
	if (_sliding) {
		return;
	}
	const auto from = (_content && isVisible() && !anim::Disabled())
		? CapturePage(this, panelRect())
		: QPixmap();
	if (page == Page::Main) {
		_history.clear();
	} else if (forward && _content && page != _page) {
		_history.push_back(_page);
	} else if (!forward && !_history.empty() && _history.back() == page) {
		_history.pop_back();
	}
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
	layout();
	_scroll->scrollToY(0);
	update();
	if (from.isNull()) {
		revealAndHighlightTarget(std::exchange(_pendingTargetId, QString()));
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

void SettingsBox::rebuild() {
	if (!_content) {
		return;
	}
	// After the click that asked for it has finished.
	QTimer::singleShot(0, this, [=] {
		const auto top = _scroll->scrollTop();
		const auto panelWidth = std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin);
		const auto reveal = TelegramLook() && !anim::Disabled() && !_sliding && isVisible();
		auto from = reveal
			? Ui::GrabWidget(_content, QRect(QPoint(), _content->size()), st::boxBg->c)
			: QPixmap();
		const auto fromHeight = panelHeight();
		delete _revealOverlay.data();
		_reveal.stop();
		_content = _scroll->setOwnedWidget(buildPage(_page));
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
		_content->resizeToWidth(panelWidth);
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
	_menu->addAction(u"Edit Profile"_q, [=] {
		_menu->hideMenu(true);
		_callbacks.showProfile();
	}, &st::menuIconEdit);
	_menu->addAction(u"Log Out"_q, [=] {
		closeAnd(_callbacks.showLogout);
	}, &st::menuIconLeaveAttention);
	_menu->popup(_more->mapToGlobal(QPoint(_more->width(), _more->height())));
}

void SettingsBox::checkForUpdates() {
	if (_checkingForUpdates) {
		return;
	}
	_checkingForUpdates = true;
	ShowFeedbackToast(this, u"Checking for updates…"_q, FeedbackCategory::Update, FeedbackSeverity::RoutineInfo);
	const auto manager = new QNetworkAccessManager(this);
	auto request = QNetworkRequest(QUrl(u"https://api.github.com/repos/lucasvhol/whatagram/releases/latest"_q));
	request.setRawHeader("Accept", "application/vnd.github+json");
	request.setRawHeader("User-Agent", "Whatagram");
	request.setTransferTimeout(15000);
	request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
	const auto reply = manager->get(request);
	reply->setReadBufferSize(1024 * 1024 + 1);
	connect(reply, &QNetworkReply::readyRead, reply, [=] {
		if (reply->bytesAvailable() > 1024 * 1024) {
			reply->abort();
		}
	});
	connect(reply, &QNetworkReply::finished, this, [=] {
		_checkingForUpdates = false;
		manager->deleteLater();
		const auto tag = (reply->error() == QNetworkReply::NoError
				&& reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200)
			? Bridge::NewerReleaseTag(QCoreApplication::applicationVersion(), reply->readAll())
			: std::nullopt;
		if (!tag) {
			ShowFeedbackToast(this, u"Could not check for updates. Try again later."_q, FeedbackCategory::Update, FeedbackSeverity::Warning);
		} else if (!tag->isEmpty()) {
			Ui::CreateChild<ConfirmBox>(window(), u"Update available"_q,
				u"Whatagram %1 is available."_q.arg(*tag), u"Open release page"_q, [tag = *tag] {
					QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram/releases/tag/"_q + tag));
				}, false);
		} else {
			ShowFeedbackToast(this, u"Whatagram is up to date."_q, FeedbackCategory::Update, FeedbackSeverity::RoutineInfo);
		}
	});
}

SettingsBox::Page SettingsBox::parentPage() const {
	if (!_history.empty()) {
		return _history.back();
	}
	switch (_page) {
	case Page::PrivacyChoice: return Page::Privacy;
	case Page::SoundChoice: return Page::Sounds;
	case Page::Sounds: return Page::Notifications;
	case Page::Themes:
	case Page::Background:
	case Page::Seasonal: return Page::Appearance;
	case Page::StorageUsage: return Page::Data;
	case Page::MainMenu:
	case Page::Categories: return Page::Chats;
	default: return Page::Main;
	}
}

QString SettingsBox::pageTitle() const {
	if (_page == Page::SoundChoice) {
		switch (_soundTarget) {
		case SoundTarget::IncomingCall: return u"Incoming Call"_q;
		case SoundTarget::CallRingback: return u"Call Ringback"_q;
		case SoundTarget::CallBusy: return u"Call Busy"_q;
		case SoundTarget::CallConnected: return u"Call Connected"_q;
		case SoundTarget::CallEnded: return u"Call Ended"_q;
		default: return u"Incoming Message"_q;
		}
	} else if (_page != Page::PrivacyChoice) {
		return PageTitle(_page);
	}
	const auto &c = _privacyCategory;
	return (c == u"last"_q) ? u"Last Seen"_q
		: (c == u"online"_q) ? u"Online"_q
		: (c == u"profile"_q) ? u"Profile Photo"_q
		: (c == u"status"_q) ? u"About"_q
		: (c == u"groupadd"_q) ? u"Groups"_q
		: (c == u"readreceipts"_q) ? u"Read Receipts"_q
		: (c == u"calladd"_q) ? u"Calls"_q
		: u"Auto-Delete Messages"_q;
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
	if (page == 5) {
		_core->fetchPrivacy();
	}
	showPage(Page(std::clamp(page, 0, int(Page::About))), true);
}

void SettingsBox::debugEntry(Page page, const QString &targetId) {
	navigateToSetting(page, targetId);
}

void SettingsBox::setSearchExpanded(bool expanded) {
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

void SettingsBox::layout() {
	if (_content) {
		_content->resizeToWidth(std::max(0, std::min(SettingsPanelWidth(), width() - 2 * st::forwardMargin)));
	}
	const auto panel = panelRect();
	auto top = panel.y() + st::forwardTitleHeight;
	const auto searchProgress = (_page == Page::Main)
		? _searchAnim.value(_searchExpanded ? 1. : 0.)
		: 0.;
	const auto searchHeight = int(std::round(kSearchBarHeight * searchProgress));
	_searchBand = QRect(panel.x(), top, panel.width(), searchHeight);
	if (_search) {
		// While it opens the field stays shown, even on the first frame
		// (no height yet): hiding it would take away the focus it was just
		// given, and the first key typed would be lost.
		const auto opening = _searchExpanded && _page == Page::Main;
		if (_page == Page::Main && (searchHeight > 0 || opening)) {
			const auto pad = st::settingsPadding.left();
			const auto searchW = std::max(panel.width() - 2 * pad, 60);
			_search->resizeToWidth(searchW);
			_search->moveToLeft(panel.x() + pad, top + (searchHeight - _search->height()) / 2);
			_search->show();
			if (_searchClear) {
				_searchClear->moveToLeft(
					_search->x() + searchW - _searchClear->width(),
					_search->y() + (_search->height() - _searchClear->height()) / 2);
				_searchClear->setVisible(_searchExpanded && !_search->getLastText().isEmpty());
				_searchClear->raise();
			}
			top += searchHeight;
		} else {
			_search->hide();
			if (_searchClear) {
				_searchClear->hide();
			}
		}
	}
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	_more->moveToLeft(panel.right() + 1 - _close->width() - _more->width() + 6, panel.y() + (st::forwardTitleHeight - _more->height()) / 2);
	_more->setVisible(_page == Page::Main);
	_searchToggle->moveToLeft(_more->x() - _searchToggle->width() + 4, panel.y() + (st::forwardTitleHeight - _searchToggle->height()) / 2);
	_searchToggle->setVisible(_page == Page::Main);
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	_back->setVisible(_page != Page::Main);
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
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
		} else if (event->type() == QEvent::KeyPress && _page == Page::Main && _searchExpanded && _content) {
			const auto key = static_cast<QKeyEvent*>(event)->key();
			if (key == Qt::Key_Up
				|| key == Qt::Key_Down
				|| key == Qt::Key_Return
				|| key == Qt::Key_Enter) {
				if (_content->handleKeyPress(static_cast<QKeyEvent*>(event))) {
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
	p.setOpacity(std::clamp(_searchBand.height() / double(kSearchBarHeight), 0., 1.));
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(QPen(border, st::settingsSearchBorder));
	p.setBrush(bg);
	p.drawRoundedRect(rect, radius, radius);
	p.restore();
}

void SettingsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	PaintPageSurface(p, this, panel);
	paintSearchSurface(p);
	const auto backShown = (_page != Page::Main);
	const auto titleBaseline = panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + (backShown ? _back->width() : st::settingsPadding.left()),
		titleBaseline,
		pageTitle());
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
	if ((e->modifiers() & Qt::ControlModifier) && e->key() == Qt::Key_F && _page == Page::Main) {
		setSearchExpanded(true);
	} else if (e->key() == Qt::Key_Escape) {
		if (_page == Page::Main && _searchExpanded) {
			setSearchExpanded(false);
		} else if (_page != Page::Main) {
			showPage(parentPage(), false);
		} else {
			close();
		}
	} else if (e->key() == Qt::Key_Backspace && _page != Page::Main) {
		showPage(parentPage(), false);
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
