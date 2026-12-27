// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/theme.h"
#include "window/settings_box.h"
#include "window/seasonal.h"

#include "core/application.h"
#include "ui/painter.h"
#include "ui/style/style_core.h"
#include "ui/style/style_core_palette.h"
#include "styles/palette.h"
#include "styles/style_whatagram.h"

#include <QtCore/QFile>
#include <set>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QColor>
#include <QtGui/QLinearGradient>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QStyleHints>
#include <QtGui/QtEvents>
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

// Forest Dusk: Whatagram-exclusive dark green variation derived from the
// WhatsApp Web dark foundation (Forest Night), preserving deep slate-green
// surfaces and teal-green outgoing bubbles.
constexpr auto kWhatsAppDark = R"(
windowBg: #111b21;
windowFg: #fafafa;
windowBgOver: #1f2b31;
windowBgRipple: #2a3942;
windowFgOver: #fafafa;
windowSubTextFg: #ffffff99;
windowSubTextFgOver: #ffffff99;
windowBoldFg: #fafafa;
windowBoldFgOver: #fafafa;
windowBgActive: #00a884;
windowFgActive: #0a0a0a;
windowActiveTextFg: #06cf9c;
windowShadowFg: #00000080;
shadowFg: #ffffff1a;
activeButtonBg: #00a884;
activeButtonBgOver: #06cf9c;
activeButtonBgRipple: #008069;
activeButtonFg: #0a0a0a;
activeButtonFgOver: #0a0a0a;
activeLineFg: #00a884;
lightButtonBg: #18242b;
lightButtonBgOver: #1f2b31;
lightButtonBgRipple: #2a3942;
lightButtonFg: #06cf9c;
lightButtonFgOver: #06cf9c;
attentionButtonFg: #fa99a4;
attentionButtonFgOver: #ffb3bc;
attentionButtonBgOver: #321622;
attentionButtonBgRipple: #471c2d;
menuBg: #18242b;
menuBgOver: #223038;
menuBgRipple: #2a3942;
menuIconFg: #ffffff99;
menuIconFgOver: #fafafa;
menuSeparatorFg: #ffffff1a;
boxBg: #18242b;
boxTextFg: #fafafa;
boxTitleFg: #fafafa;
boxDividerBg: #202e36;
layerBg: #00000052;
tooltipBg: #1e2b32;
tooltipFg: #fafafa;
placeholderFg: #ffffff99;
placeholderFgActive: #757778;
inputBorderFg: #ffffff1a;
filterInputActiveBg: #18242b;
filterInputInactiveBg: #18242b;
filterInputBorderFg: #00a884;
checkboxFg: #ffffff99;
titleBg: #111b21;
titleBgActive: #111b21;
titleShadow: shadowFg;
titleFg: #ffffff99;
titleFgActive: #fafafa;
titleButtonBg: titleBg;
titleButtonBgActive: titleBgActive;
titleButtonFg: #ffffff99;
titleButtonFgOver: #fafafa;
titleButtonFgActive: #fafafa;
titleButtonFgActiveOver: #fafafa;
titleButtonBgOver: #1f2b31;
titleButtonBgActiveOver: #1f2b31;
titleButtonCloseBg: titleButtonBg;
titleButtonCloseBgActive: titleButtonBgActive;
titleButtonCloseFg: titleButtonFg;
titleButtonCloseFgActive: titleButtonFgActive;
titleButtonCloseBgOver: #e81123;
titleButtonCloseBgActiveOver: #e81123;
titleButtonCloseFgOver: #ffffff;
titleButtonCloseFgActiveOver: #ffffff;
dialogsBg: #111b21;
dialogsVerifiedIconBg: #0085f4;
dialogsVerifiedIconFg: #ffffff;
dialogsVerifiedIconBgActive: #0085f4;
dialogsVerifiedIconFgActive: #ffffff;
dialogsVerifiedIconBgOver: #0085f4;
dialogsVerifiedIconFgOver: #ffffff;
dialogsNameFg: #fafafa;
dialogsNameFgOver: #fafafa;
dialogsTextFg: #ffffff99;
dialogsTextFgOver: #ffffff99;
dialogsTextFgService: #fafafa;
dialogsDateFg: #ffffff99;
dialogsDateFgOver: #ffffff99;
dialogsDraftFg: #06cf9c;
dialogsDraftFgOver: #06cf9c;
dialogsSendingIconFg: #ffffff99;
dialogsSentIconFg: #ffffff99;
dialogsSentIconFgOver: #ffffff99;
dialogsUnreadBg: #00a884;
dialogsUnreadBgOver: #00a884;
dialogsUnreadBgMuted: #3b4a54;
dialogsUnreadBgMutedOver: #465762;
dialogsUnreadFg: #0a0a0a;
dialogsUnreadFgOver: #0a0a0a;
dialogsOnlineBadgeFg: #25d366;
dialogsOnlineBadgeFgOver: #25d366;
dialogsBgOver: #1f2b31;
dialogsBgActive: #26353d;
dialogsNameFgActive: #fafafa;
dialogsChatIconFgActive: #fafafa;
dialogsDateFgActive: #ffffff99;
dialogsTextFgActive: #ffffff99;
dialogsTextFgServiceActive: #fafafa;
dialogsDraftFgActive: #06cf9c;
dialogsSendingIconFgActive: #ffffff99;
dialogsSentIconFgActive: #ffffff99;
dialogsUnreadBgActive: #00a884;
dialogsUnreadBgMutedActive: #3b4a54;
dialogsUnreadFgActive: #0a0a0a;
dialogsOnlineBadgeFgActive: #25d366;
dialogsRippleBg: #2a3942;
dialogsRippleBgActive: #34444e;
topBarBg: #111b21;
emojiPanBg: #18242b;
emojiPanCategories: #141f25;
emojiPanHeaderFg: #ffffff99;
emojiPanHeaderBg: #18242b;
historyTextInFg: #fafafa;
historyTextOutFg: #fafafa;
historyLinkInFg: #06cf9c;
historyLinkOutFg: #71eb85;
msgInMonoFg: #fafafa;
msgOutMonoFg: #fafafa;
msgInMonoFgSelected: #fafafa;
msgOutMonoFgSelected: #fafafa;
historyOutIconFg: #9dc1b9;
historyOutIconFgSelected: #53bdeb;
historySendingOutIconFg: #ffffff99;
historyUnreadBarBg: #18242b;
historyUnreadBarBorder: #ffffff1a;
historyUnreadBarFg: #ffffff99;
msgInBg: #1e2b32;
msgInBgSelected: #26353d;
msgOutBg: #005c4b;
msgOutBgSelected: #024c3e;
msgInShadow: #00000030;
msgOutShadow: #00000030;
msgInDateFg: #ffffff99;
msgOutDateFg: #9dc1b9;
msgInDateFgSelected: #ffffffcc;
msgOutDateFgSelected: #b7d6cf;
msgInServiceFg: #06cf9c;
msgOutServiceFg: #9dc1b9;
msgInServiceFgSelected: #06cf9c;
msgOutServiceFgSelected: #b7d6cf;
msgServiceFg: #ffffff99;
msgServiceBg: #18242b;
msgServiceBgSelected: #202e36;
msgInReplyBarColor: #06cf9c;
msgOutReplyBarColor: #06cf9c;
msgInReplyBarSelColor: #25d366;
msgOutReplyBarSelColor: #25d366;
msgFileInBg: #00a884;
msgFileInBgOver: #06cf9c;
msgFileOutBg: #00a884;
msgFileOutBgOver: #06cf9c;
historyFileInIconFg: #0a0a0a;
historyFileOutIconFg: #0a0a0a;
historyFileThumbIconFg: #ffffff;
msgWaveformInActive: #00a884;
msgWaveformInInactive: #3b4a54;
msgWaveformOutActive: #71eb85;
msgWaveformOutInactive: #2b7466;
historyToDownBg: #18242b;
historyToDownBgOver: #223038;
historyToDownFg: #ffffff99;
historyToDownFgOver: #fafafa;
historyComposeAreaBg: #111b21;
historyComposeAreaFg: #fafafa;
historyComposeAreaFgService: #ffffff99;
historyComposeIconFg: #ffffff99;
historyComposeIconFgOver: #fafafa;
historySendIconFg: #ffffff99;
historySendIconFgOver: #06cf9c;
historyPinnedBg: #18242b;
historyReplyBg: #18242b;
historyReplyIconFg: #06cf9c;
historyComposeButtonBg: #1e2b32;
historyComposeButtonBgOver: #26353d;
mainMenuBg: #111b21;
mainMenuCoverBg: #18242b;
scrollBarBg: #ffffff22;
scrollBarBgOver: #ffffff44;
historyScrollBarBg: #ffffff22;
historyScrollBarBgOver: #ffffff44;
toastBg: #eeeeeef2;
toastFg: #0a0a0a;
searchedBarBg: #18242b;
searchedBarFg: #ffffff99;
msgSelectOverlay: #00a8844c;
msgStickerOverlay: #00a8847f;
callAnswerBg: #00a884;
callAnswerRipple: #008069;
callAnswerBgOuter: #00a88426;
historyCallArrowInFg: #00a884;
tooltipBorderFg: #2a3942;
)";

