// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/seasonal_effect.h"
#include "ui/effects/festive_icons.h"

#include "ui/effects/drifting_particles.h"
#include "ui/effects/festive_fall.h"
#include "ui/effects/fireworks_animation.h"
#include "ui/effects/fireworks_bursts.h"
#include "ui/effects/snowflakes.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/palette.h"
#include "styles/style_widgets.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QTimer>
#include <QtGui/QPaintEvent>

#include <array>
#include <optional>

namespace Ui {
namespace {

// Subtle on purpose: a handful of sprites drifting over the cover.
constexpr auto kDriftCount = 12;
constexpr auto kDriftSpeed = 1.6;

// The particles take ten seconds for some 150 px, half a pixel a frame; the
// fireworks' sparks are quick.
constexpr auto kFrameInterval = 33;
constexpr auto kQuickFrameInterval = 16;

[[nodiscard]] bool DarkBackground() {
	return st::windowBg->c.lightnessF() < 0.5;
}

// tdesktop draws its snow in a light gray on the night cover; on a light
// cover the same gray would vanish, so it takes the subdued text color.
[[nodiscard]] QColor SnowColor() {
	if (DarkBackground()) {
		return QColor(230, 230, 230);
	}
	auto color = st::windowSubTextFg->c;
	color.setAlpha(170);
	return color;
}

// The other festive themes' falls, in their theme's accent: light on a dark
// cover (as the snow), deeper and a little faded on a light one.
[[nodiscard]] std::optional<FestiveFall::Kind> FallKind(Window::Season season) {
	using Window::Season;
	switch (season) {
	case Season::Valentine: return FestiveFall::Kind::Hearts;
	case Season::NewYear: return FestiveFall::Kind::Fireworks;
	case Season::Halloween: return FestiveFall::Kind::Moons;
	case Season::Christmas:
	case Season::Birthday:
	case Season::None:
		break;
	}
	return std::nullopt;
}

[[nodiscard]] QColor FallColor(Window::Season season) {
	using Window::Season;
	const auto dark = DarkBackground();
	auto result = [&] {
		switch (season) {
		case Season::Valentine: // rose
			return dark ? QColor(0xFF, 0xA8, 0xC0) : QColor(0xE0, 0x24, 0x5E);
		case Season::NewYear: // champagne gold
			return dark ? QColor(0xF6, 0xD4, 0x7A) : QColor(0xB8, 0x8A, 0x06);
		case Season::Halloween: // moonlight
			return dark ? QColor(0xFF, 0xDE, 0xA0) : QColor(0xC8, 0x64, 0x0C);
		default:
			return SnowColor();
		}
	}();
	if (!dark) {
		result.setAlpha(190);
	}
	return result;
}

[[nodiscard]] QImage StarSprite(int size, QColor color) {
	return FourPointStarImage({ .size = size, .color = color });
}

// The birthday's colors: tdesktop's confetti.
constexpr auto kConfetti = std::array{ 0xE8BC2C, 0xD0049E, 0x02CBFE, 0xFE8C27, 0x6CB859 };

// The Drift style's sprites: Birthday's confetti stars (its default),
// Christmas's stars in the snow's color, Halloween's moons and stars.
[[nodiscard]] std::vector<DriftingSprite> Sprites(Window::Season season) {
	using Window::Season;
	const auto px = [](int size) { return style::ConvertScale(size); };
	auto result = std::vector<DriftingSprite>();
	switch (season) {
	case Season::Birthday:
		for (const auto rgb : kConfetti) {
			result.push_back({ .image = StarSprite(px(8), QColor::fromRgb(rgb)), .maxAlpha = 220, .randomRotate = true });
		}
		break;
	case Season::Christmas: {
		const auto color = SnowColor();
		for (const auto size : { 6, 8, 11 }) {
			result.push_back({ .image = StarSprite(px(size), color), .maxAlpha = 230, .randomRotate = true });
		}
	} break;
	case Season::Halloween: {
		using Kind = FestiveFall::Kind;
		const auto color = FallColor(season);
		result.push_back({ .image = FestiveFall::Sprite(Kind::Moons, true, 12., color), .maxAlpha = 230 });
		result.push_back({ .image = FestiveFall::Sprite(Kind::Moons, true, 9., color), .maxAlpha = 230 });
		result.push_back({ .image = FestiveFall::Sprite(Kind::Moons, false, 6., color), .maxAlpha = 230, .randomRotate = true });
	} break;
	default:
		break;
	}
	return result;
}

// The fireworks' colors: the season's accent and its neighbors, deeper on
// a light cover; the birthday's are its confetti.
[[nodiscard]] std::vector<QColor> BurstColors(Window::Season season) {
	using Window::Season;
	const auto dark = DarkBackground();
	const auto list = [](std::initializer_list<int> rgbs) {
		auto result = std::vector<QColor>();
		for (const auto rgb : rgbs) {
			result.push_back(QColor::fromRgb(rgb));
		}
		return result;
	};
	switch (season) {
	case Season::Birthday:
		return list({ kConfetti[0], kConfetti[1], kConfetti[2], kConfetti[3], kConfetti[4] });
	case Season::NewYear:
	default:
		// Champagne gold, pale gold, amber, rose gold, silver.
		return dark
			? list({ 0xF6D47A, 0xFFF1C9, 0xF2A93B, 0xF5B7A0, 0xDCE6F2 })
			: list({ 0xB88A06, 0xC9A227, 0xD9822B, 0xC4685A, 0x6F829C });
	}
}

} // namespace

// One pace for all that is on the screen (the chat list and a conversation
// have an effect each), so a frame of them all is shown at once.
class SeasonalTicker final : public QObject {
public:
	static void Set(not_null<SeasonalEffect*> effect, int interval) {
		if (!Instance) {
			Instance = new SeasonalTicker(QCoreApplication::instance());
		}
		Instance->_list.emplace_or_assign(effect, Entry{ interval });
		Instance->refresh();
	}
	static void Remove(not_null<SeasonalEffect*> effect) {
		if (Instance && Instance->_list.remove(effect)) {
			Instance->refresh();
		}
	}

private:
	struct Entry {
		int interval = 0;
		crl::time shown = 0;
	};

