// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "ui/fade.h"
#include "core/application.h"
#include "window/theme.h"
#include "window/tray.h"
#include "window/background.h"
#include "window/auto_download.h"
#include "window/link_preview.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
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

} // namespace

bool NotificationPreview() {
	return Settings().value(u"notifications/preview"_q, true).toBool();
}

int SavedScale() {
	return Settings().value(u"ui/scale"_q, 0).toInt();
}

SettingsBox::SettingsBox(QWidget *parent, SettingsCallbacks callbacks)
: RpWidget(parent)
, _callbacks(std::move(callbacks))
, _night(this, u"Night mode"_q, Theme::NightMode())
, _scaleGroup(std::make_shared<Ui::RadiobuttonGroup>(SavedScale() ? SavedScale() : 100))
, _restart(this, rpl::single(u"Restart now"_q), st::defaultLightButton)
, _backgroundGroup(std::make_shared<Ui::RadiobuttonGroup>(int(Background::CurrentMode())))
, _chooseImage(this, rpl::single(u"Choose image…"_q), st::defaultLightButton)
, _telegramStyle(this, u"Telegram-style popups (off: Windows notifications)"_q, !_callbacks.nativeNotifications())
, _preview(this, u"Show message text in notifications"_q, NotificationPreview())
, _linkPreviews(this, u"Make link previews (fetches the page from this computer)"_q, LinkPreviewsEnabled())
, _blocked(this, rpl::single(u"Privacy and blocked users"_q), st::defaultLightButton)
, _done(this, rpl::single(u"Done"_q), st::defaultActiveButton) {
	_scaleAtStart = _scaleGroup->current();
	for (const auto scale : kScales) {
		_scales.push_back(object_ptr<Ui::Radiobutton>(
			this,
			_scaleGroup,
			scale,
			u"%1%"_q.arg(scale)));
	}
	const auto repaintAll = [] {
		for (const auto widget : QApplication::allWidgets()) {
			widget->update();
		}
	};
	const auto modes = std::array{
		std::pair{ Background::Mode::Gradient, u"Gradient"_q },
		std::pair{ Background::Mode::Plain, u"Plain"_q },
		std::pair{ Background::Mode::Image, u"Image"_q },
	};
	for (const auto &[mode, label] : modes) {
		_backgrounds.push_back(object_ptr<Ui::Radiobutton>(this, _backgroundGroup, int(mode), label));
	}
	// The file dialog is modal: open it after the click finishes (as
	// tdesktop defers its dialogs), or the pressed button stays stuck.
	const auto chooseImage = [=] {
		QTimer::singleShot(0, this, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				repaintAll();
			}
			// Show what is actually in use (unchanged when cancelled).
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
			repaintAll();
		}
	});
	_chooseImage->setClickedCallback(chooseImage);
	using Download = AutoDownload::Type;
	for (const auto group : { false, true }) {
		for (const auto &[type, label] : {
				std::pair{ Download::Photos, u"Photos"_q },
				std::pair{ Download::Voice, u"Voice"_q },
				std::pair{ Download::Videos, u"Videos"_q },
				std::pair{ Download::Files, u"Files"_q } }) {
			auto box = object_ptr<Ui::Checkbox>(this, label, AutoDownload::Enabled(type, group));
			box->checkedChanges() | rpl::on_next([=, type = type](bool on) {
				AutoDownload::SetEnabled(type, group, on);
			}, lifetime());
			_downloads.push_back(std::move(box));
		}
	}
	if (_callbacks.hasTray()) {
		_autostart.create(this, u"Launch when Windows starts"_q, Tray::AutostartEnabled());
		_autostart->checkedChanges() | rpl::on_next([](bool on) {
			Tray::SetAutostart(on);
		}, lifetime());
	} else {
		_telegramStyle->setDisabled(true);
	}
	_restart->hide();
	_night->checkedChanges() | rpl::on_next([=](bool night) {
		Theme::SetNightMode(night);
		update();
	}, lifetime());
	_scaleGroup->setChangedCallback([=](int scale) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, scale);
		// lib_ui scales once at start (as tdesktop asks to restart).
		_restart->setVisible(scale != _scaleAtStart);
	});
	_restart->setClickedCallback([=] { restart(); });
	// The restart button appears after a scale change; make room for it.
	_restart->shownValue() | rpl::skip(1) | rpl::on_next([=](bool) {
		layout();
		update();
	}, lifetime());
	_telegramStyle->checkedChanges() | rpl::on_next([=](bool telegram) {
		_callbacks.setNativeNotifications(!telegram);
	}, lifetime());
	_linkPreviews->checkedChanges() | rpl::on_next([](bool on) {
		SetLinkPreviewsEnabled(on);
	}, lifetime());
	_preview->checkedChanges() | rpl::on_next([](bool on) {
		auto settings = Settings();
		settings.setValue(u"notifications/preview"_q, on);
	}, lifetime());
	_done->setClickedCallback([=] { close(); });
	_blocked->setClickedCallback([=] {
		if (const auto show = _callbacks.showPrivacy) {
			close();
			show();
		}
	});

	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

