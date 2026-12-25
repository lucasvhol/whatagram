// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/effects/animations.h"
#include "ui/helpers.h"
#include "ui/rp_widget.h"
#include "ui/style/style_core_icon.h"

#include <QtCore/QMargins>
#include <QtCore/QPointer>
#include <QtCore/QRect>
#include <QtCore/QRectF>
#include <QtCore/QSize>
#include <QtCore/QString>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

class QPainter;

namespace Ui {
class RippleAnimation;
} // namespace Ui

namespace Window {

[[nodiscard]] QMargins ToggleOverhang();
[[nodiscard]] QSize ToggleOuterSize();
void PaintToggle(QPainter &p, QRectF track, double on);

namespace SettingsInternal {

[[nodiscard]] bool TelegramLook();
[[nodiscard]] int SettingsPanelWidth();
[[nodiscard]] int SettingsRowHeight();
[[nodiscard]] int SettingsCoverHeight();
[[nodiscard]] crl::time ToggleDuration();

} // namespace SettingsInternal

class SettingsFooterWidget final : public Ui::RpWidget {
public:
	explicit SettingsFooterWidget(QWidget *parent);

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	Ui::Whatagram::FooterLink _hover = Ui::Whatagram::FooterLink::None;
};

// One settings page: a cover, section headers, icon rows (tdesktop's
// Settings buttons, with a ripple) and rows of option widgets.
class SettingsPage final : public Ui::RpWidget {
public:
	explicit SettingsPage(QWidget *parent);

	void addCover(Fn<Bridge::Profile()> profile, Fn<QByteArray()> picture, Fn<void()> click);
	// The wide window's left column: a small cover, and one rounded row per
	// section, the open one marked. With `where` the row is a search result
	// (what the setting is called, and under it where it is).
	void addNavigationCover(Fn<Bridge::Profile()> profile, Fn<QByteArray()> picture, Fn<void()> click);
	void addNavigation(const style::icon *icon, const QString &text, Fn<bool()> selected, Fn<void()> click, const QString &where = QString());
	// A thin line between groups of sections.
	void addNavigationLine();
	void addHeader(const QString &text);
	void addRow(const style::icon *icon, const QString &text, Fn<QString()> value, Fn<void()> click);
	// A row whose icon is drawn by `paintIcon` in the icons' box (the app's
	// own icon), its title in bold: About Whatagram.
	void addFeaturedRow(Fn<void(QPainter&, QRect)> paintIcon, const QString &text, Fn<QString()> value, Fn<void()> click);
	// Widgets created with this page as their parent, side by side.
	void addWidgets(std::vector<QWidget*> widgets, int columnWidth = 0, int indent = 0);
	// One widget as wide as the page's text (its height stays).
	void addStretched(QWidget *widget);
	void addDivider();
	// tdesktop's settings rows: the whole row toggles a switch on its right.
	void addToggle(const style::icon *icon, const QString &text, Fn<bool()> value, Fn<void(bool)> set, bool enabled = true);
	// One of several choices: a radio circle on the left.
	void addRadio(const QString &text, Fn<bool()> checked, Fn<void()> choose);
	// An action in the accent color ("Choose from file").
	void addButton(const style::icon *icon, const QString &text, Fn<void()> click, bool attention = false);
	// Gray explanation under a group of rows.
	void addDescription(const QString &text);
	// tdesktop's discrete slider (interface scale).
	void addSlider(std::vector<int> values, Fn<int()> current, Fn<void(int)> set, bool percent = true);
	// tdesktop's notification position: a screen with its four corners.
	void addCorners(Fn<int()> current, Fn<void(int)> set);
	struct Tile {
		QString label;
		Fn<void(QPainter&, QRect)> paint;
		Fn<bool()> selected;
		Fn<void()> choose;
	};
	// Previews to pick from (chat backgrounds).
	void addTiles(std::vector<Tile> tiles);
	void addFooter(const QString &text);
	void relayout();

	void setLastEntryId(const QString &id);
	// Festive artwork (a FestiveSettingsIconResource) in the icon's place.
	void setLastFestiveIcon(const QString &resource);
	[[nodiscard]] std::optional<QRect> entryRectById(const QString &id) const;
	void highlightId(const QString &id);

	void setRevealCallback(Fn<void(int top, int bottom)> callback);
	bool handleKeyPress(QKeyEvent *e);
	void clearKeyboardFocus();

	[[nodiscard]] int entryCount() const { return int(_entries.size()); }
	[[nodiscard]] int focusedIndex() const { return _focused; }

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;

private:
	enum class Type {
		Cover,
		Header,
		Row,
		Widgets,
		Divider,
		Footer,
		Toggle,
		Radio,
		Button,
		Description,
		Slider,
		Tiles,
		Corners,
	};
	struct Entry {
		Type type = Type::Row;
		QString id;
		QString text;
		const style::icon *icon = nullptr;
		QString festiveIcon;
		Fn<void(QPainter&, QRect)> paintIcon;
		bool bold = false;
		bool navigation = false;
		bool stretched = false;
		QString where;
		Fn<QString()> value;
		Fn<void()> click;
		std::vector<QPointer<QWidget>> widgets;
		int columnWidth = 0;
		int indent = 0;
		int top = 0;
		int height = 0;
		Fn<bool()> checked;
		Fn<void(bool)> toggled;
		bool enabled = true;
		bool attention = false; // a destructive action, in red
		std::shared_ptr<Ui::Animations::Simple> animation;
		std::vector<int> values;
		Fn<int()> sliderValue;
		Fn<void(int)> sliderSet;
		std::vector<Tile> tiles;
	};
	struct Grid {
		int cols = 1;
		int size = 0;
		float64 step = 0.;
	};

	[[nodiscard]] QRect sliderTrack(const Entry &entry) const;
	[[nodiscard]] int sliderAt(QPoint point) const;
	void slideTo(int index, int x, bool animated = false);
	void paintSlider(QPainter &p, const Entry &entry);
	[[nodiscard]] QRect screenRect(const Entry &entry) const;
	[[nodiscard]] QRect cornerRect(const Entry &entry, int corner) const;
	[[nodiscard]] std::pair<int, int> cornerAt(QPoint point) const;
	void paintCorners(QPainter &p, const Entry &entry);
	[[nodiscard]] static Grid TileGrid(int count, int width);
	[[nodiscard]] QRect tileRect(const Entry &entry, int k) const;
	[[nodiscard]] std::pair<int, int> tileAt(QPoint point) const;
	void paintTiles(QPainter &p, const Entry &entry);
	[[nodiscard]] int entryAt(QPoint point) const;
	// What a row's hover, ripple and mark cover.
	[[nodiscard]] QRect rowSurface(const Entry &entry) const;
	void paintNavigation(QPainter &p, const Entry &entry);
	[[nodiscard]] bool isInteractive(int index) const;
	[[nodiscard]] QString tooltipAt(int index) const;
	void stepSlider(int index, int delta);
	void activateEntry(int index);

	std::vector<Entry> _entries;
	Fn<Bridge::Profile()> _profile;
	Fn<QByteArray()> _coverPicture;
	Fn<void(int top, int bottom)> _revealCallback;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	Ui::Whatagram::HoverAnimator<int> _hover;
	Ui::Animations::Simple _cornerAnim;
	Ui::Animations::Simple _highlightAnim;
	QString _highlightId;
	int _cornerFrom = -1;
	int _rippleIndex = -1;
	int _over = -1;
	int _focused = -1;
	int _pressed = -1;
	int _sliding = -1;
	std::pair<int, int> _pressedTile = { -1, -1 };
};

} // namespace Window
