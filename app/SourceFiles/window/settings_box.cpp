// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"
#include "window/sound.h"

#include "ui/fade.h"
#include "core/application.h"
#include "window/theme.h"
#include "window/tray.h"
#include "window/background.h"
#include "window/auto_download.h"
#include "window/link_preview.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/qt_object_factory.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QProcess>
#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

constexpr auto kScales = std::array{ 100, 125, 150, 175, 200 };
constexpr auto kSlideDuration = crl::time(240);

rpl::event_stream<> &Changes() {
	static auto result = rpl::event_stream<>();
	return result;
}

void SetBool(const QString &key, bool value) {
	auto settings = Settings();
	settings.setValue(key, value);
	Changes().fire({});
}

void RepaintAll() {
	for (const auto widget : QApplication::allWidgets()) {
		widget->update();
	}
}

} // namespace

void PaintToggle(QPainter &p, QRectF track, double on) {
	auto hq = PainterHighQualityEnabler(p);
	auto color = anim::color(st::windowSubTextFg, st::windowActiveTextFg, on);
	color.setAlphaF(0.45);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	p.drawRoundedRect(track, track.height() / 2., track.height() / 2.);
	const auto knob = 20.;
	const auto x = track.x() - 2 + (track.width() - knob + 4) * on;
	p.setBrush(anim::color(st::windowBg, st::windowActiveTextFg, on));
	p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 1.5));
	p.drawEllipse(QRectF(x, track.center().y() - knob / 2., knob, knob));
}

QString PrivacyValueName(const QString &value) {
	if (value == u"all"_q) return u"Everybody"_q;
	if (value == u"contacts"_q) return u"My Contacts"_q;
	if (value == u"contact_blacklist"_q) return u"My Contacts Except\u2026"_q;
	if (value == u"none"_q) return u"Nobody"_q;
	if (value == u"match_last_seen"_q) return u"Same as Last Seen"_q;
	return value;
}

bool NotificationPreview() {
	return Settings().value(u"notifications/preview"_q, true).toBool();
}

int SavedScale() {
	return Settings().value(u"ui/scale"_q, 0).toInt();
}

bool SendWithEnter() {
	return Settings().value(u"chats/send_enter"_q, true).toBool();
}

bool SendTypingStatus() {
	return Settings().value(u"chats/send_typing"_q, true).toBool();
}

QString MessageSound() {
	return Settings().value(u"notifications/message_sound"_q, u"telegram"_q).toString();
}

QString MentionSound() {
	return Settings().value(u"notifications/mention_sound"_q, u"pidgin-alert"_q).toString();
}

bool GroupSounds() {
	return Settings().value(u"notifications/group_sounds"_q, true).toBool();
}

bool NotificationSound() {
	return Settings().value(u"notifications/sound"_q, true).toBool();
}

rpl::producer<> SettingsChanges() {
	return Changes().events();
}

ArchivePlace ArchiveDisplay() {
	const auto value = Settings().value(u"dialogs/archive"_q, 0).toInt();
	return (value == 1) ? ArchivePlace::Collapsed
		: (value == 2) ? ArchivePlace::MainMenu
		: (value == 3) ? ArchivePlace::TopButton
		: ArchivePlace::List;
}

int SavedDialogsWidth() {
	return Settings().value(u"ui/dialogs_width"_q, 0).toInt();
}

void SaveDialogsWidth(int width) {
	auto settings = Settings();
	settings.setValue(u"ui/dialogs_width"_q, width);
}

bool MessagesOnLeft() {
	return Settings().value(u"chats/all_left"_q, false).toBool();
}

void SetArchiveDisplay(ArchivePlace place) {
	auto settings = Settings();
	settings.setValue(u"dialogs/archive"_q, int(place));
	Changes().fire({});
}

// One settings page: a cover, section headers, icon rows (tdesktop's
// Settings buttons, with a ripple) and rows of option widgets.
class SettingsPage final : public Ui::RpWidget {
public:
	explicit SettingsPage(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
	}

