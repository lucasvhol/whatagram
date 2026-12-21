// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/emoji_panel.h"
#include "ui/system_emoji.h"
#include "ui/box_chrome.h"
#include "ui/sticker_player.h"
#include "base/unique_qptr.h"
#include "ui/widgets/popup_menu.h"

#include "core/application.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "emoji_suggestions.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSettings>
#include <QtCore/QTimer>
#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kRecentLimit = 32; // four rows

using Section = Ui::Emoji::Section;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

std::vector<EmojiPtr> LoadRecent() {
	auto result = std::vector<EmojiPtr>();
	const auto list = Settings().value(u"emoji/recent"_q).toStringList();
	for (const auto &text : list) {
		if (const auto emoji = Ui::Emoji::Find(text)) {
			result.push_back(emoji);
		}
	}
	return result;
}

struct SectionInfo {
	Section section;
	QString title;
	const style::IconButton *tab;
};

const std::vector<SectionInfo> &Sections() {
	static const auto result = std::vector<SectionInfo>{
		{ Section::Recent, u"Frequently used"_q, &st::emojiPanTabRecent },
		{ Section::People, u"Smileys & People"_q, &st::emojiPanTabPeople },
		{ Section::Nature, u"Animals & Nature"_q, &st::emojiPanTabNature },
		{ Section::Food, u"Food & Drink"_q, &st::emojiPanTabFood },
		{ Section::Activity, u"Activity"_q, &st::emojiPanTabActivity },
		{ Section::Travel, u"Travel & Places"_q, &st::emojiPanTabTravel },
		{ Section::Objects, u"Objects"_q, &st::emojiPanTabObjects },
		{ Section::Symbols, u"Symbols & Flags"_q, &st::emojiPanTabSymbols },
	};
	return result;
}

} // namespace

void RememberEmoji(EmojiPtr emoji) {
	auto list = Settings().value(u"emoji/recent"_q).toStringList();
	const auto text = emoji->text();
	list.removeAll(text);
	list.prepend(text);
	while (list.size() > kRecentLimit) {
		list.removeLast();
	}
	auto settings = Settings();
	settings.setValue(u"emoji/recent"_q, list);
}

class EmojiList final : public Ui::RpWidget {
public:
	explicit EmojiList(QWidget *parent);

	void setRecent(std::vector<EmojiPtr> recent);
	// Shows only the emoji found for a search (empty query: everything).
	void setSearch(const QString &query, std::vector<EmojiPtr> found);
	[[nodiscard]] bool searching() const {
		return !_query.isEmpty();
	}
	void choose(EmojiPtr emoji) {
		_chosen.fire_copy(emoji);
	}
	[[nodiscard]] int sectionTop(int index) const;
	[[nodiscard]] int sectionAt(int y) const;
	[[nodiscard]] rpl::producer<EmojiPtr> chosen() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Block {
		QString title;
		std::vector<EmojiPtr> emoji;
		int top = 0;
		int height = 0;
	};
	struct Cell {
		int block = -1;
		int index = -1;
		explicit operator bool() const { return block >= 0; }
		friend bool operator==(Cell, Cell) = default;
	};

	[[nodiscard]] int gridLeft() const;
	[[nodiscard]] Cell cellAt(QPoint point) const;
	[[nodiscard]] QRect cellRect(Cell cell) const;
	void setSelected(Cell cell);

	std::vector<Block> _blocks;
	// While searching, _blocks holds the results; the categories wait here.
	std::vector<Block> _categories;
	QString _query;
	Cell _selected;
	Cell _pressed;
	Ui::Whatagram::HoverAnimator<int> _hover;
	rpl::event_stream<EmojiPtr> _chosen;
};

EmojiList::EmojiList(QWidget *parent) : RpWidget(parent) {
	setMouseTracking(true);
	for (const auto &info : Sections()) {
		auto block = Block{ .title = info.title };
		if (info.section != Section::Recent) {
			for (const auto emoji : Ui::Emoji::GetSection(info.section)) {
				block.emoji.push_back(emoji);
			}
		}
		_blocks.push_back(std::move(block));
	}
}