// Forest Night: WhatsApp Web dark palette (client revision 1056776232).
constexpr auto kForestNight = R"(
windowBg: #161717;
windowFg: #fafafa;
windowBgOver: #2d2e2e;
windowBgRipple: #454646;
windowFgOver: #fafafa;
windowSubTextFg: #ffffff99;
windowSubTextFgOver: #ffffff99;
windowBoldFg: #fafafa;
windowBoldFgOver: #fafafa;
windowBgActive: #21c063;
windowFgActive: #0a0a0a;
windowActiveTextFg: #21c063;
windowShadowFg: #00000080;
shadowFg: #ffffff1a;
activeButtonBg: #21c063;
activeButtonBgOver: #25d366;
activeButtonBgRipple: #1daa61;
activeButtonFg: #0a0a0a;
activeButtonFgOver: #0a0a0a;
activeLineFg: #21c063;
lightButtonBg: #1d1f1f;
lightButtonBgOver: #2d2e2e;
lightButtonBgRipple: #454646;
lightButtonFg: #21c063;
lightButtonFgOver: #21c063;
attentionButtonFg: #fa99a4;
attentionButtonFgOver: #ffb3bc;
attentionButtonBgOver: #321622;
attentionButtonBgRipple: #471c2d;
menuBg: #1d1f1f;
menuBgOver: #2d2e2e;
menuBgRipple: #454646;
menuIconFg: #ffffff99;
menuIconFgOver: #fafafa;
menuSeparatorFg: #ffffff1a;
boxBg: #1d1f1f;
boxTextFg: #fafafa;
boxTitleFg: #fafafa;
boxDividerBg: #242626;
layerBg: #00000052;
tooltipBg: #1d1f1f;
tooltipFg: #fafafa;
placeholderFg: #ffffff99;
placeholderFgActive: #757778;
inputBorderFg: #ffffff1a;
filterInputActiveBg: #1d1f1f;
filterInputInactiveBg: #1d1f1f;
filterInputBorderFg: #21c063;
checkboxFg: #ffffff99;
titleBg: #161717;
titleBgActive: #161717;
titleShadow: shadowFg;
titleFg: #ffffff99;
titleFgActive: #fafafa;
titleButtonBg: titleBg;
titleButtonBgActive: titleBgActive;
titleButtonFg: #ffffff99;
titleButtonFgOver: #fafafa;
titleButtonFgActive: #fafafa;
titleButtonFgActiveOver: #fafafa;
titleButtonBgOver: #2d2e2e;
titleButtonBgActiveOver: #2d2e2e;
titleButtonCloseBg: titleButtonBg;
titleButtonCloseBgActive: titleButtonBgActive;
titleButtonCloseFg: titleButtonFg;
titleButtonCloseFgActive: titleButtonFgActive;
titleButtonCloseBgOver: #e81123;
titleButtonCloseBgActiveOver: #e81123;
titleButtonCloseFgOver: #ffffff;
titleButtonCloseFgActiveOver: #ffffff;
dialogsBg: #161717;
dialogsVerifiedIconBg: #0085f4;
dialogsVerifiedIconFg: #ffffff;
dialogsVerifiedIconBgActive: #0085f4;
dialogsVerifiedIconFgActive: #ffffff;
dialogsVerifiedIconBgOver: #0085f4;
dialogsVerifiedIconFgOver: #ffffff;
dialogsNameFg: #fafafa;
dialogsNameFgOver: #fafafa;
dialogsTextFg: #ffffff99;
dialogsTextFgOver: #ffffff99;
dialogsTextFgService: #fafafa;
dialogsDateFg: #ffffff99;
dialogsDateFgOver: #ffffff99;
dialogsDraftFg: #21c063;
dialogsDraftFgOver: #21c063;
dialogsSendingIconFg: #ffffff99;
dialogsSentIconFg: #ffffff99;
dialogsSentIconFgOver: #ffffff99;
dialogsUnreadBg: #21c063;
dialogsUnreadBgOver: #21c063;
dialogsUnreadBgMuted: #424445;
dialogsUnreadBgMutedOver: #525456;
dialogsUnreadFg: #0a0a0a;
dialogsUnreadFgOver: #0a0a0a;
dialogsOnlineBadgeFg: #25d366;
dialogsOnlineBadgeFgOver: #25d366;
dialogsBgOver: #2d2e2e;
dialogsBgActive: #2d2e2e;
dialogsNameFgActive: #fafafa;
dialogsChatIconFgActive: #fafafa;
dialogsDateFgActive: #ffffff99;
dialogsTextFgActive: #ffffff99;
dialogsTextFgServiceActive: #fafafa;
dialogsDraftFgActive: #21c063;
dialogsSendingIconFgActive: #ffffff99;
dialogsSentIconFgActive: #ffffff99;
dialogsUnreadBgActive: #21c063;
dialogsUnreadBgMutedActive: #424445;
dialogsUnreadFgActive: #0a0a0a;
dialogsOnlineBadgeFgActive: #25d366;
dialogsRippleBg: #454646;
dialogsRippleBgActive: #454646;
topBarBg: #161717;
emojiPanBg: #1d1f1f;
emojiPanCategories: #161717;
emojiPanHeaderFg: #ffffff99;
emojiPanHeaderBg: #1d1f1f;
historyTextInFg: #fafafa;
historyTextOutFg: #fafafa;
historyLinkInFg: #21c063;
historyLinkOutFg: #71eb85;
msgInMonoFg: #fafafa;
msgOutMonoFg: #fafafa;
msgInMonoFgSelected: #fafafa;
msgOutMonoFgSelected: #fafafa;
historyOutIconFg: #a1b8af;
historyOutIconFgSelected: #53bdeb;
historySendingOutIconFg: #ffffff99;
historyUnreadBarBg: #1d1f1f;
historyUnreadBarBorder: #ffffff1a;
historyUnreadBarFg: #ffffff99;
msgInBg: #242626;
msgInBgSelected: #2d2e2e;
msgOutBg: #144d37;
msgOutBgSelected: #103d2c;
msgInShadow: #00000030;
msgOutShadow: #00000030;
msgInDateFg: #ffffff99;
msgOutDateFg: #a1b8af;
msgInDateFgSelected: #ffffffcc;
msgOutDateFgSelected: #bdd1c9;
msgInServiceFg: #21c063;
msgOutServiceFg: #a1b8af;
msgInServiceFgSelected: #21c063;
msgOutServiceFgSelected: #bdd1c9;
msgServiceFg: #ffffff99;
msgServiceBg: #1d1f1f;
msgServiceBgSelected: #242626;
msgInReplyBarColor: #21c063;
msgOutReplyBarColor: #21c063;
msgInReplyBarSelColor: #71eb85;
msgOutReplyBarSelColor: #71eb85;
msgFileInBg: #21c063;
msgFileInBgOver: #25d366;
msgFileOutBg: #21c063;
msgFileOutBgOver: #25d366;
historyFileInIconFg: #0a0a0a;
historyFileOutIconFg: #0a0a0a;
historyFileThumbIconFg: #ffffff;
msgWaveformInActive: #21c063;
msgWaveformInInactive: #424445;
msgWaveformOutActive: #71eb85;
msgWaveformOutInactive: #2a6b52;
historyToDownBg: #1d1f1f;
historyToDownBgOver: #2d2e2e;
historyToDownFg: #ffffff99;
historyToDownFgOver: #fafafa;
historyComposeAreaBg: #161717;
historyComposeAreaFg: #fafafa;
historyComposeAreaFgService: #ffffff99;
historyComposeIconFg: #ffffff99;
historyComposeIconFgOver: #fafafa;
historySendIconFg: #ffffff99;
historySendIconFgOver: #21c063;
historyPinnedBg: #1d1f1f;
historyReplyBg: #1d1f1f;
historyReplyIconFg: #21c063;
historyComposeButtonBg: #242626;
historyComposeButtonBgOver: #2d2e2e;
mainMenuBg: #161717;
mainMenuCoverBg: #1d1f1f;
scrollBarBg: #ffffff22;
scrollBarBgOver: #ffffff44;
historyScrollBarBg: #ffffff22;
historyScrollBarBgOver: #ffffff44;
toastBg: #eeeeeef2;
toastFg: #0a0a0a;
searchedBarBg: #1d1f1f;
searchedBarFg: #ffffff99;
msgSelectOverlay: #21c0634c;
msgStickerOverlay: #21c0637f;
callAnswerBg: #21c063;
callAnswerRipple: #1daa61;
callAnswerBgOuter: #21c06326;
historyCallArrowInFg: #21c063;
tooltipBorderFg: #2d2e2e;
)";
// Forest Day: WhatsApp Web light palette (client revision 1056776232).
constexpr auto kWhatsAppLight = R"(
windowBg: #ffffff;
windowFg: #0a0a0a;
windowBgOver: #f6f5f4;
windowBgRipple: #e8e6e3;
windowFgOver: #0a0a0a;
windowSubTextFg: #00000099;
windowSubTextFgOver: #00000099;
windowBoldFg: #0a0a0a;
windowBoldFgOver: #0a0a0a;
windowBgActive: #1daa61;
windowFgActive: #ffffff;
windowActiveTextFg: #1b8755;
windowShadowFg: #00000028;
shadowFg: #0000001a;
activeButtonBg: #15603e;
activeButtonBgOver: #1b7a4f;
activeButtonBgRipple: #104b31;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #1daa61;
lightButtonBg: #ffffff;
lightButtonFg: #1b8755;
lightButtonFgOver: #1b8755;
lightButtonBgOver: #f7f5f3;
lightButtonBgRipple: #e8e6e3;
attentionButtonFg: #b80531;
attentionButtonFgOver: #990429;
attentionButtonBgOver: #fde8eb;
attentionButtonBgRipple: #fbd8dc;
menuBg: #ffffff;
menuBgOver: #f6f5f4;
menuBgRipple: #e8e6e3;
menuIconFg: #00000099;
menuIconFgOver: #0a0a0a;
menuSeparatorFg: #0000001a;
boxBg: #ffffff;
boxTextFg: #0a0a0a;
boxTitleFg: #0a0a0a;
boxDividerBg: #f7f5f3;
layerBg: #00000052;
tooltipBg: #242626;
tooltipFg: #ffffff;
placeholderFg: #00000099;
placeholderFgActive: #959393;
inputBorderFg: #00000033;
filterInputActiveBg: #f7f5f3;
filterInputInactiveBg: #f7f5f3;
filterInputBorderFg: #1b8755;
checkboxFg: #00000099;
titleBg: #ffffff;
titleBgActive: #ffffff;
titleShadow: shadowFg;
titleFg: #00000099;
titleFgActive: #0a0a0a;
titleButtonBg: titleBg;
titleButtonBgActive: titleBgActive;
titleButtonFg: #00000099;
titleButtonFgOver: #0a0a0a;
titleButtonFgActive: #0a0a0a;
titleButtonFgActiveOver: #0a0a0a;
titleButtonBgOver: #f6f5f4;
titleButtonBgActiveOver: #f6f5f4;
titleButtonCloseBg: titleButtonBg;
titleButtonCloseBgActive: titleButtonBgActive;
titleButtonCloseFg: titleButtonFg;
titleButtonCloseFgActive: titleButtonFgActive;
titleButtonCloseBgOver: #e81123;
titleButtonCloseBgActiveOver: #e81123;
titleButtonCloseFgOver: #ffffff;
titleButtonCloseFgActiveOver: #ffffff;
dialogsBg: #ffffff;
dialogsVerifiedIconBg: #0085f4;
dialogsVerifiedIconFg: #ffffff;
dialogsVerifiedIconBgActive: #0085f4;
dialogsVerifiedIconFgActive: #ffffff;
dialogsVerifiedIconBgOver: #0085f4;
dialogsVerifiedIconFgOver: #ffffff;
dialogsNameFg: #0a0a0a;
dialogsNameFgOver: #0a0a0a;
dialogsTextFg: #00000099;
dialogsTextFgOver: #00000099;
dialogsTextFgService: #0a0a0a;
dialogsDateFg: #00000099;
dialogsDateFgOver: #00000099;
dialogsDraftFg: #1b8755;
dialogsDraftFgOver: #1b8755;
dialogsSendingIconFg: #00000099;
dialogsSentIconFg: #00000099;
dialogsSentIconFgOver: #00000099;
dialogsUnreadBg: #1daa61;
dialogsUnreadBgMuted: #959393;
dialogsUnreadBgMutedOver: #757778;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsOnlineBadgeFg: #25d366;
dialogsOnlineBadgeFgOver: #25d366;
dialogsBgOver: #f6f5f4;
dialogsUnreadBgOver: #1daa61;
dialogsBgActive: #f6f5f4;
dialogsNameFgActive: #0a0a0a;
dialogsChatIconFgActive: #0a0a0a;
dialogsDateFgActive: #00000099;
dialogsTextFgActive: #00000099;
dialogsTextFgServiceActive: #0a0a0a;
dialogsDraftFgActive: #1b8755;
dialogsSendingIconFgActive: #00000099;
dialogsSentIconFgActive: #00000099;
dialogsUnreadBgActive: #1daa61;
dialogsUnreadBgMutedActive: #959393;
dialogsUnreadFgActive: #ffffff;
dialogsOnlineBadgeFgActive: #25d366;
dialogsRippleBg: #e8e6e3;
dialogsRippleBgActive: #e8e6e3;
topBarBg: #ffffff;
emojiPanBg: #ffffff;
emojiPanCategories: #f7f5f3;
emojiPanHeaderFg: #00000099;
emojiPanHeaderBg: #ffffff;
historyTextInFg: #0a0a0a;
historyTextOutFg: #0a0a0a;
historyLinkInFg: #1b8755;
historyLinkOutFg: #15603e;
msgInMonoFg: #0a0a0a;
msgOutMonoFg: #0a0a0a;
msgInMonoFgSelected: #0a0a0a;
msgOutMonoFgSelected: #0a0a0a;
historyOutIconFg: #576554;
historyOutIconFgSelected: #007bfc;
historySendingOutIconFg: #00000099;
historyUnreadBarBg: #f7f5f3;
historyUnreadBarBorder: #0000001a;
historyUnreadBarFg: #00000099;
msgInBg: #ffffff;
msgInBgSelected: #f6f5f4;
msgOutBg: #d9fdd3;
msgOutBgSelected: #c5ebc0;
msgInShadow: #0000001a;
msgOutShadow: #0000001a;
msgInDateFg: #00000099;
msgOutDateFg: #576554;
msgInDateFgSelected: #000000cc;
msgOutDateFgSelected: #3f4c3d;
msgInServiceFg: #1b8755;
msgOutServiceFg: #15603e;
msgInServiceFgSelected: #15603e;
msgOutServiceFgSelected: #15603e;
msgServiceFg: #0a0a0a;
msgServiceBg: #ffffffe6;
msgServiceBgSelected: #f7f5f3;
msgInReplyBarColor: #1daa61;
msgOutReplyBarColor: #1daa61;
msgInReplyBarSelColor: #15603e;
msgOutReplyBarSelColor: #15603e;
msgFileInBg: #1daa61;
msgFileInBgOver: #15603e;
msgFileOutBg: #1daa61;
msgFileOutBgOver: #15603e;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #ffffff;
historyFileThumbIconFg: #ffffff;
msgWaveformInActive: #1daa61;
msgWaveformInInactive: #c2bdb8;
msgWaveformOutActive: #15603e;
msgWaveformOutInactive: #8fcf96;
historyToDownBg: #ffffff;
historyToDownBgOver: #f6f5f4;
historyToDownFg: #00000099;
historyToDownFgOver: #0a0a0a;
historyComposeAreaBg: #f7f5f3;
historyComposeAreaFg: #0a0a0a;
historyComposeAreaFgService: #00000099;
historyComposeIconFg: #00000099;
historyComposeIconFgOver: #0a0a0a;
historySendIconFg: #00000099;
historySendIconFgOver: #1b8755;
historyPinnedBg: #f7f5f3;
historyReplyBg: #f7f5f3;
historyReplyIconFg: #1b8755;
historyComposeButtonBg: #ffffff;
historyComposeButtonBgOver: #f6f5f4;
mainMenuBg: #ffffff;
mainMenuCoverBg: #15603e;
scrollBarBg: #00000022;
scrollBarBgOver: #00000044;
historyScrollBarBg: #00000022;
historyScrollBarBgOver: #00000044;
toastBg: #242626f0;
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