	explicit SeasonalTicker(QObject *parent) : QObject(parent) {
		_timer.setTimerType(Qt::PreciseTimer); // an even pace
		_timer.callOnTimeout(this, [=] { tick(); });
	}

	void refresh() {
		auto interval = 0;
		for (const auto &[effect, entry] : _list) {
			interval = interval ? std::min(interval, entry.interval) : entry.interval;
		}
		if (!interval) {
			_timer.stop();
		} else if (!_timer.isActive() || _timer.interval() != interval) {
			_timer.start(interval);
		}
	}

	void tick() {
		const auto now = crl::now();
		auto due = std::vector<not_null<SeasonalEffect*>>();
		for (auto &[effect, entry] : _list) {
			// Next to a quicker one: every other tick, or so.
			if (now - entry.shown + _timer.interval() / 2 >= entry.interval) {
				entry.shown = now;
				due.push_back(effect);
			}
		}
		for (const auto &effect : due) {
			if (_list.contains(effect)) {
				effect->frame();
			}
		}
		LiveLayer::Flush();
	}

	static QPointer<SeasonalTicker> Instance;

	base::flat_map<not_null<SeasonalEffect*>, Entry> _list;
	QTimer _timer;

};

QPointer<SeasonalTicker> SeasonalTicker::Instance;

SeasonalEffect::SeasonalEffect(QWidget *parent, Args args)
: RpWidget(parent)
, _season(args.season)
, _chosenStyle(args.style)
, _style(args.style.value_or(Window::StyleFor(Window::CurrentSeasonalPrefs(), args.season)))
, _background(std::move(args.background))
, _snowLayers(std::clamp(args.snowLayers, 1, 4))
, _opacity(args.opacity)
, _pauseWhenInactive(args.pauseWhenInactive)
, _celebratePending(args.celebrate && Window::IsCelebration(args.season))
, _layer(this) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	// Not WA_OpaquePaintEvent (as tdesktop's own snow widget): Qt moves an
	// opaque widget by copying its old pixels, and the menu slides it in,
	// which left stale strips on the cover. The background still paints
	// everything beneath, so it looks the same.
	style::PaletteChanged() | rpl::on_next([=] {
		applyPalette();
	}, lifetime());
	// Another style chosen for this season: play that one from now on.
	if (!_chosenStyle) {
		Window::SeasonalChanges() | rpl::on_next([=] {
			const auto style = Window::StyleFor(Window::CurrentSeasonalPrefs(), _season);
			if (_style != style) {
				_style = style;
				destroyAmbient();
				if (isVisible()) {
					create();
				}
				update();
			}
		}, lifetime());
	}
}

SeasonalEffect::~SeasonalEffect() {
	SeasonalTicker::Remove(this);
}

// The particles' time: stands still while nothing should move, so they go
// on from where they were.
crl::time SeasonalEffect::clock() const {
	return (_heldAt ? _heldAt : crl::now()) - _heldFor;
}

