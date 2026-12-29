// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_board.h"

#include "media/playback.h"
#include "ui/abstract_button.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/image/image_prepare.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/thumbnail_blur.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/popup_menu.h"
#include "styles/palette.h"
#include "styles/style_layers.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"

#include <QtCore/QRegularExpression>
#include <QtGui/QShortcut>
#include <QtGui/QTextLayout>
#include <QtGui/QtEvents>
#include <QtWidgets/QApplication>

namespace Window {
namespace {

constexpr auto kClockEvery = 20 * 1000; // "5 min ago" stays true
constexpr auto kLongestText = 700; // more than any card has room for

// White on the dark ends of a card, in every theme.
constexpr auto kSeenRingAlpha = 140;

[[nodiscard]] StatusGridMetrics GridMetrics() {
	return {
		.side = st::forwardPadding.left(),
		.gap = st::statusCardGap,
		.card = st::statusCardWidth,
		.minCard = st::statusCardMinWidth,
	};
}

// The round "+" on our own card.
class AddStatusButton final : public Ui::AbstractButton {
public:
	explicit AddStatusButton(QWidget *parent) : AbstractButton(parent) {
		resize(st::statusCardAdd, st::statusCardAdd);
		setAccessibleName(u"New status"_q);
		setFocusPolicy(Qt::TabFocus);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		// White: it is on a picture, where the accent may hardly show.
		const auto over = isOver() || isDown() || hasFocus();
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, over ? 255 : 225));
		p.drawEllipse(rect());
		if (hasFocus()) {
			const auto line = double(st::statusRingWidth);
			const auto skip = line / 2.;
			p.setPen(QPen(st::windowBgActive->c, line));
			p.setBrush(Qt::NoBrush);
			p.drawEllipse(QRectF(rect()).marginsRemoved({ skip, skip, skip, skip }));
		}
		PaintPlus(p, rect(), QColor(24, 24, 24));
	}

	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

	void focusInEvent(QFocusEvent *e) override {
		update();
	}

	void focusOutEvent(QFocusEvent *e) override {
		update();
	}

public:
	static void PaintPlus(QPainter &p, QRect rect, QColor color) {
		const auto arm = rect.width() * 7 / 32.;
		const auto center = QRectF(rect).center();
		p.setPen(QPen(color, rect.width() / 16., Qt::SolidLine, Qt::RoundCap));
		p.drawLine(center - QPointF(arm, 0.), center + QPointF(arm, 0.));
		p.drawLine(center - QPointF(0., arm), center + QPointF(0., arm));
	}

};

// All of the text in the largest size that fits; the smallest one ends in
// "…" when there is still more.
void PaintStatusText(QPainter &p, QRect rect, const Bridge::Message &status) {
	auto text = status.text.trimmed().left(kLongestText);
	const auto words = text.split(QRegularExpression(u"\\s+"_q), Qt::SkipEmptyParts);
	text.replace(u'\n', QChar(QChar::LineSeparator));
	auto option = QTextOption(Qt::AlignHCenter);
	option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
	auto font = StatusFont(status.statusFont);
	// An emoji or two with nothing else is the picture.
	const auto picture = (text.size() <= 8) && ranges::none_of(text, [](QChar c) {
		return c.isLetterOrNumber() || c.unicode() < 128;
	});
	const auto sizes = { picture ? 52 : 26, 22, 18, 15, 13 };
	for (const auto size : sizes) {
		font.setPixelSize(style::ConvertScale(size));
		const auto metrics = QFontMetrics(font);
		const auto smallest = (size == *(end(sizes) - 1));
		if (!smallest && ranges::any_of(words, [&](const QString &word) {
			return metrics.horizontalAdvance(word) > rect.width();
		})) {
			continue; // rather smaller than broken in the middle
		}
		auto layout = QTextLayout(text, font);
		layout.setTextOption(option);
		auto starts = std::vector<int>();
		layout.beginLayout();
		while (true) {
			auto line = layout.createLine();
			if (!line.isValid()) {
				break;
			}
			line.setLineWidth(rect.width());
			starts.push_back(line.textStart());
		}
		layout.endLayout();
		const auto height = metrics.height();
		const auto room = std::max(rect.height() / height, 1);
		const auto count = int(starts.size());
		if (count > room && !smallest) {
			continue;
		}
		const auto shown = std::min(count, room);
		auto top = rect.y() + (rect.height() - shown * height) / 2;
		p.setFont(font);
		for (auto i = 0; i != shown; ++i, top += height) {
			const auto last = (i + 1 == shown) && (shown < count);
			const auto till = (i + 1 < count) ? starts[i + 1] : int(text.size());
			auto line = text.mid(starts[i], last ? -1 : (till - starts[i])).replace(QChar(QChar::LineSeparator), u' ').trimmed();
			if (last) {
				line = metrics.elidedText(line, Qt::ElideRight, rect.width());
			}
			p.drawText(QRect(rect.x(), top, rect.width(), height), Qt::AlignCenter | Qt::TextSingleLine, line);
		}
		return;
	}
}

