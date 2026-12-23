// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "settings/widgets/camera_preview.h"
#include "settings/widgets/device_chooser_box.h"
#include "settings/widgets/microphone_test.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/qt_object_factory.h"

#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QCameraDevice>
#include <QtMultimedia/QMediaDevices>

namespace Window {
namespace {

template <typename Device>
QString ResolveDeviceLabel(
		const QByteArray &savedId,
		const QList<Device> &devices,
		const QString &defaultText) {
	if (savedId.isEmpty()) {
		return defaultText;
	}
	for (const auto &dev : devices) {
		if (dev.id() == savedId) {
			return dev.description();
		}
	}
	return u"Unavailable"_q;
}

template <typename Device>
Device ResolveDevice(
		const QByteArray &savedId,
		const QList<Device> &devices,
		const Device &fallback) {
	if (!savedId.isEmpty()) {
		for (const auto &dev : devices) {
			if (dev.id() == savedId) {
				return dev;
			}
		}
	}
	return fallback;
}

} // namespace

void SettingsBox::buildDevicesPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	auto *watcher = new QMediaDevices(raw.get());
	connect(watcher, &QMediaDevices::audioOutputsChanged, raw.get(), [=] { rebuild(); });
	connect(watcher, &QMediaDevices::audioInputsChanged, raw.get(), [=] { rebuild(); });
	connect(watcher, &QMediaDevices::videoInputsChanged, raw.get(), [=] { rebuild(); });

	raw->addHeader(u"Calls"_q);
	raw->addToggle(&st::menuIconCallsReceive, u"Accept calls on this device"_q, [] { return AcceptCallsHere(); }, [](bool on) {
		SetBool(u"calls/accept"_q, on);
	});
	raw->addDescription(u"Off: calls don't ring here; answer them on your phone."_q);
	raw->addDivider();

	raw->addHeader(u"Audio devices"_q);
	raw->addRow(&st::menuIconSoundOn, u"Speakers or headphones"_q, [] {
		return ResolveDeviceLabel(
			SelectedAudioOutputId(),
			QMediaDevices::audioOutputs(),
			u"System default"_q);
	}, [=] {
		keepFocusAfter(Ui::CreateChild<ChooseMediaDeviceBox>(
			this,
			MediaDeviceKind::AudioOutput,
			u"Speakers or headphones"_q,
			[=] { rebuild(); }));
	});

	const auto inputs = QMediaDevices::audioInputs();
	const auto activeInput = ResolveDevice(
		SelectedAudioInputId(),
		inputs,
		QMediaDevices::defaultAudioInput());
	raw->addRow(&st::settingsIconVoice, u"Microphone"_q, [] {
		return ResolveDeviceLabel(
			SelectedAudioInputId(),
			QMediaDevices::audioInputs(),
			u"System default"_q);
	}, [=] {
		keepFocusAfter(Ui::CreateChild<ChooseMediaDeviceBox>(
			this,
			MediaDeviceKind::AudioInput,
			u"Microphone"_q,
			[=] { rebuild(); }));
	});
	raw->addToggle(nullptr, u"Echo and noise cancellation"_q, [] { return CallEchoSuppression(); }, [=](bool on) {
		SetBool(u"calls/echo_suppression"_q, on);
		_core->setEchoSuppression(on);
	});
	raw->addDescription(u"Removes the other person's voice coming back from your speakers, and steady background noise, from your microphone. You can both talk at the same time."_q);

	raw->addHeader(u"Microphone test"_q);
	raw->setLastEntryId(u"devices.mic_test"_q);
	raw->addWidgets({ new MicTestWidget(raw, activeInput) }, 0, 0);
	raw->addDivider();

	const auto cameras = QMediaDevices::videoInputs();
	const auto activeCam = ResolveDevice(
		SelectedCameraId(),
		cameras,
		QMediaDevices::defaultVideoInput());
	raw->addHeader(u"Camera"_q);
	raw->setLastEntryId(u"devices.camera"_q);
	raw->addRow(&st::settingsIconVideos, u"Camera"_q, [] {
		return ResolveDeviceLabel(
			SelectedCameraId(),
			QMediaDevices::videoInputs(),
			u"System default"_q);
	}, [=] {
		keepFocusAfter(Ui::CreateChild<ChooseMediaDeviceBox>(
			this,
			MediaDeviceKind::Camera,
			u"Camera"_q,
			[=] { rebuild(); }));
	});

	auto *preview = new CameraPreviewWidget(raw, activeCam);
	raw->addHeader(u"Camera preview"_q);
	raw->addWidgets({ preview }, 0, 0);
	if (!activeCam.isNull()) {
		raw->addButton(&st::settingsIconVideos, u"Start or stop the preview"_q, [preview] {
			preview->setActive(!preview->isActive());
		});
	}
}

} // namespace Window