void SeasonalEffect::hold(bool still) {
	if (still == (_heldAt != 0)) {
		return;
	} else if (still) {
		_heldAt = crl::now();
	} else {
		_heldFor += crl::now() - std::exchange(_heldAt, 0);
	}
	if (_drift) {
		_drift->setPaused(still); // has a clock of its own
	}
}

// Everything moves here, once a frame, and only the spots the particles
// leave and reach are drawn.
void SeasonalEffect::frame() {
	const auto covered = _layer.covered();
	hold(covered);
	if (covered) {
		return;
	}
	auto changed = particlesRegion();
	const auto now = clock();
	for (const auto &snow : _snow) {
		snow->advance(now);
	}
	for (const auto &fall : _fall) {
		fall->advance(now);
	}
	if (_drift) {
		_drift->advance();
	}
	if (_bursts) {
		_bursts->advance(now);
	}
	if (_salvo) {
		_salvo->advance(now);
	}
	changed += particlesRegion();
	if (_salvo && _salvo->finished()) {
		_salvo = nullptr; // finite: done, freed
		refreshAnimation();
	}
	if (_fireworks) {
		update(changed); // it needs a usual repaint anyway
	} else {
		_layer.repaint(changed, [&](QPainter &p) { paintParticles(p); });
	}
}

bool SeasonalEffect::hasSnow() const {
	return !_snow.empty();
}

bool SeasonalEffect::hasFall() const {
	return !_fall.empty();
}

bool SeasonalEffect::hasDrift() const {
	return _drift != nullptr;
}

bool SeasonalEffect::hasBursts() const {
	return _bursts != nullptr;
}

bool SeasonalEffect::celebrating() const {
	return _fireworks || _salvo;
}

bool SeasonalEffect::driftAnimating() const {
	return _drift && animating();
}

bool SeasonalEffect::animating() const {
	return _ticking && !_heldAt;
}

void SeasonalEffect::create() {
	using Window::Season;
	// Decoration only: nothing at all when animations are off globally.
	if (_season == Season::None || anim::Disabled()) {
		return;
	}
	using Style = Window::EffectStyle;
	const auto falls = (_style == Style::Fall) || (_style == Style::Rise);
	if (_season == Season::Christmas && falls && _snow.empty()) {
		for (auto i = 0; i != _snowLayers; ++i) {
			auto snow = std::make_unique<Snowflakes>(clock());
			snow->setBrush(SnowColor());
			_snow.push_back(std::move(snow));
		}
	}
	// The other festive themes fall exactly as the snow, as many layers.
	if (const auto kind = FallKind(_season); kind && falls && _fall.empty()) {
		for (auto i = 0; i != _snowLayers; ++i) {
			auto fall = std::make_unique<FestiveFall>(*kind, clock(), _style == Style::Rise);
			fall->setColor(FallColor(_season));
			_fall.push_back(std::move(fall));
		}
	}
	if (_style == Style::Fireworks && !_bursts) {
		_bursts = std::make_unique<FireworksBursts>(FireworksBursts::Args{
			.colors = BurstColors(_season),
			.density = float64(_snowLayers), // as many on a taller area
		}, clock());
	}
	if (_style == Style::Drift && !_drift) {
		auto sprites = Sprites(_season);
		if (!sprites.empty()) {
			_drift = std::make_unique<DriftingParticles>(DriftingParticles::Config{
				.sprites = std::move(sprites),
				.count = kDriftCount * _snowLayers, // as dense on a taller area
				.speed = kDriftSpeed,
				.checkBounds = true,
				.spawnInCircle = false,
				.spread = true,
			});
			applyDriftGeometry();
			_drift->setPaused(_heldAt != 0);
		}
	}
	if (!_paused) {
		startFireworks();
	}
	refreshAnimation();
}

void SeasonalEffect::destroy() {
	// Hidden: nothing keeps scheduling frames.
	destroyAmbient();
	_fireworks = nullptr;
	_salvo = nullptr;
	_layer.forget();
	refreshAnimation();
}

void SeasonalEffect::destroyAmbient() {
	_snow.clear();
	_fall.clear();
	_drift = nullptr;
	_bursts = nullptr;
}

void SeasonalEffect::startFireworks() {
	if (!_celebratePending || anim::Disabled() || !isVisible()) {
		return;
	}
	_celebratePending = false;
	if (_season == Window::Season::NewYear) {
		// New Year's own fireworks, in its gold, rather than confetti.
		_salvo = std::make_unique<FireworksBursts>(FireworksBursts::Args{
			.colors = BurstColors(_season),
			.salvo = 5,
		}, clock());
		refreshAnimation();
		return;
	}
	// Upstream's: ticks by itself while it lasts, over the whole area.
	_fireworks = std::make_unique<FireworksAnimation>([=] { update(); });
}