void PaintWaves(QPainter &p, QRect rect, const QByteArray &waveform) {
	constexpr auto kBars = 17;
	const auto step = rect.width() / double(kBars);
	const auto highest = rect.height();
	p.setPen(QPen(st::mediaviewControlFg->c, step * .5, Qt::SolidLine, Qt::RoundCap));
	for (auto i = 0; i != kBars; ++i) {
		const auto sample = waveform.isEmpty()
			? 22 + ((i * 23 + i * i * 5) % 48)
			: std::min(int(uchar(waveform[i * waveform.size() / kBars])), 100);
		const auto half = std::max(highest * sample / 200., step * .1);
		const auto x = rect.x() + (i + .5) * step;
		const auto y = rect.y() + rect.height() / 2.;
		p.drawLine(QPointF(x, y - half), QPointF(x, y + half));
	}
}

// How long a video or a voice message is, in the card's top right corner.
void PaintDuration(QPainter &p, QRect card, const Bridge::Message &status, int centerY) {
	const auto video = (status.kind == Bridge::Kind::Video);
	const auto duration = status.media ? status.media->duration : 0;
	const auto text = (duration > 0) ? Media::FormatDuration(duration * 1000LL) : QString();
	const auto triangle = video ? style::ConvertScale(7) : 0;
	if (text.isEmpty() && !triangle) {
		return;
	}
	const auto &font = st::statusCardInfoFont;
	const auto padding = style::ConvertScale(7);
	const auto skip = (triangle && !text.isEmpty()) ? style::ConvertScale(4) : 0;
	const auto height = style::ConvertScale(20);
	const auto width = 2 * padding + triangle + skip + (text.isEmpty() ? 0 : font->width(text));
	const auto pill = QRect(
		card.x() + card.width() - st::statusCardPadding - width,
		centerY - height / 2,
		width,
		height);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(0, 0, 0, 120));
	p.drawRoundedRect(pill, height / 2., height / 2.);
	if (triangle) {
		const auto left = double(pill.x() + padding);
		const auto middle = pill.y() + height / 2.;
		p.setBrush(st::mediaviewControlFg);
		p.drawPolygon(QPolygonF({
			QPointF(left, middle - triangle * .6),
			QPointF(left + triangle, middle),
			QPointF(left, middle + triangle * .6),
		}));
	}
	p.setFont(font);
	p.setPen(st::mediaviewControlFg);
	p.drawText(pill.x() + padding + triangle + skip, pill.y() + (height - font->height) / 2 + font->ascent, text);
}

void PaintShade(QPainter &p, QRect rect, int alpha, bool down) {
	auto gradient = QLinearGradient(rect.topLeft(), QPointF(rect.x(), rect.y() + rect.height()));
	gradient.setColorAt(down ? 1. : 0., QColor(0, 0, 0, alpha));
	gradient.setColorAt(.5, QColor(0, 0, 0, alpha * 9 / 20));
	gradient.setColorAt(down ? 0. : 1., QColor(0, 0, 0, 0));
	p.fillRect(rect, gradient);
}

} // namespace

StatusBoard::StatusBoard(
	not_null<Ui::ElasticScroll*> scroll,
	not_null<QWidget*> overlayParent,
	not_null<Bridge::Core*> core)
: RpWidget(scroll)
, _scroll(scroll)
, _overlayParent(overlayParent)
, _core(core)
, _metrics(GridMetrics())
, _add(object_ptr<AddStatusButton>(this))
, _corners(Images::CornersMask(st::statusCardRadius)) {
	setObjectName(u"statusBoard"_q);
	setAccessibleName(u"Status updates"_q);
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_add->setClickedCallback([=] { ShowStatusComposer(_overlayParent, _core); });
	_scroll->sizeValue() | rpl::on_next([=](QSize size) {
		resizeToWidth(size.width());
	}, lifetime());
	_core->statusesChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		_userpics.remove(jid);
		forgetCards();
	}, lifetime());
	style::PaletteChanged() | rpl::on_next([=] { forgetCards(); }, lifetime());
	connect(&_clock, &QTimer::timeout, this, [=] { forgetCards(); });
	_clock.start(kClockEvery);
	refresh();
}

StatusBoard::~StatusBoard() = default;

int StatusBoard::preferredWidth() const {
	return StatusGridWidth(_largestSection, _metrics);
}

