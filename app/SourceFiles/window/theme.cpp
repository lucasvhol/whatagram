// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/theme.h"

#include "core/application.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_palette.h"

#include <QtCore/QFile>
#include <QtCore/QSettings>
#include <QtGui/QColor>
#include <QtWidgets/QApplication>
#include <QtWidgets/QWidget>

namespace Window::Theme {
namespace {

auto Theme = Kind::Day;

// The night theme's blues in WhatsApp's teal (hue 168), lightness and
// saturation kept; grays and the read ticks stay.
QColor Greener(QByteArrayView key, QColor color) {
	// The ticks, and people's own colors (photos, names), stay.
	if (key.startsWith("historyOutIcon")
		|| key.startsWith("historyPeer")
		|| key.startsWith("historyFileOutIconFg")) {
		return color;
	}
	auto h = 0.f, s = 0.f, l = 0.f, a = 0.f;
	color.getHslF(&h, &s, &l, &a);
	const auto degrees = h * 360.;
	// The dark slate surfaces (list, incoming bubbles) stay: only accents.
	if (h < 0 || s < 0.3 || l < 0.22 || degrees < 185. || degrees > 235.) {
		return color;
	}
	return QColor::fromHslF(168.f / 360.f, std::min(s * 1.1f, 1.f), l, a);
}

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

// "name: #rrggbb[aa]; // comment" or "name: otherName;" per line, as in a
// .tdesktop-theme colors file.
bool ApplyColors(const QByteArray &text, bool green) {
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
			auto color = QColor(byte(0), byte(1), byte(2), (hex.size() == 8) ? byte(3) : uchar(255));
			if (green) {
				color = Greener(QByteArrayView(name), color);
			}
			const auto r = uchar(color.red()), g = uchar(color.green()), b = uchar(color.blue());
			const auto a = uchar(color.alpha());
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

bool Apply(Kind kind) {
	if (kind != Kind::Day) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly) || !ApplyColors(file.readAll(), kind == Kind::Green)) {
			return false;
		}
	} else {
		style::main_palette::reset();
	}
	Theme = kind;
	return true;
}

Kind Saved() {
	auto settings = Settings();
	const auto value = settings.value(u"ui/theme"_q);
	if (!value.isValid()) {
		return Kind::Green; // the default
	}
	const auto i = value.toInt();
	return (i == 0) ? Kind::Day : (i == 1) ? Kind::Night : Kind::Green;
}

} // namespace

Kind Current() {
	return Theme;
}

void SetCurrent(Kind kind) {
	if (kind == Theme || !Apply(kind)) {
		return;
	}
	auto settings = Settings();
	settings.setValue(u"ui/theme"_q, int(kind));
	if (kind != Kind::Day) {
		settings.setValue(u"ui/dark_theme"_q, int(kind));
	}
	Repaint();
}

bool NightMode() {
	return Theme != Kind::Day;
}

void SetNightMode(bool night) {
	if (!night) {
		SetCurrent(Kind::Day);
		return;
	}
	const auto dark = Settings().value(u"ui/dark_theme"_q, int(Kind::Green)).toInt();
	SetCurrent((dark == int(Kind::Night)) ? Kind::Night : Kind::Green);
}

void ApplySaved() {
	if (const auto kind = Saved(); kind != Kind::Day) {
		Apply(kind);
	}
}

} // namespace Window::Theme