void SeasonalEffect::refreshAnimation() {
	const auto quick = (_bursts || _salvo);
	const auto any = quick || _drift || !_snow.empty() || !_fall.empty();
	const auto run = any
		&& !_paused
		&& isVisible()
		&& !anim::Disabled()
		&& (!_pauseWhenInactive || isActiveWindow());
	hold(!run);
	_ticking = run;
	if (run) {
		SeasonalTicker::Set(this, quick ? kQuickFrameInterval : kFrameInterval);
	} else {
		SeasonalTicker::Remove(this);
	}
}

bool SeasonalEffect::eventHook(QEvent *e) {
	const auto type = e->type();
	if (type == QEvent::WindowActivate || type == QEvent::WindowDeactivate) {
		refreshAnimation();
	}
	return RpWidget::eventHook(e);
}

void SeasonalEffect::setPaused(bool paused) {
	if (_paused == paused) {
		return;
	}
	_paused = paused;
	refreshAnimation();
	if (!paused) {
		startFireworks();
	}
	update();
}

void SeasonalEffect::replay() {
	if (!Window::IsCelebration(_season)) {
		// Ambient seasons: start their particles afresh.
		destroy();
		if (isVisible()) {
			create();
		}
		update();
		return;
	}
	_fireworks = nullptr;
	_salvo = nullptr;
	_celebratePending = true;
	if (!_paused) {
		startFireworks();
	}
	update();
}

void SeasonalEffect::applyPalette() {
	for (const auto &snow : _snow) {
		snow->setBrush(SnowColor());
	}
	for (const auto &fall : _fall) {
		fall->setColor(FallColor(_season));
	}
	if (_bursts) {
		_bursts->setColors(BurstColors(_season));
	}
	if (_salvo) {
		_salvo->setColors(BurstColors(_season));
	}
	if (_drift) {
		// The sprites carry their colors: make them again for this palette.
		_drift = nullptr;
		create();
	}
	update();
}

void SeasonalEffect::showEvent(QShowEvent *e) {
	RpWidget::showEvent(e);
	create();
}

void SeasonalEffect::hideEvent(QHideEvent *e) {
	destroy();
	RpWidget::hideEvent(e);
}

void SeasonalEffect::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	applyDriftGeometry();
}

void SeasonalEffect::setExcluded(QRect area) {
	if (_excluded != area) {
		_excluded = area;
		applyDriftGeometry();
	}
}

void SeasonalEffect::applyDriftGeometry() {
	if (_drift) {
		const auto field = QRectF(rect());
		_drift->setGeometry(field, field.marginsAdded({ 8, 8, 8, 8 }), QRectF(_excluded));
	}
}

void SeasonalEffect::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (_background) {
		p.save();
		_background(p, e->rect());
		p.restore();
	}
	_layer.keep(p, e->region());
	p.save();
	paintParticles(p);
	p.restore();
	if (_fireworks && !_fireworks->paint(p, rect())) {
		_fireworks = nullptr; // finite: done, freed
	}
}

// Each layer covers its own band, so density matches the cover's.
QRectF SeasonalEffect::band(int index, int count) const {
	const auto size = height() / float64(std::max(count, 1));
	return QRectF(0., size * index, width(), size);
}

void SeasonalEffect::paintParticles(QPainter &p) {
	p.setOpacity(_opacity);
	const auto paintBands = [&](const auto &layers) {
		const auto count = int(layers.size());
		for (auto i = 0; i != count; ++i) {
			layers[i]->paint(p, band(i, count));
		}
	};
	paintBands(_snow);
	paintBands(_fall);
	if (_drift) {
		_drift->paint(p);
	}
	if (_bursts) {
		_bursts->paint(p, QRectF(rect()));
	}
	if (_salvo) {
		_salvo->paint(p, QRectF(rect()));
	}
}

QRegion SeasonalEffect::particlesRegion() const {
	auto result = QRegion();
	const auto addBands = [&](const auto &layers) {
		const auto count = int(layers.size());
		for (auto i = 0; i != count; ++i) {
			result += layers[i]->region(band(i, count));
		}
	};
	addBands(_snow);
	addBands(_fall);
	if (_drift) {
		result += _drift->region();
	}
	if (_bursts) {
		result += _bursts->region(QRectF(rect()));
	}
	if (_salvo) {
		result += _salvo->region(QRectF(rect()));
	}
	return result;
}