	void addCover(Fn<Bridge::Profile()> profile, Fn<void()> click) {
		_entries.push_back({ .type = Type::Cover, .click = std::move(click) });
		_profile = std::move(profile);
	}
	void addHeader(const QString &text) {
		_entries.push_back({ .type = Type::Header, .text = text });
	}
	void addRow(const style::icon *icon, const QString &text, Fn<QString()> value, Fn<void()> click) {
		_entries.push_back({
			.type = Type::Row,
			.text = text,
			.icon = icon,
			.value = std::move(value),
			.click = std::move(click),
		});
	}
	// Widgets created with this page as their parent, side by side.
	void addWidgets(std::vector<QWidget*> widgets, int columnWidth = 0, int indent = 0) {
		auto entry = Entry{ .type = Type::Widgets, .columnWidth = columnWidth, .indent = indent };
		for (const auto widget : widgets) {
			entry.widgets.push_back(widget);
			widget->show();
		}
		_entries.push_back(std::move(entry));
	}
	void addDivider() {
		_entries.push_back({ .type = Type::Divider });
	}
	// tdesktop's settings rows: the whole row toggles a switch on its right.
	void addToggle(const style::icon *icon, const QString &text, Fn<bool()> value, Fn<void(bool)> set, bool enabled = true) {
		auto entry = Entry{
			.type = Type::Toggle,
			.text = text,
			.icon = icon,
			.checked = std::move(value),
			.toggled = std::move(set),
			.enabled = enabled,
		};
		entry.animation = std::make_shared<Ui::Animations::Simple>();
		_entries.push_back(std::move(entry));
	}
	// One of several choices: a radio circle on the left.
	void addRadio(const QString &text, Fn<bool()> checked, Fn<void()> choose) {
		auto entry = Entry{ .type = Type::Radio, .text = text, .click = std::move(choose), .checked = std::move(checked) };
		entry.animation = std::make_shared<Ui::Animations::Simple>();
		_entries.push_back(std::move(entry));
	}
	// An action in the accent color ("Choose from file").
	void addButton(const style::icon *icon, const QString &text, Fn<void()> click) {
		_entries.push_back({ .type = Type::Button, .text = text, .icon = icon, .click = std::move(click) });
	}
	// Gray explanation under a group of rows.
	void addDescription(const QString &text) {
		_entries.push_back({ .type = Type::Description, .text = text });
	}
	// tdesktop's discrete slider (interface scale).
	void addSlider(std::vector<int> values, Fn<int()> current, Fn<void(int)> set) {
		_entries.push_back({
			.type = Type::Slider,
			.values = std::move(values),
			.sliderValue = std::move(current),
			.sliderSet = std::move(set),
		});
	}
	struct Tile {
		QString label;
		Fn<void(QPainter&, QRect)> paint;
		Fn<bool()> selected;
		Fn<void()> choose;
	};
	// Previews to pick from (chat backgrounds).
	void addTiles(std::vector<Tile> tiles) {
		_entries.push_back({ .type = Type::Tiles, .tiles = std::move(tiles) });
	}
	void addFooter(const QString &text) {
		_entries.push_back({ .type = Type::Footer, .text = text });
	}
	void relayout() {
		resizeToWidth(width());
		update();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		const auto &padding = st::settingsPadding;
		auto y = 0;
		for (auto &entry : _entries) {
			entry.top = y;
			switch (entry.type) {
			case Type::Cover: entry.height = st::settingsCoverHeight; break;
			case Type::Header: entry.height = st::settingsSectionHeight + 4; break;
			case Type::Row: entry.height = st::settingsRowHeight; break;
			case Type::Divider: entry.height = st::infoDividerHeight + 2 * 6; break;
			case Type::Footer: entry.height = 44; break;
			case Type::Toggle:
			case Type::Radio:
			case Type::Button: entry.height = st::settingsRowHeight; break;
			case Type::Description: {
				const auto w = newWidth - padding.left() - padding.right();
				entry.height = QFontMetrics(st::normalFont->f).boundingRect(
					QRect(0, 0, std::max(w, 1), 10000),
					Qt::TextWordWrap,
					entry.text).height() + 8 + 14;
			} break;
			case Type::Slider: entry.height = st::settingsSliderHeight; break;
			case Type::Tiles: entry.height = st::settingsTileSize + 34; break;
			case Type::Widgets: {
				auto x = padding.left() + entry.indent;
				auto height = 0;
				for (const auto &widget : entry.widgets) {
					if (!widget || widget->isHidden()) {
						continue;
					}
					const auto rp = static_cast<Ui::RpWidget*>(widget.data());
					if (const auto checkbox = dynamic_cast<Ui::Checkbox*>(widget.data()); checkbox && !entry.columnWidth) {
						checkbox->resizeToNaturalWidth(newWidth - padding.left() - padding.right());
					}
					const auto margins = rp->getMargins();
					rp->moveToLeft(x, y + 4, newWidth); // margins are its own
					height = std::max(height, rp->heightNoMargins());
					x += entry.columnWidth ? entry.columnWidth : (rp->width() - margins.left() - margins.right() + 16);
				}
				entry.height = height ? (height + 14) : 0;
			} break;
			}
			y += entry.height;
		}
		return y + 6;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		const auto &padding = st::settingsPadding;
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			const auto rect = QRect(0, entry.top, width(), entry.height);
			if (!rect.intersects(e->rect())) {
				continue;
			}
			const auto clickable = (entry.type == Type::Row)
				|| (entry.type == Type::Cover)
				|| (entry.type == Type::Radio)
				|| (entry.type == Type::Button)
				|| (entry.type == Type::Toggle && entry.enabled);
			if (clickable && i == _over) {
				p.fillRect(rect, st::windowBgOver);
			}
			if (clickable && _ripple && i == _rippleIndex) {
				_ripple->paint(p, 0, entry.top, width());
				if (_ripple->empty()) {
					_ripple.reset();
				}
			}
			switch (entry.type) {
			case Type::Cover: {
				const auto profile = _profile ? _profile() : Bridge::Profile();
				const auto size = st::settingsCoverPhoto;
				const auto top = entry.top + (entry.height - size) / 2;
				Ui::Telezap::PaintInitialsUserpic(
					p,
					padding.left(),
					top,
					size,
					profile.jid.isEmpty() ? u"me"_q : profile.jid,
					profile.name);
				const auto left = padding.left() + size + 18;
				const auto available = width() - left - padding.right();
				p.setFont(st::infoNameFont);
				p.setPen(st::windowBoldFg);
				const auto name = profile.name.isEmpty() ? u"My profile"_q : profile.name;
				p.drawText(left, top + size / 2 - 4, st::infoNameFont->elided(name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				const auto phone = profile.jid.isEmpty() ? QString() : Ui::Telezap::FallbackTitle(profile.jid);
				p.drawText(left, top + size / 2 + 4 + st::normalFont->ascent, phone);
			} break;
			case Type::Header:
				p.setFont(st::semiboldFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(
					padding.left(),
					entry.top + entry.height - 6 - st::semiboldFont->descent,
					entry.text);
				break;
			case Type::Row: {
				if (entry.icon) {
					entry.icon->paint(
						p,
						padding.left() - 2,
						entry.top + (entry.height - entry.icon->height()) / 2,
						width());
				}
				const auto left = padding.left() + (entry.icon ? st::settingsRowTextLeft : 0);
				const auto value = entry.value ? entry.value() : QString();
				const auto valueWidth = st::normalFont->width(value);
				p.setFont(st::normalFont);
				p.setPen(st::windowActiveTextFg);
				const auto baseline = entry.top + (entry.height - st::normalFont->height) / 2 + st::normalFont->ascent;
				p.drawText(width() - padding.right() - valueWidth, baseline, value);
				p.setPen(st::windowBoldFg);
				p.setFont(st::settingsRowFont);
				p.drawText(
					left,
					entry.top + (entry.height - st::settingsRowFont->height) / 2 + st::settingsRowFont->ascent,
					st::settingsRowFont->elided(entry.text, width() - left - padding.right() - valueWidth - 12));
			} break;
			case Type::Divider:
				p.fillRect(0, entry.top + 6, width(), st::infoDividerHeight, st::boxDividerBg);
				break;
			case Type::Toggle: {
				const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
				auto left = padding.left();
				if (entry.icon) {
					entry.icon->paint(p, padding.left() - 2, entry.top + (entry.height - entry.icon->height()) / 2, width());
					left += st::settingsRowTextLeft;
				}
				p.setOpacity(entry.enabled ? 1. : 0.5);
				p.setFont(st::settingsRowFont);
				p.setPen(st::windowBoldFg);
				const auto switchLeft = width() - padding.right() - st::settingsToggleWidth;
				p.drawText(
					QRect(left, entry.top, switchLeft - 12 - left, entry.height),
					Qt::AlignVCenter | Qt::AlignLeft,
					st::settingsRowFont->elided(entry.text, switchLeft - 12 - left));
				PaintToggle(p, QRectF(switchLeft, entry.top + (entry.height - 14) / 2., st::settingsToggleWidth, 14), on);
				p.setOpacity(1.);
			} break;
			case Type::Radio: {
				const auto on = entry.animation->value(entry.checked() ? 1. : 0.);
				auto hq = PainterHighQualityEnabler(p);
				const auto r = 9.;
				const auto c = QPointF(padding.left() + r, entry.top + entry.height / 2.);
				p.setPen(QPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, on), 2.));
				p.setBrush(Qt::NoBrush);
				p.drawEllipse(c, r, r);
				if (on > 0.) {
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowActiveTextFg);
					p.drawEllipse(c, 5. * on, 5. * on);
				}
				p.setFont(st::settingsRowFont);
				p.setPen(st::windowBoldFg);
				p.drawText(
					QRect(padding.left() + 2 * int(r) + 16, entry.top, width(), entry.height),
					Qt::AlignVCenter | Qt::AlignLeft,
					entry.text);
			} break;
			case Type::Button: {
				auto left = padding.left();
				if (entry.icon) {
					entry.icon->paint(p, padding.left() - 2, entry.top + (entry.height - entry.icon->height()) / 2, width());
					left += st::settingsRowTextLeft;
				}
				p.setFont(st::settingsRowFont);
				p.setPen(st::windowActiveTextFg);
				p.drawText(QRect(left, entry.top, width(), entry.height), Qt::AlignVCenter | Qt::AlignLeft, entry.text);
			} break;
			case Type::Description: {
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(padding.left(), entry.top + 8, width() - padding.left() - padding.right(), entry.height - 8),
					Qt::TextWordWrap,
					entry.text);
			} break;
			case Type::Slider: paintSlider(p, entry); break;
			case Type::Tiles: paintTiles(p, entry); break;
			case Type::Footer:
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(rect, Qt::AlignCenter, entry.text);
				break;
			case Type::Widgets:
				break;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		if (_sliding >= 0) {
			slideTo(_sliding, e->pos().x());
			return;
		}
		if (tileAt(e->pos()).first >= 0) {
			setCursor(style::cur_pointer);
			if (_over != -1) {
				_over = -1;
				update();
			}
			return;
		}
		if (sliderAt(e->pos()) >= 0) {
			setCursor(style::cur_pointer);
			return;
		}
		const auto over = entryAt(e->pos());
		if (_over != over) {
			_over = over;
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		update();
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (const auto slider = sliderAt(e->pos()); slider >= 0) {
			_sliding = slider;
			slideTo(slider, e->pos().x());
			return;
		}
		if (const auto [entry, tile] = tileAt(e->pos()); entry >= 0) {
			_pressedTile = { entry, tile };
			return;
		}
		const auto index = entryAt(e->pos());
		if (index < 0) {
			return;
		}
		const auto &entry = _entries[index];
		_rippleIndex = index;
		_ripple = std::make_unique<Ui::RippleAnimation>(
			st::defaultRippleAnimation,
			Ui::RippleAnimation::RectMask(QSize(width(), entry.height)),
			[=] { update(); });
		_ripple->add(e->pos() - QPoint(0, entry.top));
		_pressed = index;
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (std::exchange(_sliding, -1) >= 0) {
			return;
		}
		if (const auto pressed = std::exchange(_pressedTile, { -1, -1 }); pressed.first >= 0) {
			if (tileAt(e->pos()) == pressed) {
				const auto choose = _entries[pressed.first].tiles[pressed.second].choose;
				const auto weak = QPointer<SettingsPage>(this);
				QTimer::singleShot(0, this, [=] {
					choose();
					if (weak) {
						weak->update();
					}
				});
			}
			return;
		}
		if (_ripple) {
			_ripple->lastStop();
		}
		const auto pressed = std::exchange(_pressed, -1);
		if (pressed >= 0 && pressed == entryAt(e->pos())) {
			auto &entry = _entries[pressed];
			if (entry.type == Type::Toggle) {
				const auto on = !entry.checked();
				entry.animation->start([=] { update(); }, on ? 0. : 1., on ? 1. : 0., 150);
				entry.toggled(on);
				return;
			} else if (entry.type == Type::Radio) {
				// Only its own group: the radios next to it.
				const auto fade = [&](int i) {
					auto &other = _entries[i];
					if (other.checked()) {
						other.animation->start([=] { update(); }, 1., 0., 150);
					}
				};
				for (auto i = pressed - 1; i >= 0 && _entries[i].type == Type::Radio; --i) {
					fade(i);
				}
				for (auto i = pressed + 1; i < int(_entries.size()) && _entries[i].type == Type::Radio; ++i) {
					fade(i);
				}
				entry.animation->start([=] { update(); }, 0., 1., 150);
			}
			// After the release finishes: the callback may replace us.
			const auto click = entry.click;
			if (click) {
				// The click may replace this page (a sub-page): touch
				// nothing of it afterwards.
				const auto weak = QPointer<SettingsPage>(this);
				QTimer::singleShot(0, this, [=] {
					click();
					if (weak) {
						weak->update();
					}
				});
			}
		}
	}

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
	};
	struct Entry {
		Type type = Type::Row;
		QString text;
		const style::icon *icon = nullptr;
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
		std::shared_ptr<Ui::Animations::Simple> animation;
		std::vector<int> values;
		Fn<int()> sliderValue;
		Fn<void(int)> sliderSet;
		std::vector<Tile> tiles;
	};

