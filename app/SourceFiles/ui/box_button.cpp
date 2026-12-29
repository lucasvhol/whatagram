// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/box_button.h"

#include "ui/widgets/buttons.h"
#include "styles/palette.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"

#include <QtCore/QEvent>
#include <cmath>

namespace Ui::Whatagram {
namespace {

// Red enough for white words, in the light themes and the dark ones.
constexpr auto kRed = QColor(0xc9, 0x34, 0x3f);

[[nodiscard]] double Luminance(QColor color) {
	const auto linear = [](double c) {
		return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
	};
	return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

[[nodiscard]] double Contrast(QColor a, QColor b) {
	const auto first = Luminance(a);
	const auto second = Luminance(b);
	return (std::max(first, second) + 0.05) / (std::min(first, second) + 0.05);
}

// The box itself with some of its text color: the same step from every
// theme's box, where the palette's own "over" color may be none at all.
[[nodiscard]] QColor OnBox(double part) {
	return anim::color(st::boxBg->c, st::windowBoldFg->c, part);
}

[[nodiscard]] QColor ReadableRed(QColor on) {
	auto result = st::attentionButtonFg->c;
	for (auto part = 0.1; Contrast(result, on) < 4.5 && part < 1.; part += 0.1) {
		result = anim::color(st::attentionButtonFg->c, st::windowBoldFg->c, part);
	}
	return result;
}

struct Styles {
	Styles() {
		const auto prepare = [](style::RoundButton &st, style::owned_color &bg, style::owned_color &over, style::owned_color &ripple) {
			st = st::boxButton;
			st.textBg = bg.color();
			st.textBgOver = over.color();
			st.ripple.color = ripple.color();
		};
		main = st::boxButton;
		prepare(danger, red, redOver, redRipple);
		prepare(quiet, soft, softOver, softRipple);
		quiet.textFg = quiet.textFgOver = st::windowBoldFg;
		quietDanger = quiet;
		quietDanger.textFg = quietDanger.textFgOver = redText.color();
		danger.textFg = danger.textFgOver = white.color();
		refresh();
		// Before any button's own: they repaint with what is set here.
		style::PaletteChanged() | rpl::on_next([=] { refresh(); }, lifetime);
	}

	void refresh() {
		const auto bg = OnBox(.1);
		const auto over = OnBox(.16);
		soft.update(bg);
		softOver.update(over);
		softRipple.update(OnBox(.22));
		redText.update(ReadableRed(over));
	}

	style::owned_color red{ kRed };
	style::owned_color redOver{ kRed.darker(108) };
	style::owned_color redRipple{ kRed.darker(120) };
	style::owned_color white{ QColor(255, 255, 255) };
	style::owned_color soft{ QColor() };
	style::owned_color softOver{ QColor() };
	style::owned_color softRipple{ QColor() };
	style::owned_color redText{ QColor() };
	style::RoundButton main;
	style::RoundButton danger;
	style::RoundButton quiet;
	style::RoundButton quietDanger;
	rpl::lifetime lifetime;
};

class Button final : public Ui::RoundButton {
public:
	Button(QWidget *parent, const QString &text, BoxButton type)
	: RoundButton(parent, rpl::single(text), BoxButtonStyle(type)) {
		events() | rpl::filter([](not_null<QEvent*> e) {
			return e->type() == QEvent::EnabledChange;
		}) | rpl::on_next([=] { refresh(); }, lifetime());
		style::PaletteChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	}

protected:
	void onStateChanged(State was, StateChangeSource source) override {
		RoundButton::onStateChanged(was, source);
		refresh();
	}

private:
	void refresh() {
		const auto off = isDisabled() || !isEnabled();
		if (off || _off) {
			_off = off;
			setBrushOverride(off ? std::make_optional(QBrush(OnBox(.06))) : std::nullopt);
			setTextFgOverride(off ? std::make_optional(OnBox(.5)) : std::nullopt);
		}
	}

	bool _off = false;

};

} // namespace

const style::RoundButton &BoxButtonStyle(BoxButton type) {
	static const auto styles = std::make_unique<Styles>();
	switch (type) {
	case BoxButton::Main: return styles->main;
	case BoxButton::Danger: return styles->danger;
	case BoxButton::Quiet: return styles->quiet;
	case BoxButton::QuietDanger: return styles->quietDanger;
	}
	Unexpected("Type in BoxButtonStyle.");
}

object_ptr<Ui::RoundButton> MakeBoxButton(QWidget *parent, const QString &text, BoxButton type) {
	return object_ptr<Button>(parent, text, type);
}

int PlaceBoxButtons(
		int left,
		int top,
		int width,
		const std::vector<Ui::RoundButton*> &buttons,
		Ui::RoundButton *apart) {
	const auto y = top + st::boxButtonsSkip;
	// In a narrow window all of them give some of the room beside their
	// words, rather than cover each other.
	auto all = buttons;
	if (apart && !apart->isHidden()) {
		all.push_back(apart);
	}
	auto over = (int(all.size()) - 1) * st::boxButtonsGap - width;
	for (const auto button : all) {
		button->setFullWidth(0);
		over += button->width();
	}
	if (over > 0) {
		const auto less = (over + int(all.size()) - 1) / int(all.size());
		for (const auto button : all) {
			button->setFullWidth(std::max(button->width() - less, st::boxButton.height));
		}
	}
	auto right = left + width;
	for (const auto button : buttons) {
		right -= button->width();
		button->moveToLeft(right, y);
		right -= st::boxButtonsGap;
	}
	if (apart) {
		apart->moveToLeft(left, y);
	}
	return BoxButtonsHeight();
}

int BoxButtonsHeight() {
	return st::boxButtonsSkip + st::boxButton.height + st::boxButtonsBottom;
}

} // namespace Ui::Whatagram