int StatusBoard::contentHeight(int width) {
	layoutItems(width);
	return _contentHeight;
}

rpl::producer<> StatusBoard::layoutChanges() const {
	return _layoutChanges.events();
}

int StatusBoard::resizeGetHeight(int newWidth) {
	layoutItems(newWidth);
	return std::max(_contentHeight, _scroll->height());
}

void StatusBoard::forgetCards() {
	_cards.clear();
	update();
}

void StatusBoard::refresh() {
	const auto selected = (_selected >= 0) ? _items[_selected].key : QString();
	const auto oldWidth = preferredWidth();
	const auto oldHeight = _contentHeight;
	const auto &snapshot = _core->statuses();
	// What a card shows is what opening it starts with: the first update
	// not seen yet, or else the newest one.
	auto previews = QHash<QString, const Bridge::Message*>();
	auto fresh = QSet<QString>();
	for (const auto &status : snapshot.items) {
		const auto from = status.fromMe ? QString() : status.sender;
		if (fresh.contains(from)) {
			continue;
		}
		auto &preview = previews[from];
		if (!status.fromMe && !snapshot.viewed.contains(status.id)) {
			preview = &status;
			fresh.insert(from);
		} else if (!preview || status.ts >= preview->ts) {
			preview = &status;
		}
	}
	const auto addCard = [&](StatusAuthor author) {
		const auto mine = (author.section == StatusSection::Mine);
		const auto preview = previews.value(mine ? QString() : author.sender, nullptr);
		_items.push_back({
			.type = Type::Card,
			.author = std::move(author),
			.preview = preview ? std::make_optional(*preview) : std::nullopt,
		});
		_items.back().key = mine ? u"mine"_q : u"from:"_q + _items.back().author.sender;
	};

	_items.clear();
	auto authors = CollectStatusAuthors(_core);
	const auto count = [&](StatusSection section) {
		return int(ranges::count(authors, section, &StatusAuthor::section));
	};
	const auto recent = count(StatusSection::Recent);
	const auto viewed = count(StatusSection::Viewed);
	const auto muted = count(StatusSection::Muted);
	const auto addSection = [&](StatusSection section) {
		for (auto &author : authors) {
			if (author.section == section) {
				addCard(std::move(author));
			}
		}
	};
	if (!muted) {
		_showMuted = false;
		_disclosure.stop();
	}
	addCard(std::move(authors.front()));
	authors.erase(authors.begin());
	addSection(StatusSection::Recent);
	if (!recent) {
		_items.push_back({
			.type = Type::Note,
			.author = {
				.name = viewed ? u"You're all caught up"_q : u"No updates right now"_q,
				.section = StatusSection::Empty,
			},
			.key = u"note"_q,
		});
	}
	if (viewed) {
		_items.push_back({
			.type = Type::Heading,
			.author = { .name = u"Viewed updates"_q, .section = StatusSection::Viewed },
			.key = u"viewed"_q,
		});
		addSection(StatusSection::Viewed);
	}
	if (muted) {
		_items.push_back({
			.type = Type::Heading,
			.author = {
				.name = u"Muted updates"_q,
				.count = muted,
				.section = StatusSection::Muted,
			},
			.key = u"muted"_q,
		});
		if (_showMuted) {
			addSection(StatusSection::Muted);
		}
	}
	_largestSection = std::max({ recent + 1, viewed, muted });
	_add->setVisible(_items.front().preview.has_value());

	_pressed = _selected = -1;
	if (!selected.isEmpty()) {
		// Someone hidden with the muted ones: their heading instead.
		for (const auto &key : { selected, u"muted"_q, u"mine"_q }) {
			const auto i = ranges::find(_items, key, &Item::key);
			if (i != end(_items)) {
				_selected = int(i - begin(_items));
				break;
			}
		}
	}
	for (auto i = _pictures.begin(); i != _pictures.end();) {
		const auto here = ranges::contains(snapshot.items, i.key(), &Bridge::Message::id);
		i = here ? std::next(i) : _pictures.erase(i);
	}
	_cards.clear();
	resizeToWidth(_scroll->width());
	if (underMouse()) {
		updateHover(mapFromGlobal(QCursor::pos()));
	}
	update();
	if (preferredWidth() != oldWidth || _contentHeight != oldHeight) {
		_layoutChanges.fire({});
	}
}