namespace {

// How long a preview plays before it stops by itself.
constexpr auto kPreviewDuration = 12000;
constexpr auto kPreviewHeight = 112;

} // namespace

SeasonalPreview::SeasonalPreview(QWidget *parent)
: RpWidget(parent) {
	resize(width(), style::ConvertScale(kPreviewHeight));
	style::PaletteChanged() | rpl::on_next([=] { update(); }, lifetime());
	// The icon strip follows the seasonal options.
	Window::SeasonalChanges() | rpl::on_next([=] { refreshIcons(); }, lifetime());
	refreshIcons();
}

void SeasonalPreview::play(Window::Season season) {
	stop();
	_season = season;
	refreshIcons();
	if (season == Window::Season::None) {
		update();
		return;
	}
	_effect = CreateChild<SeasonalEffect>(this, SeasonalEffect::Args{
		.season = season,
		.celebrate = true, // the explicit replay
		.background = [=](QPainter &p, QRect clip) { paintCard(p, clip); },
	});
	_effect->setGeometry(rect());
	_effect->show();
	// A one-shot stop, dropped with the effect if it goes first.
	const auto effect = _effect;
	QTimer::singleShot(kPreviewDuration, effect, [=] {
		if (_effect == effect) {
			stop();
		}
	});
	update();
}

void SeasonalPreview::stop() {
	if (const auto effect = std::exchange(_effect, nullptr)) {
		effect->hide(); // stops scheduling at once
		effect->deleteLater();
	}
	update();
}

void SeasonalPreview::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	if (_effect) {
		_effect->setGeometry(rect());
	}
}

void SeasonalPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	paintCard(p, e->rect());
}

void SeasonalPreview::paintCard(QPainter &p, QRect clip) {
	// The main menu's cover, in miniature: its background and a caption.
	p.fillRect(clip, st::windowBg);
	{
		PainterHighQualityEnabler hq(p);
		p.setPen(QPen(st::shadowFg, 1.));
		p.setBrush(Qt::NoBrush);
		const auto radius = style::ConvertScale(10);
		p.drawRoundedRect(QRectF(rect()).marginsRemoved({ 0.5, 0.5, 0.5, 0.5 }), radius, radius);
	}
	paintIcons(p);
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	const auto text = (_season == Window::Season::None)
		? u"Preview plays here"_q
		: (Window::SeasonName(_season) + u" preview"_q);
	p.drawText(rect().marginsRemoved({ 14, 10, 14, 10 }), Qt::AlignLeft | Qt::AlignBottom, text);
}

void SeasonalPreview::refreshIcons() {
	// The pack the menu would use: the one playing, else today's or the
	// chosen experience's, so it can be seen before the option is on.
	// Resolved here, not in paintCard: that runs on every particle frame.
	const auto prefs = Window::CurrentSeasonalPrefs();
	const auto today = Window::ResolveSeason(prefs, QDate::currentDate());
	const auto season = (_season != Window::Season::None)
		? _season
		: (today != Window::Season::None)
		? today
		: prefs.custom;
	const auto pack = Window::MenuIconPackForSeason(season);
	// A few of the side menu's rows.
	const auto ids = std::array{
		u"profile"_q,
		u"new_chat"_q,
		u"new_group"_q,
		u"starred"_q,
		u"settings"_q,
	};
	const auto exists = [](const QString &path) { return QFile::exists(path); };
	_icons.clear();
	for (const auto &id : ids) {
		if (auto resource = Window::FestiveMenuIconResource(pack, id, exists); !resource.isEmpty()) {
			_icons.push_back(std::move(resource));
		}
	}
	_iconsOn = (prefs.festiveMenuIcons || prefs.festiveSettingsIcons)
		&& (prefs.mode != Window::SeasonalMode::Disabled);
	update();
}

void SeasonalPreview::paintIcons(QPainter &p) {
	if (_icons.empty()) {
		return;
	}
	// As they'd look in this palette; faded while the option is off.
	const auto size = style::ConvertScale(24); // menu icons' size
	const auto skip = style::ConvertScale(12);
	auto x = style::ConvertScale(14);
	const auto y = style::ConvertScale(14);
	p.save();
	p.setOpacity(_iconsOn ? 1. : 0.5);
	for (const auto &resource : _icons) {
		if (PaintFestiveIcon(p, resource, QRect(x, y, size, size), st::menuIconFg->c)) {
			x += size + skip;
		}
	}
	p.restore();
}

} // namespace Ui