Core::SettingsFile Settings() {
	return Core::SettingsFile();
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
constexpr auto kModernForestDark = R"(
windowBg: #181818;
windowBgOver: #232424;
boxBg: #202020;
boxDividerBg: #262828;
dialogsBg: #181818;
dialogsBgOver: #262727;
dialogsBgActive: #2c2e2e;
msgInBg: #242626;
historyComposeAreaBg: #181818;
historyComposeButtonBg: #242626;
)";
constexpr auto kModernForestLight = R"(
windowBg: #fafafa;
windowBgOver: #f2f1ef;
boxBg: #ffffff;
boxDividerBg: #f4f2f0;
dialogsBg: #fafafa;
dialogsBgOver: #f2f1ef;
dialogsBgActive: #ebe9e6;
msgInBg: #ffffff;
historyComposeAreaBg: #f4f2f0;
historyComposeButtonBg: #ffffff;
)";
constexpr auto kOceanDusk = R"(
windowBg: #1a2634;
windowFg: #e9eff5;
windowBgOver: #233345;
windowBgRipple: #2b3f54;
windowFgOver: #e9eff5;
windowSubTextFg: #8fa3b8;
windowSubTextFgOver: #8fa3b8;
windowBoldFg: #e9eff5;
windowBoldFgOver: #e9eff5;
windowBgActive: #5eb5f7;
windowFgActive: #ffffff;
windowActiveTextFg: #5eb5f7;
activeButtonBg: #5eb5f7;
activeButtonBgOver: #73c0f9;
activeButtonBgRipple: #449fe5;
activeButtonFg: #0d1824;
activeButtonFgOver: #0d1824;
activeLineFg: #5eb5f7;
menuBg: #233345;
menuBgOver: #2b3f54;
boxBg: #233345;
boxTextFg: #e9eff5;
boxTitleFg: #e9eff5;
boxDividerBg: #151f2b;
dialogsBg: #1a2634;
dialogsBgOver: #233345;
dialogsBgActive: #2b4562;
dialogsNameFg: #e9eff5;
dialogsNameFgOver: #e9eff5;
dialogsNameFgActive: #ffffff;
dialogsTextFg: #8fa3b8;
dialogsTextFgOver: #b4c4d4;
dialogsTextFgActive: #e9eff5;
dialogsDateFg: #8fa3b8;
dialogsDateFgOver: #b4c4d4;
dialogsDateFgActive: #e9eff5;
dialogsSentIconFg: #5eb5f7;
dialogsSentIconFgOver: #5eb5f7;
dialogsSentIconFgActive: #ffffff;
dialogsUnreadBg: #5eb5f7;
dialogsUnreadFg: #0d1824;
dialogsUnreadBgActive: #ffffff;
dialogsUnreadFgActive: #1a2634;
dialogsUnreadBgMutedActive: #5a7d9f;
topBarBg: #233345;
msgInBg: #243447;
msgInBgSelected: #2d445d;
msgOutBg: #2b547e;
msgOutBgSelected: #356696;
msgServiceFg: #e9eff5;
msgServiceBg: #15212dd8;
msgServiceBgSelected: #2b4562;
historyOutIconFg: #7ec4f8;
historyOutIconFgSelected: #ffffff;
historyTextInFg: #e9eff5;
historyTextOutFg: #e9eff5;
historyComposeAreaBg: #233345;
historyComposeButtonBg: #233345;
historyComposeButtonBgOver: #2b3f54;
)";

