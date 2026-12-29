// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/starred_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/text_match.h"
#include "ui/wa_markup.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QTimer>
#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainterPath>
#include <QtGui/QtEvents>

#include <map>

namespace Window {
namespace {

const auto kFilterLabels = std::array{
	u"All"_q,
	u"Text"_q,
	u"Media"_q,
	u"Files"_q,
	u"Links"_q,
};
constexpr auto kFilterHeight = 34;
constexpr auto kSearchBarHeight = 42;
constexpr auto kDateHeaderHeight = 28;
constexpr auto kRowHeight = 70;
constexpr auto kThumbSize = 44;

[[nodiscard]] bool ContainsUrl(const QString &text) {
	static const auto kUrlRe = QRegularExpression(uR"(https?://\S+|www\.\S+)"_q, QRegularExpression::CaseInsensitiveOption);
	return kUrlRe.match(text).hasMatch();
}

[[nodiscard]] QString FormatDateGroup(int64_t ts) {
	if (ts <= 0) {
		return u"Earlier"_q;
	}
	const auto dt = QDateTime::fromSecsSinceEpoch(ts);
	const auto today = QDate::currentDate();
	if (dt.date() == today) {
		return u"Today"_q;
	}
	if (dt.date() == today.addDays(-1)) {
		return u"Yesterday"_q;
	}
	return QLocale().toString(dt.date(), QLocale::ShortFormat);
}

[[nodiscard]] QString MediaTypeBadge(const Bridge::Message &msg) {
	if (!msg.media) {
		return msg.preview ? u"Link"_q : QString();
	}
	switch (msg.media->kind) {
	case Bridge::Kind::Image: return u"Photo"_q;
	case Bridge::Kind::Video: return u"Video"_q;
	case Bridge::Kind::Sticker: return u"Sticker"_q;
	case Bridge::Kind::Voice: return u"Voice message"_q;
	case Bridge::Kind::Audio: return u"Audio"_q;
	case Bridge::Kind::Document: return msg.media->fileName.isEmpty() ? u"File"_q : msg.media->fileName;
	case Bridge::Kind::Location: return u"Location"_q;
	case Bridge::Kind::Contact: return u"Contact"_q;
	case Bridge::Kind::Poll: return u"Poll"_q;
	default: return QString();
	}
}

// Sizes are written at 100%: the interface scale grows them.
[[nodiscard]] int Px(int size) {
	return style::ConvertScale(size);
}

[[nodiscard]] QString EntryKey(const Bridge::SearchHit &hit) {
	return hit.chat + u'|' + hit.id;
}

} // namespace

class FavoritesList final : public Ui::RpWidget {
public:
	FavoritesList(QWidget *parent, not_null<Bridge::Core*> core)
	: RpWidget(parent)
	, _core(core) {
		setMouseTracking(true);
	}

	void setEntries(std::vector<FavoriteEntry> entries, bool hasAnyFavorites) {
		_entries = std::move(entries);
		_hasAnyFavorites = hasAnyFavorites;
		_over = -1;
		_pressed = -1;
		// Prune selections that no longer exist.
		std::set<QString> valid;
		for (const auto &entry : _entries) {
			valid.insert(EntryKey(entry.hit));
		}
		std::erase_if(_selected, [&](const QString &k) { return !valid.contains(k); });
		if (_selected.empty()) {
			_selecting = false;
		}
		rebuildLayout();
	}

	void setMinHeight(int h) {
		_minHeight = h;
		resizeToWidth(width());
	}

	[[nodiscard]] bool selecting() const { return _selecting; }
	[[nodiscard]] int selectedCount() const { return int(_selected.size()); }

	void clearSelection() {
		_selecting = false;
		_selected.clear();
		_selectionChanged.fire({});
		update();
	}

	void removeSelected() {
		if (_selected.empty()) {
			return;
		}
		std::vector<std::pair<QString, QString>> toRemove;
		toRemove.reserve(_selected.size());
		for (const auto &entry : _entries) {
			if (_selected.contains(EntryKey(entry.hit))) {
				toRemove.emplace_back(entry.hit.chat, entry.hit.id);
			}
		}
		clearSelection();
		for (const auto &[chat, id] : toRemove) {
			_core->star(chat, id, false);
		}
	}

