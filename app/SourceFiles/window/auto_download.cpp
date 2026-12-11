// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/auto_download.h"

#include "core/application.h"
#include "settings/settings_preferences.h"

#include <QtCore/QSettings>

#include <array>
#include <optional>

namespace Window::AutoDownload {
namespace {

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QString Key(Type type, bool group) {
	const auto name = [&] {
		switch (type) {
		case Type::Photos: return u"photos"_q;
		case Type::Voice: return u"voice"_q;
		case Type::Videos: return u"videos"_q;
		case Type::Files: return u"files"_q;
		}
		return QString();
	}();
	return u"download/"_q + (group ? u"group_"_q : u"private_"_q) + name;
}

// WhatsApp's defaults: photos and voice notes download, videos and files
// wait for a click.
bool Default(Type type) {
	return (type == Type::Photos) || (type == Type::Voice);
}

// Read once (checked while painting), written through.
std::array<std::optional<bool>, 8> &Cache() {
	static auto cache = std::array<std::optional<bool>, 8>();
	return cache;
}

int Index(Type type, bool group) {
	return int(type) + (group ? 4 : 0);
}

} // namespace

bool Enabled(Type type, bool group) {
	auto &cached = Cache()[Index(type, group)];
	if (!cached) {
		cached = Settings().value(Key(type, group), Default(type)).toBool();
	}
	return *cached;
}

namespace {

void Write(Type type, bool group, bool enabled) {
	auto settings = Settings();
	settings.setValue(Key(type, group), enabled);
	Cache()[Index(type, group)] = enabled;
}

constexpr auto kTypes = std::array{
	Type::Photos,
	Type::Voice,
	Type::Videos,
	Type::Files,
};

[[nodiscard]] bool PresetEnables(Preset preset, Type type, bool group) {
	switch (preset) {
	case Preset::PhotosAndVoice: return Default(type);
	case Preset::PrivateEverything: return !group || Default(type);
	case Preset::Nothing: return false;
	}
	return false;
}

} // namespace

void SetEnabled(Type type, bool group, bool enabled) {
	Write(type, group, enabled);
	NotifySettingsChanged();
}

void ApplyPreset(Preset preset) {
	for (const auto group : { false, true }) {
		for (const auto type : kTypes) {
			Write(type, group, PresetEnables(preset, type, group));
		}
	}
	NotifySettingsChanged();
}

std::optional<Preset> CurrentPreset() {
	for (const auto preset : {
			Preset::PhotosAndVoice,
			Preset::PrivateEverything,
			Preset::Nothing }) {
		auto matches = true;
		for (const auto group : { false, true }) {
			for (const auto type : kTypes) {
				if (Enabled(type, group) != PresetEnables(preset, type, group)) {
					matches = false;
				}
			}
		}
		if (matches) {
			return preset;
		}
	}
	return std::nullopt;
}

bool Allowed(Bridge::Kind kind, int64_t size, bool group) {
	switch (kind) {
	case Bridge::Kind::Sticker:
		return true;
	case Bridge::Kind::Image:
		return Enabled(Type::Photos, group);
	case Bridge::Kind::Voice:
		return Enabled(Type::Voice, group);
	case Bridge::Kind::Video:
		return Enabled(Type::Videos, group) && size > 0 && size <= kSizeLimit;
	case Bridge::Kind::Audio:
	case Bridge::Kind::Document:
		return Enabled(Type::Files, group) && size > 0 && size <= kSizeLimit;
	default:
		return false;
	}
}

} // namespace Window::AutoDownload