void StatusBoard::layoutItems(int width) {
	if (_items.empty()) {
		return; // being created
	}
	const auto cardSize = StatusGridCard(0, 0, width, _metrics).size();
	const auto oldSize = _items.front().rect.size();
	if (cardSize != oldSize) {
		_cards.clear();
		_ripple = nullptr;
	}
	auto top = _metrics.side;
	auto index = 0; // in this section
	const auto finishSection = [&] {
		if (const auto count = std::exchange(index, 0)) {
			top = StatusGridCard(count - 1, top, width, _metrics).bottom() + 1 + _metrics.gap;
		}
	};
	for (auto &item : _items) {
		if (item.type == Type::Card) {
			item.rect = StatusGridCard(index++, top, width, _metrics);
		} else if (item.type == Type::Heading) {
			finishSection();
			const auto outer = _metrics.side / 2;
			item.rect = QRect(outer, top, std::max(width - 2 * outer, 0), st::infoSectionHeader);
			top += item.rect.height() + _metrics.gap / 2;
		} else {
			// Beside our own card, or under it when there is one column.
			const auto &mine = _items.front().rect;
			const auto left = mine.x() + mine.width() + _metrics.gap;
			const auto right = width - _metrics.side;
			if (right - left >= _metrics.minCard) {
				item.rect = QRect(left, top, right - left, mine.height());
			} else {
				finishSection();
				item.rect = QRect(_metrics.side, top, std::max(right - _metrics.side, 0), mine.height() / 2);
				top += item.rect.height() + _metrics.gap;
			}
		}
	}
	finishSection();
	const auto heading = (_items.back().type == Type::Heading);
	_contentHeight = top - (heading ? _metrics.gap / 2 : _metrics.gap) + (heading ? _metrics.gap : _metrics.side);
	const auto &mine = _items.front().rect;
	const auto padding = st::statusCardPadding;
	_add->move(
		mine.x() + mine.width() - padding - _add->width(),
		mine.y() + mine.height() - padding - _add->height());
}

bool StatusBoard::selectable(int index) const {
	if (index < 0 || index >= int(_items.size())) {
		return false;
	}
	const auto &item = _items[index];
	return (item.type == Type::Card)
		|| (item.type == Type::Heading && item.author.section == StatusSection::Muted);
}

int StatusBoard::itemAt(QPoint point) const {
	for (auto i = 0; i != int(_items.size()); ++i) {
		if (_items[i].rect.contains(point)) {
			return selectable(i) ? i : -1;
		}
	}
	return -1;
}

void StatusBoard::paintEvent(QPaintEvent *e) {
	// On the panel's own background, down to its rounded corners.
	auto p = QPainter(this);
	const auto frame = 2 * st::statusRingWidth;
	for (auto i = 0; i != int(_items.size()); ++i) {
		const auto &item = _items[i];
		if (!item.rect.adjusted(-frame, -frame, frame, frame).intersects(e->rect())) {
			continue;
		}
		if (item.type == Type::Heading) {
			paintHeading(p, item);
		} else if (item.type == Type::Note) {
			paintNote(p, item);
		} else {
			paintCard(p, item);
		}
		if (i == _selected && _keyboard && hasFocus()) {
			auto hq = PainterHighQualityEnabler(p);
			const auto line = double(st::statusRingWidth);
			const auto heading = (item.type == Type::Heading);
			const auto out = heading ? -line / 2. : line * 1.5;
			const auto radius = heading ? st::settingsNavigationRadius : st::statusCardRadius + out;
			p.setPen(QPen(st::windowActiveTextFg->c, line));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(QRectF(item.rect).adjusted(-out, -out, out, out), radius, radius);
		}
	}
}

void StatusBoard::paintHeading(QPainter &p, const Item &item) {
	auto hq = PainterHighQualityEnabler(p);
	const auto muted = (item.author.section == StatusSection::Muted);
	const auto &rect = item.rect;
	if (muted) {
		const auto radius = st::settingsNavigationRadius;
		if (const auto over = _hover.value(item.key); over > 0.) {
			p.setOpacity(over);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(rect, radius, radius);
			p.setOpacity(1.);
		}
		if (_ripple && _rippleKey == item.key) {
			_ripple->paint(p, rect.x(), rect.y(), width());
			if (_ripple->empty()) {
				_ripple = nullptr;
			}
		}
	}
	const auto &icon = st::statusDisclosure;
	const auto left = _metrics.side;
	const auto skip = style::ConvertScale(8);
	const auto available = std::max(rect.x() + rect.width() - left - (muted ? (icon.width() + 2 * skip) : 0), 0);
	const auto label = muted
		? item.author.name + u" · "_q + QString::number(item.author.count)
		: item.author.name;
	const auto text = st::semiboldFont->elided(label, available);
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(left, rect.y() + (rect.height() - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, text);
	if (muted) {
		p.save();
		p.translate(
			left + st::semiboldFont->width(text) + skip + icon.width() / 2.,
			rect.y() + rect.height() / 2.);
		p.rotate(180. * _disclosure.value(_showMuted ? 1. : 0.));
		icon.paint(p, -icon.width() / 2, -icon.height() / 2, width());
		p.restore();
	}
}

void StatusBoard::paintNote(QPainter &p, const Item &item) {
	const auto padding = 2 * _metrics.gap;
	const auto inner = item.rect.marginsRemoved({ padding, 0, padding, 0 });
	const auto about = ranges::contains(_items, StatusSection::Viewed, [](const Item &other) {
		return other.author.section;
	})
		? u"The ones you've seen are below."_q
		: u"Your contacts' photos, videos and texts show here for a day."_q;
	const auto flags = int(Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap);
	const auto aboutHeight = QFontMetrics(st::normalFont->f)
		.boundingRect(QRect(0, 0, inner.width(), 10000), flags, about).height();
	const auto skip = style::ConvertScale(6);
	const auto &font = st::semiboldFont;
	const auto top = inner.y() + (inner.height() - font->height - skip - aboutHeight) / 2;
	p.setFont(font);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(inner.x(), top, inner.width(), font->height), Qt::AlignCenter, font->elided(item.author.name, inner.width()));
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(QRect(inner.x(), top + font->height + skip, inner.width(), aboutHeight), flags, about);
}

