// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "ui/fade.h"
#include "core/application.h"
#include "window/theme.h"
#include "window/tray.h"
#include "window/background.h"
#include "window/auto_download.h"
#include "window/link_preview.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/qt_object_factory.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QProcess>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QtEvents>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

constexpr auto kScales = std::array{ 100, 125, 150, 200 };
constexpr auto kSlideDuration = crl::time(240);

rpl::event_stream<> &Changes() {
	static auto result = rpl::event_stream<>();
	return result;
}

void SetBool(const QString &key, bool value) {
	auto settings = Settings();
	settings.setValue(key, value);
	Changes().fire({});
}

void RepaintAll() {
	for (const auto widget : QApplication::allWidgets()) {
		widget->update();
	}
}

} // namespace

bool NotificationPreview() {
	return Settings().value(u"notifications/preview"_q, true).toBool();
}

int SavedScale() {
	return Settings().value(u"ui/scale"_q, 0).toInt();
}

bool SendWithEnter() {
	return Settings().value(u"chats/send_enter"_q, true).toBool();
}

bool SendTypingStatus() {
	return Settings().value(u"chats/send_typing"_q, true).toBool();
}

bool NotificationSound() {
	return Settings().value(u"notifications/sound"_q, true).toBool();
}

rpl::producer<> SettingsChanges() {
	return Changes().events();
}

// One settings page: a cover, section headers, icon rows (tdesktop's
// Settings buttons, with a ripple) and rows of option widgets.
class SettingsPage final : public Ui::RpWidget {
public:
	explicit SettingsPage(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
	}