void EmojiList::setRecent(std::vector<EmojiPtr> recent) {
	auto &categories = searching() ? _categories : _blocks;
	categories.front().emoji = std::move(recent);
	_selected = _pressed = Cell();
	resizeToWidth(width());
	update();
}

void EmojiList::setSearch(const QString &query, std::vector<EmojiPtr> found) {
	const auto was = searching();
	_query = query;
	if (!searching()) {
		if (was) {
			_blocks = std::move(_categories);
			_categories.clear();
		}
	} else {
		if (!was) {
			_categories = std::move(_blocks);
		}
		_blocks = { Block{ .title = u"Search results"_q, .emoji = std::move(found) } };
	}
	_selected = _pressed = Cell();
	_hover.clear([=] { update(); });
	resizeToWidth(width());
	update();
}

rpl::producer<EmojiPtr> EmojiList::chosen() const {
	return _chosen.events();
}

int EmojiList::gridLeft() const {
	return (width() - st::emojiPanColumns * st::emojiPanCell) / 2;
}

int EmojiList::resizeGetHeight(int newWidth) {
	auto top = 0;
	for (auto &block : _blocks) {
		block.top = top;
		const auto rows = (int(block.emoji.size()) + st::emojiPanColumns - 1)
			/ st::emojiPanColumns;
		// An empty "frequently used" takes no room.
		block.height = rows
			? (st::emojiPanHeaderHeight + rows * st::emojiPanCell)
			: 0;
		top += block.height;
	}
	return top + st::emojiPanSidePadding;
}

int EmojiList::sectionTop(int index) const {
	return (index >= 0 && index < int(_blocks.size())) ? _blocks[index].top : 0;
}

int EmojiList::sectionAt(int y) const {
	for (auto i = int(_blocks.size()); i != 0;) {
		--i;
		if (_blocks[i].height > 0 && _blocks[i].top <= y) {
			return i;
		}
	}
	return 0;
}

QRect EmojiList::cellRect(Cell cell) const {
	const auto &block = _blocks[cell.block];
	const auto row = cell.index / st::emojiPanColumns;
	const auto column = cell.index % st::emojiPanColumns;
	return QRect(
		gridLeft() + column * st::emojiPanCell,
		block.top + st::emojiPanHeaderHeight + row * st::emojiPanCell,
		st::emojiPanCell,
		st::emojiPanCell);
}

EmojiList::Cell EmojiList::cellAt(QPoint point) const {
	const auto x = point.x() - gridLeft();
	if (x < 0 || x >= st::emojiPanColumns * st::emojiPanCell) {
		return {};
	}
	for (auto i = 0; i != int(_blocks.size()); ++i) {
		const auto &block = _blocks[i];
		const auto y = point.y() - block.top - st::emojiPanHeaderHeight;
		if (block.height == 0 || y < 0 || point.y() >= block.top + block.height) {
			continue;
		}
		const auto index = (y / st::emojiPanCell) * st::emojiPanColumns
			+ (x / st::emojiPanCell);
		return (index < int(block.emoji.size())) ? Cell{ i, index } : Cell();
	}
	return {};
}

void EmojiList::setSelected(Cell cell) {
	if (_selected == cell) {
		return;
	}
	_selected = cell;
	const auto key = cell ? std::optional{ cell.block * 10000 + cell.index } : std::nullopt;
	_hover.setOver(key, [=] { update(); });
	setCursor(_selected ? style::cur_pointer : style::cur_default);
	update();
}