void StatusBoard::paintCard(QPainter &p, const Item &item) {
	auto i = _cards.find(item.key);
	if (i == _cards.end()) {
		i = _cards.insert(item.key, composeCard(item));
	}
	const auto &rect = item.rect;
	p.drawImage(rect.topLeft(), *i);
	// Over a photo the theme's own colors would hardly show.
	const auto light = item.preview.has_value();
	if (const auto over = _hover.value(item.key); over > 0.) {
		auto hq = PainterHighQualityEnabler(p);
		auto color = light ? QColor(255, 255, 255) : st::windowBoldFg->c;
		color.setAlphaF(over * (light ? .12 : .05));
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawRoundedRect(rect, st::statusCardRadius, st::statusCardRadius);
	}
	if (_ripple && _rippleKey == item.key) {
		const auto color = QColor(255, 255, 255, 48);
		_ripple->paint(p, rect.x(), rect.y(), width(), light ? &color : nullptr);
		if (_ripple->empty()) {
			_ripple = nullptr;
		}
	}
}

QImage StatusBoard::composeCard(const Item &item) {
	const auto ratio = style::DevicePixelRatio();
	const auto size = item.rect.size();
	const auto full = QRect(QPoint(), size);
	auto result = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	{
		auto p = QPainter(&result);
		auto hq = PainterHighQualityEnabler(p);
		if (!item.preview) {
			paintNothingOfMine(p, full, item.author);
		} else {
			const auto &status = *item.preview;
			const auto padding = st::statusCardPadding;
			const auto photo = st::statusCardPhoto;
			const auto visual = (status.kind == Bridge::Kind::Image || status.kind == Bridge::Kind::Video);
			paintPreview(p, full, status);
			// White words stay readable over a photo or a light color.
			const auto bright = visual || (StatusBackground(status).lightnessF() > .6);
			const auto shaded = size.height() * 2 / 5;
			PaintShade(p, QRect(0, 0, size.width(), size.height() / 3), visual ? 110 : 50, false);
			PaintShade(p, QRect(0, size.height() - shaded, size.width(), shaded), bright ? 200 : 110, true);

			const auto userpic = QRect(padding, padding, photo, photo);
			paintUserpic(p, userpic, item.author);
			const auto out = double(st::statusRingWidth) * 1.5;
			PaintStatusRing(
				p,
				QRectF(userpic).adjusted(-out, -out, out, out),
				item.author.segments,
				st::windowBgActive->c,
				QColor(255, 255, 255, kSeenRingAlpha));
			PaintDuration(p, full, status, userpic.y() + userpic.height() / 2);

			const auto mine = (item.author.section == StatusSection::Mine);
			const auto available = size.width() - 2 * padding - (mine ? st::statusCardAdd + padding / 2 : 0);
			const auto &nameFont = st::semiboldFont;
			const auto &infoFont = st::statusCardInfoFont;
			const auto infoTop = size.height() - padding - infoFont->height;
			const auto ago = StatusAgo(item.author.newest);
			auto info = StatusCountText(item.author.count) + u" · "_q + ago;
			if (infoFont->width(info) > available) {
				info = ago; // the ring shows how many
			}
			p.setPen(st::mediaviewControlFg);
			p.setFont(nameFont);
			p.drawText(padding, infoTop - nameFont->height + nameFont->ascent, nameFont->elided(item.author.name, available));
			p.setFont(infoFont);
			p.setOpacity(.85);
			p.drawText(padding, infoTop + infoFont->ascent, infoFont->elided(info, available));
		}
	}
	result = Images::Round(std::move(result), Images::CornersMaskRef(_corners));
	result.setDevicePixelRatio(ratio);
	return result;
}

