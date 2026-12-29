// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/audio_output.h"

#include "core/application.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QSettings>
#include <QtMultimedia/QAudioDevice>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaDevices>
#include <QtMultimedia/QSoundEffect>

namespace Media {
namespace {

QAudioDevice ChosenOutputDevice() {
	const auto settings = Core::SettingsFile();
	const auto saved = QByteArray::fromHex(settings.value(u"audio/output_device_id"_q).toByteArray());
	if (!saved.isEmpty()) {
		for (const auto &device : QMediaDevices::audioOutputs()) {
			if (device.id() == saved) {
				return device;
			}
		}
	}
	return QMediaDevices::defaultAudioOutput();
}

QMediaDevices *Devices() {
	static const auto result = new QMediaDevices(qApp);
	return result;
}

} // namespace

void RefreshOutputDevice(not_null<QAudioOutput*> output) {
	const auto device = ChosenOutputDevice();
	if (!device.isNull() && output->device() != device) {
		output->setDevice(device);
	}
}

void ApplyOutputDevice(not_null<QAudioOutput*> output) {
	RefreshOutputDevice(output);
	QObject::connect(Devices(), &QMediaDevices::audioOutputsChanged, output.get(), [=] {
		RefreshOutputDevice(output);
	});
}

void RefreshOutputDevice(not_null<QSoundEffect*> effect) {
	const auto device = ChosenOutputDevice();
	if (!device.isNull() && effect->audioDevice() != device) {
		effect->setAudioDevice(device);
	}
}

void ApplyOutputDevice(not_null<QSoundEffect*> effect) {
	RefreshOutputDevice(effect);
	QObject::connect(Devices(), &QMediaDevices::audioOutputsChanged, effect.get(), [=] {
		RefreshOutputDevice(effect);
	});
}

} // namespace Media