void EmojiList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::emojiPanBg);
	if (searching() && _blocks.front().emoji.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::emojiPanHeaderFg);
		p.drawText(
			QRect(0, 0, width(), 3 * st::emojiPanCell),
			Qt::AlignCenter | Qt::TextWordWrap,
			u"No emoji found for \u201C%1\u201D."_q.arg(_query));
		return;
	}

	const auto shown = st::emojiPanEmojiSize;
	const auto skip = (st::emojiPanCell - shown) / 2;
	for (auto i = 0; i != int(_blocks.size()); ++i) {
		const auto &block = _blocks[i];
		if (!block.height
			|| block.top + block.height <= clip.top()
			|| block.top >= clip.bottom() + 1) {
			continue;
		}
		p.setFont(st::emojiPanHeaderFont);
		p.setPen(st::emojiPanHeaderFg);
		p.drawText(
			gridLeft() + skip / 2,
			block.top + st::emojiPanHeaderTop + st::emojiPanHeaderFont->ascent,
			block.title);
		for (auto index = 0; index != int(block.emoji.size()); ++index) {
			const auto rect = cellRect({ i, index });
			if (!rect.intersects(clip)) {
				continue;
			}
			const auto hover = _hover.value(i * 10000 + index);
			if (hover > 0.) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				auto bg = st::windowBgOver->c;
				bg.setAlphaF(bg.alphaF() * hover);
				p.setBrush(bg);
				p.drawRoundedRect(
					rect.marginsRemoved({ 1, 1, 1, 1 }),
					st::emojiPanHoverRadius,
					st::emojiPanHoverRadius);
			}
			Ui::Whatagram::DrawEmoji(
				p,
				block.emoji[index],
				shown,
				rect.x() + skip,
				rect.y() + skip);
		}
	}
}

void EmojiList::mouseMoveEvent(QMouseEvent *e) {
	setSelected(cellAt(e->pos()));
}

void EmojiList::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = cellAt(e->pos());
	}
}

void EmojiList::mouseReleaseEvent(QMouseEvent *e) {
	const auto pressed = std::exchange(_pressed, Cell());
	if (e->button() == Qt::LeftButton && pressed && pressed == cellAt(e->pos())) {
		_chosen.fire_copy(_blocks[pressed.block].emoji[pressed.index]);
	}
}

void EmojiList::leaveEventHook(QEvent *e) {
	setSelected({});
}

// The emoji whose names match the words: "heart" finds ❤️, 😍, 💔...
// (lib_ui's emoji suggestions, the ":heart" autocomplete's data).
[[nodiscard]] static std::vector<EmojiPtr> EmojiForQuery(const QString &query) {
	auto result = std::vector<EmojiPtr>();
	const auto words = query.trimmed().toLower();
	if (words.isEmpty()) {
		return result;
	}
	const auto utf16 = Ui::Emoji::utf16string(
		reinterpret_cast<const Ui::Emoji::utf16char*>(words.utf16()),
		words.size());
	for (const auto &suggestion : Ui::Emoji::GetSuggestions(utf16)) {
		const auto emoji = suggestion.emoji();
		const auto found = Ui::Emoji::Find(QString::fromUtf16(
			reinterpret_cast<const char16_t*>(emoji.data()),
			emoji.size()));
		if (found && ranges::find(result, found) == end(result)) {
			result.push_back(found);
		}
	}
	return result;
}

int EmojiPanel::NaturalWidth() {
	return st::emojiPanColumns * st::emojiPanCell + 2 * st::emojiPanSidePadding;
}

// A grid of recently seen stickers; images load lazily from the cache and
// missing ones are downloaded once.
class StickerList final : public Ui::RpWidget {
public:
	explicit StickerList(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
		_animTimer.setInterval(33);
		connect(&_animTimer, &QTimer::timeout, [=] { tickAnimations(); });
	}

	void setSource(StickerSource source) {
		_source = std::move(source);
	}