	[[nodiscard]] rpl::producer<std::pair<QString, QString>> chosen() const {
		return _chosen.events();
	}
	[[nodiscard]] rpl::producer<std::pair<QString, QString>> forwardRequests() const {
		return _forwardRequests.events();
	}
	[[nodiscard]] rpl::producer<> selectionChanged() const {
		return _selectionChanged.events();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		Q_UNUSED(newWidth);
		return std::max(_contentHeight, _minHeight);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto w = width();
		if (_entries.empty()) {
			paintEmptyState(p, rect());
			return;
		}
		const auto clip = e ? e->rect() : rect();
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			const auto r = QRect(0, row.top, w, row.height);
			if (!r.intersects(clip)) {
				continue;
			}
			if (row.isHeader) {
				p.setFont(st::semiboldFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(st::forwardPadding.left(), r.y() + Px(4), w - 2 * st::forwardPadding.left(), r.height() - Px(4)),
					Qt::AlignVCenter | Qt::AlignLeft,
					row.header);
				continue;
			}
			const auto &entry = _entries[row.entryIndex];
			const auto key = EntryKey(entry.hit);
			const auto isSelected = _selected.contains(key);
			const auto isOver = (i == _over);
			if (isSelected) {
				auto selBg = st::windowBgActive->c;
				selBg.setAlpha(28);
				p.fillRect(r, selBg);
			} else if (isOver) {
				p.fillRect(r, st::windowBgOver);
			}

			auto x = st::forwardPadding.left();
			if (_selecting) {
				const auto boxSize = Px(20);
				const auto box = QRect(x, r.y() + (r.height() - boxSize) / 2, boxSize, boxSize);
				auto hq = PainterHighQualityEnabler(p);
				if (isSelected) {
					p.setPen(Qt::NoPen);
					p.setBrush(st::windowBgActive);
					p.drawEllipse(box);
					p.setPen(QPen(st::windowFgActive->c, 2., Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
					p.drawLine(box.x() + Px(5), box.y() + Px(10), box.x() + Px(9), box.y() + Px(14));
					p.drawLine(box.x() + Px(9), box.y() + Px(14), box.x() + Px(15), box.y() + Px(7));
				} else {
					p.setPen(QPen(st::windowSubTextFg->c, 1.5));
					p.setBrush(Qt::NoBrush);
					p.drawEllipse(box);
				}
				x += boxSize + Px(12);
			}

			const auto avatarSize = Px(42);
			const auto avatarRect = QRect(x, r.y() + (r.height() - avatarSize) / 2, avatarSize, avatarSize);
			Ui::Whatagram::PaintInitialsUserpic(p, avatarRect.x(), avatarRect.y(), avatarSize, entry.hit.chat, entry.chatTitle);
			x += avatarSize + Px(12);

			auto rightEdge = w - st::forwardPadding.right();
			if (!entry.thumbnail.isNull()) {
				const auto thumbRect = QRect(
					rightEdge - Px(kThumbSize),
					r.y() + (r.height() - Px(kThumbSize)) / 2,
					Px(kThumbSize),
					Px(kThumbSize));
				auto path = QPainterPath();
				path.addRoundedRect(thumbRect, 6, 6);
				p.save();
				p.setClipPath(path);
				p.drawImage(thumbRect, entry.thumbnail, Ui::Whatagram::CoverSourceRect(entry.thumbnail.size(), thumbRect.size()));
				p.restore();
				rightEdge -= Px(kThumbSize) + Px(10);
			}

			const auto when = entry.hit.ts > 0
				? QLocale().toString(QDateTime::fromSecsSinceEpoch(entry.hit.ts).time(), QLocale::ShortFormat)
				: QString();
			p.setFont(st::normalFont);
			const auto timeW = when.isEmpty() ? 0 : st::normalFont->width(when) + Px(8);
			if (!when.isEmpty()) {
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(rightEdge - timeW, r.y() + Px(10), timeW, st::semiboldFont->height),
					Qt::AlignVCenter | Qt::AlignRight,
					when);
			}

			const auto textW = std::max(rightEdge - timeW - x, 40);
			p.setFont(st::semiboldFont);
			p.setPen(st::boxTitleFg);
			p.drawText(
				QRect(x, r.y() + Px(10), textW, st::semiboldFont->height),
				Qt::AlignVCenter | Qt::AlignLeft,
				st::semiboldFont->elided(entry.chatTitle, textW));

			const auto subW = std::max(rightEdge - x, 40);
			auto sub = entry.previewText;
			if (!entry.typeLabel.isEmpty()) {
				sub = sub.isEmpty()
					? entry.typeLabel
					: (u"[%1] %2"_q.arg(entry.typeLabel, sub));
			}
			if (!entry.senderLabel.isEmpty()) {
				sub = u"%1: %2"_q.arg(entry.senderLabel, sub);
			}
			if (sub.isEmpty()) {
				sub = u"Message"_q;
			}
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				QRect(x, r.y() + Px(36), subW, st::normalFont->height + Px(4)),
				Qt::AlignVCenter | Qt::AlignLeft,
				st::normalFont->elided(sub, subW));
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto idx = rowAt(e->pos().y());
		if (_over != idx) {
			_over = idx;
			setCursor(_over >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
			update();
		}
	}

	void leaveEventHook(QEvent *e) override {
		Q_UNUSED(e);
		if (_over >= 0) {
			_over = -1;
			setCursor(Qt::ArrowCursor);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		const auto idx = rowAt(e->pos().y());
		if (idx < 0) {
			return;
		}
		if (e->button() == Qt::RightButton) {
			showContextMenu(_rows[idx].entryIndex, e->globalPosition().toPoint());
			return;
		}
		if (e->button() == Qt::LeftButton) {
			_pressed = idx;
		}
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton || _pressed < 0) {
			return;
		}
		const auto idx = rowAt(e->pos().y());
		const auto was = _pressed;
		_pressed = -1;
		if (idx != was || idx < 0) {
			return;
		}
		const auto &entry = _entries[_rows[idx].entryIndex];
		if (_selecting || (e->modifiers() & Qt::ControlModifier)) {
			_selecting = true;
			toggleSelection(EntryKey(entry.hit));
			return;
		}
		_chosen.fire_copy({ entry.hit.chat, entry.hit.id });
	}

private:
	struct Row {
		bool isHeader = false;
		QString header;
		int entryIndex = -1;
		int top = 0;
		int height = 0;
	};

	void paintEmptyState(QPainter &p, QRect area) {
		const auto cx = area.center().x();
		const auto cy = area.center().y() - Px(16);
		const auto &icon = st::menuIconStar;
		auto hq = PainterHighQualityEnabler(p);
		auto circleBg = st::windowBgActive->c;
		circleBg.setAlpha(28);
		p.setPen(Qt::NoPen);
		p.setBrush(circleBg);
		p.drawEllipse(QPoint(cx, cy - Px(34)), Px(30), Px(30));
		icon.paint(p, cx - icon.width() / 2, cy - Px(34) - icon.height() / 2, area.width(), st::windowActiveTextFg->c);

		const auto title = _hasAnyFavorites ? u"No matching messages"_q : u"No starred messages yet"_q;
		const auto subtitle = _hasAnyFavorites
			? u"Try other words."_q
			: u"Star messages to keep them here and easily find them later."_q;
		const auto textW = std::max(area.width() - Px(64), Px(180));
		p.setFont(st::semiboldFont);
		p.setPen(st::boxTitleFg);
		p.drawText(
			QRect((area.width() - textW) / 2, cy + Px(8), textW, st::semiboldFont->height + Px(6)),
			Qt::AlignCenter,
			title);
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect((area.width() - textW) / 2, cy + Px(34), textW, st::normalFont->height * 3),
			Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
			subtitle);
	}

