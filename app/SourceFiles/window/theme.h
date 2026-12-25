// SPDX-License-Identifier: GPL-3.0-or-later
//
// Day / night themes. The night palette is tdesktop's own night theme
// (vendored colors, see third_party/Resources/PROVENANCE.md), applied to
// lib_ui's palette the way tdesktop's Window::Theme applies a theme file.
#pragma once

#include "ui/box_chrome.h"
#include "ui/rp_widget.h"
#include "window/seasonal.h"

#include <QtCore/QDate>
#include <QtCore/QRect>
#include <QtCore/QString>
#include <QtGui/QColor>

#include <array>
#include <optional>

class QPainter;
class QSettings;

namespace Window::Theme {

enum class Kind {
	Day,          // Ocean Day
	Night,        // Ocean Night (tdesktop's night theme)
	Green,        // Forest Night (WhatsApp Web dark palette)
	WhatsAppDark, // Forest Dusk (Whatagram dark green variation, default)
	WhatsAppLight,// Forest Day (WhatsApp Web light palette)
	OceanDusk,    // Ocean Dusk (slate-blue dusk)
	Christmas,    // Christmas (Forest Dusk with red, gold and pine)
	Valentine,    // Valentine (deep wine, rose and pink)
	Halloween,    // Halloween (night purple and pumpkin orange)
	NewYear,      // New Year (midnight navy, indigo and gold)
};

[[nodiscard]] Kind Current();

// The "Forwarded" line's color in a bubble: each theme's accent, muted
// (msgIn/OutForwardedFg and their Selected states, kept here because the
// palette's tokens come from lib_ui).
struct ForwardedColors {
	QColor in;
	QColor out;
	QColor inSelected; // over msgInBgSelected
	QColor outSelected; // over msgOutBgSelected
};
[[nodiscard]] ForwardedColors ForwardedColorsFor(Kind kind);
// Derived from the palette's service colors, for a palette with no
// forwarding colors of its own: muted toward the message text.
[[nodiscard]] ForwardedColors DerivedForwardedColors(
	QColor inService,
	QColor outService,
	QColor inText,
	QColor outText);
// The current theme's, resolved once when the palette changes.
[[nodiscard]] const QColor &ForwardedFg(bool out, bool selected);

// The settings search field's surface (settingsSearchBg, ...Over,
// ...Active and its border), raised a little from the settings panel
// (boxBg) toward its text, with a trace of the theme's accent.
struct SettingsSearchColors {
	QColor bg;
	QColor bgOver;
	QColor bgActive;
	QColor border; // when not focused
	QColor borderActive;
};
[[nodiscard]] SettingsSearchColors DeriveSettingsSearchColors(
	QColor panel,
	QColor text,
	QColor accent);
// The current theme's, resolved once when the palette changes.
[[nodiscard]] const SettingsSearchColors &SettingsSearch();
// Applies and remembers the choice; repaints every window.
void SetCurrent(Kind kind);

// True for Forest Day, Forest Dusk, and Forest Night.
[[nodiscard]] bool IsForest();
// Night or Green.
[[nodiscard]] bool NightMode();
// Day, or back to the last dark theme.
void SetNightMode(bool night);
// At startup, before the first window shows.
[[nodiscard]] std::optional<bool> SystemPrefersDark();
void ApplyFirstRunDefaults(QSettings &settings, std::optional<bool> systemPrefersDark);
void ApplyFirstRunDefaults();
void ApplySaved();
[[nodiscard]] Kind ChosenBase();
void RefreshAppearance();
// Christmas, New Year, Valentine or Halloween.
[[nodiscard]] bool IsFestive(Kind kind);
// The festive theme standing in for the chosen one while its season is on
// and the seasonal option asks for it (the choice is kept); none otherwise.
[[nodiscard]] std::optional<Kind> SeasonalKind();
[[nodiscard]] std::optional<Kind> SeasonalKindForDate(QDate date);
[[nodiscard]] Kind EffectiveForDate(QDate date);
// The season a festive theme belongs to (Christmas, New Year, Valentine,
// Halloween); None for the six regular themes.
[[nodiscard]] Season FestiveSeason(Kind kind);
// The festive menu icon pack for now: ResolveMenuIconPack with the theme in
// use (a festive one chosen by hand, or standing in for the season). The
// pack only picks artwork; colors stay the palette's.
[[nodiscard]] MenuIconPack CurrentMenuIconPack();
// The same for the Settings column.
[[nodiscard]] MenuIconPack CurrentSettingsIconPack();
// The season whose effect plays now: ResolveEffectSeason with the theme in
// use, so a festive theme brings its effect when the option asks for it.
[[nodiscard]] Season CurrentEffectSeason();
// Follows the season (started once, after the seasonal watcher).
void StartSeasonalTheme();

// The chat area's plain color for WhatsApp's themes (none for the others,
// which draw their own gradient).
[[nodiscard]] std::optional<QColor> ChatBackground();
// WCAG 2.1 contrast ratio between two opaque colors (1.0..21.0).
[[nodiscard]] double ContrastRatio(QColor a, QColor b);

// Miniature Telegram-style chat preview for theme selection tiles.
void PaintThemePreview(QPainter &p, QRect r, Kind kind);
[[nodiscard]] QString ThemeName(Kind kind);

// Interactive 2-family (Forest / Ocean) miniature theme selector.
class ThemeFamilyCards final : public Ui::RpWidget {
public:
	struct Item {
		Kind kind;
		QString family;
		QString label;
	};

	explicit ThemeFamilyCards(QWidget *parent);

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;

private:
	[[nodiscard]] int computeHeight(int totalW) const;
	struct Tiles {
		bool oneRow = false;
		int width = 0;
		int previewHeight = 0;
		int height = 0; // with its label
	};
	[[nodiscard]] Tiles tiles(int totalW) const;
	[[nodiscard]] std::array<QRect, 6> tileRects() const;
	[[nodiscard]] int tileAt(QPoint pos) const;
	void selectTile(int index);

	Ui::Whatagram::HoverAnimator<int> _hover;
	int _pressed = -1;
};

} // namespace Window::Theme