// Christmas: Forest Dusk's dark base in pine green, with deep red
// outgoing bubbles, a festive red accent and gold highlights.
constexpr auto kChristmas = R"(
windowBg: #0f1a16;
windowBgOver: #18271f;
windowBgRipple: #223428;
windowBgActive: #d8414f;
windowFgActive: #ffffff;
windowActiveTextFg: #f0c75e;
activeButtonBg: #c8323f;
activeButtonBgOver: #d8414f;
activeButtonBgRipple: #a52733;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #d8414f;
lightButtonBg: #14221c;
lightButtonBgOver: #1b2c24;
lightButtonBgRipple: #223428;
lightButtonFg: #f0c75e;
lightButtonFgOver: #f6d47a;
menuBg: #14221c;
menuBgOver: #1d2e26;
menuBgRipple: #223428;
boxBg: #14221c;
boxDividerBg: #1a2b23;
tooltipBg: #1b2c24;
filterInputActiveBg: #14221c;
filterInputInactiveBg: #14221c;
filterInputBorderFg: #d8414f;
titleBg: #0f1a16;
titleBgActive: #0f1a16;
titleButtonBgOver: #18271f;
titleButtonBgActiveOver: #18271f;
dialogsBg: #0f1a16;
dialogsBgOver: #18271f;
dialogsBgActive: #3a1b22;
dialogsRippleBg: #223428;
dialogsRippleBgActive: #4a2129;
dialogsDraftFg: #f0c75e;
dialogsDraftFgOver: #f0c75e;
dialogsDraftFgActive: #f0c75e;
dialogsUnreadBg: #d8414f;
dialogsUnreadBgOver: #d8414f;
dialogsUnreadBgActive: #f0c75e;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsUnreadFgActive: #2a1205;
dialogsUnreadBgMuted: #34463d;
dialogsUnreadBgMutedOver: #3d5146;
dialogsUnreadBgMutedActive: #5a3a40;
topBarBg: #0f1a16;
emojiPanBg: #14221c;
emojiPanCategories: #111d18;
emojiPanHeaderBg: #14221c;
historyLinkInFg: #f0c75e;
historyLinkOutFg: #ffd98a;
historyOutIconFg: #e9b7bd;
historyOutIconFgSelected: #f0c75e;
historyUnreadBarBg: #14221c;
msgInBg: #1a2b24;
msgInBgSelected: #22382e;
msgOutBg: #7a1f2b;
msgOutBgSelected: #651823;
msgOutDateFg: #e9b7bd;
msgOutDateFgSelected: #f3cfd3;
msgInServiceFg: #f0c75e;
msgOutServiceFg: #f6d47a;
msgInServiceFgSelected: #f0c75e;
msgOutServiceFgSelected: #f6d47a;
msgServiceBg: #14221c;
msgServiceBgSelected: #1a2b23;
msgInReplyBarColor: #f0c75e;
msgOutReplyBarColor: #f0c75e;
msgInReplyBarSelColor: #f6d47a;
msgOutReplyBarSelColor: #f6d47a;
msgFileInBg: #c8323f;
msgFileInBgOver: #d8414f;
msgFileOutBg: #f0c75e;
msgFileOutBgOver: #f6d47a;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #4a1219;
msgWaveformInActive: #d8414f;
msgWaveformInInactive: #34463d;
msgWaveformOutActive: #f0c75e;
msgWaveformOutInactive: #a4545f;
historyToDownBg: #14221c;
historyToDownBgOver: #1d2e26;
historyComposeAreaBg: #0f1a16;
historySendIconFgOver: #f0c75e;
historyPinnedBg: #14221c;
historyReplyBg: #14221c;
historyReplyIconFg: #f0c75e;
historyComposeButtonBg: #1a2b24;
historyComposeButtonBgOver: #22382e;
historyBg: #0d1813;
mainMenuBg: #0f1a16;
mainMenuCoverBg: #3a1b22;
searchedBarBg: #14221c;
msgSelectOverlay: #d8414f4c;
msgStickerOverlay: #d8414f7f;
historyCallArrowInFg: #d8414f;
tooltipBorderFg: #1d2e26;
)";

// Valentine: the same dark base in deep wine, rose bubbles and pink accents.
constexpr auto kValentine = R"(
windowBg: #1a1015;
windowBgOver: #27171f;
windowBgRipple: #38202d;
windowBgActive: #ff5c8a;
windowFgActive: #ffffff;
windowActiveTextFg: #ffadc6;
activeButtonBg: #e0457a;
activeButtonBgOver: #ff5c8a;
activeButtonBgRipple: #c23d6a;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #ff5c8a;
lightButtonBg: #21141b;
lightButtonBgOver: #2c1a24;
lightButtonBgRipple: #38202d;
lightButtonFg: #ffadc6;
lightButtonFgOver: #ffc2d4;
menuBg: #21141b;
menuBgOver: #301c27;
menuBgRipple: #38202d;
boxBg: #21141b;
boxDividerBg: #2a1922;
tooltipBg: #2c1a24;
filterInputActiveBg: #21141b;
filterInputInactiveBg: #21141b;
filterInputBorderFg: #ff5c8a;
titleBg: #1a1015;
titleBgActive: #1a1015;
titleButtonBgOver: #27171f;
titleButtonBgActiveOver: #27171f;
dialogsBg: #1a1015;
dialogsBgOver: #27171f;
dialogsBgActive: #4a1a2f;
dialogsRippleBg: #38202d;
dialogsRippleBgActive: #5c2038;
dialogsDraftFg: #ffadc6;
dialogsDraftFgOver: #ffadc6;
dialogsDraftFgActive: #ffadc6;
dialogsUnreadBg: #ff5c8a;
dialogsUnreadBgOver: #ff5c8a;
dialogsUnreadBgActive: #ffadc6;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsUnreadFgActive: #3a0f1f;
dialogsUnreadBgMuted: #4a2e3b;
dialogsUnreadBgMutedOver: #563545;
dialogsUnreadBgMutedActive: #6a3a50;
topBarBg: #1a1015;
emojiPanBg: #21141b;
emojiPanCategories: #1c1117;
emojiPanHeaderBg: #21141b;
historyLinkInFg: #ffadc6;
historyLinkOutFg: #ffd0dd;
historyOutIconFg: #f4bfd0;
historyOutIconFgSelected: #ffadc6;
historyUnreadBarBg: #21141b;
msgInBg: #2b1a23;
msgInBgSelected: #3d2331;
msgOutBg: #8c2d55;
msgOutBgSelected: #76244a;
msgOutDateFg: #f4bfd0;
msgOutDateFgSelected: #f9d5e0;
msgInServiceFg: #ffadc6;
msgOutServiceFg: #ffc2d4;
msgInServiceFgSelected: #ffadc6;
msgOutServiceFgSelected: #ffc2d4;
msgServiceBg: #21141b;
msgServiceBgSelected: #2a1922;
msgInReplyBarColor: #ffadc6;
msgOutReplyBarColor: #ffadc6;
msgInReplyBarSelColor: #ffc2d4;
msgOutReplyBarSelColor: #ffc2d4;
msgFileInBg: #e0457a;
msgFileInBgOver: #ff5c8a;
msgFileOutBg: #ffadc6;
msgFileOutBgOver: #ffc2d4;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #4a0f27;
msgWaveformInActive: #ff5c8a;
msgWaveformInInactive: #4a2e3b;
msgWaveformOutActive: #ffadc6;
msgWaveformOutInactive: #b0607f;
historyToDownBg: #21141b;
historyToDownBgOver: #301c27;
historyComposeAreaBg: #1a1015;
historySendIconFgOver: #ffadc6;
historyPinnedBg: #21141b;
historyReplyBg: #21141b;
historyReplyIconFg: #ffadc6;
historyComposeButtonBg: #2b1a23;
historyComposeButtonBgOver: #3d2331;
historyBg: #170d12;
mainMenuBg: #1a1015;
mainMenuCoverBg: #4a1a2f;
searchedBarBg: #21141b;
msgSelectOverlay: #ff5c8a4c;
msgStickerOverlay: #ff5c8a7f;
historyCallArrowInFg: #ff5c8a;
tooltipBorderFg: #301c27;
)";
// Halloween: night purple surfaces, purple bubbles, pumpkin orange and amber.
constexpr auto kHalloween = R"(
windowBg: #130e19;
windowBgOver: #1f1626;
windowBgRipple: #2f2139;
windowBgActive: #f07c1e;
windowFgActive: #ffffff;
windowActiveTextFg: #ffae42;
activeButtonBg: #e06d14;
activeButtonBgOver: #f07c1e;
activeButtonBgRipple: #c95c0e;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #f07c1e;
lightButtonBg: #19121f;
lightButtonBgOver: #241a2d;
lightButtonBgRipple: #2f2139;
lightButtonFg: #ffae42;
lightButtonFgOver: #ffc06b;
menuBg: #19121f;
menuBgOver: #281c31;
menuBgRipple: #2f2139;
boxBg: #19121f;
boxDividerBg: #22182a;
tooltipBg: #241a2d;
filterInputActiveBg: #19121f;
filterInputInactiveBg: #19121f;
filterInputBorderFg: #f07c1e;
titleBg: #130e19;
titleBgActive: #130e19;
titleButtonBgOver: #1f1626;
titleButtonBgActiveOver: #1f1626;
dialogsBg: #130e19;
dialogsBgOver: #1f1626;
dialogsBgActive: #3a2150;
dialogsRippleBg: #2f2139;
dialogsRippleBgActive: #4a2a62;
dialogsDraftFg: #ffae42;
dialogsDraftFgOver: #ffae42;
dialogsDraftFgActive: #ffae42;
dialogsUnreadBg: #f07c1e;
dialogsUnreadBgOver: #f07c1e;
dialogsUnreadBgActive: #ffae42;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsUnreadFgActive: #2a1205;
dialogsUnreadBgMuted: #3d2f48;
dialogsUnreadBgMutedOver: #4a3a56;
dialogsUnreadBgMutedActive: #5a4468;
topBarBg: #130e19;
emojiPanBg: #19121f;
emojiPanCategories: #150f1c;
emojiPanHeaderBg: #19121f;
historyLinkInFg: #ffae42;
historyLinkOutFg: #ffc982;
historyOutIconFg: #cdb6e6;
historyOutIconFgSelected: #ffae42;
historyUnreadBarBg: #19121f;
msgInBg: #23192b;
msgInBgSelected: #33243e;
msgOutBg: #4f2a73;
msgOutBgSelected: #41235f;
msgOutDateFg: #cdb6e6;
msgOutDateFgSelected: #e2d3f2;
msgInServiceFg: #ffae42;
msgOutServiceFg: #ffc06b;
msgInServiceFgSelected: #ffae42;
msgOutServiceFgSelected: #ffc06b;
msgServiceBg: #19121f;
msgServiceBgSelected: #22182a;
msgInReplyBarColor: #ffae42;
msgOutReplyBarColor: #ffae42;
msgInReplyBarSelColor: #ffc06b;
msgOutReplyBarSelColor: #ffc06b;
msgFileInBg: #e06d14;
msgFileInBgOver: #f07c1e;
msgFileOutBg: #ffae42;
msgFileOutBgOver: #ffc06b;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #3b1a04;
msgWaveformInActive: #f07c1e;
msgWaveformInInactive: #3d2f48;
msgWaveformOutActive: #ffae42;
msgWaveformOutInactive: #8a64ad;
historyToDownBg: #19121f;
historyToDownBgOver: #281c31;
historyComposeAreaBg: #130e19;
historySendIconFgOver: #ffae42;
historyPinnedBg: #19121f;
historyReplyBg: #19121f;
historyReplyIconFg: #ffae42;
historyComposeButtonBg: #23192b;
historyComposeButtonBgOver: #33243e;
historyBg: #100c15;
mainMenuBg: #130e19;
mainMenuCoverBg: #3a2150;
searchedBarBg: #19121f;
msgSelectOverlay: #f07c1e4c;
msgStickerOverlay: #f07c1e7f;
historyCallArrowInFg: #f07c1e;
tooltipBorderFg: #281c31;
)";