	void rebuildLayout() {
		_rows.clear();
		auto y = 4;
		auto lastDate = QString();
		for (auto i = 0; i != int(_entries.size()); ++i) {
			const auto &date = _entries[i].dateLabel;
			if (date != lastDate) {
				lastDate = date;
				_rows.push_back(Row{
					.isHeader = true,
					.header = date,
					.top = y,
					.height = Px(kDateHeaderHeight),
				});
				y += Px(kDateHeaderHeight);
			}
			_rows.push_back(Row{
				.isHeader = false,
				.entryIndex = i,
				.top = y,
				.height = Px(kRowHeight),
			});
			y += Px(kRowHeight);
		}
		_contentHeight = y + Px(8);
		resizeToWidth(width());
		update();
	}

	[[nodiscard]] int rowAt(int y) const {
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (!row.isHeader && y >= row.top && y < row.top + row.height) {
				return i;
			}
		}
		return -1;
	}

	void toggleSelection(const QString &key) {
		if (_selected.contains(key)) {
			_selected.erase(key);
			if (_selected.empty()) {
				_selecting = false;
			}
		} else {
			_selected.insert(key);
		}
		_selectionChanged.fire({});
		update();
	}

	void showContextMenu(int entryIndex, QPoint globalPos) {
		if (entryIndex < 0 || entryIndex >= int(_entries.size())) {
			return;
		}
		const auto entry = _entries[entryIndex];
		_menu = nullptr;
		_menu.reset(new Ui::PopupMenu(this, st::popupMenuWithIcons));
		_menu->addAction(u"Show in chat"_q, [=] {
			_chosen.fire_copy({ entry.hit.chat, entry.hit.id });
		}, &st::menuIconShowInChat);
		if (!entry.previewText.isEmpty()) {
			_menu->addAction(u"Copy text"_q, [=] {
				if (const auto cb = QGuiApplication::clipboard()) {
					cb->setText(entry.previewText);
				}
			}, &st::menuIconCopy);
		}
		_menu->addAction(u"Forward"_q, [=] {
			_forwardRequests.fire_copy({ entry.hit.chat, entry.hit.id });
		}, &st::menuIconForward);
		_menu->addAction(u"Unstar"_q, [=] {
			_core->star(entry.hit.chat, entry.hit.id, false);
		}, &st::menuIconDelete);
		_menu->addSeparator();
		_menu->addAction(_selecting ? u"Toggle selection"_q : u"Select"_q, [=] {
			_selecting = true;
			toggleSelection(EntryKey(entry.hit));
		}, &st::menuIconSelect);
		_menu->popup(globalPos);
	}