	[[nodiscard]] QRect sliderTrack(const Entry &entry) const {
		const auto &padding = st::settingsPadding;
		return QRect(padding.left() + 6, entry.top + st::settingsSliderHeight - 22, width() - padding.left() - padding.right() - 12, 4);
	}
	[[nodiscard]] int sliderAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			if (entry.type == Type::Slider
				&& sliderTrack(entry).adjusted(-10, -14, 10, 14).contains(point)) {
				return i;
			}
		}
		return -1;
	}
	void slideTo(int index, int x) {
		const auto &entry = _entries[index];
		const auto track = sliderTrack(entry);
		const auto count = int(entry.values.size());
		if (count < 2) {
			return;
		}
		const auto step = track.width() / double(count - 1);
		const auto k = std::clamp(int(std::round((x - track.x()) / step)), 0, count - 1);
		if (entry.sliderValue() != entry.values[k]) {
			entry.sliderSet(entry.values[k]);
			update();
		}
	}
	void paintSlider(QPainter &p, const Entry &entry) {
		const auto track = sliderTrack(entry);
		const auto count = int(entry.values.size());
		const auto current = entry.sliderValue();
		auto index = 0;
		for (auto k = 0; k != count; ++k) {
			if (entry.values[k] == current) {
				index = k;
			}
		}
		const auto step = (count > 1) ? track.width() / double(count - 1) : 0.;
		const auto x = track.x() + step * index;
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(track, 2, 2);
		p.setBrush(st::windowActiveTextFg);
		p.drawRoundedRect(QRectF(track.x(), track.y(), x - track.x(), track.height()), 2, 2);
		p.setFont(st::normalFont);
		for (auto k = 0; k != count; ++k) {
			const auto cx = track.x() + step * k;
			p.setPen(Qt::NoPen);
			p.setBrush(k <= index ? st::windowActiveTextFg : st::windowBgOver);
			p.drawEllipse(QPointF(cx, track.center().y() + 0.5), 4., 4.);
			const auto label = u"%1%"_q.arg(entry.values[k]);
			const auto w = st::normalFont->width(label);
			p.setPen(k == index ? st::windowActiveTextFg : st::windowSubTextFg);
			const auto lx = std::clamp(int(cx - w / 2.), 0, width() - w);
			p.drawText(lx, track.y() - 14, label);
		}
		p.setPen(QPen(st::windowActiveTextFg, 2.));
		p.setBrush(st::windowBg);
		p.drawEllipse(QPointF(x, track.center().y() + 0.5), 8., 8.);
	}
	[[nodiscard]] QRect tileRect(const Entry &entry, int k) const {
		const auto &padding = st::settingsPadding;
		const auto count = int(entry.tiles.size());
		const auto size = st::settingsTileSize;
		const auto gap = std::max((width() - padding.left() - padding.right() - count * size) / std::max(count - 1, 1), 8);
		return QRect(padding.left() + k * (size + gap), entry.top + 6, size, size);
	}
	[[nodiscard]] std::pair<int, int> tileAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			if (entry.type != Type::Tiles) {
				continue;
			}
			for (auto k = 0; k != int(entry.tiles.size()); ++k) {
				if (tileRect(entry, k).contains(point)) {
					return { i, k };
				}
			}
		}
		return { -1, -1 };
	}
	void paintTiles(QPainter &p, const Entry &entry) {
		auto hq = PainterHighQualityEnabler(p);
		for (auto k = 0; k != int(entry.tiles.size()); ++k) {
			const auto &tile = entry.tiles[k];
			const auto r = tileRect(entry, k);
			auto path = QPainterPath();
			path.addRoundedRect(QRectF(r), 8, 8);
			p.save();
			p.setClipPath(path);
			tile.paint(p, r);
			p.restore();
			if (tile.selected()) {
				// tdesktop marks the chosen background with an accent ring.
				p.setPen(QPen(st::windowActiveTextFg, 3.));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(QRectF(r).adjusted(1.5, 1.5, -1.5, -1.5), 7, 7);
			} else {
				p.setPen(QPen(st::shadowFg, 1.));
				p.setBrush(Qt::NoBrush);
				p.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
			}
			p.setFont(st::normalFont);
			p.setPen(tile.selected() ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(QRect(r.x() - 10, r.bottom() + 6, r.width() + 20, st::normalFont->height), Qt::AlignHCenter, tile.label);
		}
	}

	[[nodiscard]] int entryAt(QPoint point) const {
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &entry = _entries[i];
			const auto clickable = (entry.type == Type::Row)
				|| (entry.type == Type::Cover)
				|| (entry.type == Type::Radio)
				|| (entry.type == Type::Button)
				|| (entry.type == Type::Toggle && entry.enabled);
			if (clickable && point.y() >= entry.top && point.y() < entry.top + entry.height) {
				return i;
			}
		}
		return -1;
	}

	std::vector<Entry> _entries;
	Fn<Bridge::Profile()> _profile;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	int _rippleIndex = -1;
	int _over = -1;
	int _pressed = -1;
	int _sliding = -1;
	std::pair<int, int> _pressedTile = { -1, -1 };
};

