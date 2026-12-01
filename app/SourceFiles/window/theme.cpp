// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/theme.h"
#include "window/settings_box.h"

#include "core/application.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_palette.h"

#include <QtCore/QFile>
#include <set>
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
	// Green has higher perceived luminance than blue at the same HSL lightness;
	// darken outgoing bubble backgrounds slightly to preserve WCAG AA contrast.
	const auto outL = key.startsWith("msgOutBg") ? (l * 0.78f) : l;
	return QColor::fromHslF(168.f / 360.f, std::min(s * 1.1f, 1.f), outL, a);
}

// WhatsApp's own colors (WhatsApp Web's dark and light palettes): dark
// slate panels, the teal sent bubble, the green accent, blue read ticks.
constexpr auto kWhatsAppDark = R"(
windowBg: #111b21;
windowFg: #e9edef;
windowBgOver: #202c33;
windowBgRipple: #2a3942;
windowFgOver: #e9edef;
windowSubTextFg: #8696a0;
windowSubTextFgOver: #8696a0;
windowBoldFg: #e9edef;
windowBoldFgOver: #e9edef;
windowBgActive: #00a884;
windowFgActive: #111b21;
windowActiveTextFg: #00a884;
windowShadowFg: #00000080;
shadowFg: #00000040;
activeButtonBg: #00a884;
activeButtonBgOver: #06cf9c;
activeButtonBgRipple: #008069;
activeButtonFg: #111b21;
activeButtonFgOver: #111b21;
activeLineFg: #00a884;
lightButtonBg: #111b21;
lightButtonBgOver: #202c33;
lightButtonBgRipple: #2a3942;
lightButtonFg: #00a884;
lightButtonFgOver: #00a884;
menuBg: #233138;
menuBgOver: #182229;
menuBgRipple: #111b21;
menuIconFg: #aebac1;
menuIconFgOver: #e9edef;
menuSeparatorFg: #3b4a54;
boxBg: #233138;
boxTextFg: #e9edef;
boxTitleFg: #e9edef;
boxDividerBg: #111b21;
layerBg: #0b141acc;
tooltipBg: #233138;
tooltipFg: #e9edef;
placeholderFg: #8696a0;
placeholderFgActive: #667781;
inputBorderFg: #3b4a54;
filterInputActiveBg: #202c33;
filterInputInactiveBg: #202c33;
checkboxFg: #8696a0;
titleBg: #202c33;
titleBgActive: #202c33;
titleFg: #8696a0;
titleFgActive: #e9edef;
titleButtonFg: #8696a0;
titleButtonFgActive: #aebac1;
titleButtonBgOver: #2a3942;
titleButtonBgActiveOver: #2a3942;
dialogsBg: #111b21;
dialogsVerifiedIconBg: #00a884;
dialogsVerifiedIconFg: #ffffff;
dialogsVerifiedIconBgActive: #00a884;
dialogsVerifiedIconFgActive: #ffffff;
dialogsVerifiedIconBgOver: #00a884;
dialogsVerifiedIconFgOver: #ffffff;
dialogsNameFg: #e9edef;
dialogsTextFg: #8696a0;
dialogsTextFgService: #e9edef;
dialogsDateFg: #8696a0;
dialogsDraftFg: #00a884;
dialogsSentIconFg: #8696a0;
dialogsUnreadBg: #00a884;
dialogsUnreadBgMuted: #3b4a54;
dialogsUnreadFg: #111b21;
dialogsOnlineBadgeFg: #00a884;
dialogsBgOver: #202c33;
dialogsNameFgOver: #e9edef;
dialogsTextFgOver: #8696a0;
dialogsDateFgOver: #8696a0;
dialogsUnreadBgOver: #00a884;
dialogsUnreadBgMutedOver: #3b4a54;
dialogsUnreadFgOver: #111b21;
dialogsBgActive: #2a3942;
dialogsNameFgActive: #e9edef;
dialogsChatIconFgActive: #e9edef;
dialogsDateFgActive: #aebac1;
dialogsTextFgActive: #aebac1;
dialogsTextFgServiceActive: #e9edef;
dialogsDraftFgActive: #00a884;
dialogsSendingIconFgActive: #aebac1;
dialogsSentIconFgActive: #53bdeb;
dialogsUnreadBgActive: #00a884;
dialogsUnreadBgMutedActive: #3b4a54;
dialogsUnreadFgActive: #111b21;
dialogsOnlineBadgeFgActive: #00a884;
dialogsRippleBg: #2a3942;
dialogsRippleBgActive: #374248;
topBarBg: #202c33;
emojiPanBg: #233138;
emojiPanCategories: #1d282f;
emojiPanHeaderFg: #8696a0;
emojiPanHeaderBg: #233138;
historyTextInFg: #e9edef;
historyTextOutFg: #e9edef;
historyLinkInFg: #53bdeb;
historyLinkOutFg: #53bdeb;
historyOutIconFg: #9dc1b9;
historyOutIconFgSelected: #53bdeb;
historySendingOutIconFg: #8696a0;
historyUnreadBarBg: #182229;
historyUnreadBarBorder: #111b21;
historyUnreadBarFg: #8696a0;
msgInBg: #202c33;
msgInBgSelected: #2a3942;
msgOutBg: #005c4b;
msgOutBgSelected: #025144;
msgInShadow: #00000030;
msgOutShadow: #00000030;
msgInDateFg: #8696a0;
msgOutDateFg: #9dc1b9;
msgInServiceFg: #06cf9c;
msgOutServiceFg: #9dc1b9;
msgServiceFg: #8696a0;
msgServiceBg: #182229;
msgServiceBgSelected: #202c33;
msgInReplyBarColor: #06cf9c;
msgOutReplyBarColor: #06cf9c;
msgFileInBg: #00a884;
msgFileOutBg: #06cf9c;
msgWaveformInActive: #00a884;
msgWaveformInInactive: #3b4a54;
msgWaveformOutActive: #06cf9c;
msgWaveformOutInactive: #2b7466;
historyToDownBg: #202c33;
historyToDownBgOver: #2a3942;
historyToDownFg: #8696a0;
historyToDownFgOver: #aebac1;
historyComposeAreaBg: #202c33;
historyComposeAreaFg: #e9edef;
historyComposeAreaFgService: #8696a0;
historyComposeIconFg: #8696a0;
historyComposeIconFgOver: #aebac1;
historySendIconFg: #8696a0;
historySendIconFgOver: #00a884;
historyPinnedBg: #202c33;
historyReplyBg: #1d282f;
historyReplyIconFg: #00a884;
historyComposeButtonBg: #202c33;
historyComposeButtonBgOver: #2a3942;
mainMenuBg: #111b21;
mainMenuCoverBg: #202c33;
scrollBarBg: #ffffff22;
scrollBarBgOver: #ffffff44;
historyScrollBarBg: #ffffff22;
historyScrollBarBgOver: #ffffff44;
toastBg: #233138f0;
toastFg: #e9edef;
)";
constexpr auto kWhatsAppLight = R"(
windowBg: #ffffff;
windowFg: #111b21;
windowBgOver: #f5f6f6;
windowBgRipple: #e9edef;
windowSubTextFg: #667781;
windowSubTextFgOver: #667781;
windowBoldFg: #111b21;
windowBoldFgOver: #111b21;
windowBgActive: #00a884;
windowFgActive: #ffffff;
windowActiveTextFg: #008069;
windowShadowFg: #00000028;
shadowFg: #00000018;
activeButtonBg: #008069;
activeButtonBgOver: #006c59;
activeButtonBgRipple: #015c4b;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #00a884;
lightButtonBg: #ffffff;
lightButtonFg: #008069;
lightButtonFgOver: #008069;
lightButtonBgOver: #f0f2f5;
lightButtonBgRipple: #e9edef;
attentionButtonFg: #d92d20;
attentionButtonFgOver: #b42318;
attentionButtonBgOver: #fef3f2;
attentionButtonBgRipple: #fee4e2;
menuBg: #ffffff;
menuBgOver: #f5f6f6;
menuBgRipple: #e9edef;
menuIconFg: #54656f;
menuIconFgOver: #111b21;
menuSeparatorFg: #e9edef;
boxBg: #ffffff;
boxTextFg: #111b21;
boxTitleFg: #111b21;
boxDividerBg: #f0f2f5;
layerBg: #111b2166;
tooltipBg: #233138;
tooltipFg: #ffffff;
placeholderFg: #667781;
placeholderFgActive: #8696a0;
inputBorderFg: #d1d7db;
filterInputActiveBg: #f0f2f5;
filterInputInactiveBg: #f0f2f5;
filterInputBorderFg: #00a884;
checkboxFg: #667781;
titleBg: #f0f2f5;
titleBgActive: #f0f2f5;
titleFg: #667781;
titleFgActive: #111b21;
titleButtonFg: #667781;
titleButtonFgActive: #54656f;
titleButtonBgOver: #e9edef;
titleButtonBgActiveOver: #e9edef;
dialogsBg: #ffffff;
dialogsVerifiedIconBg: #00a884;
dialogsVerifiedIconFg: #ffffff;
dialogsVerifiedIconBgActive: #00a884;
dialogsVerifiedIconFgActive: #ffffff;
dialogsVerifiedIconBgOver: #00a884;
dialogsVerifiedIconFgOver: #ffffff;
dialogsNameFg: #111b21;
dialogsNameFgOver: #111b21;
dialogsTextFg: #667781;
dialogsTextFgOver: #667781;
dialogsDateFg: #667781;
dialogsDateFgOver: #667781;
dialogsDraftFg: #008069;
dialogsDraftFgOver: #008069;
dialogsSendingIconFg: #667781;
dialogsSentIconFg: #667781;
dialogsSentIconFgOver: #667781;
dialogsUnreadBg: #25d366;
dialogsUnreadBgMuted: #c4c9cc;
dialogsUnreadBgMutedOver: #b8bec2;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsOnlineBadgeFg: #25d366;
dialogsOnlineBadgeFgOver: #25d366;
dialogsBgOver: #f5f6f6;
dialogsUnreadBgOver: #25d366;
dialogsBgActive: #f0f2f5;
dialogsNameFgActive: #111b21;
dialogsChatIconFgActive: #111b21;
dialogsDateFgActive: #667781;
dialogsTextFgActive: #667781;
dialogsTextFgServiceActive: #111b21;
dialogsDraftFgActive: #008069;
dialogsSendingIconFgActive: #667781;
dialogsSentIconFgActive: #008069;
dialogsUnreadBgActive: #25d366;
dialogsUnreadBgMutedActive: #c4c9cc;
dialogsUnreadFgActive: #ffffff;
dialogsOnlineBadgeFgActive: #25d366;
dialogsRippleBgActive: #e9edef;
topBarBg: #f0f2f5;
historyTextInFg: #111b21;
historyTextOutFg: #111b21;
historyLinkInFg: #006c59;
historyLinkOutFg: #006c59;
historyInMonoFg: #111b21;
historyOutMonoFg: #111b21;
historyOutIconFg: #667781;
historyOutIconFgSelected: #008069;
historySendingOutIconFg: #667781;
msgInBg: #ffffff;
msgInBgSelected: #f5f6f6;
msgOutBg: #d9fdd3;
msgOutBgSelected: #c8f0c1;
msgInDateFg: #667781;
msgOutDateFg: #667781;
msgInDateFgSelected: #54656f;
msgOutDateFgSelected: #54656f;
msgInServiceFg: #008069;
msgOutServiceFg: #008069;
msgInServiceFgSelected: #008069;
msgOutServiceFgSelected: #008069;
msgServiceFg: #54656f;
msgServiceBg: #ffffffee;
msgInReplyBarColor: #06cf9c;
msgOutReplyBarColor: #06cf9c;
msgInReplyBarSelColor: #00a884;
msgOutReplyBarSelColor: #00a884;
msgFileInBg: #00a884;
msgFileInBgOver: #008069;
msgFileOutBg: #00a884;
msgFileOutBgOver: #008069;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #ffffff;
historyFileThumbIconFg: #ffffff;
msgWaveformInActive: #00a884;
msgWaveformInInactive: #aebac1;
msgWaveformOutActive: #008069;
msgWaveformOutInactive: #8fd3a6;
historyToDownBg: #ffffff;
historyToDownBgOver: #f5f6f6;
historyToDownFg: #54656f;
historyToDownFgOver: #111b21;
historyComposeAreaBg: #f0f2f5;
historyComposeIconFg: #54656f;
historyComposeIconFgOver: #111b21;
historySendIconFg: #54656f;
historySendIconFgOver: #008069;
historyPinnedBg: #f0f2f5;
historyReplyBg: #f0f2f5;
historyReplyIconFg: #008069;
historyComposeButtonBg: #ffffff;
historyComposeButtonBgOver: #f5f6f6;
mainMenuBg: #ffffff;
mainMenuCoverBg: #008069;
scrollBarBg: #00000022;
scrollBarBgOver: #00000044;
historyScrollBarBg: #00000022;
historyScrollBarBgOver: #00000044;
toastBg: #233138f0;
toastFg: #ffffff;
)";