	const not_null<Bridge::Core*> _core;
	std::vector<FavoriteEntry> _entries;
	std::vector<Row> _rows;
	std::set<QString> _selected;
	bool _selecting = false;
	bool _hasAnyFavorites = false;
	int _contentHeight = 0;
	int _minHeight = 0;
	int _over = -1;
	int _pressed = -1;
	base::unique_qptr<Ui::PopupMenu> _menu;
	rpl::event_stream<std::pair<QString, QString>> _chosen;
	rpl::event_stream<std::pair<QString, QString>> _forwardRequests;
	rpl::event_stream<> _selectionChanged;
};

StarredBox::StarredBox(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core)
, _search(this, st::forwardSearchField, rpl::single(u"Search starred messages"_q))
, _searchClear(this, st::dialogsSearchClear)
, _scroll(this)
, _close(this, st::infoBoxClose) {
	setMouseTracking(true);
	_list = _scroll->setOwnedWidget(object_ptr<FavoritesList>(_scroll.data(), core));
	_list->show();
	_searchClear->hide();
	_searchClear->setClickedCallback([=] {
		_search->setText(QString());
		_search->setFocus();
	});
	_search->changes() | rpl::on_next([=] {
		_query = _search->getLastText().trimmed();
		_searchClear->setVisible(!_query.isEmpty());
		applyFilter();
	}, lifetime());
	_list->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
		close();
		_chosen.fire_copy(target);
	}, lifetime());
	_list->forwardRequests() | rpl::on_next([=](std::pair<QString, QString> target) {
		close();
		_forwardRequests.fire_copy(target);
	}, lifetime());
	_list->selectionChanged() | rpl::on_next([=] {
		update();
	}, lifetime());
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &) {
		// Any chat's: during a sync they come many at a time.
		if (!std::exchange(_reloadQueued, true)) {
			QTimer::singleShot(250, this, [=] {
				_reloadQueued = false;
				reload();
			});
		}
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	reload();
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

rpl::producer<std::pair<QString, QString>> StarredBox::chosen() const {
	return _chosen.events();
}

rpl::producer<std::pair<QString, QString>> StarredBox::forwardRequests() const {
	return _forwardRequests.events();
}

void StarredBox::reload() {
	auto hits = _core->starredMessages(500);
	std::map<QString, QStringList> idsByChat;
	for (const auto &hit : hits) {
		idsByChat[hit.chat].push_back(hit.id);
	}
	std::map<QString, Bridge::Message> msgByKey;
	for (const auto &[chat, ids] : idsByChat) {
		for (const auto &msg : _core->messagesById(chat, ids)) {
			msgByKey[chat + u'|' + msg.id] = msg;
		}
	}
	_allEntries.clear();
	_allEntries.reserve(hits.size());
	for (auto &hit : hits) {
		FavoriteEntry entry;
		entry.hit = std::move(hit);
		const auto chatInfo = _core->chat(entry.hit.chat);
		entry.isGroup = chatInfo && (chatInfo->kind == 1);
		entry.chatTitle = !entry.hit.chatTitle.isEmpty()
			? entry.hit.chatTitle
			: (chatInfo && !chatInfo->title.isEmpty()
				? chatInfo->title
				: Ui::Whatagram::FallbackTitle(entry.hit.chat));
		if (const auto it = msgByKey.find(EntryKey(entry.hit)); it != msgByKey.end()) {
			entry.message = it->second;
			entry.hasMessage = true;
		}
		const auto rawText = entry.hasMessage && !entry.message.text.isEmpty()
			? entry.message.text
			: entry.hit.text;
		entry.previewText = Ui::Whatagram::WhatsAppPlain(_core->withNames(rawText)).trimmed();
		entry.dateLabel = FormatDateGroup(entry.hit.ts);
		if (entry.hit.fromMe) {
			entry.senderLabel = u"You"_q;
		} else if (entry.isGroup) {
			entry.senderLabel = !entry.hit.senderName.isEmpty()
				? entry.hit.senderName
				: Ui::Whatagram::FallbackTitle(entry.hit.sender);
		}
		if (entry.hasMessage) {
			entry.typeLabel = MediaTypeBadge(entry.message);
			if (entry.message.media) {
				const auto k = entry.message.media->kind;
				entry.hasMedia = (k == Bridge::Kind::Image || k == Bridge::Kind::Video || k == Bridge::Kind::Sticker);
				entry.hasFile = (k == Bridge::Kind::Document || k == Bridge::Kind::Audio || k == Bridge::Kind::Voice);
				if (!entry.message.media->thumbnail.isEmpty()) {
					entry.thumbnail.loadFromData(entry.message.media->thumbnail);
				}
			}
			entry.hasLink = entry.message.preview.has_value() || ContainsUrl(rawText);
		} else {
			entry.hasLink = ContainsUrl(rawText);
		}
		_allEntries.push_back(std::move(entry));
	}
	applyFilter();
}

void StarredBox::applyFilter() {
	const auto query = Ui::Whatagram::FoldForSearch(_query);
	std::vector<FavoriteEntry> filtered;
	filtered.reserve(_allEntries.size());
	for (const auto &entry : _allEntries) {
		switch (_filter) {
		case FavoriteFilter::All: break;
		case FavoriteFilter::Text:
			if (entry.hasMedia || entry.hasFile) {
				continue;
			}
			break;
		case FavoriteFilter::Media:
			if (!entry.hasMedia) {
				continue;
			}
			break;
		case FavoriteFilter::Files:
			if (!entry.hasFile) {
				continue;
			}
			break;
		case FavoriteFilter::Links:
			if (!entry.hasLink) {
				continue;
			}
			break;
		}
		if (!query.isEmpty()) {
			const auto found = [&](const QString &text) {
				return Ui::Whatagram::FoldForSearch(text).contains(query);
			};
			if (!found(entry.chatTitle)
				&& !found(entry.senderLabel)
				&& !found(entry.previewText)
				&& !found(entry.typeLabel)) {
				continue;
			}
		}
		filtered.push_back(entry);
	}
	_list->setEntries(std::move(filtered), !_allEntries.empty());
	update();
}

void StarredBox::setFilter(FavoriteFilter filter) {
	if (_filter == filter) {
		return;
	}
	_filter = filter;
	applyFilter();
}

QRect StarredBox::panelRect() const {
	const auto w = std::min(st::forwardWidth + Px(100), width() - 2 * st::forwardMargin);
	const auto h = std::min(st::forwardHeight + Px(60), height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

QRect StarredBox::filterRect(int index) const {
	const auto panel = panelRect();
	const auto y = panel.y() + st::forwardTitleHeight + Px(kSearchBarHeight) + Px(4);
	auto x = panel.x() + st::forwardPadding.left();
	for (auto i = 0; i != int(kFilterLabels.size()); ++i) {
		const auto w = st::semiboldFont->width(kFilterLabels[i]) + Px(22);
		const auto r = QRect(x, y, w, Px(26));
		if (i == index) {
			return r;
		}
		x += w + Px(6);
	}
	return QRect();
}

QRect StarredBox::bulkRemoveRect() const {
	const auto panel = panelRect();
	return QRect(panel.right() - Px(166), panel.y() + Px(12), Px(84), Px(28));
}

QRect StarredBox::bulkCancelRect() const {
	const auto panel = panelRect();
	return QRect(panel.right() - Px(78), panel.y() + Px(12), Px(34), Px(28));
}

void StarredBox::updateControls() {
	const auto panel = panelRect();
	const auto searchTop = panel.y() + st::forwardTitleHeight + Px(4);
	const auto searchLeft = panel.x() + st::forwardPadding.left();
	const auto searchW = panel.width() - st::forwardPadding.left() - st::forwardPadding.right();
	_search->setGeometry(searchLeft, searchTop, searchW, Px(kSearchBarHeight) - Px(8));
	_searchClear->moveToLeft(searchLeft + searchW - _searchClear->width() - Px(2), searchTop + (_search->height() - _searchClear->height()) / 2);
	const auto listTop = panel.y() + st::forwardTitleHeight + Px(kSearchBarHeight) + Px(kFilterHeight);
	_scroll->setGeometry(panel.x(), listTop, panel.width(), panel.bottom() + 1 - st::forwardRadius - listTop);
	_list->setMinHeight(_scroll->height());
	_list->resizeToWidth(panel.width());
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
}

void StarredBox::resizeEvent(QResizeEvent *e) {
	Q_UNUSED(e);
	updateControls();
}

void StarredBox::paintEvent(QPaintEvent *e) {
	Q_UNUSED(e);
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	const auto title = _list && _list->selecting()
		? u"%1 selected"_q.arg(_list->selectedCount())
		: (_allEntries.empty()
			? u"Starred messages"_q
			: u"Starred messages (%1)"_q.arg(_allEntries.size()));
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		title);

	if (_list && _list->selecting()) {
		const auto rm = bulkRemoveRect();
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(_hoverBulkRemove ? st::attentionButtonFg : st::windowBgActive);
		p.drawRoundedRect(rm, 6, 6);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowFgActive);
		p.drawText(rm, Qt::AlignCenter, u"Remove"_q);

		const auto cancel = bulkCancelRect();
		p.setPen(_hoverBulkCancel ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(cancel, Qt::AlignCenter, u"Esc"_q);
	}

	// Filter pills.
	auto hq = PainterHighQualityEnabler(p);
	p.setFont(st::semiboldFont);
	for (auto i = 0; i != int(kFilterLabels.size()); ++i) {
		const auto r = filterRect(i);
		const auto active = (int(_filter) == i);
		p.setPen(Qt::NoPen);
		if (active) {
			p.setBrush(st::windowBgActive);
		} else if (_hoverFilter == i) {
			p.setBrush(st::windowBgOver);
		} else {
			auto pill = st::windowBgOver->c;
			pill.setAlpha(140);
			p.setBrush(pill);
		}
		p.drawRoundedRect(r, r.height() / 2., r.height() / 2.);
		p.setPen(active ? st::windowFgActive : st::windowFg);
		p.drawText(r, Qt::AlignCenter, kFilterLabels[i]);
	}
}

void StarredBox::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	auto overFilter = -1;
	for (auto i = 0; i != int(kFilterLabels.size()); ++i) {
		if (filterRect(i).contains(pos)) {
			overFilter = i;
			break;
		}
	}
	const auto selecting = _list && _list->selecting();
	const auto overRemove = selecting && bulkRemoveRect().contains(pos);
	const auto overCancel = selecting && bulkCancelRect().contains(pos);
	if (overFilter != _hoverFilter || overRemove != _hoverBulkRemove || overCancel != _hoverBulkCancel) {
		_hoverFilter = overFilter;
		_hoverBulkRemove = overRemove;
		_hoverBulkCancel = overCancel;
		setCursor((_hoverFilter >= 0 || _hoverBulkRemove || _hoverBulkCancel) ? Qt::PointingHandCursor : Qt::ArrowCursor);
		update();
	}
}

void StarredBox::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	if (!panelRect().contains(pos)) {
		close();
		return;
	}
	for (auto i = 0; i != int(kFilterLabels.size()); ++i) {
		if (filterRect(i).contains(pos)) {
			setFilter(FavoriteFilter(i));
			return;
		}
	}
	if (_list && _list->selecting()) {
		if (bulkRemoveRect().contains(pos)) {
			_list->removeSelected();
			return;
		}
		if (bulkCancelRect().contains(pos)) {
			_list->clearSelection();
			return;
		}
	}
}

void StarredBox::mouseReleaseEvent(QMouseEvent *e) {
	Q_UNUSED(e);
}

void StarredBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		if (_list && _list->selecting()) {
			_list->clearSelection();
		} else if (!_query.isEmpty()) {
			_search->setText(QString());
		} else {
			close();
		}
	}
}

void StarredBox::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