SettingsBox::SettingsBox(QWidget *parent, not_null<Bridge::Core*> core, SettingsCallbacks callbacks)
: RpWidget(parent)
, _core(core)
, _callbacks(std::move(callbacks))
, _scroll(this)
, _back(this, st::settingsBack)
, _close(this, st::infoBoxClose)
, _scaleGroup(std::make_shared<Ui::RadiobuttonGroup>(SavedScale() ? SavedScale() : 100))
, _backgroundGroup(std::make_shared<Ui::RadiobuttonGroup>(int(Background::CurrentMode()))) {
	_scaleAtStart = _scaleGroup->current();
	_back->setClickedCallback([=] { showPage(parentPage(), false); });
	_core->privacy() | rpl::on_next([=](std::map<QString, QString> values) {
		const auto timer = _privacy[u"timer"_q];
		_privacy = std::move(values);
		if (!timer.isEmpty()) {
			_privacy[u"timer"_q] = timer;
		}
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	_scaleGroup->setChangedCallback([=](int scale) {
		auto settings = Settings();
		settings.setValue(u"ui/scale"_q, scale);
		// lib_ui scales once at start (as tdesktop asks to restart).
		if (_content) {
			showPage(_page, true);
		}
	});
	const auto chooseImage = [=] {
		// The file dialog is modal: open it after the click finishes.
		QTimer::singleShot(0, this, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				RepaintAll();
			}
			_backgroundGroup->setValue(int(Background::CurrentMode()));
		});
	};
	_backgroundGroup->setChangedCallback([=](int value) {
		const auto mode = Background::Mode(value);
		if (mode == Background::CurrentMode()) {
			return;
		} else if (mode == Background::Mode::Image) {
			chooseImage();
		} else {
			Background::SetMode(mode);
			RepaintAll();
		}
	});
	_core->profile() | rpl::on_next([=](Bridge::Profile profile) {
		_profile = profile;
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		if (_content) {
			_content->update();
		}
	}, lifetime());
	_core->fetchProfile();

	setGeometry(parent->rect());
	showPage(Page::Main, true);
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

QString SettingsBox::PageTitle(Page page) {
	switch (page) {
	case Page::Main: return u"Settings"_q;
	case Page::Notifications: return u"Notifications and Sounds"_q;
	case Page::Chats: return u"Chat Settings"_q;
	case Page::Data: return u"Data and Storage"_q;
	case Page::Appearance: return u"Appearance"_q;
	case Page::Privacy: return u"Privacy and Security"_q;
	case Page::PrivacyChoice: return QString();
	case Page::SoundChoice: return QString();
	}
	return QString();
}

object_ptr<SettingsPage> SettingsBox::buildPage(Page page) {
	auto result = object_ptr<SettingsPage>(_scroll.data());
	const auto raw = result.data();
	switch (page) {
	case Page::Main: {
		raw->addCover([=] { return _profile; }, [=] { closeAnd(_callbacks.showProfile); });
		raw->addDivider();
		raw->addRow(&st::settingsIconNotifications, u"Notifications and Sounds"_q, nullptr, [=] {
			showPage(Page::Notifications, true);
		});
		raw->addRow(&st::settingsIconPrivacy, u"Privacy and Security"_q, nullptr, [=] {
			_core->fetchPrivacy();
			showPage(Page::Privacy, true);
		});
		raw->addRow(&st::settingsIconChats, u"Chat Settings"_q, nullptr, [=] {
			showPage(Page::Chats, true);
		});
		raw->addRow(&st::settingsIconData, u"Data and Storage"_q, nullptr, [=] {
			showPage(Page::Data, true);
		});
		raw->addRow(&st::settingsIconAppearance, u"Appearance"_q, [] {
			const auto kind = Theme::Current();
			return (kind == Theme::Kind::Day) ? u"Day"_q
				: (kind == Theme::Kind::Night) ? u"Night"_q
				: u"Night Green"_q;
		}, [=] {
			showPage(Page::Appearance, true);
		});
		raw->addDivider();
		raw->addRow(&st::settingsIconShortcuts, u"Keyboard Shortcuts"_q, nullptr, [=] {
			closeAnd(_callbacks.showShortcuts);
		});
		if (_callbacks.hasTray && _callbacks.hasTray()) {
			raw->addToggle(&st::settingsIconLaunch, u"Launch when Windows starts"_q, [] {
				return Tray::AutostartEnabled();
			}, [](bool on) {
				Tray::SetAutostart(on);
			});
		}
		raw->addFooter(u"Telezap "_q + QCoreApplication::applicationVersion());
	} break;
	case Page::Notifications: {
		raw->addHeader(u"Notifications for chats"_q);
		const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
		raw->addToggle(nullptr, u"Telezap's own popups"_q, [=] {
			return !_callbacks.nativeNotifications();
		}, [=](bool telegram) {
			_callbacks.setNativeNotifications(!telegram);
		}, hasTray);
		raw->addToggle(nullptr, u"Show message preview"_q, [] {
			return NotificationPreview();
		}, [](bool on) {
			auto settings = Settings();
			settings.setValue(u"notifications/preview"_q, on);
		});
		raw->addDescription(u"Popups appear in the corner of the screen, as in Telegram. Off: Windows' own notifications are used."_q);
		raw->addDivider();
		raw->addHeader(u"Sounds"_q);
		raw->addToggle(nullptr, u"Play sounds"_q, [] {
			return NotificationSound();
		}, [](bool on) {
			SetBool(u"notifications/sound"_q, on);
		});
		raw->addRow(nullptr, u"Message sound"_q, [] { return SoundName(MessageSound()); }, [=] {
			_soundMention = false;
			showPage(Page::SoundChoice, true);
		});
		raw->addRow(nullptr, u"Mention sound"_q, [] { return SoundName(MentionSound()); }, [=] {
			_soundMention = true;
			showPage(Page::SoundChoice, true);
		});
		raw->addToggle(nullptr, u"Sounds for group messages"_q, [] {
			return GroupSounds();
		}, [](bool on) {
			SetBool(u"notifications/group_sounds"_q, on);
		});
		raw->addDescription(u"The mention sound plays for messages that mention you or reply to you. With group sounds off, only those make a sound in groups."_q);
	} break;
	case Page::Chats: {
		raw->addHeader(u"Message layout"_q);
		raw->addRadio(u"WhatsApp: yours on the right"_q, [] { return !MessagesOnLeft(); }, [] {
			SetBool(u"chats/all_left"_q, false);
		});
		raw->addRadio(u"Telegram: all on the left"_q, [] { return MessagesOnLeft(); }, [] {
			SetBool(u"chats/all_left"_q, true);
		});
		raw->addDivider();
		raw->addHeader(u"Sending"_q);
		raw->addRadio(u"Send with Enter"_q, [] { return SendWithEnter(); }, [] {
			SetBool(u"chats/send_enter"_q, true);
		});
		raw->addRadio(u"Send with Ctrl+Enter"_q, [] { return !SendWithEnter(); }, [] {
			SetBool(u"chats/send_enter"_q, false);
		});
		raw->addDivider();
		raw->addHeader(u"Privacy in chats"_q);
		raw->addToggle(nullptr, u"Show when I'm typing"_q, [] {
			return SendTypingStatus();
		}, [](bool on) {
			SetBool(u"chats/send_typing"_q, on);
		});
		raw->addToggle(nullptr, u"Link previews"_q, [] {
			return LinkPreviewsEnabled();
		}, [](bool on) {
			SetLinkPreviewsEnabled(on);
		});
		raw->addDescription(u"Making a link preview fetches the page from this computer, which shows your IP address to that site."_q);
		raw->addDivider();
		raw->addHeader(u"Archived chats"_q);
		for (const auto &[place, text] : {
				std::pair{ ArchivePlace::List, u"Show in the chat list"_q },
				std::pair{ ArchivePlace::Collapsed, u"Collapsed in the chat list"_q },
				std::pair{ ArchivePlace::TopButton, u"A button next to search"_q },
				std::pair{ ArchivePlace::MainMenu, u"Move to the main menu"_q } }) {
			raw->addRadio(text, [place = place] { return ArchiveDisplay() == place; }, [place = place] {
				SetArchiveDisplay(place);
			});
		}
	} break;
	case Page::Data: {
		using Download = AutoDownload::Type;
		for (const auto group : { false, true }) {
			if (group) {
				raw->addDivider();
			}
			raw->addHeader(group ? u"Automatic download in groups"_q : u"Automatic download in private chats"_q);
			for (const auto &[type, label, icon] : {
					std::tuple{ Download::Photos, u"Photos"_q, &st::settingsIconPhotos },
					std::tuple{ Download::Voice, u"Voice messages"_q, &st::settingsIconVoice },
					std::tuple{ Download::Videos, u"Videos"_q, &st::settingsIconVideos },
					std::tuple{ Download::Files, u"Files"_q, &st::settingsIconFiles } }) {
				raw->addToggle(icon, label, [=, type = type] {
					return AutoDownload::Enabled(type, group);
				}, [=, type = type](bool on) {
					AutoDownload::SetEnabled(type, group, on);
				});
			}
		}
		raw->addDescription(u"Videos and files download automatically up to 16 MB."_q);
	} break;
	case Page::Privacy: {
		// tdesktop's Privacy and Security: each row shows its value and
		// opens its options.
		const auto value = [=](const QString &category) {
			return [=]() -> QString {
				const auto i = _privacy.find(category);
				if (category == u"timer"_q) {
					return (i == _privacy.end()) ? QString() : Ui::Telezap::TtlText(i->second.toInt());
				} else if (i == _privacy.end()) {
					return u"\u2026"_q;
				} else if (category == u"readreceipts"_q) {
					return (i->second == u"all"_q) ? u"On"_q : u"Off"_q;
				} else if (category == u"calladd"_q) {
					return (i->second == u"known"_q) ? u"Silence unknown"_q : u"Everybody"_q;
				}
				return PrivacyValueName(i->second);
			};
		};
		const auto open = [=](const QString &category) {
			return [=] {
				_privacyCategory = category;
				showPage(Page::PrivacyChoice, true);
			};
		};
		raw->addHeader(u"Privacy"_q);
		for (const auto &[category, title] : {
				std::pair{ u"last"_q, u"Last Seen"_q },
				std::pair{ u"online"_q, u"Online"_q },
				std::pair{ u"profile"_q, u"Profile Photo"_q },
				std::pair{ u"status"_q, u"About"_q },
				std::pair{ u"groupadd"_q, u"Groups"_q },
				std::pair{ u"calladd"_q, u"Calls"_q },
				std::pair{ u"readreceipts"_q, u"Read Receipts"_q } }) {
			raw->addRow(nullptr, title, value(category), open(category));
		}
		raw->addDivider();
		raw->addHeader(u"Messages"_q);
		raw->addRow(nullptr, u"Default Message Timer"_q, value(u"timer"_q), open(u"timer"_q));
		raw->addDivider();
		raw->addRow(&st::settingsIconBlocked, u"Blocked Users"_q, [=] {
			const auto count = _core->blocklist().size();
			return count ? QString::number(count) : u"None"_q;
		}, [=] {
			closeAnd(_callbacks.showBlocked);
		});
	} break;
	case Page::SoundChoice: {
		const auto key = _soundMention ? u"notifications/mention_sound"_q : u"notifications/message_sound"_q;
		const auto current = [=] {
			return _soundMention ? MentionSound() : MessageSound();
		};
		const auto choose = [=](const QString &value) {
			auto settings = Settings();
			settings.setValue(key, value);
			// Heard at once, as in ZapFast.
			PlaySound(value);
		};
		raw->addHeader(_soundMention ? u"For mentions and replies to you"_q : u"For new messages"_q);
		for (const auto &value : { u"telegram"_q, u"pidgin"_q, u"pidgin-alert"_q, u"none"_q }) {
			raw->addRadio(SoundName(value), [=] { return current() == value; }, [=] { choose(value); });
		}
		const auto custom = [=] {
			const auto value = current();
			return value != u"telegram"_q && value != u"pidgin"_q && value != u"pidgin-alert"_q && value != u"none"_q;
		};
		if (custom()) {
			raw->addRadio(SoundName(current()), custom, [=] { PlaySound(current()); });
		}
		raw->addButton(&st::settingsIconChooseSound, u"Choose from File"_q, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a sound"_q,
				QString(),
				u"Sounds (*.wav *.mp3 *.ogg *.m4a *.flac)"_q);
			if (!path.isEmpty()) {
				choose(path);
				showPage(Page::SoundChoice, false);
			}
		});
	} break;
	case Page::PrivacyChoice: {
		const auto category = _privacyCategory;
		const auto current = [=] {
			const auto i = _privacy.find(category);
			return (i == _privacy.end()) ? QString() : i->second;
		};
		const auto choose = [=](const QString &value) {
			return [=] {
				if (current() == value) {
					// Unchanged (and an except list must not be re-sent).
					QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
					return;
				}
				if (category == u"timer"_q) {
					_core->setDefaultTimer(value.toInt());
				} else {
					_core->setPrivacy(category, value);
				}
				_privacy[category] = value;
				QTimer::singleShot(180, this, [=] { showPage(Page::Privacy, false); });
			};
		};
		auto options = std::vector<std::pair<QString, QString>>();
		auto header = QString();
		auto about = QString();
		if (category == u"timer"_q) {
			header = u"Default message timer"_q;
			for (const auto secs : { 0, 86400, 7 * 86400, 90 * 86400 }) {
				options.push_back({ QString::number(secs), Ui::Telezap::TtlText(secs) });
			}
			about = u"New chats you start will have disappearing messages on, for this long."_q;
		} else if (category == u"online"_q) {
			header = u"Who can see when I'm online"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"match_last_seen"_q, u"Same as Last Seen"_q } };
		} else if (category == u"calladd"_q) {
			// WhatsApp's "Silence unknown callers".
			header = u"Who can call me"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"known"_q, u"Silence unknown callers"_q } };
			about = u"Calls from numbers you don't know are silenced; they still show in the chat and in notifications."_q;
		} else if (category == u"readreceipts"_q) {
			header = u"Read receipts"_q;
			options = { { u"all"_q, u"On"_q }, { u"none"_q, u"Off"_q } };
			about = u"Off: you won't send or receive read receipts. They are always sent in groups."_q;
		} else {
			header = (category == u"last"_q)
				? u"Who can see my last seen"_q
				: (category == u"profile"_q)
				? u"Who can see my profile photo"_q
				: (category == u"status"_q)
				? u"Who can see my About"_q
				: u"Who can add me to groups"_q;
			options = { { u"all"_q, u"Everybody"_q }, { u"contacts"_q, u"My Contacts"_q } };
			// "My contacts except…": shown when the account holds it; the
			// people it leaves out are chosen on the phone (as in ZapFast).
			if (current() == u"contact_blacklist"_q) {
				options.push_back({ u"contact_blacklist"_q, u"My Contacts Except…"_q });
			}
			if (category != u"groupadd"_q) {
				options.push_back({ u"none"_q, u"Nobody"_q });
			}
			about = (current() == u"contact_blacklist"_q)
				? u"The people left out are chosen on your phone: Settings → Privacy."_q
				: u"To leave out particular people, choose “My contacts except…” on your phone; Telezap shows and keeps it."_q;
		}
		raw->addHeader(header);
		for (const auto &[value, text] : options) {
			raw->addRadio(text, [=, value = value] { return current() == value; }, choose(value));
		}
		if (!about.isEmpty()) {
			raw->addDescription(about);
		}
	} break;
	case Page::Appearance: {
		raw->addHeader(u"Theme"_q);
		for (const auto &[kind, text] : {
				std::pair{ Theme::Kind::Green, u"Night Green (WhatsApp)"_q },
				std::pair{ Theme::Kind::Night, u"Night (Telegram)"_q },
				std::pair{ Theme::Kind::Day, u"Day"_q } }) {
			raw->addRadio(text, [kind = kind] { return Theme::Current() == kind; }, [=, kind = kind] {
				// After the choice has moved (the palette changes everything).
				QTimer::singleShot(160, this, [=] {
					Theme::SetCurrent(kind);
					update();
				});
			});
		}
		raw->addDivider();
		raw->addHeader(u"Chat Background"_q);
		const auto tile = [=](Background::Mode mode, const QString &label) {
			return SettingsPage::Tile{
				.label = label,
				.paint = [=](QPainter &p, QRect r) {
					Background::PaintPreview(p, r, mode);
					if (mode == Background::Mode::Image && !Background::HasImage()) {
						const auto &icon = st::settingsIconPhotos;
						icon.paint(p, r.x() + (r.width() - icon.width()) / 2, r.y() + (r.height() - icon.height()) / 2, r.right());
					}
				},
				.selected = [=] { return Background::CurrentMode() == mode; },
				.choose = [=] { _backgroundGroup->setValue(int(mode)); },
			};
		};
		raw->addTiles({
			tile(Background::Mode::Gradient, u"Gradient"_q),
			tile(Background::Mode::Plain, u"Plain"_q),
			tile(Background::Mode::Image, Background::HasImage() ? u"Your image"_q : u"Image"_q),
		});
		raw->addButton(&st::settingsIconChooseImage, u"Choose from File"_q, [=] {
			const auto path = QFileDialog::getOpenFileName(
				this,
				u"Choose a background image"_q,
				QString(),
				u"Images (*.jpg *.jpeg *.png *.webp *.bmp)"_q);
			if (!path.isEmpty() && Background::SetImage(path)) {
				RepaintAll();
			}
			_backgroundGroup->setValue(int(Background::CurrentMode()));
		});
		raw->addDivider();
		raw->addHeader(u"Interface Scale"_q);
		raw->addSlider(std::vector<int>(kScales.begin(), kScales.end()), [=] {
			return _scaleGroup->current();
		}, [=](int scale) {
			_scaleGroup->setValue(scale);
		});
		if (_scaleGroup->current() != _scaleAtStart) {
			raw->addButton(&st::settingsIconRestart, u"Restart Now to Apply"_q, [=] { this->restart(); });
		} else {
			raw->addDescription(u"Takes effect after a restart."_q);
		}
	} break;
	}
	return result;
}