// New Year: midnight navy, indigo bubbles, electric blue and gold.
constexpr auto kNewYear = R"(
windowBg: #0c1020;
windowBgOver: #171d32;
windowBgRipple: #262e4a;
windowBgActive: #6f7bff;
windowFgActive: #ffffff;
windowActiveTextFg: #f0c75e;
activeButtonBg: #5c68ea;
activeButtonBgOver: #6f7bff;
activeButtonBgRipple: #4c58d8;
activeButtonFg: #ffffff;
activeButtonFgOver: #ffffff;
activeLineFg: #6f7bff;
lightButtonBg: #121729;
lightButtonBgOver: #1c2239;
lightButtonBgRipple: #262e4a;
lightButtonFg: #f0c75e;
lightButtonFgOver: #f6d47a;
menuBg: #121729;
menuBgOver: #1f263f;
menuBgRipple: #262e4a;
boxBg: #121729;
boxDividerBg: #1a2036;
tooltipBg: #1c2239;
filterInputActiveBg: #121729;
filterInputInactiveBg: #121729;
filterInputBorderFg: #6f7bff;
titleBg: #0c1020;
titleBgActive: #0c1020;
titleButtonBgOver: #171d32;
titleButtonBgActiveOver: #171d32;
dialogsBg: #0c1020;
dialogsBgOver: #171d32;
dialogsBgActive: #2a2f6a;
dialogsRippleBg: #262e4a;
dialogsRippleBgActive: #353a7a;
dialogsDraftFg: #f0c75e;
dialogsDraftFgOver: #f0c75e;
dialogsDraftFgActive: #f0c75e;
dialogsUnreadBg: #6f7bff;
dialogsUnreadBgOver: #6f7bff;
dialogsUnreadBgActive: #f0c75e;
dialogsUnreadFg: #ffffff;
dialogsUnreadFgOver: #ffffff;
dialogsUnreadFgActive: #2a1d05;
dialogsUnreadBgMuted: #353d5a;
dialogsUnreadBgMutedOver: #434b6a;
dialogsUnreadBgMutedActive: #4a4f80;
topBarBg: #0c1020;
emojiPanBg: #121729;
emojiPanCategories: #0e1224;
emojiPanHeaderBg: #121729;
historyLinkInFg: #f0c75e;
historyLinkOutFg: #ffd98a;
historyOutIconFg: #c3c8f0;
historyOutIconFgSelected: #f0c75e;
historyUnreadBarBg: #121729;
msgInBg: #1b2138;
msgInBgSelected: #29314f;
msgOutBg: #2b307a;
msgOutBgSelected: #24285e;
msgOutDateFg: #c3c8f0;
msgOutDateFgSelected: #dde0f8;
msgInServiceFg: #f0c75e;
msgOutServiceFg: #f6d47a;
msgInServiceFgSelected: #f0c75e;
msgOutServiceFgSelected: #f6d47a;
msgServiceBg: #121729;
msgServiceBgSelected: #1a2036;
msgInReplyBarColor: #f0c75e;
msgOutReplyBarColor: #f0c75e;
msgInReplyBarSelColor: #f6d47a;
msgOutReplyBarSelColor: #f6d47a;
msgFileInBg: #5c68ea;
msgFileInBgOver: #6f7bff;
msgFileOutBg: #f0c75e;
msgFileOutBgOver: #f6d47a;
historyFileInIconFg: #ffffff;
historyFileOutIconFg: #1d2150;
msgWaveformInActive: #6f7bff;
msgWaveformInInactive: #353d5a;
msgWaveformOutActive: #f0c75e;
msgWaveformOutInactive: #6a70b0;
historyToDownBg: #121729;
historyToDownBgOver: #1f263f;
historyComposeAreaBg: #0c1020;
historySendIconFgOver: #f0c75e;
historyPinnedBg: #121729;
historyReplyBg: #121729;
historyReplyIconFg: #f0c75e;
historyComposeButtonBg: #1b2138;
historyComposeButtonBgOver: #29314f;
historyBg: #0a0d1a;
mainMenuBg: #0c1020;
mainMenuCoverBg: #2a2f6a;
searchedBarBg: #121729;
msgSelectOverlay: #6f7bff4c;
msgStickerOverlay: #6f7bff7f;
historyCallArrowInFg: #6f7bff;
tooltipBorderFg: #1f263f;
)";

constexpr auto kMediaViewTokens = R"(
mediaviewMenuBg: #383838;
mediaviewMenuBgOver: #505050;
mediaviewMenuBgRipple: #676767;
mediaviewMenuFg: #ffffff;
mediaviewBg: #222222eb;
mediaviewVideoBg: imageBg;
mediaviewControlBg: #0000003c;
mediaviewControlFg: #ffffff;
mediaviewCaptionBg: #11111180;
mediaviewCaptionFg: mediaviewControlFg;
mediaviewTextLinkFg: #70baf5;
mediaviewSaveMsgBg: toastBg;
mediaviewSaveMsgFg: toastFg;
mediaviewPlaybackActive: #c7c7c7;
mediaviewPlaybackInactive: #252525;
mediaviewPlaybackActiveOver: #ffffff;
mediaviewPlaybackInactiveOver: #474747;
mediaviewPlaybackProgressFg: #ffffffc7;
mediaviewPlaybackIconFg: mediaviewPlaybackActive;
mediaviewPlaybackIconFgOver: mediaviewPlaybackActiveOver;
mediaviewPlaybackIconRipple: #ffffff14;
mediaviewPipControlsFg: #ffffffd9;
mediaviewPipControlsFgOver: #ffffff;
mediaviewPipPlaybackActive: #ffffffda;
mediaviewPipPlaybackInactive: #ffffff26;
)";

// Resolved when a theme is applied, read for every forwarded message.
ForwardedColors CurrentForwarded;
SettingsSearchColors CurrentSettingsSearch;

void RefreshForwarded(Kind kind) {
	CurrentForwarded = ForwardedColorsFor(kind);
	if (!CurrentForwarded.in.isValid()) {
		CurrentForwarded = DerivedForwardedColors(
			st::msgInServiceFg->c,
			st::msgOutServiceFg->c,
			st::historyTextInFg->c,
			st::historyTextOutFg->c);
	}
}