// The keys a colors text sets ("name: value;" per line).
std::set<QByteArray> KeysOf(const QByteArray &text) {
	auto result = std::set<QByteArray>();
	for (const auto &line : text.split('\n')) {
		const auto colon = line.indexOf(':');
		if (colon > 0 && !line.trimmed().startsWith("//")) {
			result.insert(line.left(colon).trimmed());
		}
	}
	return result;
}

// `base` (a theme file) with `overrides` on top: each color set once.
QByteArray Overlay(const QByteArray &base, const QByteArray &overrides) {
	const auto keys = KeysOf(overrides);
	auto result = QByteArray();
	for (const auto &line : base.split('\n')) {
		const auto colon = line.indexOf(':');
		if (colon > 0 && keys.contains(line.left(colon).trimmed())) {
			continue;
		}
		result += line + '\n';
	}
	return result + overrides;
}

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

// "name: #rrggbb[aa]; // comment" or "name: otherName;" per line, as in a
// .tdesktop-theme colors file. Two passes ensure aliases always resolve
// after overrides even when an alias precedes its target in `Overlay`.
bool ApplyColors(const QByteArray &text, bool green) {
	auto palette = style::palette();
	auto applied = 0;
	auto aliases = std::vector<std::pair<QByteArray, QByteArray>>();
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
		if (!value.startsWith('#')) {
			aliases.emplace_back(name, value);
			continue;
		}
		const auto key = QLatin1String(name.constData(), name.size());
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
	}
	for (const auto &[name, value] : aliases) {
		const auto key = QLatin1String(name.constData(), name.size());
		const auto from = QLatin1String(value.constData(), value.size());
		if (palette.setColor(key, from) == style::palette::SetResult::Ok) {
			++applied;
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

constexpr auto kModernDark = R"(
windowBg: #181818;
windowBgOver: #232323;
boxBg: #202020;
dialogsBg: #181818;
dialogsBgOver: #242424;
dialogsBgActive: #313131;
msgInBg: #252525;
msgOutBg: #333333;
historyComposeAreaBg: #252525;
)";
constexpr auto kModernLight = R"(
windowBg: #fafafa;
windowBgOver: #eeeeee;
boxBg: #ffffff;
dialogsBg: #fafafa;
dialogsBgOver: #eeeeee;
dialogsBgActive: #e1e1e1;
msgInBg: #ffffff;
msgOutBg: #e6e6e6;
historyComposeAreaBg: #fafafa;
)";
bool Apply(Kind kind) {
	if (kind == Kind::WhatsAppDark) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly)
			|| !ApplyColors(Overlay(file.readAll(), QByteArray(kWhatsAppDark) + (ModernLook() ? kModernDark : "")), false)) {
			return false;
		}
	} else if (kind == Kind::WhatsAppLight) {
		style::main_palette::reset();
		if (!ApplyColors(QByteArray(kWhatsAppLight) + (ModernLook() ? kModernLight : ""), false)) {
			return false;
		}
	} else if (kind != Kind::Day) {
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
	// WhatsApp's colors are the default; Night Green was before them.
	if (!value.isValid()
		|| (value.toInt() == int(Kind::Green) && !settings.value(u"ui/whatsapp_theme_offered"_q).toBool())) {
		settings.setValue(u"ui/whatsapp_theme_offered"_q, true);
		settings.setValue(u"ui/theme"_q, int(Kind::WhatsAppDark));
		return Kind::WhatsAppDark;
	}
	const auto i = value.toInt();
	return (i >= 0 && i <= int(Kind::WhatsAppLight)) ? Kind(i) : Kind::WhatsAppDark;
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
	if (kind != Kind::Day && kind != Kind::WhatsAppLight) {
		settings.setValue(u"ui/dark_theme"_q, int(kind));
	}
	Repaint();
}

