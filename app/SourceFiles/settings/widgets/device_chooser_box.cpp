// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings/widgets/device_chooser_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_layers.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"

#include <QtCore/QTimer>
#include <QtGui/QtEvents>
#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QCameraDevice>
#include <QtMultimedia/QMediaDevices>

#include <algorithm>

namespace Window {
namespace {

constexpr auto kButtonsBottom = 10;

QString DeviceSettingsKey(MediaDeviceKind kind) {
	switch (kind) {
	case MediaDeviceKind::AudioOutput: return u"audio/output_device_id"_q;
	case MediaDeviceKind::AudioInput: return u"audio/input_device_id"_q;
	case MediaDeviceKind::Camera: return u"video/camera_id"_q;
	}
	return {};
}

QByteArray SelectedDeviceId(MediaDeviceKind kind) {
	switch (kind) {
	case MediaDeviceKind::AudioOutput: return SelectedAudioOutputId();
	case MediaDeviceKind::AudioInput: return SelectedAudioInputId();
	case MediaDeviceKind::Camera: return SelectedCameraId();
	}
	return {};
}

QString DefaultLabel(MediaDeviceKind kind) {
	switch (kind) {
	case MediaDeviceKind::AudioOutput:
	case MediaDeviceKind::AudioInput:
		return u"Default system device"_q;
	case MediaDeviceKind::Camera:
		return u"Default system camera"_q;
	}
	return u"Default"_q;
}

} // namespace

ChooseMediaDeviceBox::ChooseMediaDeviceBox(
	QWidget *parent,
	MediaDeviceKind kind,
	const QString &title,
	Fn<void()> onChosen)
: RpWidget(parent)
, _kind(kind)
, _title(title)
, _onChosen(std::move(onChosen))
, _scroll(this)
, _close(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	_close->setClickedCallback([=] { close(); });
	auto *devices = new QMediaDevices(this);
	if (_kind == MediaDeviceKind::AudioOutput) {
		connect(devices, &QMediaDevices::audioOutputsChanged, this, [=] { rebuildList(); });
	} else if (_kind == MediaDeviceKind::AudioInput) {
		connect(devices, &QMediaDevices::audioInputsChanged, this, [=] { rebuildList(); });
	} else {
		connect(devices, &QMediaDevices::videoInputsChanged, this, [=] { rebuildList(); });
	}
	rebuildList();
	setGeometry(parent->rect());
	resizeEvent(nullptr);
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void ChooseMediaDeviceBox::rebuildList() {
	using SettingsInternal::Settings;

	auto page = object_ptr<SettingsPage>(this);
	auto *raw = page.data();
	const auto saved = SelectedDeviceId(_kind);
	const auto key = DeviceSettingsKey(_kind);

	const auto choose = [=](const QByteArray &id) {
		auto settings = Settings();
		if (id.isEmpty()) {
			settings.remove(key);
		} else {
			settings.setValue(key, QString::fromLatin1(id.toHex()));
		}
		NotifySettingsChanged();
		if (_onChosen) {
			_onChosen();
		}
		QTimer::singleShot(140, this, [=] { close(); });
	};

	raw->addRadio(DefaultLabel(_kind), [saved] { return saved.isEmpty(); }, [=] {
		choose(QByteArray());
	});

	auto foundSaved = saved.isEmpty();
	if (_kind == MediaDeviceKind::AudioOutput) {
		for (const auto &dev : QMediaDevices::audioOutputs()) {
			const auto id = dev.id();
			if (saved == id) {
				foundSaved = true;
			}
			raw->addRadio(dev.description(), [saved, id] { return saved == id; }, [=] { choose(id); });
		}
	} else if (_kind == MediaDeviceKind::AudioInput) {
		for (const auto &dev : QMediaDevices::audioInputs()) {
			const auto id = dev.id();
			if (saved == id) {
				foundSaved = true;
			}
			raw->addRadio(dev.description(), [saved, id] { return saved == id; }, [=] { choose(id); });
		}
	} else {
		for (const auto &dev : QMediaDevices::videoInputs()) {
			const auto id = dev.id();
			if (saved == id) {
				foundSaved = true;
			}
			raw->addRadio(dev.description(), [saved, id] { return saved == id; }, [=] { choose(id); });
		}
	}

	if (!foundSaved) {
		raw->addDescription(u"The previously selected device is currently disconnected."_q);
	}

	_list = _scroll->setOwnedWidget(std::move(page));
	_list->show();
	resizeEvent(nullptr);
}

QRect ChooseMediaDeviceBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto contentH = _list ? _list->heightNoMargins() : 160;
	const auto maxH = std::max(height() - 2 * st::forwardMargin, 220);
	const auto h = std::min(
		st::forwardTitleHeight + contentH + kButtonsBottom + _close->height() + 8,
		maxH);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void ChooseMediaDeviceBox::resizeEvent(QResizeEvent *) {
	if (_list) {
		const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
		_list->resizeToWidth(w);
	}
	const auto panel = panelRect();
	const auto scrollTop = panel.y() + st::forwardTitleHeight;
	const auto scrollBottom = panel.bottom() + 1 - kButtonsBottom - _close->height() - 8;
	_scroll->setGeometry(panel.x(), scrollTop, panel.width(), std::max(scrollBottom - scrollTop, 0));
	_close->moveToLeft(
		panel.right() + 1 - 10 - _close->width(),
		panel.bottom() + 1 - kButtonsBottom - _close->height());
}

void ChooseMediaDeviceBox::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		_title);
}

void ChooseMediaDeviceBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void ChooseMediaDeviceBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if (_list && _list->handleKeyPress(e)) {
		return;
	}
}

void ChooseMediaDeviceBox::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