bool Apply(Kind kind) {
	if (kind == Kind::WhatsAppDark) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly)
			|| !ApplyColors(Overlay(file.readAll(), QByteArray(kWhatsAppDark) + (ModernLook() ? kModernForestDark : "") + kMediaViewTokens), false)) {
			return false;
		}
	} else if (kind == Kind::Green) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly)
			|| !ApplyColors(Overlay(file.readAll(), QByteArray(kForestNight) + (ModernLook() ? kModernForestDark : "") + kMediaViewTokens), false)) {
			return false;
		}
	} else if (kind == Kind::WhatsAppLight) {
		style::main_palette::reset();
		if (!ApplyColors(QByteArray(kWhatsAppLight) + (ModernLook() ? kModernForestLight : "") + kMediaViewTokens, false)) {
			return false;
		}
	} else if (IsFestive(kind)) {
		const auto festive = (kind == Kind::Christmas)
			? kChristmas
			: (kind == Kind::NewYear)
			? kNewYear
			: (kind == Kind::Valentine)
			? kValentine
			: kHalloween;
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly)
			|| !ApplyColors(Overlay(file.readAll(), QByteArray(kWhatsAppDark) + festive + kMediaViewTokens), false)) {
			return false;
		}
	} else if (kind == Kind::OceanDusk) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly)
			|| !ApplyColors(Overlay(file.readAll(), QByteArray(kOceanDusk) + kMediaViewTokens), false)) {
			return false;
		}
	} else if (kind != Kind::Day) {
		auto file = QFile(u":/themes/night.tdesktop-theme-colors"_q);
		if (!file.open(QIODevice::ReadOnly) || !ApplyColors(Overlay(file.readAll(), kMediaViewTokens), false)) {
			return false;
		}
	} else {
		style::main_palette::reset();
	}
	Theme = kind;
	RefreshForwarded(kind);
	CurrentSettingsSearch = DeriveSettingsSearchColors(
		st::boxBg->c,
		st::boxTextFg->c,
		st::windowActiveTextFg->c);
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
	return (i >= 0 && i <= int(Kind::NewYear)) ? Kind(i) : Kind::WhatsAppDark;
}

// What to show now: the season's theme, or the user's own choice.
Kind Effective() {
	const auto seasonal = SeasonalKind();
	return seasonal ? *seasonal : Saved();
}

} // namespace

Kind Current() {
	return Theme;
}

ForwardedColors ForwardedColorsFor(Kind kind) {
	// WCAG AA (4.5:1) against each bubble and its selected color; checked
	// by the theme tests.
	const auto c = [](const char *in, const char *out, const char *inSelected, const char *outSelected) {
		return ForwardedColors{
			QColor(QLatin1String(in)),
			QColor(QLatin1String(out)),
			QColor(QLatin1String(inSelected)),
			QColor(QLatin1String(outSelected)),
		};
	};
	switch (kind) {
	case Kind::Green: // Forest Night: muted sage
		return c("#86b69a", "#a1b8af", "#8fbfa3", "#a9c2b8");
	case Kind::WhatsAppDark: // Forest Dusk
		return c("#7db3a4", "#b2cfc8", "#86bbac", "#accbc3");
	case Kind::WhatsAppLight: // Forest Day: darker botanical green
		return c("#527a65", "#4e7662", "#4c7360", "#3f6652");
	case Kind::Night: // Ocean Night
		return c("#7fa9cf", "#a9c6e0", "#eaf2fa", "#eaf2fa");
	case Kind::Day: // Ocean Day
		return c("#4a7397", "#4c7590", "#3b5f7e", "#3b5f79");
	case Kind::OceanDusk:
		return c("#8cb3d6", "#b0cde6", "#97bcdd", "#d6e6f4");
	case Kind::Christmas: // softened champagne gold
		return c("#c9b67d", "#e0bd92", "#d0be88", "#e6c59c");
	case Kind::Valentine:
		return c("#d7a3b6", "#f2ccda", "#deadbf", "#f2ccda");
	case Kind::Halloween:
		return c("#d9a66a", "#e8c49a", "#dfaf77", "#e8c49a");
	case Kind::NewYear:
		return c("#c9b67d", "#dccfa6", "#d0be88", "#dccfa6");
	}
	return {};
}

ForwardedColors DerivedForwardedColors(
		QColor inService,
		QColor outService,
		QColor inText,
		QColor outText) {
	// A third of the way from the accent to the text: the accent's hue,
	// with less of its saturation.
	const auto mix = [](const QColor &a, const QColor &b) {
		const auto t = 1. / 3.;
		return QColor::fromRgbF(
			float(a.redF() + (b.redF() - a.redF()) * t),
			float(a.greenF() + (b.greenF() - a.greenF()) * t),
			float(a.blueF() + (b.blueF() - a.blueF()) * t));
	};
	const auto in = mix(inService, inText);
	const auto out = mix(outService, outText);
	return { in, out, in, out };
}

SettingsSearchColors DeriveSettingsSearchColors(
		QColor panel,
		QColor text,
		QColor accent) {
	const auto mix = [](const QColor &a, const QColor &b, double t) {
		return QColor::fromRgbF(
			float(a.redF() + (b.redF() - a.redF()) * t),
			float(a.greenF() + (b.greenF() - a.greenF()) * t),
			float(a.blueF() + (b.blueF() - a.blueF()) * t));
	};
	// A light panel needs less to show a surface than a dark one.
	const auto dark = (panel.lightnessF() < 0.5);
	const auto raise = dark ? 0.075 : 0.05;
	const auto tint = [&](double t) {
		// The theme's own hue, faintly: charcoal stays charcoal, a green
		// or blue panel keeps its color.
		return mix(mix(panel, text, t), accent, dark ? 0.035 : 0.025);
	};
	return {
		.bg = tint(raise),
		.bgOver = tint(raise + 0.03),
		.bgActive = tint(raise + 0.015),
		.border = tint(raise + 0.015),
		.borderActive = tint(raise + 0.14),
	};
}

const SettingsSearchColors &SettingsSearch() {
	if (!CurrentSettingsSearch.bg.isValid()) {
		CurrentSettingsSearch = DeriveSettingsSearchColors(
			st::boxBg->c,
			st::boxTextFg->c,
			st::windowActiveTextFg->c);
	}
	return CurrentSettingsSearch;
}

const QColor &ForwardedFg(bool out, bool selected) {
	if (!CurrentForwarded.in.isValid()) {
		RefreshForwarded(Theme);
	}
	return out
		? (selected ? CurrentForwarded.outSelected : CurrentForwarded.out)
		: (selected ? CurrentForwarded.inSelected : CurrentForwarded.in);
}

bool IsFestive(Kind kind) {
	return kind == Kind::Christmas
		|| kind == Kind::NewYear
		|| kind == Kind::Valentine
		|| kind == Kind::Halloween;
}

Season FestiveSeason(Kind kind) {
	switch (kind) {
	case Kind::Christmas: return Season::Christmas;
	case Kind::NewYear: return Season::NewYear;
	case Kind::Valentine: return Season::Valentine;
	case Kind::Halloween: return Season::Halloween;
	default: return Season::None;
	}
}

MenuIconPack CurrentMenuIconPack() {
	return ResolveMenuIconPack(
		CurrentSeasonalPrefs(),
		QDate::currentDate(),
		FestiveSeason(Current()));
}

MenuIconPack CurrentSettingsIconPack() {
	return ResolveSettingsIconPack(
		CurrentSeasonalPrefs(),
		QDate::currentDate(),
		FestiveSeason(Current()));
}

Season CurrentEffectSeason() {
	return ResolveEffectSeason(
		CurrentSeasonalPrefs(),
		QDate::currentDate(),
		FestiveSeason(Current()));
}

std::optional<Kind> SeasonalKindForDate(QDate date) {
	const auto prefs = CurrentSeasonalPrefs();
	if (!prefs.seasonalThemes) {
		return std::nullopt;
	}
	switch (ResolveSeason(prefs, date)) {
	case Season::Christmas: return Kind::Christmas;
	case Season::NewYear: return Kind::NewYear;
	case Season::Valentine: return Kind::Valentine;
	case Season::Halloween: return Kind::Halloween;
	default: return std::nullopt;
	}
}

std::optional<Kind> SeasonalKind() {
	return SeasonalKindForDate(QDate::currentDate());
}

Kind EffectiveForDate(QDate date) {
	const auto seasonal = SeasonalKindForDate(date);
	return seasonal ? *seasonal : Saved();
}

void SetCurrent(Kind kind) {
	{
		auto settings = Settings();
		settings.setValue(u"ui/theme"_q, int(kind));
		if (kind != Kind::Day && kind != Kind::WhatsAppLight) {
			settings.setValue(u"ui/dark_theme"_q, int(kind));
		}
	}
	// Another theme picked during the season: the user wants that one,
	// so the season stops standing in for it.
	if (const auto seasonal = SeasonalKind(); seasonal && kind != *seasonal) {
		auto prefs = CurrentSeasonalPrefs();
		prefs.seasonalThemes = false;
		SetSeasonalPrefs(prefs); // StartSeasonalTheme applies `kind`
	}
	if (kind == Theme || !Apply(kind)) {
		return;
	}
	Repaint();
}

void StartSeasonalTheme() {
	static auto lifetime = rpl::lifetime();
	static auto started = false;
	if (started) {
		return;
	}
	started = true;
	SeasonalChanges() | rpl::on_next([] {
		const auto kind = Effective();
		if (kind != Theme && Apply(kind)) {
			Repaint();
		}
	}, lifetime);
}

void RefreshAppearance() {
	if (Apply(Theme)) {
		Repaint();
	}
}

bool IsForest() {
	return Theme == Kind::WhatsAppLight
		|| Theme == Kind::WhatsAppDark
		|| Theme == Kind::Green;
}

bool NightMode() {
	return Theme != Kind::Day && Theme != Kind::WhatsAppLight;
}

