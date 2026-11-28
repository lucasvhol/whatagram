// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/auto_download.h"

#include "core/application.h"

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

void SetEnabled(Type type, bool group, bool enabled) {
	auto settings = Settings();
	settings.setValue(Key(type, group), enabled);
	Cache()[Index(type, group)] = enabled;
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