int SettingsBox::panelHeight() const {
	const auto content = _content ? _content->height() : 0;
	return std::min(st::forwardTitleHeight + content + st::forwardRadius, height() - 2 * st::forwardMargin);
}

QRect SettingsBox::panelRect() const {
	const auto w = std::min(st::settingsWidth, width() - 2 * st::forwardMargin);
	const auto h = _slide.animating()
		? int(std::round(_heightFrom + (_heightTo - _heightFrom) * _slide.value(1.)))
		: panelHeight();
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void SettingsBox::showPage(Page page, bool forward) {
	const auto panelWidth = std::min(st::settingsWidth, width() - 2 * st::forwardMargin);
	const auto animate = _content && isVisible();
	if (animate) {
		_slideFrom = Ui::GrabWidget(_scroll.data(), QRect(), st::boxBg->c);
		_heightFrom = panelRect().height();
	}
	_page = page;
	_content = _scroll->setOwnedWidget(buildPage(page));
	_content->show();
	_content->resizeToWidth(panelWidth);
	_scroll->scrollToY(0);
	layout();
	if (!animate) {
		update();
		return;
	}
	_heightTo = panelHeight();
	_slideTo = Ui::GrabWidget(_scroll.data(), QRect(), st::boxBg->c);
	_slideForward = forward;
	_scroll->hide();
	_back->hide();
	_slide.stop();
	_slide.start([=] {
		layout();
		update();
		if (!_slide.animating()) {
			_slideFrom = _slideTo = QPixmap();
			_scroll->show();
			_back->setVisible(_page != Page::Main);
			layout();
		}
	}, 0., 1., kSlideDuration, anim::easeOutCirc);
}

SettingsBox::Page SettingsBox::parentPage() const {
	return (_page == Page::PrivacyChoice)
		? Page::Privacy
		: (_page == Page::SoundChoice)
		? Page::Notifications
		: Page::Main;
}

QString SettingsBox::pageTitle() const {
	if (_page == Page::SoundChoice) {
		return _soundMention ? u"Mention Sound"_q : u"Message Sound"_q;
	} else if (_page != Page::PrivacyChoice) {
		return PageTitle(_page);
	}
	const auto &c = _privacyCategory;
	return (c == u"last"_q) ? u"Last Seen"_q
		: (c == u"online"_q) ? u"Online"_q
		: (c == u"profile"_q) ? u"Profile Photo"_q
		: (c == u"status"_q) ? u"About"_q
		: (c == u"groupadd"_q) ? u"Groups"_q
		: (c == u"readreceipts"_q) ? u"Read Receipts"_q
		: (c == u"calladd"_q) ? u"Calls"_q
		: u"Default Message Timer"_q;
}

void SettingsBox::debugClick(int y) {
	if (!_content) {
		return;
	}
	const auto point = QPointF(100, y);
	const auto global = QPointF(_content->mapToGlobal(point.toPoint()));
	auto press = QMouseEvent(QEvent::MouseButtonPress, point, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &press);
	auto release = QMouseEvent(QEvent::MouseButtonRelease, point, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
	QCoreApplication::sendEvent(_content.data(), &release);
}

void SettingsBox::debugPage(int page) {
	if (page == 5) {
		_core->fetchPrivacy();
	}
	showPage(Page(std::clamp(page, 0, 5)), true);
}

void SettingsBox::layout() {
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	if (_content) {
		_content->resizeToWidth(panel.width());
	}
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
	_back->moveToLeft(panel.x(), panel.y() + (st::forwardTitleHeight - _back->height()) / 2);
	if (!_slide.animating()) {
		_back->setVisible(_page != Page::Main);
	}
}

void SettingsBox::resizeEvent(QResizeEvent *e) {
	layout();
}

void SettingsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	const auto backShown = (_page != Page::Main);
	const auto titleLeft = panel.x() + (backShown ? _back->width() : st::settingsPadding.left());
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		titleLeft,
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		pageTitle());
	if (_slide.animating()) {
		// tdesktop's section slide: the new page comes in from one side
		// over the old one, which moves a third and fades.
		const auto progress = _slide.value(1.);
		const auto w = panel.width();
		const auto top = panel.y() + st::forwardTitleHeight;
		const auto clip = QRect(panel.x(), top, w, panel.bottom() + 1 - st::forwardRadius - top);
		p.save();
		p.setClipRect(clip);
		const auto dir = _slideForward ? 1 : -1;
		const auto ratio = devicePixelRatioF();
		p.setOpacity(1. - progress);
		p.drawPixmap(panel.x() - int(dir * progress * w / 3), top, _slideFrom);
		p.setOpacity(1.);
		const auto x = panel.x() + int(dir * (1. - progress) * w);
		p.fillRect(QRect(x, top, w, int(_slideTo.height() / ratio)), st::boxBg);
		p.drawPixmap(x, top, _slideTo);
		p.restore();
		if (backShown) {
			// The back arrow fades in with its page.
			p.setOpacity(progress);
			const auto &icon = st::settingsBack.icon;
			icon.paint(
				p,
				panel.x() + (_back->width() - icon.width()) / 2,
				panel.y() + (st::forwardTitleHeight - icon.height()) / 2,
				width());
			p.setOpacity(1.);
		}
	}
}

void SettingsBox::restart() {
	// The new process waits for this one's single-instance lock.
	QProcess::startDetached(QCoreApplication::applicationFilePath(), { u"--restarted"_q });
	QCoreApplication::quit();
}

void SettingsBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void SettingsBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		if (_page != Page::Main) {
			showPage(parentPage(), false);
		} else {
			close();
		}
	} else if (e->key() == Qt::Key_Backspace && _page != Page::Main) {
		showPage(parentPage(), false);
	}
}

void SettingsBox::close() {
	Ui::Telezap::FadeOutLayer(this);
}

void SettingsBox::closeAnd(Fn<void()> callback) {
	close();
	if (callback) {
		callback();
	}
}

} // namespace Window