std::optional<QColor> ChatBackground() {
	switch (Theme) {
	case Kind::WhatsAppDark: return ModernLook() ? QColor(0x12, 0x19, 0x17) : QColor(0x0e, 0x18, 0x15);
	case Kind::Green: return ModernLook() ? QColor(0x14, 0x15, 0x15) : QColor(0x16, 0x17, 0x17);
	case Kind::WhatsAppLight: return ModernLook() ? QColor(0xf0, 0xef, 0xed) : QColor(0xf5, 0xf1, 0xeb);
	default: return std::nullopt;
	}
}

void SetNightMode(bool night) {
	if (!night) {
		// WhatsApp's dark goes to WhatsApp's light; tdesktop's to Day.
		SetCurrent((Theme == Kind::WhatsAppDark || IsFestive(Theme)) ? Kind::WhatsAppLight : Kind::Day);
		return;
	}
	if (Theme == Kind::WhatsAppLight) {
		SetCurrent(Kind::WhatsAppDark);
		return;
	}
	const auto dark = Settings().value(u"ui/dark_theme"_q, int(Kind::WhatsAppDark)).toInt();
	SetCurrent(IsFestive(Kind(dark))
		? Kind(dark)
		: (dark == int(Kind::Night))
		? Kind::Night
		: (dark == int(Kind::Green))
		? Kind::Green
		: (dark == int(Kind::OceanDusk))
		? Kind::OceanDusk
		: Kind::WhatsAppDark);
}

std::optional<bool> SystemPrefersDark() {
	if (const auto hints = QGuiApplication::styleHints()) {
		switch (hints->colorScheme()) {
		case Qt::ColorScheme::Dark: return true;
		case Qt::ColorScheme::Light: return false;
		case Qt::ColorScheme::Unknown: return std::nullopt;
		}
	}
	return std::nullopt;
}

void ApplyFirstRunDefaults(QSettings &settings, std::optional<bool> systemPrefersDark) {
	if (settings.value(u"app/first_run_defaults"_q).toBool()) {
		return;
	}
	if (!settings.contains(u"ui/theme"_q) && !settings.contains(u"seasonal/mode"_q)) {
		const auto dark = systemPrefersDark.value_or(false);
		const auto kind = dark ? Kind::Green : Kind::WhatsAppLight;
		settings.setValue(u"ui/theme"_q, int(kind));
		settings.setValue(u"ui/whatsapp_theme_offered"_q, true);
		if (dark) {
			settings.setValue(u"ui/dark_theme"_q, int(Kind::Green));
		}
		settings.setValue(u"seasonal/mode"_q, int(SeasonalMode::Disabled));
	}
	settings.setValue(u"app/first_run_defaults"_q, true);
	settings.sync();
}

void ApplyFirstRunDefaults() {
	auto settings = Settings();
	ApplyFirstRunDefaults(settings.forWriting(), SystemPrefersDark());
}

Kind ChosenBase() {
	const auto saved = Saved();
	return IsFestive(saved) ? Kind::WhatsAppDark : saved;
}

void ApplySaved() {
	if (const auto kind = Effective(); kind != Kind::Day) {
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

QString ThemeName(Kind kind) {
	switch (kind) {
	case Kind::WhatsAppLight: return u"Forest Day"_q;
	case Kind::WhatsAppDark: return u"Forest Dusk"_q;
	case Kind::Green: return u"Forest Night"_q;
	case Kind::Day: return u"Ocean Day"_q;
	case Kind::OceanDusk: return u"Ocean Dusk"_q;
	case Kind::Night: return u"Ocean Night"_q;
	case Kind::Christmas: return u"Christmas"_q;
	case Kind::Valentine: return u"Valentine"_q;
	case Kind::Halloween: return u"Halloween"_q;
	case Kind::NewYear: return u"New Year"_q;
	}
	return {};
}

void PaintThemePreview(QPainter &p, QRect r, Kind kind) {
	struct Colors { QColor bg, bg2, bar, in, out, line; };
	const auto colors = [kind] {
		switch (kind) {
		case Kind::Day:
			return Colors{ QColor(0xd8, 0xe7, 0xd0), QColor(0xc4, 0xdc, 0xcf), QColor(0xff, 0xff, 0xff), QColor(0xff, 0xff, 0xff), QColor(0xef, 0xfd, 0xde), QColor(0x3a, 0x89, 0xd8) };
		case Kind::OceanDusk:
			return Colors{ QColor(0x18, 0x24, 0x32), QColor(0x20, 0x30, 0x42), QColor(0x23, 0x33, 0x45), QColor(0x24, 0x34, 0x47), QColor(0x2b, 0x54, 0x7e), QColor(0x5e, 0xb5, 0xf7) };
		case Kind::Night:
			return Colors{ QColor(0x0f, 0x1b, 0x27), QColor(0x16, 0x29, 0x3a), QColor(0x17, 0x21, 0x2b), QColor(0x18, 0x25, 0x33), QColor(0x2b, 0x52, 0x78), QColor(0x6a, 0xb3, 0xf3) };
		case Kind::WhatsAppDark:
			return Colors{ QColor(0x0e, 0x18, 0x15), QColor(0x13, 0x20, 0x1c), QColor(0x11, 0x1b, 0x21), QColor(0x1e, 0x2b, 0x32), QColor(0x00, 0x5c, 0x4b), QColor(0x06, 0xcf, 0x9c) };
		case Kind::WhatsAppLight:
			return Colors{ QColor(0xf5, 0xf1, 0xeb), QColor(0xeb, 0xe4, 0xd9), QColor(0xff, 0xff, 0xff), QColor(0xff, 0xff, 0xff), QColor(0xd9, 0xfd, 0xd3), QColor(0x1d, 0xaa, 0x61) };
		case Kind::Green:
			return Colors{ QColor(0x16, 0x17, 0x17), QColor(0x1d, 0x1f, 0x1f), QColor(0x16, 0x17, 0x17), QColor(0x24, 0x26, 0x26), QColor(0x14, 0x4d, 0x37), QColor(0x21, 0xc0, 0x63) };
		case Kind::Christmas:
			return Colors{ QColor(0x0b, 0x18, 0x13), QColor(0x1d, 0x10, 0x14), QColor(0x0f, 0x1a, 0x16), QColor(0x1a, 0x2b, 0x24), QColor(0x7a, 0x1f, 0x2b), QColor(0xf0, 0xc7, 0x5e) };
		case Kind::Valentine:
			return Colors{ QColor(0x16, 0x0c, 0x11), QColor(0x2b, 0x0f, 0x1b), QColor(0x1a, 0x10, 0x15), QColor(0x2b, 0x1a, 0x23), QColor(0x8c, 0x2d, 0x55), QColor(0xff, 0xad, 0xc6) };
		case Kind::NewYear:
			return Colors{ QColor(0x0a, 0x0d, 0x1a), QColor(0x1a, 0x1c, 0x3a), QColor(0x0c, 0x10, 0x20), QColor(0x1b, 0x21, 0x38), QColor(0x2b, 0x30, 0x7a), QColor(0xf0, 0xc7, 0x5e) };
		case Kind::Halloween:
			return Colors{ QColor(0x11, 0x0c, 0x16), QColor(0x24, 0x14, 0x0a), QColor(0x13, 0x0e, 0x19), QColor(0x23, 0x19, 0x2b), QColor(0x4f, 0x2a, 0x73), QColor(0xff, 0xae, 0x42) };
		}
		return Colors{};
	}();
	auto grad = QLinearGradient(r.topLeft(), r.bottomRight());
	grad.setColorAt(0., colors.bg);
	grad.setColorAt(1., colors.bg2);
	p.fillRect(r, grad);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	const auto w = r.width(), h = r.height();
	p.fillRect(QRect(r.x(), r.y(), w, int(h * 0.17)), colors.bar);
	p.setBrush(colors.in);
	p.drawRoundedRect(QRectF(r.x() + w * 0.08, r.y() + h * 0.25, w * 0.64, h * 0.24), 7, 7);
	p.setBrush(colors.out);
	p.drawRoundedRect(QRectF(r.x() + w * 0.28, r.y() + h * 0.56, w * 0.64, h * 0.26), 7, 7);
	p.setBrush(colors.line);
	p.drawRoundedRect(QRectF(r.x() + w * 0.14, r.y() + h * 0.31, w * 0.34, h * 0.05), 2, 2);
	auto bar = colors.line;
	bar.setAlphaF(0.45);
	p.setBrush(bar);
	p.drawRoundedRect(QRectF(r.x() + w * 0.14, r.y() + h * 0.40, w * 0.46, h * 0.04), 2, 2);
	p.drawRoundedRect(QRectF(r.x() + w * 0.35, r.y() + h * 0.63, w * 0.44, h * 0.045), 2, 2);
	p.drawRoundedRect(QRectF(r.x() + w * 0.47, r.y() + h * 0.72, w * 0.32, h * 0.04), 2, 2);
	if (IsFestive(kind)) {
		// A little snow, pink confetti, or pumpkin-colored sparks.
		p.setBrush((kind == Kind::Christmas)
			? QColor(255, 255, 255, 200)
			: (kind == Kind::NewYear)
			? QColor(0xf6, 0xd4, 0x7a, 230)
			: (kind == Kind::Valentine)
			? QColor(0xff, 0x8f, 0xb1, 220)
			: QColor(0xff, 0x9a, 0x2e, 220));
		const auto flakes = std::array<QPointF, 7>{ {
			{ 0.06, 0.22 }, { 0.83, 0.24 }, { 0.92, 0.45 }, { 0.12, 0.6 },
			{ 0.2, 0.9 }, { 0.6, 0.92 }, { 0.78, 0.5 } } };
		const auto d = std::max(w / 60., 1.2);
		for (const auto &f : flakes) {
			p.drawEllipse(QPointF(r.x() + w * f.x(), r.y() + h * f.y()), d, d);
		}
	}
}

namespace {

const std::array<ThemeFamilyCards::Item, 6> &ThemeItems() {
	static const auto items = std::array<ThemeFamilyCards::Item, 6>{
		ThemeFamilyCards::Item{ Kind::WhatsAppLight, u"Forest"_q, u"Day"_q },
		ThemeFamilyCards::Item{ Kind::WhatsAppDark,  u"Forest"_q, u"Dusk"_q },
		ThemeFamilyCards::Item{ Kind::Green,         u"Forest"_q, u"Night"_q },
		ThemeFamilyCards::Item{ Kind::Day,           u"Ocean"_q,  u"Day"_q },
		ThemeFamilyCards::Item{ Kind::OceanDusk,     u"Ocean"_q,  u"Dusk"_q },
		ThemeFamilyCards::Item{ Kind::Night,         u"Ocean"_q,  u"Night"_q },
	};
	return items;
}

} // namespace

ThemeFamilyCards::ThemeFamilyCards(QWidget *parent)
: RpWidget(parent) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	resize(style::ConvertScale(420), computeHeight(style::ConvertScale(420)));
	style::PaletteChanged() | rpl::on_next([=] { update(); }, lifetime());
}

ThemeFamilyCards::Tiles ThemeFamilyCards::tiles(int totalW) const {
	// Every tile is the same size: its preview, then its label. The two
	// families are side by side where there is room for six.
	const auto tileGap = st::introPrefsThemeTileGap;
	auto result = Tiles();
	result.oneRow = (totalW >= st::introPrefsThemeOneRowWidth);
	result.width = std::max(
		(result.oneRow
			? (totalW - 4 * tileGap - st::introPrefsThemeFamilySkip) / 6
			: (totalW - 2 * tileGap) / 3),
		st::introPrefsThemeTileMinWidth);
	result.previewHeight = int(std::round(result.width * (result.oneRow ? 0.75 : 0.62)));
	result.height = result.previewHeight
		+ st::introPrefsThemeLabelSkip
		+ st::normalFont->height
		+ st::introPrefsThemeLabelSkip;
	return result;
}

int ThemeFamilyCards::computeHeight(int totalW) const {
	const auto tile = tiles(totalW);
	const auto family = st::introPrefsThemeFamilyHeaderHeight + tile.height;
	return tile.oneRow
		? family
		: (2 * family + st::introPrefsThemeFamilyGap);
}

std::array<QRect, 6> ThemeFamilyCards::tileRects() const {
	const auto tileGap = st::introPrefsThemeTileGap;
	const auto headerH = st::introPrefsThemeFamilyHeaderHeight;
	const auto familyGap = st::introPrefsThemeFamilyGap;
	const auto tile = tiles(width());
	const auto tileW = tile.width;
	std::array<QRect, 6> rects;
	for (int i = 0; i < 6; ++i) {
		const auto family = i / 3;
		const auto col = i % 3;
		// The second family: right of the first one, or under it. Its last
		// tile ends at the widget's edge, whatever the division left over.
		const auto familyLeft = (tile.oneRow && family)
			? (width() - 3 * tileW - 2 * tileGap)
			: 0;
		const auto y = headerH
			+ (tile.oneRow ? 0 : (family * (headerH + tile.height + familyGap)));
		rects[i] = QRect(familyLeft + col * (tileW + tileGap), y, tileW, tile.height);
	}
	return rects;
}

int ThemeFamilyCards::tileAt(QPoint pos) const {
	const auto rects = tileRects();
	for (int i = 0; i < 6; ++i) {
		if (rects[i].contains(pos)) {
			return i;
		}
	}
	return -1;
}

void ThemeFamilyCards::selectTile(int index) {
	if (index < 0 || index >= 6) {
		return;
	}
	const auto kind = ThemeItems()[index].kind;
	QTimer::singleShot(16, this, [=] {
		SetCurrent(kind);
		update();
	});
}

void ThemeFamilyCards::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	const auto h = computeHeight(width());
	if (height() != h) {
		resize(width(), h);
	}
}