	void addCover(Fn<Bridge::Profile()> profile, Fn<void()> click) {
		_entries.push_back({ .type = Type::Cover, .click = std::move(click) });
		_profile = std::move(profile);
	}
	void addHeader(const QString &text) {
		_entries.push_back({ .type = Type::Header, .text = text });
	}
	void addRow(const style::icon *icon, const QString &text, Fn<QString()> value, Fn<void()> click) {
		_entries.push_back({
			.type = Type::Row,
			.text = text,
			.icon = icon,
			.value = std::move(value),
			.click = std::move(click),
		});
	}
	// Widgets created with this page as their parent, side by side.
	void addWidgets(std::vector<QWidget*> widgets, int columnWidth = 0, int indent = 0) {
		auto entry = Entry{ .type = Type::Widgets, .columnWidth = columnWidth, .indent = indent };
		for (const auto widget : widgets) {
			entry.widgets.push_back(widget);
			widget->show();
		}
		_entries.push_back(std::move(entry));
	}
	void addDivider() {
		_entries.push_back({ .type = Type::Divider });
	}
	void addFooter(const QString &text) {
		_entries.push_back({ .type = Type::Footer, .text = text });
	}
	void relayout() {
		resizeToWidth(width());
		update();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		const auto &padding = st::settingsPadding;
		auto y = 0;
		for (auto &entry : _entries) {
			entry.top = y;
			switch (entry.type) {
			case Type::Cover: entry.height = st::settingsCoverHeight; break;
			case Type::Header: entry.height = st::settingsSectionHeight + 4; break;
			case Type::Row: entry.height = st::settingsRowHeight; break;
			case Type::Divider: entry.height = st::infoDividerHeight + 2 * 6; break;
			case Type::Footer: entry.height = 44; break;
			case Type::Widgets: {
				auto x = padding.left() + entry.indent;
				auto height = 0;
				for (const auto &widget : entry.widgets) {
					if (!widget || widget->isHidden()) {
						continue;
					}
					const auto rp = static_cast<Ui::RpWidget*>(widget.data());
					if (const auto checkbox = dynamic_cast<Ui::Checkbox*>(widget.data()); checkbox && !entry.columnWidth) {
						checkbox->resizeToNaturalWidth(newWidth - padding.left() - padding.right());
					}
					const auto margins = rp->getMargins();
					rp->moveToLeft(x, y + 4, newWidth); // margins are its own
					height = std::max(height, rp->heightNoMargins());
					x += entry.columnWidth ? entry.columnWidth : (rp->width() - margins.left() - margins.right() + 16);
				}
				entry.height = height ? (height + 14) : 0;
			} break;
			}
			y += entry.height;
		}
		return y + 6;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		const auto &padding = st::settingsPadding;
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			const auto rect = QRect(0, entry.top, width(), entry.height);
			if (!rect.intersects(e->rect())) {
				continue;
			}
			const auto clickable = (entry.type == Type::Row || entry.type == Type::Cover);
			if (clickable && i == _over) {
				p.fillRect(rect, st::windowBgOver);
			}
			if (clickable && _ripple && i == _rippleIndex) {
				_ripple->paint(p, 0, entry.top, width());
				if (_ripple->empty()) {
					_ripple.reset();
				}
			}
			switch (entry.type) {
			case Type::Cover: {
				const auto profile = _profile ? _profile() : Bridge::Profile();
				const auto size = st::settingsCoverPhoto;
				const auto top = entry.top + (entry.height - size) / 2;
				Ui::Telezap::PaintInitialsUserpic(
					p,
					padding.left(),
					top,
					size,
					profile.jid.isEmpty() ? u"me"_q : profile.jid,
					profile.name);
				const auto left = padding.left() + size + 18;
				const auto available = width() - left - padding.right();
				p.setFont(st::infoNameFont);
				p.setPen(st::windowBoldFg);
				const auto name = profile.name.isEmpty() ? u"My profile"_q : profile.name;
				p.drawText(left, top + size / 2 - 4, st::infoNameFont->elided(name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				const auto phone = profile.jid.isEmpty() ? QString() : Ui::Telezap::FallbackTitle(profile.jid);
				p.drawText(left, top + size / 2 + 4 + st::normalFont->ascent, phone);
			} break;
			case Type::Header:
				p.setFont(st::semiboldFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(
					padding.left(),
					entry.top + entry.height - 6 - st::semiboldFont->descent,
					entry.text);
				break;
			case Type::Row: {
				if (entry.icon) {
					entry.icon->paint(
						p,
						padding.left() - 2,
						entry.top + (entry.height - entry.icon->height()) / 2,
						width());
				}
				const auto left = padding.left() + st::settingsRowTextLeft;
				const auto value = entry.value ? entry.value() : QString();
				const auto valueWidth = st::normalFont->width(value);
				p.setFont(st::normalFont);
				p.setPen(st::windowActiveTextFg);
				const auto baseline = entry.top + (entry.height - st::normalFont->height) / 2 + st::normalFont->ascent;
				p.drawText(width() - padding.right() - valueWidth, baseline, value);
				p.setPen(st::windowBoldFg);
				p.setFont(st::settingsRowFont);
				p.drawText(
					left,
					entry.top + (entry.height - st::settingsRowFont->height) / 2 + st::settingsRowFont->ascent,
					st::settingsRowFont->elided(entry.text, width() - left - padding.right() - valueWidth - 12));
			} break;
			case Type::Divider:
				p.fillRect(0, entry.top + 6, width(), st::infoDividerHeight, st::boxDividerBg);
				break;
			case Type::Footer:
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(rect, Qt::AlignCenter, entry.text);
				break;
			case Type::Widgets:
				break;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = entryAt(e->pos());
		if (_over != over) {
			_over = over;
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

	void mousePressEvent(QMouseEvent *e) override {
		const auto index = entryAt(e->pos());
		if (index < 0 || e->button() != Qt::LeftButton) {
			return;
		}
		const auto &entry = _entries[index];
		_rippleIndex = index;
		_ripple = std::make_unique<Ui::RippleAnimation>(
			st::defaultRippleAnimation,
			Ui::RippleAnimation::RectMask(QSize(width(), entry.height)),
			[=] { update(); });
		_ripple->add(e->pos() - QPoint(0, entry.top));
		_pressed = index;
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (_ripple) {
			_ripple->lastStop();
		}
		const auto pressed = std::exchange(_pressed, -1);
		if (pressed >= 0 && pressed == entryAt(e->pos())) {
			// After the release finishes: the callback may replace us.
			const auto click = _entries[pressed].click;
			QTimer::singleShot(0, this, [=] { click(); });
		}
	}

private:
	enum class Type {
		Cover,
		Header,
		Row,
		Widgets,
		Divider,
		Footer,
	};
	struct Entry {
		Type type = Type::Row;
		QString text;
		const style::icon *icon = nullptr;
		Fn<QString()> value;
		Fn<void()> click;
		std::vector<QPointer<QWidget>> widgets;
		int columnWidth = 0;
		int indent = 0;
		int top = 0;
		int height = 0;
	};

	[[nodiscard]] int entryAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			if ((entry.type == Type::Row || entry.type == Type::Cover)
				&& point.y() >= entry.top
				&& point.y() < entry.top + entry.height) {
				return i;
			}
		}
		return -1;
	}

	std::vector<Entry> _entries;
	Fn<Bridge::Profile()> _profile;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	int _rippleIndex = -1;
	int _over = -1;
	int _pressed = -1;
};

SettingsBox::SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks)
: RpWidget(parent)
, _core(core)
, _callbacks(std::move(callbacks))
, _scroll(this)
, _back(this, st::settingsBack)
, _close(this, st::infoBoxClose)
, _scaleGroup(std::make_shared<Ui::RadiobuttonGroup>(SavedScale() ? SavedScale() : 100))
, _backgroundGroup(std::make_shared<Ui::RadiobuttonGroup>(int(Background::CurrentMode()))) {
	_scaleAtStart = _scaleGroup->current();
	_back->setClickedCallback([=] { showPage(Page::Main, false); });
	_close->setClickedCallback([=] { close(); });
	_scaleGroup->setChangedCallback([=](int scale) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, scale);
		// lib_ui scales once at start (as tdesktop asks to restart).
		if (_content) {
			showPage(_page, true);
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
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

QString SettingsBox::PageTitle(Page page) {
	switch (page) {
	case Page::Main: return u"Settings"_q;
	case Page::Notifications: return u"Notifications and Sounds"_q;
	case Page::Chats: return u"Chat Settings"_q;
	case Page::Data: return u"Data and Storage"_q;
	case Page::Appearance: return u"Appearance"_q;
	}
	return QString();
}

object_ptr<SettingsPage> SettingsBox::buildPage(Page page) {
	auto result = object_ptr<SettingsPage>(_scroll.data());
	const auto raw = result.data();
	const auto checkbox = [&](const QString &text, bool checked, Fn<void(bool)> changed) {
		const auto box = Ui::CreateChild<Ui::Checkbox>(raw, text, checked);
		box->checkedChanges() | rpl::on_next([=](bool on) { changed(on); }, box->lifetime());
		raw->addWidgets({ box });
		return box;
	};
	switch (page) {
	case Page::Main: {
		raw->addCover([=] { return _profile; }, [=] { closeAnd(_callbacks.showProfile); });
		raw->addDivider();
		raw->addRow(&st::settingsIconNotifications, u"Notifications and Sounds"_q, nullptr, [=] {
			showPage(Page::Notifications, true);
		});
		raw->addRow(&st::settingsIconPrivacy, u"Privacy and Security"_q, nullptr, [=] {
			closeAnd(_callbacks.showPrivacy);
		});
		raw->addRow(&st::settingsIconChats, u"Chat Settings"_q, nullptr, [=] {
			showPage(Page::Chats, true);
		});
		raw->addRow(&st::settingsIconData, u"Data and Storage"_q, nullptr, [=] {
			showPage(Page::Data, true);
		});
		raw->addRow(&st::settingsIconAppearance, u"Appearance"_q, [] {
			return Theme::NightMode() ? u"Night"_q : u"Day"_q;
		}, [=] {
			showPage(Page::Appearance, true);
		});
		raw->addDivider();
		raw->addRow(&st::settingsIconShortcuts, u"Keyboard Shortcuts"_q, nullptr, [=] {
			closeAnd(_callbacks.showShortcuts);
		});
		if (_callbacks.hasTray && _callbacks.hasTray()) {
			raw->addHeader(u"General"_q);
			checkbox(u"Launch when Windows starts"_q, Tray::AutostartEnabled(), [](bool on) {
				Tray::SetAutostart(on);
			});
		}
		raw->addFooter(u"Telezap "_q + QCoreApplication::applicationVersion());
	} break;
	case Page::Notifications: {
		raw->addHeader(u"Notifications"_q);
		const auto popups = checkbox(
			u"Telegram-style popups (off: Windows notifications)"_q,
			!_callbacks.nativeNotifications(),
			[=](bool telegram) { _callbacks.setNativeNotifications(!telegram); });
		if (!_callbacks.hasTray || !_callbacks.hasTray()) {
			popups->setDisabled(true);
		}
		checkbox(u"Show message text in notifications"_q, NotificationPreview(), [](bool on) {
			auto settings = Settings();
			settings.setValue(u"notifications/preview"_q, on);
		});
		raw->addHeader(u"Sounds"_q);
		checkbox(u"Play a sound for new messages"_q, NotificationSound(), [](bool on) {
			SetBool(u"notifications/sound"_q, on);
		});
	} break;
	case Page::Chats: {
		raw->addHeader(u"Sending"_q);
		checkbox(u"Send with Enter (off: Ctrl+Enter; Enter adds a line)"_q, SendWithEnter(), [](bool on) {
			SetBool(u"chats/send_enter"_q, on);
		});
		checkbox(u"Show “typing…” to others while I type"_q, SendTypingStatus(), [](bool on) {
			SetBool(u"chats/send_typing"_q, on);
		});
		raw->addHeader(u"Link previews"_q);
		checkbox(u"Make link previews (fetches the page from this computer)"_q, LinkPreviewsEnabled(), [](bool on) {
			SetLinkPreviewsEnabled(on);
		});
	} break;
	case Page::Data: {
		using Download = AutoDownload::Type;
		for (const auto group : { false, true }) {
			raw->addHeader(group ? u"Auto-download in groups"_q : u"Auto-download in private chats"_q);
			auto boxes = std::vector<QWidget*>();
			for (const auto &[type, label] : {
					std::pair{ Download::Photos, u"Photos"_q },
					std::pair{ Download::Voice, u"Voice"_q },
					std::pair{ Download::Videos, u"Videos"_q },
					std::pair{ Download::Files, u"Files"_q } }) {
				const auto box = Ui::CreateChild<Ui::Checkbox>(raw, label, AutoDownload::Enabled(type, group));
				box->checkedChanges() | rpl::on_next([=, type = type](bool on) {
					AutoDownload::SetEnabled(type, group, on);
				}, box->lifetime());
				boxes.push_back(box);
			}
			raw->addWidgets(boxes, st::settingsDownloadWidth);
		}
		raw->addFooter(u"Videos and files download automatically up to 16 MB."_q);
	} break;
	case Page::Appearance: {
		raw->addHeader(u"Theme"_q);
		checkbox(u"Night mode"_q, Theme::NightMode(), [=](bool night) {
			Theme::SetNightMode(night);
			update();
		});
		raw->addHeader(u"Chat background"_q);
		auto radios = std::vector<QWidget*>();
		for (const auto &[mode, label] : {
				std::pair{ Background::Mode::Gradient, u"Gradient"_q },
				std::pair{ Background::Mode::Plain, u"Plain"_q },
				std::pair{ Background::Mode::Image, u"Image"_q } }) {
			radios.push_back(Ui::CreateChild<Ui::Radiobutton>(raw, _backgroundGroup, int(mode), label));
		}
		raw->addWidgets(radios, st::settingsRadioWidth);
		const auto choose = Ui::CreateChild<Ui::RoundButton>(raw, rpl::single(u"Choose image…"_q), st::defaultLightButton);
		choose->setClickedCallback([=] {
			_backgroundGroup->setValue(int(Background::Mode::Image));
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
		});
		// Light buttons: the text, not the background, lines up.
		raw->addWidgets({ choose }, 0, -(choose->width() - st::defaultLightButton.style.font->width(u"Choose image…"_q)) / 2);
		raw->addHeader(u"Interface scale"_q);
		auto scales = std::vector<QWidget*>();
		for (const auto scale : kScales) {
			scales.push_back(Ui::CreateChild<Ui::Radiobutton>(raw, _scaleGroup, scale, u"%1%"_q.arg(scale)));
		}
		raw->addWidgets(scales, st::settingsRadioWidth);
		if (_scaleGroup->current() != _scaleAtStart) {
			const auto restart = Ui::CreateChild<Ui::RoundButton>(raw, rpl::single(u"Restart now to apply"_q), st::defaultLightButton);
			restart->setClickedCallback([=] { this->restart(); });
			raw->addWidgets({ restart }, 0, -(restart->width() - st::defaultLightButton.style.font->width(u"Restart now to apply"_q)) / 2);
		}
	} break;
	}
	return result;
}

int SettingsBox::panelHeight() const {
	const auto content = _content ? _content->height() : 0;
	return std::min(st::forwardTitleHeight + content + st::forwardRadius, height() - 2 * st::forwardMargin);
}

QRect SettingsBox::panelRect() const {
	const auto w = std::min(st::settingsWidth, width() - 2 * st::forwardMargin);
	const auto h = _slide.animating()
		? int(std::round(_heightFrom + (_heightTo - _heightFrom) * _slide.value(1.)))
		: panelHeight();
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void SettingsBox::showPage(Page page, bool forward) {
	const auto panelWidth = std::min(st::settingsWidth, width() - 2 * st::forwardMargin);
	const auto animate = _content && isVisible();
	if (animate) {
		_slideFrom = Ui::GrabWidget(_scroll.data(), QRect(), st::boxBg->c);
		_heightFrom = panelRect().height();
	}
	_page = page;
	_content = _scroll->setOwnedWidget(buildPage(page));
	_content->show();
	_content->resizeToWidth(panelWidth);
	_scroll->scrollToY(0);
	layout();
	if (!animate) {
		update();
		return;
	}
	_heightTo = panelHeight();
	_slideTo = Ui::GrabWidget(_scroll.data(), QRect(), st::boxBg->c);
	_slideForward = forward;
	_scroll->hide();
	_back->hide();
	_slide.stop();
	_slide.start([=] {
		layout();
		update();
		if (!_slide.animating()) {
			_slideFrom = _slideTo = QPixmap();
			_scroll->show();
			_back->setVisible(_page != Page::Main);
			layout();
		}
	}, 0., 1., kSlideDuration, anim::easeOutCirc);
}

void SettingsBox::debugPage(int page) {
	showPage(Page(std::clamp(page, 0, 4)), true);
}

void SettingsBox::layout() {
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	if (_content) {
		_content->resizeToWidth(panel.width());
	}
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	if (!_slide.animating()) {
		_back->setVisible(_page != Page::Main);
	}
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
	layout();
}

void SettingsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	const auto backShown = (_page != Page::Main);
	const auto titleLeft = panel.x() + (backShown ? _back->width() : st::settingsPadding.left());
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		titleLeft,
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		PageTitle(_page));
	if (_slide.animating()) {
		// tdesktop's section slide: the new page comes in from one side
		// over the old one, which moves a third and fades.
		const auto progress = _slide.value(1.);
		const auto w = panel.width();
		const auto top = panel.y() + st::forwardTitleHeight;
		const auto clip = QRect(panel.x(), top, w, panel.bottom() + 1 - st::forwardRadius - top);
		p.save();
		p.setClipRect(clip);
		const auto dir = _slideForward ? 1 : -1;
		const auto ratio = devicePixelRatioF();
		p.setOpacity(1. - progress);
		p.drawPixmap(panel.x() - int(dir * progress * w / 3), top, _slideFrom);
		p.setOpacity(1.);
		const auto x = panel.x() + int(dir * (1. - progress) * w);
		p.fillRect(QRect(x, top, w, int(_slideTo.height() / ratio)), st::boxBg);
		p.drawPixmap(x, top, _slideTo);
		p.restore();
		if (backShown) {
			// The back arrow fades in with its page.
			p.setOpacity(progress);
			const auto &icon = st::settingsBack.icon;
			icon.paint(
				p,
				panel.x() + (_back->width() - icon.width()) / 2,
				panel.y() + (st::forwardTitleHeight - icon.height()) / 2,
				width());
			p.setOpacity(1.);
		}
	}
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
	if (e->key() == Qt::Key_Escape) {
		if (_page != Page::Main) {
			showPage(Page::Main, false);
		} else {
			close();
		}
	} else if (e->key() == Qt::Key_Backspace && _page != Page::Main) {
		showPage(Page::Main, false);
	}
}

void SettingsBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

void SettingsBox::closeAnd(Fn<void()> callback) {
	close();
	if (callback) {
		callback();
	}
}

} // namespace Window