	void refresh() {
		if (!_source.list) {
			return;
		}
		auto stickers = _source.list();
		// Keep decoded images of stickers still listed.
		auto images = std::map<QString, QPixmap>();
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			if (!_images[i].isNull()) {
				images.emplace(_stickers[i].chat + u'\n' + _stickers[i].id, _images[i]);
			}
		}
		_stickers = std::move(stickers);
		_images.assign(_stickers.size(), QPixmap());
		_players.clear();
		_animTimer.stop();
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			const auto j = images.find(_stickers[i].chat + u'\n' + _stickers[i].id);
			if (j != images.end()) {
				_images[i] = j->second;
			}
		}
		_over = -1;
	_hover.reset();
		resizeToWidth(width());
		update();
	}

	// Cached files arrived: look again at the ones not shown yet.
	void refreshCached() {
		if (!_source.list) {
			return;
		}
		const auto fresh = _source.list();
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			for (const auto &one : fresh) {
				if (one.chat == _stickers[i].chat && one.id == _stickers[i].id) {
					_stickers[i].cached = one.cached;
				}
			}
		}
		update();
	}

	[[nodiscard]] rpl::producer<Bridge::Sticker> chosen() const {
		return _chosen.events();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		// WhatsApp's sections: favorites, then recent.
		_rects.assign(_stickers.size(), QRect());
		_headers.clear();
		const auto size = std::max((newWidth - 2 * st::emojiPanSidePadding) / kColumns, 1);
		auto y = st::emojiPanSidePadding;
		auto column = 0;
		auto section = -1;
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			const auto kind = _stickers[i].favorite ? 0 : 1;
			if (kind != section) {
				if (column) {
					y += size;
					column = 0;
				}
				section = kind;
				_headers.push_back({ y, (kind == 0) ? u"Favorites"_q : u"Recent"_q });
				y += st::emojiPanHeaderHeight;
			}
			_rects[i] = QRect(st::emojiPanSidePadding + column * size, y, size, size);
			if (++column == kColumns) {
				column = 0;
				y += size;
			}
		}
		if (column) {
			y += size;
		}
		return std::max(y + st::emojiPanSidePadding, 1);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::emojiPanBg);
		if (_stickers.empty()) {
			p.setFont(st::normalFont);
			p.setPen(st::emojiPanHeaderFg);
			p.drawText(
				rect().marginsRemoved({ 20, 0, 20, 0 }),
				Qt::AlignCenter | Qt::TextWordWrap,
				u"Your favorite stickers (star one on your phone) and the ones you send appear here."_q);
			return;
		}
		p.setFont(st::emojiPanHeaderFont);
		p.setPen(st::emojiPanHeaderFg);
		for (const auto &[top, title] : _headers) {
			p.drawText(
				st::emojiPanSidePadding + 6,
				top + (st::emojiPanHeaderHeight - st::emojiPanHeaderFont->height) / 2 + st::emojiPanHeaderFont->ascent,
				title);
		}
		const auto size = cell();
		auto anyAnimated = false;
		const auto now = crl::now();
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			const auto r = cellRect(i);
			if (!r.intersects(e->rect())) {
				continue;
			}
			const auto hover = _hover.value(i);
			if (hover > 0.) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				auto bg = st::windowBgOver->c;
				bg.setAlphaF(bg.alphaF() * hover);
				p.setBrush(bg);
				p.drawRoundedRect(r.marginsRemoved({ 2, 2, 2, 2 }), st::emojiPanHoverRadius, st::emojiPanHoverRadius);
			}
			auto &image = _images[i];
			auto &sticker = _stickers[i];
			const auto ratio = devicePixelRatioF();
			const auto inner = int((size - 8) * ratio);
			if (sticker.cached && _source.bytes && !_players.contains(i) && !_staticStickers.contains(i)) {
				const auto bytes = _source.bytes(sticker);
				auto player = std::make_unique<Ui::Whatagram::StickerPlayer>(bytes, QSize(inner, inner));
				if (player->animated()) {
					_players.emplace(i, std::move(player));
				} else {
					_staticStickers.insert(i);
					if (image.isNull()) {
						auto decoded = QImage();
						decoded.loadFromData(bytes);
						if (decoded.isNull() && player->lottie()) {
							decoded = player->frame();
						}
						if (!decoded.isNull()) {
							image = QPixmap::fromImage(decoded.scaled(
								QSize(inner, inner),
								Qt::KeepAspectRatio,
								Qt::SmoothTransformation));
							image.setDevicePixelRatio(ratio);
						}
					}
				}
			} else if (image.isNull() && sticker.cached && _source.bytes && _staticStickers.contains(i)) {
				const auto bytes = _source.bytes(sticker);
				auto decoded = QImage();
				decoded.loadFromData(bytes);
				if (decoded.isNull()) {
					decoded = Ui::Whatagram::StickerPlayer(bytes, QSize(inner, inner)).frame();
				}
				if (!decoded.isNull()) {
					image = QPixmap::fromImage(decoded.scaled(
						QSize(inner, inner),
						Qt::KeepAspectRatio,
						Qt::SmoothTransformation));
					image.setDevicePixelRatio(ratio);
				}
			} else if (!sticker.cached && _source.download && _requested.insert(sticker.chat + u'\n' + sticker.id).second) {
				_source.download(sticker);
			}
			const auto drawScale = 1. + 0.06 * hover;
			if (const auto pit = _players.find(i); pit != _players.end() && pit->second) {
				anyAnimated = true;
				_painted[i] = now;
				auto frame = pit->second->frame();
				if (!frame.isNull()) {
					frame.setDevicePixelRatio(ratio);
					const auto shown = QSizeF(frame.size()) / ratio;
					p.save();
					p.translate(r.center() + QPointF(0.5, 0.5));
					p.scale(drawScale, drawScale);
					p.drawImage(QRectF(-shown.width() / 2., -shown.height() / 2., shown.width(), shown.height()), frame);
					p.restore();
				}
			} else if (!image.isNull()) {
				const auto shown = QSizeF(image.size()) / image.devicePixelRatio();
				p.save();
				p.translate(r.center() + QPointF(0.5, 0.5));
				p.scale(drawScale, drawScale);
				p.drawPixmap(QPointF(-shown.width() / 2., -shown.height() / 2.), image);
				p.restore();
			}
		}
		if (anyAnimated && !anim::Disabled() && !_animTimer.isActive()) {
			_animTimer.start();
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto index = indexAt(e->pos());
		if (_over != index) {
			_over = index;
			_hover.setOver((index >= 0) ? std::optional{ index } : std::nullopt, [=] { update(); });
			setCursor(index >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			if (const auto index = indexAt(e->pos()); index >= 0) {
				_chosen.fire_copy(_stickers[index]);
			}
		}
	}

	void contextMenuEvent(QContextMenuEvent *e) override {
		const auto index = indexAt(e->pos());
		if (index < 0) {
			return;
		}
		const auto sticker = _stickers[index];
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		_menu->addAction(
			sticker.favorite ? u"Remove from Favorites"_q : u"Add to Favorites"_q,
			[=] { _favoriteToggles.fire_copy(sticker); },
			sticker.favorite ? &st::menuIconUnfave : &st::menuIconFave);
		// The panel's dropdown hides when the mouse leaves it, and the menu
		// takes the mouse: it stays open while the menu is up.
		_menuShown.fire(true);
		_menu->setDestroyedCallback(crl::guard(this, [=] { _menuShown.fire(false); }));
		_menu->popup(e->globalPos());
	}

public:
	[[nodiscard]] rpl::producer<Bridge::Sticker> favoriteToggles() const {
		return _favoriteToggles.events();
	}
	[[nodiscard]] rpl::producer<bool> menuShown() const {
		return _menuShown.events();
	}

protected:

	void leaveEventHook(QEvent *e) override {
		_over = -1;
		_hover.clear([=] { update(); });
		update();
	}

	void hideEvent(QHideEvent *e) override {
		_animTimer.stop();
		RpWidget::hideEvent(e);
	}

private:
	static constexpr auto kColumns = 4;

	void tickAnimations() {
		if (!isVisible() || anim::Disabled()) {
			_animTimer.stop();
			return;
		}
		const auto now = crl::now();
		auto dirty = false;
		for (auto it = _players.begin(); it != _players.end();) {
			const auto pit = _painted.find(it->first);
			if (pit != _painted.end() && now - pit->second > 500) {
				it = _players.erase(it);
				continue;
			}
			if (it->second && it->second->advance(now)) {
				dirty = true;
			}
			++it;
		}
		if (_players.empty()) {
			_animTimer.stop();
		} else if (dirty) {
			update();
		}
	}

	int cell() const {
		return (width() - 2 * st::emojiPanSidePadding) / kColumns;
	}
	QRect cellRect(int index) const {
		return (index < int(_rects.size())) ? _rects[index] : QRect();
	}
	int indexAt(QPoint point) const {
		for (auto i = 0; i != int(_stickers.size()); ++i) {
			if (cellRect(i).contains(point)) {
				return i;
			}
		}
		return -1;
	}

	StickerSource _source;
	std::vector<Bridge::Sticker> _stickers;
	std::vector<QPixmap> _images;
	std::vector<QRect> _rects;
	std::vector<std::pair<int, QString>> _headers;
	std::set<QString> _requested;
	std::map<int, std::unique_ptr<Ui::Whatagram::StickerPlayer>> _players;
	std::set<int> _staticStickers;
	std::map<int, crl::time> _painted;
	QTimer _animTimer;
	Ui::Whatagram::HoverAnimator<int> _hover;
	int _over = -1;
	rpl::event_stream<Bridge::Sticker> _chosen;
	rpl::event_stream<Bridge::Sticker> _favoriteToggles;
	rpl::event_stream<bool> _menuShown;
	base::unique_qptr<Ui::PopupMenu> _menu;
};

