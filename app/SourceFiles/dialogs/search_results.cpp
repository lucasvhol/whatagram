// SPDX-License-Identifier: GPL-3.0-or-later
#include "dialogs/search_results.h"

#include "dialogs/dialogs_list.h"

#include "ui/helpers.h"
#include "ui/wa_markup.h"
#include "ui/painter.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Dialogs {
namespace {

constexpr auto kMaxChats = 20;
constexpr auto kMaxMessages = 200;

QString Title(const Bridge::Chat &chat) {
	return chat.title.isEmpty() ? Ui::Whatagram::FallbackTitle(chat.id) : chat.title;
}

} // namespace

SearchResults::SearchResults(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
}

bool SearchResults::setQuery(const QString &query) {
	if (_query == query) {
		return false;
	}
	_query = query;
	rebuild();
	return true;
}

std::optional<QRect> SearchResults::moveSelection(int delta) {
	const auto size = int(_rows.size());
	auto next = (_selected < 0) ? (delta > 0 ? 0 : size - 1) : _selected + delta;
	for (; next >= 0 && next < size; next += delta) {
		const auto &row = _rows[next];
		if (row.type != Row::Type::Header) {
			_selected = next;
			update();
			return QRect(0, row.top, width(), row.height);
		}
	}
	return std::nullopt;
}

void SearchResults::chooseSelection() {
	if (_selected >= 0 || moveSelection(1)) {
		chooseRow(_selected);
	}
}

void SearchResults::setHits(const QString &header, std::vector<Bridge::SearchHit> hits) {
	_query.clear();
	_rows.clear();
	_hover.reset();
	_ripple.reset();
	_pressed = -1;
	_selected = -1;
	_rows.push_back({ .header = header });
	for (auto &hit : hits) {
		_rows.push_back({ .type = Row::Type::Message, .hit = std::move(hit) });
	}
	resizeToWidth(width());
	update();
}

rpl::producer<SearchChosen> SearchResults::chosen() const {
	return _chosen.events();
}

void SearchResults::setMinHeight(int height) {
	_minHeight = height;
}

void SearchResults::rebuild() {
	_rows.clear();
	_hover.reset();
	_ripple.reset();
	_pressed = -1;
	_selected = -1;
	if (!_query.isEmpty()) {
		// Chats by name (all words must appear), main list and archive.
		const auto words = _query.split(u' ', Qt::SkipEmptyParts);
		auto chats = std::vector<Bridge::Chat>();
		for (const auto archived : { false, true }) {
			for (auto &chat : _core->chats(archived, 0, 100000)) {
				const auto title = Title(chat);
				const auto match = ranges::all_of(words, [&](const QString &w) {
					return title.contains(w, Qt::CaseInsensitive) || chat.id.contains(w);
				});
				if (match && int(chats.size()) < kMaxChats) {
					chats.push_back(std::move(chat));
				}
			}
		}
		if (!chats.empty()) {
			_rows.push_back({ .header = u"Chats"_q });
			for (auto &chat : chats) {
				_rows.push_back({ .type = Row::Type::Chat, .chat = std::move(chat) });
			}
		}
		const auto hits = _core->searchMessages(_query, kMaxMessages);
		_rows.push_back({ .header = hits.empty()
			? u"No messages found"_q
			: (hits.size() >= size_t(kMaxMessages))
			? u"Messages (latest %1)"_q.arg(kMaxMessages)
			: u"Messages (%1)"_q.arg(hits.size()) });
		for (const auto &hit : hits) {
			_rows.push_back({ .type = Row::Type::Message, .hit = hit });
		}
	}
	resizeToWidth(width());
	update();
}

int SearchResults::resizeGetHeight(int newWidth) {
	auto top = 0;
	for (auto &row : _rows) {
		row.top = top;
		row.height = (row.type == Row::Type::Header)
			? st::searchHeaderHeight
			: st::dialogsRowHeight;
		top += row.height;
	}
	return std::max(top, _minHeight);
}

int SearchResults::rowAt(int y) const {
	for (auto i = 0; i != int(_rows.size()); ++i) {
		if (y >= _rows[i].top && y < _rows[i].top + _rows[i].height) {
			return (_rows[i].type == Row::Type::Header) ? -1 : i;
		}
	}
	return -1;
}

void SearchResults::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	p.fillRect(clip, st::dialogsBg);
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto &row = _rows[i];
		if (row.top + row.height <= clip.top() || row.top > clip.bottom()) {
			continue;
		}
		if (row.type == Row::Type::Header) {
			p.fillRect(0, row.top, width(), row.height, st::searchedBarBg);
			p.setFont(st::semiboldFont);
			p.setPen(st::searchedBarFg);
			p.drawText(
				st::dialogsPadding.left(),
				row.top + (row.height - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				row.header);
			continue;
		}
		const auto over = (i == _selected) ? 1. : _hover.value(i);
		const auto bg = anim::color(st::dialogsBg, st::dialogsBgOver, over);
		if (row.type == Row::Type::Chat) {
			paintChat(p, row, bg);
		} else {
			paintHit(p, row, bg);
		}
		const auto rippleColor = st::dialogsRippleBg->c;
		_ripple.paint(p, i, 0, row.top, width(), &rippleColor);
		if (i == _selected) {
			p.fillRect(0, row.top, 2 * st::lineWidth, row.height, st::windowActiveTextFg);
		}
	}
}