QRect SettingsBox::panelRect() const {
	const auto w = std::min(st::settingsWidth, width() - 2 * st::forwardMargin);
	const auto h = std::min(_contentHeight, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void SettingsBox::layout() {
	// Measure first (top-relative), then place inside the centered panel.
	const auto &padding = st::settingsPadding;
	auto y = st::forwardTitleHeight;
	_sections.clear();
	const auto rowSkip = st::settingsRowSkip;
	_sections.push_back({ u"Appearance"_q, y });
	y += st::settingsSectionHeight;
	std::vector<std::pair<Ui::RpWidget*, QPoint>> placed;
	// Light buttons: their text (not their background) lines up with the
	// section titles.
	const auto buttonInset = [](not_null<Ui::RoundButton*> button, const QString &text) {
		return (button->width() - st::defaultLightButton.style.font->width(text)) / 2;
	};
	placed.push_back({ _night.data(), { padding.left(), y } });
	y += _night->heightNoMargins() + rowSkip;
	_sections.push_back({ u"Interface scale"_q, y });
	y += st::settingsSectionHeight;
	auto x = padding.left();
	for (const auto &radio : _scales) {
		placed.push_back({ radio.data(), { x, y } });
		x += st::settingsRadioWidth;
	}
	y += _scales.front()->heightNoMargins() + rowSkip;
	_sections.push_back({ u"Chat background"_q, y });
	y += st::settingsSectionHeight;
	x = padding.left();
	for (const auto &radio : _backgrounds) {
		placed.push_back({ radio.data(), { x, y } });
		x += st::settingsRadioWidth;
	}
	y += _backgrounds.front()->heightNoMargins() + rowSkip / 2;
	// On its own row, aligned with the radio buttons.
	placed.push_back({ _chooseImage.data(), { padding.left() - buttonInset(_chooseImage.data(), u"Choose image\u2026"_q), y } });
	y += _chooseImage->height() + rowSkip / 2;
	if (!_restart->isHidden()) {
		placed.push_back({ _restart.data(), { padding.left() - buttonInset(_restart.data(), u"Restart now"_q), y } });
		y += _restart->height() + rowSkip;
	}
	// Auto-download: one row of four per scope (videos and files up to 16 MB).
	for (const auto group : { false, true }) {
		_sections.push_back({ group ? u"Auto-download in groups"_q : u"Auto-download in private chats"_q, y });
		y += st::settingsSectionHeight;
		x = padding.left();
		for (auto i = 0; i != 4; ++i) {
			const auto &box = _downloads[(group ? 4 : 0) + i];
			placed.push_back({ box.data(), { x, y } });
			x += st::settingsDownloadWidth;
		}
		y += _downloads.front()->heightNoMargins() + rowSkip;
	}
	_sections.push_back({ u"Notifications"_q, y });
	y += st::settingsSectionHeight;
	placed.push_back({ _telegramStyle.data(), { padding.left(), y } });
	y += _telegramStyle->heightNoMargins() + rowSkip;
	placed.push_back({ _preview.data(), { padding.left(), y } });
	y += _preview->heightNoMargins() + rowSkip;
	_sections.push_back({ u"Privacy"_q, y });
	y += st::settingsSectionHeight;
	placed.push_back({ _linkPreviews.data(), { padding.left(), y } });
	y += _linkPreviews->heightNoMargins() + rowSkip / 2;
	placed.push_back({ _blocked.data(), { padding.left() - buttonInset(_blocked.data(), u"Privacy and blocked users"_q), y } });
	y += _blocked->height() + rowSkip / 2;
	if (_autostart) {
		_sections.push_back({ u"General"_q, y });
		y += st::settingsSectionHeight;
		placed.push_back({ _autostart.data(), { padding.left(), y } });
		y += _autostart->heightNoMargins() + rowSkip;
	}
	y += padding.bottom();
	placed.push_back({ _done.data(), { 0, y } });
	y += _done->height() + padding.bottom();
	_contentHeight = y;

	const auto panel = panelRect();
	for (const auto &[widget, at] : placed) {
		if (widget == _done.data()) {
			widget->move(panel.right() + 1 - padding.right() - widget->width(), panel.y() + at.y());
		} else {
			// Checkboxes and radios carry outer margins: align their boxes.
			const auto margins = widget->getMargins();
			widget->move(panel.x() + at.x() - margins.left(), panel.y() + at.y() - margins.top());
		}
	}
	for (auto &section : _sections) {
		section.top += panel.y();
	}
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
	for (const auto &box : { _night.data(), _telegramStyle.data(), _preview.data(), _linkPreviews.data() }) {
		box->resizeToNaturalWidth(st::settingsWidth - st::settingsPadding.left() - st::settingsPadding.right());
	}
	if (_autostart) {
		_autostart->resizeToNaturalWidth(st::settingsWidth - st::settingsPadding.left() - st::settingsPadding.right());
	}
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
	const auto &padding = st::settingsPadding;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"Settings"_q);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	for (const auto &section : _sections) {
		p.drawText(
			panel.x() + padding.left(),
			section.top + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			section.title);
	}
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.bottom() + 1 - padding.bottom() - (_done->height() - st::normalFont->height) / 2 - st::normalFont->descent,
		u"Telezap "_q + QCoreApplication::applicationVersion());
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
		close();
	}
}

void SettingsBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