EmojiPanel::EmojiPanel(QWidget *parent)
: RpWidget(parent)
, _scroll(this)
, _stickerScroll(this)
, _search(
	this,
	st::emojiPanSearchField,
	Ui::InputField::Mode::SingleLine,
	rpl::single(u"Search emoji"_q)) {
	setMouseTracking(true);
	_stickers = _stickerScroll->setOwnedWidget(object_ptr<StickerList>(_stickerScroll.data()));
	_stickers->show();
	_stickerScroll->hide();
	_list = _scroll->setOwnedWidget(object_ptr<EmojiList>(_scroll.data()));
	_list->show(); // ElasticScroll shows only widgets it reparents.
	_scroll->scrolls() | rpl::on_next([=] {
		updateActiveTab();
	}, lifetime());
	_search->changes() | rpl::on_next([=] {
		const auto query = _search->getLastText().trimmed();
		_list->setSearch(query, EmojiForQuery(query));
		_scroll->scrollToY(0);
		updateActiveTab();
	}, lifetime());
	_search->submits() | rpl::on_next([=] {
		// Enter takes the best match, as a click on it would.
		const auto found = EmojiForQuery(_search->getLastText());
		if (!found.empty()) {
			_list->choose(found.front());
		}
	}, lifetime());
	_search->cancelled() | rpl::on_next([=] {
		_search->clear();
	}, lifetime());

	const auto &sections = Sections();
	for (auto i = 0; i != int(sections.size()); ++i) {
		auto tab = object_ptr<Ui::IconButton>(this, *sections[i].tab);
		tab->setClickedCallback([=] {
			scrollToCategory(i);
		});
		_tabs.push_back(std::move(tab));
	}
	// The container (InnerDropdown) sets our width; we set our height.
	resizeToWidth(NaturalWidth());
	refreshRecent();
}