void StatusBoard::paintNothingOfMine(QPainter &p, QRect rect, const StatusAuthor &author) {
	p.fillRect(rect, st::windowBgOver);
	const auto photo = st::statusCardPhotoEmpty;
	const auto badge = photo * 3 / 8;
	const auto skip = _metrics.gap;
	const auto padding = st::statusCardPadding;
	const auto &titleFont = st::semiboldFont;
	const auto &aboutFont = st::statusCardInfoFont;
	const auto about = u"Share a photo, a video or a few words."_q;
	const auto flags = int(Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap);
	const auto width = rect.width() - 2 * padding;
	const auto aboutHeight = QFontMetrics(aboutFont->f)
		.boundingRect(QRect(0, 0, width, 10000), flags, about).height();
	const auto textSkip = style::ConvertScale(4);
	const auto height = photo + skip + titleFont->height + textSkip + aboutHeight;
	auto top = rect.y() + (rect.height() - height) / 2;
	const auto userpic = QRect(rect.x() + (rect.width() - photo) / 2, top, photo, photo);
	paintUserpic(p, userpic, author);
	const auto plus = QRect(
		userpic.x() + photo - badge + badge / 8,
		userpic.y() + photo - badge + badge / 8,
		badge,
		badge);
	const auto line = st::statusRingWidth;
	p.setPen(Qt::NoPen);
	p.setBrush(st::windowBgOver);
	p.drawEllipse(plus.marginsAdded({ line, line, line, line }));
	p.setBrush(st::activeButtonBg);
	p.drawEllipse(plus);
	AddStatusButton::PaintPlus(p, plus, st::activeButtonFg->c);
	top += photo + skip;
	p.setFont(titleFont);
	p.setPen(st::windowBoldFg);
	p.drawText(QRect(rect.x() + padding, top, width, titleFont->height), Qt::AlignCenter, titleFont->elided(u"Add status"_q, width));
	top += titleFont->height + textSkip;
	p.setFont(aboutFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(QRect(rect.x() + padding, top, width, aboutHeight), flags, about);
}

void StatusBoard::paintPreview(QPainter &p, QRect rect, const Bridge::Message &status) {
	const auto padding = st::statusCardPadding;
	const auto infoHeight = st::semiboldFont->height + st::statusCardInfoFont->height;
	const auto middle = rect.marginsRemoved({
		padding,
		padding + st::statusCardPhoto + padding / 2,
		padding,
		padding + infoHeight + padding / 2,
	});
	if (status.kind == Bridge::Kind::Image || status.kind == Bridge::Kind::Video) {
		const auto image = picture(status);
		p.fillRect(rect, st::mediaviewVideoBg->c);
		p.drawImage(rect, image, Ui::Whatagram::CoverSourceRect(image.size(), rect.size()));
		return;
	}
	p.fillRect(rect, StatusBackground(status));
	if (status.kind == Bridge::Kind::Voice || status.kind == Bridge::Kind::Audio) {
		const auto height = std::min(middle.height(), middle.width() / 2);
		const auto waves = QRect(middle.x(), middle.y() + (middle.height() - height) / 2, middle.width(), height);
		PaintWaves(p, waves, status.media ? status.media->waveform : QByteArray());
	} else {
		p.setPen(status.statusTextColor ? QColor::fromRgba(status.statusTextColor) : st::mediaviewControlFg->c);
		PaintStatusText(p, middle, status);
	}
}

void StatusBoard::paintUserpic(QPainter &p, QRect rect, const StatusAuthor &author) {
	auto i = _userpics.find(author.sender);
	if (i == _userpics.end()) {
		i = _userpics.insert(author.sender, QImage::fromData(_core->pictureBytes(author.sender)));
	}
	if (i->isNull()) {
		// "My status" is a label, not a name to take initials from.
		const auto mine = (author.section == StatusSection::Mine);
		Ui::Whatagram::PaintInitialsUserpic(p, rect.x(), rect.y(), rect.width(), author.sender, mine ? _core->cachedProfile().name : author.name);
		return;
	}
	// As a brush: a clip path would leave its edge jagged.
	const auto source = Ui::Whatagram::CoverSourceRect(i->size(), rect.size());
	auto brush = QBrush(i->copy(source.toAlignedRect())
		.scaled(rect.size() * style::DevicePixelRatio(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
	const auto scale = 1. / style::DevicePixelRatio();
	brush.setTransform(QTransform::fromScale(scale, scale) * QTransform::fromTranslate(rect.x(), rect.y()));
	p.setPen(Qt::NoPen);
	p.setBrush(brush);
	p.drawEllipse(rect);
}

QImage StatusBoard::picture(const Bridge::Message &status) {
	const auto &id = status.id;
	if (const auto i = _pictures.constFind(id); i != _pictures.cend()) {
		return *i;
	}
	if (status.media && status.media->cached && !_reading.contains(id)) {
		_reading.insert(id);
		// Large enough for the widest card, so resizing reads it once.
		const auto width = _metrics.card * 4 / 3 * style::DevicePixelRatio();
		const auto height = width * 29 / 20;
		const auto done = [=](QImage image) {
			if (!image.isNull()) {
				_pictures.insert(id, std::move(image));
				forgetCards();
			}
		};
		const auto video = (status.kind == Bridge::Kind::Video);
		crl::on_main(this, [=, mime = status.media->mime] {
			auto stream = _core->openMediaStream(u"status@broadcast"_q, id);
			if (video) {
				Ui::Whatagram::ReadVideoPreview(this, std::move(stream), mime, { 2 * height, 2 * height }, done);
			} else {
				Ui::Whatagram::ReadMediaPreview(this, std::move(stream), { width, height }, false, done);
			}
		});
	}
	if (auto image = QImage::fromData(status.media ? status.media->thumbnail : QByteArray()); !image.isNull()) {
		return Ui::Whatagram::ShouldBlurThumbnail(image)
			? Ui::Whatagram::BlurThumbnail(image)
			: image;
	}
	return Ui::Whatagram::PlaceholderBlur(id, st::windowBgActive->c);
}

void StatusBoard::updateHover(QPoint point) {
	const auto over = itemAt(point);
	_hover.setOver(
		(over >= 0) ? std::make_optional(_items[over].key) : std::nullopt,
		[=] { update(); });
	setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
}

void StatusBoard::mouseMoveEvent(QMouseEvent *e) {
	updateHover(e->pos());
}

void StatusBoard::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
	RpWidget::leaveEventHook(e);
}

void StatusBoard::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto index = itemAt(e->pos());
	if (index < 0) {
		return;
	}
	setFocus(Qt::MouseFocusReason);
	_keyboard = false;
	_selected = _pressed = index;
	const auto &item = _items[index];
	const auto radius = (item.type == Type::Heading)
		? st::settingsNavigationRadius
		: st::statusCardRadius;
	_rippleKey = item.key;
	_ripple = std::make_unique<Ui::RippleAnimation>(
		st::defaultRippleAnimation,
		Ui::RippleAnimation::RoundRectMask(item.rect.size(), radius),
		[=] { update(); });
	_ripple->add(e->pos() - item.rect.topLeft());
	update();
}

void StatusBoard::mouseReleaseEvent(QMouseEvent *e) {
	if (_ripple) {
		_ripple->lastStop();
	}
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == itemAt(e->pos())) {
		activate(pressed);
	}
}

void StatusBoard::contextMenuEvent(QContextMenuEvent *e) {
	if (e->reason() == QContextMenuEvent::Keyboard) {
		if (selectable(_selected)) {
			showMenu(_selected, mapToGlobal(_items[_selected].rect.center()));
		}
	} else if (const auto index = itemAt(e->pos()); index >= 0) {
		showMenu(index, e->globalPos());
	}
}

void StatusBoard::showMenu(int index, QPoint globalPosition) {
	const auto &item = _items[index];
	if (item.type != Type::Card) {
		return;
	}
	const auto mine = (item.author.section == StatusSection::Mine);
	const auto sender = item.author.sender;
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	if (item.preview) {
		_menu->addAction(u"View status"_q, [=, key = item.key] {
			const auto i = ranges::find(_items, key, &Item::key);
			if (i != end(_items)) {
				activate(int(i - begin(_items)));
			}
		}, &st::menuIconStatus);
	}
	if (mine) {
		_menu->addAction(u"New status"_q, [=] {
			ShowStatusComposer(_overlayParent, _core);
		}, &st::menuIconAdd);
	} else {
		const auto muted = (item.author.section == StatusSection::Muted);
		_menu->addAction(
			muted ? u"Unmute status updates"_q : u"Mute status updates"_q,
			[=] { _core->muteStatus(sender, !muted); },
			muted ? &st::menuIconUnmute : &st::menuIconMute);
	}
	_menu->popup(globalPosition);
}

void StatusBoard::activate(int index) {
	if (!selectable(index)) {
		return;
	}
	const auto &item = _items[index];
	if (item.type == Type::Heading) {
		toggleMuted();
	} else if (!item.preview) {
		ShowStatusComposer(_overlayParent, _core);
	} else {
		const auto mine = (item.author.section == StatusSection::Mine);
		Ui::CreateChild<StatusViewer>(
			_overlayParent.get(),
			_core,
			mine ? QString() : item.author.sender);
	}
}

void StatusBoard::toggleMuted() {
	const auto from = _disclosure.value(_showMuted ? 1. : 0.);
	_showMuted = !_showMuted;
	_disclosure.start([=] { update(); }, from, _showMuted ? 1. : 0., 180, anim::easeOutCirc);
	refresh();
	const auto heading = ranges::find(_items, u"muted"_q, &Item::key);
	if (_showMuted && heading != end(_items) && heading + 1 != end(_items)) {
		// The cards just shown, not only their heading.
		_scroll->scrollToY(heading->rect.y(), (heading + 1)->rect.bottom() + 1 + _metrics.gap);
	}
}

void StatusBoard::select(int index) {
	if (!selectable(index)) {
		return;
	}
	_selected = index;
	_keyboard = true;
	const auto &item = _items[index];
	setAccessibleDescription((item.type == Type::Card && item.preview)
		? item.author.name + u", "_q + StatusCountText(item.author.count) + u", "_q + StatusAgo(item.author.newest)
		: (item.type == Type::Card)
		? u"Add status"_q
		: item.author.name);
	const auto frame = 2 * st::statusRingWidth;
	_scroll->scrollToY(item.rect.y() - frame, item.rect.bottom() + 1 + frame);
	update();
}

void StatusBoard::keyPressEvent(QKeyEvent *e) {
	const auto key = Qt::Key(e->key());
	const auto arrow = (key == Qt::Key_Left)
		|| (key == Qt::Key_Right)
		|| (key == Qt::Key_Up)
		|| (key == Qt::Key_Down);
	if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
		if (_selected >= 0) {
			activate(_selected);
		} else {
			select(0);
		}
	} else if (arrow && _selected < 0) {
		select(0);
	} else if (arrow) {
		auto rects = std::vector<QRect>();
		for (auto i = 0; i != int(_items.size()); ++i) {
			rects.push_back(selectable(i) ? _items[i].rect : QRect());
		}
		// The first press after the mouse only shows where it is.
		select(_keyboard ? StatusGridStep(rects, _selected, key) : _selected);
	} else if (key == Qt::Key_Home) {
		select(0);
	} else if (key == Qt::Key_End) {
		select(int(_items.size()) - 1);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

void StatusBoard::focusInEvent(QFocusEvent *e) {
	if (e->reason() == Qt::TabFocusReason || e->reason() == Qt::BacktabFocusReason) {
		select(std::max(_selected, 0));
	}
	update();
}

void StatusBoard::focusOutEvent(QFocusEvent *e) {
	update();
}

StatusLayer::StatusLayer(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Status"_q)
, _scroll(this, st::dialogsScrollArea)
, _close(this, st::infoBoxClose) {
	setObjectName(u"statusLayer"_q);
	_board = _scroll->setOwnedWidget(object_ptr<StatusBoard>(
		_scroll.data(),
		parent,
		core));
	_board->show();
	_close->setAccessibleName(u"Close status"_q);
	_close->setClickedCallback([=] { dismiss(); });
	setCloseShown(false); // the one above also lets go of the board
	const auto escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
	escape->setContext(Qt::WidgetWithChildrenShortcut);
	connect(escape, &QShortcut::activated, this, [=] { dismiss(); });
	_board->layoutChanges() | rpl::on_next([=] { relayout(); }, lifetime());
	relayout();
	show();
	Ui::Whatagram::FadeInLayer(this);
	focusList();
}

void StatusLayer::focusList() {
	raise();
	_board->setFocus(Qt::ShortcutFocusReason);
}

void StatusLayer::dismiss() {
	_board->clearFocus();
	close();
}

int StatusLayer::preferredWidth() const {
	return _board ? _board->preferredWidth() : LayerPanel::preferredWidth();
}

int StatusLayer::layoutContent(int left, int top, int width) {
	if (!_board) {
		return 0;
	}
	const auto panelWidth = std::max(0, width + st::forwardPadding.left() + st::forwardPadding.right());
	// As tall as the cards, up to a limit or the window's own height.
	const auto available = height() - 2 * st::forwardMargin - titleHeight();
	const auto viewport = std::max(
		std::min({ _board->contentHeight(panelWidth), available, int(st::statusPopupMaxHeight) }),
		0);
	const auto x = left - st::forwardPadding.left();
	_scroll->setGeometry(x, top, panelWidth, viewport);
	_close->moveToLeft(x + panelWidth - _close->width(), top - titleHeight());
	return viewport;
}

} // namespace Window