void SearchResults::paintChat(QPainter &p, const Row &row, const QColor &bg) const {
	const auto &padding = st::dialogsPadding;
	p.fillRect(0, row.top, width(), row.height, bg);
	const auto title = Title(row.chat);
	Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), row.top + padding.top(), st::dialogsPhotoSize, row.chat.id, title);
	const auto left = st::dialogsNameLeft;
	const auto available = width() - padding.right() - left;
	p.setFont(st::dialogsNameFont);
	p.setPen(st::dialogsNameFg);
	p.drawText(left, row.top + st::dialogsNameTop + st::dialogsNameFont->ascent, st::dialogsNameFont->elided(title, available));
	p.setFont(st::dialogsDateFont);
	// As in the chat list: a bare "Sticker" or "Location" in the service color.
	const auto labelOnly = row.chat.reactionEmoji.isEmpty()
		&& row.chat.lastText.isEmpty()
		&& !Bridge::KindLabel(Bridge::Kind(row.chat.lastKind)).isEmpty();
	p.setPen(labelOnly ? st::dialogsTextFgService : st::dialogsTextFg);
	const auto preview = LastMessagePreview(row.chat);
	p.drawText(left, row.top + st::dialogsTextTop + st::dialogsDateFont->ascent, st::dialogsDateFont->elided(preview, available));
}

void SearchResults::paintHit(QPainter &p, const Row &row, const QColor &bg) const {
	const auto &padding = st::dialogsPadding;
	const auto &hit = row.hit;
	p.fillRect(0, row.top, width(), row.height, bg);
	const auto title = hit.chatTitle.isEmpty() ? Ui::Whatagram::FallbackTitle(hit.chat) : hit.chatTitle;
	Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), row.top + padding.top(), st::dialogsPhotoSize, hit.chat, title);
	const auto left = st::dialogsNameLeft;
	const auto right = width() - padding.right();
	const auto date = Ui::Whatagram::DialogDate(hit.ts);
	const auto dateWidth = st::dialogsDateFont->width(date);
	p.setFont(st::dialogsDateFont);
	p.setPen(st::dialogsDateFg);
	p.drawText(right - dateWidth, row.top + st::dialogsNameTop + st::dialogsDateFont->ascent, date);
	p.setFont(st::dialogsNameFont);
	p.setPen(st::dialogsNameFg);
	p.drawText(
		left,
		row.top + st::dialogsNameTop + st::dialogsNameFont->ascent,
		st::dialogsNameFont->elided(title, right - dateWidth - st::dialogsDateSkip - left));
	// "You: …" or the sender in groups, then the matching text.
	auto prefix = QString();
	if (hit.fromMe) {
		prefix = u"You: "_q;
	} else if (hit.chat.endsWith(u"@g.us"_q)) {
		const auto name = hit.senderName.isEmpty() ? Ui::Whatagram::FallbackTitle(hit.sender) : hit.senderName;
		prefix = name.section(u' ', 0, 0) + u": "_q;
	}
	auto text = Ui::Whatagram::WhatsAppPlain(hit.text);
	text.replace(u'\n', u' ');
	// Start near the first match, so the word is visible in long texts.
	const auto first = _query.split(u' ', Qt::SkipEmptyParts).value(0);
	const auto at = text.indexOf(first, 0, Qt::CaseInsensitive);
	if (at > 40) {
		text = u"…"_q + text.mid(at - 20);
	}
	const auto baseline = row.top + st::dialogsTextTop + st::dialogsDateFont->ascent;
	auto x = left;
	p.setFont(st::dialogsDateFont);
	if (!prefix.isEmpty()) {
		p.setPen(st::dialogsTextFgService);
		p.drawText(x, baseline, prefix);
		x += st::dialogsDateFont->width(prefix);
	}
	p.setPen(st::dialogsTextFg);
	p.drawText(x, baseline, st::dialogsDateFont->elided(text, std::max(right - x, 0)));
}

void SearchResults::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos().y());
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	}
}

void SearchResults::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto index = rowAt(e->pos().y()); index >= 0) {
		_pressed = index;
		const auto &row = _rows[index];
		_ripple.start(index, QSize(width(), row.height), e->pos() - QPoint(0, row.top), [=] { update(); });
	}
}

void SearchResults::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == rowAt(e->pos().y())) {
		chooseRow(pressed);
	}
}

void SearchResults::chooseRow(int index) {
	const auto &row = _rows[index];
	if (row.type == Row::Type::Chat) {
		_chosen.fire({ .chat = row.chat.id });
	} else if (row.type == Row::Type::Message) {
		_chosen.fire({ .chat = row.hit.chat, .messageId = row.hit.id });
	}
}

void SearchResults::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

} // namespace Dialogs