void EmojiPanel::scrollToCategory(int index) {
	// A category tab leaves the search for the full list.
	if (_list->searching()) {
		_search->clear();
	}
	const auto target = _list->sectionTop(index);
	const auto from = _scroll->scrollTop();
	if (from == target || anim::Disabled()) {
		_scrollAnim.stop();
		_scroll->scrollToY(target);
		return;
	}
	_scrollAnim.start([=] {
		const auto t = _scrollAnim.value(1.);
		_scroll->scrollToY(int(std::round(from + (target - from) * t)));
	}, 0., 1., 180, anim::easeOutCubic);
}

int EmojiPanel::resizeGetHeight(int newWidth) {
	const auto top = st::emojiPanModeTabsHeight;
	const auto listHeight = st::emojiPanHeight - st::emojiPanTabsHeight;
	const auto searchMargin = st::emojiPanSidePadding;
	const auto searchTop = top + searchMargin / 2;
	_search->resizeToWidth(newWidth - 2 * searchMargin);
	_search->moveToLeft(searchMargin, searchTop);
	const auto emojiTop = searchTop + _search->height() + searchMargin / 2;
	_scroll->setGeometry(0, emojiTop, newWidth, listHeight - emojiTop);
	_stickerScroll->setGeometry(0, top, newWidth, st::emojiPanHeight - top);
	_stickers->resizeToWidth(newWidth);
	_list->resizeToWidth(newWidth);
	// Center the visible tabs ("frequently used" hides while empty).
	const auto shown = int(ranges::count_if(_tabs, [](const auto &tab) {
		return !tab->isHidden();
	}));
	auto left = (newWidth - shown * st::emojiPanTab.width) / 2;
	for (const auto &tab : _tabs) {
		if (!tab->isHidden()) {
			tab->move(left, listHeight);
			left += st::emojiPanTab.width;
		}
	}
	return st::emojiPanHeight;
}

