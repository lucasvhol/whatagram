// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/emoji_panel.h"

#include "core/application.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QSettings>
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
	Cell _selected;
	Cell _pressed;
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
	_blocks.front().emoji = std::move(recent);
	_selected = _pressed = Cell();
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
	if (_selected) {
		update(cellRect(_selected));
	}
	_selected = cell;
	if (_selected) {
		update(cellRect(_selected));
	}
	setCursor(_selected ? style::cur_pointer : style::cur_default);
}

void EmojiList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::emojiPanBg);

	const auto size = Ui::Emoji::GetSizeLarge();
	const auto shown = size / style::DevicePixelRatio();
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
			if (_selected == Cell{ i, index }) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(
					rect.marginsRemoved({ 1, 1, 1, 1 }),
					st::emojiPanHoverRadius,
					st::emojiPanHoverRadius);
			}
			Ui::Emoji::Draw(
				p,
				block.emoji[index],
				size,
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

int EmojiPanel::NaturalWidth() {
	return st::emojiPanColumns * st::emojiPanCell + 2 * st::emojiPanSidePadding;
}

EmojiPanel::EmojiPanel(QWidget *parent)
: RpWidget(parent)
, _scroll(this) {
	_list = _scroll->setOwnedWidget(object_ptr<EmojiList>(_scroll.data()));
	_list->show(); // ElasticScroll shows only widgets it reparents.
	_scroll->scrolls() | rpl::on_next([=] {
		updateActiveTab();
	}, lifetime());

	const auto &sections = Sections();
	for (auto i = 0; i != int(sections.size()); ++i) {
		auto tab = object_ptr<Ui::IconButton>(this, *sections[i].tab);
		tab->setClickedCallback([=] {
			_scroll->scrollToY(_list->sectionTop(i));
		});
		_tabs.push_back(std::move(tab));
	}
	// The container (InnerDropdown) sets our width; we set our height.
	resizeToWidth(NaturalWidth());
	refreshRecent();
}

int EmojiPanel::resizeGetHeight(int newWidth) {
	const auto listHeight = st::emojiPanHeight - st::emojiPanTabsHeight;
	_scroll->setGeometry(0, 0, newWidth, listHeight);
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

void EmojiPanel::refreshRecent() {
	_list->setRecent(LoadRecent());
	_tabs.front()->setVisible(_list->sectionTop(1) > 0);
	resizeToWidth(width());
	updateActiveTab();
}

void EmojiPanel::updateActiveTab() {
	const auto active = _list->sectionAt(_scroll->scrollTop());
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
}

void EmojiPanel::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto top = height() - st::emojiPanTabsHeight;
	p.fillRect(0, top, width(), st::emojiPanTabsHeight, st::emojiPanCategories);
	p.fillRect(0, top, width(), st::lineWidth, st::shadowFg);
}

} // namespace History