void ThemeFamilyCards::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto &items = ThemeItems();
	const auto rects = tileRects();
	// The theme the user chose. While a festive one stands in for it, it
	// is not the one showing: only outlined, without the check.
	const auto chosen = ChosenBase();
	const auto festiveOnTop = IsFestive(Current()) && SeasonalKind().has_value();
	const auto inset = st::introPrefsThemeTileInset;
	const auto radius = double(st::introPrefsThemeTileRadius);

	for (int f = 0; f < 2; ++f) {
		const auto headerH = st::introPrefsThemeFamilyHeaderHeight;
		const auto &firstTile = rects[f * 3];
		const auto headerY = firstTile.y() - headerH;
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(firstTile.x(), headerY, rects[f * 3 + 2].right() + 1 - firstTile.x(), headerH),
			Qt::AlignLeft | Qt::AlignVCenter,
			items[f * 3].family);
	}

	for (int i = 0; i < 6; ++i) {
		const auto &item = items[i];
		const auto r = rects[i];
		const auto selected = (item.kind == chosen);
		const auto over = _hover.value(i);
		const auto pressed = (_pressed == i);
		const auto previewH = tiles(width()).previewHeight;
		const auto previewRect = QRect(
			r.x() + inset,
			r.y() + inset,
			r.width() - 2 * inset,
			previewH - 2 * inset);

		auto clip = QPainterPath();
		clip.addRoundedRect(QRectF(previewRect), radius, radius);
		p.save();
		p.setClipPath(clip);
		if (pressed) {
			p.setOpacity(0.85);
		}
		PaintThemePreview(p, previewRect, item.kind);
		p.restore();

		const auto border = !selected
			? anim::color(st::shadowFg, st::windowSubTextFg, over)
			: festiveOnTop
			? st::windowSubTextFg->c
			: st::windowActiveTextFg->c;
		const auto borderW = selected
			? st::introPrefsFocusRingWidth
			: st::lineWidth;
		p.setPen(QPen(border, borderW));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(QRectF(previewRect).adjusted(-0.5, -0.5, 0.5, 0.5), radius, radius);

		// Keyboard focus: a ring just inside the chosen tile's border.
		if (selected && hasFocus()) {
			const auto gap = st::introPrefsFocusRingGap + borderW / 2.;
			p.setPen(QPen(st::windowActiveTextFg->c, st::introPrefsFocusRingWidth / 2.));
			p.drawRoundedRect(
				QRectF(previewRect).adjusted(gap, gap, -gap, -gap),
				std::max(radius - gap, 0.),
				std::max(radius - gap, 0.));
		}

		if (selected && !festiveOnTop) {
			const auto size = st::introPrefsThemeBadgeSize;
			const auto badgeInset = st::introPrefsThemeBadgeInset;
			const auto badge = QRectF(
				previewRect.x() + previewRect.width() - badgeInset - size,
				previewRect.y() + badgeInset,
				size,
				size);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawEllipse(badge);
			const auto u = size / 13.;
			p.setPen(QPen(st::activeButtonFg->c, 1.8 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
			p.drawLine(
				QPointF(badge.x() + 3 * u, badge.y() + 7 * u),
				QPointF(badge.x() + 5 * u, badge.y() + 9 * u));
			p.drawLine(
				QPointF(badge.x() + 5 * u, badge.y() + 9 * u),
				QPointF(badge.x() + 10 * u, badge.y() + 4 * u));
		}

		p.setFont(selected ? st::semiboldFont : st::normalFont);
		p.setPen((selected && !festiveOnTop) ? st::windowActiveTextFg : st::windowFg);
		p.drawText(
			QRect(
				r.x(),
				r.y() + previewH + st::introPrefsThemeLabelSkip,
				r.width(),
				st::normalFont->height),
			Qt::AlignHCenter | Qt::AlignVCenter,
			item.label);
	}
}

void ThemeFamilyCards::mouseMoveEvent(QMouseEvent *e) {
	const auto over = tileAt(e->pos());
	if (_hover.current().value_or(-1) != over) {
		_hover.setOver(
			(over >= 0) ? std::make_optional(over) : std::nullopt,
			[=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	}
}

void ThemeFamilyCards::leaveEventHook(QEvent *) {
	_hover.clear([=] { update(); });
}

void ThemeFamilyCards::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = tileAt(e->pos());
		update();
	}
}

void ThemeFamilyCards::mouseReleaseEvent(QMouseEvent *e) {
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == tileAt(e->pos())) {
		selectTile(pressed);
	} else {
		update();
	}
}

void ThemeFamilyCards::keyPressEvent(QKeyEvent *e) {
	// A radio group: the arrows move the choice, within and across the
	// two families.
	const auto &items = ThemeItems();
	const auto chosen = ChosenBase();
	int cur = 0;
	for (int i = 0; i < 6; ++i) {
		if (items[i].kind == chosen) {
			cur = i;
			break;
		}
	}
	if (e->key() == Qt::Key_Right) {
		selectTile((cur + 1) % 6);
	} else if (e->key() == Qt::Key_Left) {
		selectTile((cur + 5) % 6);
	} else if (e->key() == Qt::Key_Down || e->key() == Qt::Key_Up) {
		selectTile((cur + 3) % 6);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void ThemeFamilyCards::focusInEvent(QFocusEvent *e) {
	RpWidget::focusInEvent(e);
	update();
}

void ThemeFamilyCards::focusOutEvent(QFocusEvent *e) {
	RpWidget::focusOutEvent(e);
	update();
}

} // namespace Window::Theme