rpl::producer<EmojiPtr> EmojiPanel::chosen() const {
	return _list->chosen();
}

rpl::producer<Bridge::Sticker> EmojiPanel::stickerChosen() const {
	return _stickers->chosen();
}

rpl::producer<bool> EmojiPanel::menuShown() const {
	// Typing a search keeps the panel up too, wherever the mouse is.
	return rpl::combine(
		rpl::single(false) | rpl::then(_stickers->menuShown()),
		rpl::single(false) | rpl::then(_search->focusedChanges())
	) | rpl::map([](bool menu, bool searching) {
		return menu || searching;
	}) | rpl::distinct_until_changed();
}

void EmojiPanel::setEmojiSearch(const QString &query) {
	_search->setText(query);
	_list->setSearch(query.trimmed(), EmojiForQuery(query));
	updateActiveTab();
}

rpl::producer<Bridge::Sticker> EmojiPanel::favoriteToggles() const {
	return _stickers->favoriteToggles();
}

void EmojiPanel::setStickerSource(StickerSource source) {
	_stickers->setSource(std::move(source));
}

void EmojiPanel::refreshStickers() {
	if (_stickersMode) {
		_stickers->refresh();
	}
}

QRect EmojiPanel::modeTabRect(bool stickers) const {
	const auto w = width() / 2;
	return QRect(stickers ? w : 0, 0, w, st::emojiPanModeTabsHeight);
}

void EmojiPanel::setEmojiOnly(bool emojiOnly) {
	if (_emojiOnly == emojiOnly) {
		return;
	}
	_emojiOnly = emojiOnly;
	if (_emojiOnly && _stickersMode) {
		setStickersMode(false);
	}
	_modeOver = -1;
	update();
}

void EmojiPanel::setStickersMode(bool stickers) {
	if (_emojiOnly) {
		stickers = false;
	}
	if (_stickersMode != stickers) {
		const auto from = _modeBarAnim.value(_stickersMode ? 1. : 0.);
		_stickersMode = stickers;
		_modeBarAnim.start([=] { update(); }, from, stickers ? 1. : 0., 180, anim::easeOutCirc);
	}
	_scroll->setVisible(!stickers);
	for (const auto &tab : _tabs) {
		tab->setVisible(!stickers);
	}
	_stickerScroll->setVisible(stickers);
	_search->setVisible(!stickers);
	if (stickers) {
		if (_search->hasFocus()) {
			_search->clearFocus();
		}
		_stickers->refresh();
	} else {
		_tabs.front()->setVisible(!LoadRecent().empty());
		resizeToWidth(width());
	}
	update();
}