void RefreshAppearance() {
	if (Apply(Theme)) {
		Repaint();
	}
}

bool NightMode() {
	return Theme != Kind::Day && Theme != Kind::WhatsAppLight;
}

std::optional<QColor> ChatBackground() {
	switch (Theme) {
	case Kind::WhatsAppDark: return ModernLook() ? QColor(0x14, 0x14, 0x14) : QColor(0x0b, 0x14, 0x1a);
	case Kind::WhatsAppLight: return ModernLook() ? QColor(0xf0, 0xf0, 0xf0) : QColor(0xef, 0xea, 0xe2);
	default: return std::nullopt;
	}
}

void SetNightMode(bool night) {
	if (!night) {
		// WhatsApp's dark goes to WhatsApp's light; tdesktop's to Day.
		SetCurrent((Theme == Kind::WhatsAppDark) ? Kind::WhatsAppLight : Kind::Day);
		return;
	}
	if (Theme == Kind::WhatsAppLight) {
		SetCurrent(Kind::WhatsAppDark);
		return;
	}
	const auto dark = Settings().value(u"ui/dark_theme"_q, int(Kind::WhatsAppDark)).toInt();
	SetCurrent((dark == int(Kind::Night)) ? Kind::Night : (dark == int(Kind::Green)) ? Kind::Green : Kind::WhatsAppDark);
}

void ApplySaved() {
	if (const auto kind = Saved(); kind != Kind::Day) {
		Apply(kind);
	}
}

double ContrastRatio(QColor a, QColor b) {
	const auto luminance = [](QColor c) {
		const auto channel = [](double v) {
			return (v <= 0.03928) ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
		};
		return 0.2126 * channel(c.redF())
			+ 0.7152 * channel(c.greenF())
			+ 0.0722 * channel(c.blueF());
	};
	const auto l1 = luminance(a);
	const auto l2 = luminance(b);
	return (std::max(l1, l2) + 0.05) / (std::min(l1, l2) + 0.05);
}

} // namespace Window::Theme
