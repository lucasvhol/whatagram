// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/theme.h"

#include "core/application.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_palette.h"

#include <QtCore/QFile>
#include <QtCore/QSettings>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

namespace Window::Theme {
namespace {

bool Night = false;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

// "name: #rrggbb[aa]; // comment" or "name: otherName;" per line, as in a
// .tdesktop-theme colors file.
bool ApplyColors(const QByteArray &text) {
	auto palette = style::palette();
	auto applied = 0;
	for (auto line : text.split('\n')) {
		const auto comment = line.indexOf("//");
		if (comment >= 0) {
			line = line.left(comment);
		}
		const auto colon = line.indexOf(':');
		const auto semicolon = line.indexOf(';');
		if (colon <= 0 || semicolon <= colon) {
			continue;
		}
		const auto name = line.left(colon).trimmed();
		const auto value = line.mid(colon + 1, semicolon - colon - 1).trimmed();
		if (name.isEmpty() || value.isEmpty()) {
			continue;
		}
		const auto key = QLatin1String(name.constData(), name.size());
		if (value.startsWith('#')) {
			const auto hex = value.mid(1);
			if (hex.size() != 6 && hex.size() != 8) {
				continue;
			}
			auto ok = true;
			const auto byte = [&](int i) {
				return uchar(hex.mid(i * 2, 2).toUInt(&ok, 16));
			};
			const auto r = byte(0), g = byte(1), b = byte(2);
			const auto a = (hex.size() == 8) ? byte(3) : uchar(255);
			if (ok && palette.setColor(key, r, g, b, a) == style::palette::SetResult::Ok) {
				++applied;
			}
		} else {
			const auto from = QLatin1String(value.constData(), value.size());
			if (palette.setColor(key, from) == style::palette::SetResult::Ok) {
				++applied;
			}
		}
	}
	if (!applied) {
		return false;
	}
	palette.finalize();
	style::main_palette::apply(palette);
	return true;
}

void Repaint() {
	style::NotifyPaletteChanged();
	for (const auto widget : QApplication::allWidgets()) {
		widget->update();
	}
}

bool Apply(bool night) {
	if (night) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly) || !ApplyColors(file.readAll())) {
			return false;
		}
	} else {
		style::main_palette::reset();
	}
	Night = night;
	return true;
}

} // namespace

bool NightMode() {
	return Night;
}

void SetNightMode(bool night) {
	if (night == Night || !Apply(night)) {
		return;
	}
	auto settings = Settings();
	settings.setValue(u"ui/night"_q, night);
	Repaint();
}

void ApplySaved() {
	if (Settings().value(u"ui/night"_q, false).toBool()) {
		Apply(true);
	}
}

} // namespace Window::Theme