void EmojiPanel::mouseMoveEvent(QMouseEvent *e) {
	const auto over = modeTabRect(false).contains(e->pos())
		? 0
		: modeTabRect(true).contains(e->pos())
		? 1
		: -1;
	if (_modeOver != over) {
		_modeOver = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void EmojiPanel::leaveEventHook(QEvent *e) {
	if (_modeOver >= 0) {
		_modeOver = -1;
		update();
	}
}

void EmojiPanel::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton || _emojiOnly) {
		return;
	}
	if (modeTabRect(false).contains(e->pos())) {
		setStickersMode(false);
	} else if (modeTabRect(true).contains(e->pos())) {
		setStickersMode(true);
	}
}

void EmojiPanel::refreshRecent() {
	// Opened again: a fresh start, not the last search.
	if (!_search->getLastText().isEmpty()) {
		_search->clear();
	}
	auto recent = LoadRecent();
	const auto hasRecent = !recent.empty();
	_list->setRecent(std::move(recent));
	_tabs.front()->setVisible(!_stickersMode && hasRecent);
	if (_stickersMode) {
		_stickers->refresh();
	}
	resizeToWidth(width());
	updateActiveTab();
}

void EmojiPanel::updateActiveTab() {
	// Search results belong to no category.
	const auto active = _list->searching()
		? -1
		: _list->sectionAt(_scroll->scrollTop());
	if (_active == active) {
		return;
	}
	_active = active;
	const auto &sections = Sections();
	for (auto i = 0; i != int(_tabs.size()); ++i) {
		const auto &st = *sections[i].tab;
		_tabs[i]->setIconOverride(
			(i == active) ? &st.iconOver : nullptr,
			(i == active) ? &st.iconOver : nullptr);
	}
	update();
}

void EmojiPanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	// tdesktop's selector tabs: Emoji | Stickers, active one underlined smoothly.
	p.fillRect(0, 0, width(), st::emojiPanModeTabsHeight, st::emojiPanBg);
	p.setFont(st::semiboldFont);
	if (_emojiOnly) {
		p.setPen(st::windowActiveTextFg);
		p.drawText(QRect(0, 0, width(), st::emojiPanModeTabsHeight), Qt::AlignCenter, u"Reactions"_q);
	} else {
		for (const auto stickers : { false, true }) {
			const auto r = modeTabRect(stickers);
			const auto active = (stickers == _stickersMode);
			const auto over = (_modeOver == (stickers ? 1 : 0)) && !active;
			if (over) {
				p.fillRect(r, st::windowBgOver);
			}
			p.setPen(active ? st::windowActiveTextFg : over ? st::windowFg : st::emojiPanHeaderFg);
			p.drawText(r, Qt::AlignCenter, stickers ? u"Stickers"_q : u"Emoji"_q);
		}
		const auto leftRect = modeTabRect(false);
		const auto rightRect = modeTabRect(true);
		const auto slide = _modeBarAnim.value(_stickersMode ? 1. : 0.);
		const auto barW = leftRect.width() / 2.;
		const auto barX = (leftRect.x() + leftRect.width() / 4.)
			+ (rightRect.x() - leftRect.x()) * slide;
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowActiveTextFg);
			p.drawRoundedRect(QRectF(barX, st::emojiPanModeTabsHeight - 2., barW, 3.), 1.5, 1.5);
		}
	}
	p.fillRect(0, st::emojiPanModeTabsHeight - st::lineWidth, width(), st::lineWidth, st::shadowFg);
	if (!_stickersMode) {
		const auto top = height() - st::emojiPanTabsHeight;
		p.fillRect(0, top, width(), st::emojiPanTabsHeight, st::emojiPanCategories);
		p.fillRect(0, top, width(), st::lineWidth, st::shadowFg);
		if (_active >= 0 && _active < int(_tabs.size()) && !_tabs[_active]->isHidden()) {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgOver);
			p.drawRoundedRect(_tabs[_active]->geometry().marginsRemoved({ 4, 4, 4, 4 }), 6, 6);
		}
	}
}

} // namespace History
