// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/effects/seasonal_effect.h"
#include "ui/qt_object_factory.h"
#include "ui/widgets/popup_menu.h"
#include "window/confirm_box.h"
#include "window/feedback.h"
#include "window/group_boxes.h"
#include "window/seasonal.h"
#include "window/theme.h"

#include <QtCore/QDate>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtGui/QCursor>

namespace Window {

void SettingsBox::buildSeasonalPage(not_null<SettingsPage*> raw) {
	addSeasonalSection(raw);
}

void SettingsBox::addSeasonalSection(not_null<SettingsPage*> raw) {
	const auto change = [=](Fn<void(SeasonalPrefs&)> edit, bool relayout) {
		auto prefs = CurrentSeasonalPrefs();
		edit(prefs);
		SetSeasonalPrefs(prefs);
		NotifySettingsChanged();
		if (relayout) {
			rebuild();
		} else {
			update();
		}
	};
	const auto mode = [] { return CurrentSeasonalPrefs().mode; };
	raw->addHeader(u"Activation mode"_q);
	raw->addRadio(u"Automatic"_q, [=] { return mode() == SeasonalMode::Automatic; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Automatic; }, true);
	});
	raw->addRadio(u"Custom"_q, [=] { return mode() == SeasonalMode::Custom; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Custom; }, true);
	});
	raw->addRadio(u"Disabled"_q, [=] { return mode() == SeasonalMode::Disabled; }, [=] {
		change([](SeasonalPrefs &p) { p.mode = SeasonalMode::Disabled; }, true);
	});
	if (mode() == SeasonalMode::Custom) {
		raw->addRow(&st::menuIconStar, u"Experience"_q, [] {
			return SeasonName(CurrentSeasonalPrefs().custom);
		}, [=] {
			_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
			const auto current = CurrentSeasonalPrefs().custom;
			for (const auto season : AllSeasons()) {
				_menu->addAction(
					SeasonName(season),
					[=] { change([=](SeasonalPrefs &p) { p.custom = season; }, false); },
					(season == current) ? &st::menuIconChecked : nullptr);
			}
			_menu->popup(QCursor::pos());
		});
	}
	raw->addDescription(
		u"Automatic activates Christmas (Dec 1\u201330), New Year (Dec 31\u2013Jan 1), Valentine's Day (Feb 14), Halloween (Oct 31), and your birthday. Your regular theme is restored automatically afterward."_q);

	if (mode() != SeasonalMode::Disabled) {
		const auto globallyAnimated = EffectiveAnimationsEnabled();
		raw->addDivider();
		raw->addHeader(u"Animations and effects"_q);
		raw->addToggle(&st::menuIconStar, u"Seasonal animations"_q, [=] {
			return globallyAnimated && CurrentSeasonalPrefs().animations;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.animations = on; }, false);
		}, globallyAnimated);
		raw->addToggle(&st::menuIconSettings, u"Effects on the whole menu"_q, [=] {
			return globallyAnimated && CurrentSeasonalPrefs().menuSnow;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.menuSnow = on; }, false);
		}, globallyAnimated);
		raw->addToggle(&st::menuIconChatBubble, u"Effects over the chat list"_q, [=] {
			return globallyAnimated && CurrentSeasonalPrefs().chatListEffects;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.chatListEffects = on; }, false);
		}, globallyAnimated);
		raw->addToggle(&st::menuIconChatBubble, u"Effects in conversations"_q, [=] {
			return globallyAnimated && CurrentSeasonalPrefs().chatEffects;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.chatEffects = on; }, false);
		}, globallyAnimated);

		// Snow, hearts, fireworks or moons: by the date, or also by the
		// festive theme in use (ResolveEffectSeason).
		raw->addDivider();
		raw->addHeader(u"When effects play"_q);
		raw->addDescription(
			u"Choose whether effects play only on holidays, or also whenever you use a festive theme."_q);
		const auto withThemes = [] { return CurrentSeasonalPrefs().effectsWithThemes; };
		raw->addRadio(u"Holidays only"_q, [=] { return !withThemes(); }, [=] {
			change([](SeasonalPrefs &p) { p.effectsWithThemes = false; }, false);
		});
		raw->addRadio(u"Holidays and festive themes"_q, withThemes, [=] {
			change([](SeasonalPrefs &p) { p.effectsWithThemes = true; }, false);
		});
		raw->setLastEntryId(u"seasonal.effects"_q);

		raw->addDivider();
		raw->addHeader(u"Icons and decorations"_q);
		raw->addToggle(&st::menuIconPalette, u"Seasonal themes"_q, [] {
			return CurrentSeasonalPrefs().seasonalThemes;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.seasonalThemes = on; }, false);
		});
		raw->addToggle(&st::menuIconPalette, u"Seasonal app icon"_q, [] {
			return CurrentSeasonalPrefs().icons;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.icons = on; }, false);
		});
		raw->addToggle(&st::menuIconStar, u"Festive menu icons"_q, [] {
			return CurrentSeasonalPrefs().festiveMenuIcons;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.festiveMenuIcons = on; }, false);
		});
		raw->addToggle(&st::menuIconSettings, u"Festive icons in Settings"_q, [] {
			return CurrentSeasonalPrefs().festiveSettingsIcons;
		}, [=](bool on) {
			change([=](SeasonalPrefs &p) { p.festiveSettingsIcons = on; }, false);
		});
		raw->addDescription(
			u"Picking another theme during a holiday temporarily turns off Seasonal themes. Festive icons adapt to your active theme."_q);
	}

	raw->addDivider();
	raw->addHeader(u"Birthday"_q);
	raw->addRow(&st::menuIconCalendar, u"Your birthday"_q, [] {
		const auto birthday = CurrentSeasonalPrefs().birthday;
		return birthday.isValid() ? QLocale().toString(birthday, u"d MMMM"_q) : u"Not set"_q;
	}, [=] {
		const auto birthday = CurrentSeasonalPrefs().birthday;
		Ui::CreateChild<InputBox>(
			this,
			u"Your birthday"_q,
			u"Day/month, like 14/03 (empty to remove)"_q,
			birthday.isValid() ? birthday.toString(u"dd/MM"_q) : QString(),
			u"Save"_q,
			[=](QString text) {
				text = text.trimmed();
				auto date = QDate();
				if (!text.isEmpty()) {
					const auto parts = text.split(QRegularExpression(uR"([/.\-\s]+)"_q), Qt::SkipEmptyParts);
					if (parts.size() >= 2) {
						date = QDate(2000, parts[1].toInt(), parts[0].toInt());
					}
					if (!date.isValid()) {
						ShowFeedbackToast(this, u"That isn't a day and month, like 14/03."_q, FeedbackCategory::Action, FeedbackSeverity::Warning);
						return;
					}
				}
				change([=](SeasonalPrefs &p) { p.birthday = date; }, false);
			});
	});
	raw->setLastEntryId(u"seasonal.birthday"_q);

	const auto preview = Ui::CreateChild<Ui::SeasonalPreview>(raw.get());

	// How each celebration's effect moves; a pick plays in the preview.
	if (mode() != SeasonalMode::Disabled) {
		raw->addDivider();
		raw->addHeader(u"Effect styles"_q);
		raw->setLastEntryId(u"seasonal.styles"_q); // a search lands on the header
		raw->addDescription(
			u"Choose how each celebration's effect moves. Picking a style plays it in the preview below."_q);
		for (const auto season : AllSeasons()) {
			if (EffectStyles(season).size() < 2) {
				continue;
			}
			raw->addRow(nullptr, SeasonName(season), [=] {
				return EffectStyleName(season, StyleFor(CurrentSeasonalPrefs(), season));
			}, [=] {
				_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
				const auto current = StyleFor(CurrentSeasonalPrefs(), season);
				for (const auto style : EffectStyles(season)) {
					_menu->addAction(EffectStyleName(season, style), [=] {
						change([=](SeasonalPrefs &p) { p.styles[season] = style; }, false);
						if (EffectiveAnimationsEnabled()) {
							preview->play(season);
						}
					}, (style == current) ? &st::menuIconChecked : nullptr);
				}
				_menu->popup(QCursor::pos());
			});
		}
	}

	raw->addDivider();
	raw->addHeader(u"Preview"_q);
	raw->addWidgets({ preview });
	raw->addButton(&st::menuIconGift, u"Preview"_q, [=] {
		if (!EffectiveAnimationsEnabled()) {
			ShowFeedbackToast(this, u"Animations are off (Battery and animations), so seasonal effects don't play."_q);
			return;
		}
		// What plays now; else the festive theme in use, so its effect
		// can be seen before choosing it; else the chosen experience.
		const auto prefs = CurrentSeasonalPrefs();
		const auto now = Theme::CurrentEffectSeason();
		const auto theme = Theme::FestiveSeason(Theme::Current());
		preview->play((now != Season::None)
			? now
			: (theme != Season::None)
			? theme
			: prefs.custom);
	});
}

} // namespace Window
