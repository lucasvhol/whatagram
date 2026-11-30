// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/shared_media_box.h"
#include "window/auto_download.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QRegularExpression>
#include <QtCore/QTimer>
#include <QtCore/QIODevice>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kPage = 200;
constexpr auto kGridSkip = 2;
constexpr auto kViewport = 420;
constexpr auto kRetainedPreviews = 36;

QString DateText(int64_t ts) {
	return QLocale().toString(QDateTime::fromSecsSinceEpoch(ts).date(), QLocale::ShortFormat);
}

QString SizeText(int64_t bytes) {
	if (bytes >= 1024 * 1024) {
		return QString::number(bytes / (1024. * 1024.), 'f', 1) + u" MB"_q;
	} else if (bytes >= 1024) {
		return QString::number(bytes / 1024) + u" KB"_q;
	}
	return QString::number(bytes) + u" B"_q;
}

QString FirstLink(const QString &text) {
	static const auto re = QRegularExpression(u"(https?://|www\\.)[^\\s]+"_q);
	const auto match = re.match(text);
	return match.hasMatch() ? match.captured(0) : QString();
}

} // namespace

QString SharedTitle(SharedKind kind) {
	switch (kind) {
	case SharedKind::Media: return u"Photos and Videos"_q;
	case SharedKind::Files: return u"Files"_q;
	case SharedKind::Links: return u"Shared Links"_q;
	case SharedKind::Voice: return u"Voice Messages"_q;
	case SharedKind::CommonGroups: return u"Groups in Common"_q;
	}
	return QString();
}

SharedMediaBox::SharedMediaBox(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &chat,
	SharedKind kind)
: LayerPanel(parent, SharedTitle(kind))
, _core(core)
, _chat(chat)
, _kind(kind)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] { close(); });
	loadMore();
	if (grid()) {
		_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
			if (change.chat != _chat) {
				return;
			}
			if (change.ids.isEmpty()) {
				refreshItems();
				return;
			}
			const auto messages = _core->messagesById(_chat, change.ids);
			for (const auto &id : change.ids) {
				const auto item = ranges::find(_items, id, &Item::id);
				const auto message = ranges::find(messages, id, &Bridge::Message::id);
				if (item == end(_items) || message == end(messages) || !message->media) {
					if (item != end(_items) || (message != end(messages)
						&& (message->kind == Bridge::Kind::Image || message->kind == Bridge::Kind::Video))) {
						refreshItems();
						return;
					}
					continue;
				}
				if (!item->message->media || item->message->media->cached != message->media->cached) {
					item->preview = {};
					item->previewSize = 0;
				}
				item->message = *message;
				if (!message->media->thumbnail.isEmpty()) {
					item->thumb.loadFromData(message->media->thumbnail);
				}
			}
			update();
		}, lifetime());
	}
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

rpl::producer<Bridge::Message> SharedMediaBox::viewRequests() const {
	return _viewRequests.events();
}

rpl::producer<QString> SharedMediaBox::showRequests() const {
	return _showRequests.events();
}

rpl::producer<QString> SharedMediaBox::openChatRequests() const {
	return _openChatRequests.events();
}

bool SharedMediaBox::grid() const {
	return _kind == SharedKind::Media;
}

int SharedMediaBox::perRow() const {
	return grid() ? 3 : 1;
}

int SharedMediaBox::rowHeight() const {
	if (grid()) {
		const auto w = innerWidth() + st::forwardPadding.left() + st::forwardPadding.right();
		return (w - (perRow() - 1) * kGridSkip) / perRow() + kGridSkip;
	}
	return st::forwardRowHeight;
}

int SharedMediaBox::contentHeight() const {
	const auto rows = (int(_items.size()) + perRow() - 1) / perRow();
	return rows * rowHeight();
}

int SharedMediaBox::viewportHeight() const {
	return std::min(kViewport, height() - 2 * st::forwardMargin - st::forwardTitleHeight - 60);
}

void SharedMediaBox::loadMore() {
	if (_exhausted) {
		return;
	}
	if (_kind == SharedKind::CommonGroups) {
		for (const auto &group : _core->commonGroups(_chat)) {
			auto title = _core->chatTitle(group);
			_items.push_back({ .id = group, .title = title.isEmpty() ? Ui::Telezap::FallbackTitle(group) : title });
		}
		_exhausted = true;
		return;
	}
	const auto ids = _core->sharedMedia(_chat, int(_kind), _nextOffset, kPage);
	_nextOffset += ids.size();
	_exhausted = (ids.size() < kPage);
	auto messages = _core->messagesById(_chat, ids);
	// messagesById answers in store order: keep ours (newest first).
	auto byId = std::map<QString, Bridge::Message>();
	for (auto &message : messages) {
		byId.emplace(message.id, std::move(message));
	}
	for (const auto &id : ids) {
		const auto i = byId.find(id);
		if (i == byId.end()) {
			continue;
		}
		const auto &m = i->second;
		auto item = Item{ .id = id, .message = m };
		const auto sender = m.fromMe ? u"You"_q : (m.senderName.isEmpty() ? Ui::Telezap::FallbackTitle(m.sender) : m.senderName);
		switch (_kind) {
		case SharedKind::Media:
			if (m.media && !m.media->thumbnail.isEmpty()) {
				item.thumb.loadFromData(m.media->thumbnail);
			}
			item.video = (m.kind == Bridge::Kind::Video);
			break;
		case SharedKind::Files:
			item.title = (m.media && !m.media->fileName.isEmpty()) ? m.media->fileName : u"File"_q;
			item.subtitle = (m.media ? SizeText(m.media->size) + u" · "_q : QString()) + DateText(m.ts);
			break;
		case SharedKind::Links:
			item.title = m.preview && !m.preview->title.isEmpty() ? m.preview->title : m.text.simplified();
			item.subtitle = FirstLink(m.text);
			break;
		case SharedKind::Voice: {
			const auto secs = m.media ? m.media->duration : 0;
			item.title = sender;
			item.subtitle = u"%1:%2 · "_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0')) + DateText(m.ts);
		} break;
		case SharedKind::CommonGroups:
			break;
		}
		_items.push_back(std::move(item));
	}
}

void SharedMediaBox::refreshItems() {
	const auto index = std::min((_scroll / rowHeight()) * perRow(), int(_items.size()));
	const auto anchor = index < int(_items.size()) ? _items[index].id : QString();
	const auto offset = _scroll % rowHeight();
	const auto loaded = std::max(_nextOffset, kPage);
	_items.clear();
	_previewOrder.clear();
	_nextOffset = 0;
	_exhausted = false;
	while (!_exhausted && _nextOffset < loaded) {
		loadMore();
	}
	const auto item = ranges::find(_items, anchor, &Item::id);
	if (item != end(_items)) {
		_scroll = int(item - begin(_items)) / perRow() * rowHeight() + offset;
	}
	_scroll = std::clamp(_scroll, 0, std::max(contentHeight() - viewportHeight(), 0));
	_over = -1;
	relayout();
}

void SharedMediaBox::requestPreview(Item &item, int side) {
	if (!item.message || !item.message->media || item.video) {
		return;
	}
	const auto &media = *item.message->media;
	const auto id = item.id;
	if (!media.cached) {
		if (item.thumb.isNull()
			&& AutoDownload::Allowed(media.kind, media.size, _chat.endsWith(u"@g.us"_q))
			&& _requestedDownloads.insert(id).second) {
			QTimer::singleShot(0, this, [=] { _core->downloadMedia(_chat, id); });
		}
		return;
	}
	if (item.previewSize == side || _previewPending || side <= 0) {
		return;
	}
	item.previewSize = side;
	_previewPending = true;
	QTimer::singleShot(0, this, [=] {
		Ui::Telezap::ReadMediaPreview(this, _core->openMediaStream(_chat, id), QSize(side, side), false,
			[=](QImage image) {
				_previewPending = false;
				const auto i = ranges::find(_items, id, &Item::id);
				if (i != end(_items) && i->previewSize == side) {
					i->preview = std::move(image);
					if (!i->preview.isNull()) {
						std::erase(_previewOrder, id);
						_previewOrder.push_back(id);
						if (_previewOrder.size() > kRetainedPreviews) {
							const auto old = ranges::find(_items, _previewOrder.front(), &Item::id);
							if (old != end(_items)) {
								old->preview = {};
								old->previewSize = 0;
							}
							_previewOrder.pop_front();
						}
					}
				}
				update();
			});
	});
}

int SharedMediaBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top + (_items.empty() ? 2 * st::forwardRowHeight : std::min(contentHeight(), viewportHeight()));
	y += 16;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

QRect SharedMediaBox::itemRect(int index) const {
	const auto panel = panelRect();
	const auto row = index / perRow();
	const auto column = index % perRow();
	const auto top = _listTop + row * rowHeight() - _scroll;
	if (grid()) {
		const auto size = rowHeight() - kGridSkip;
		return QRect(panel.x() + column * (size + kGridSkip), top, size, size);
	}
	return QRect(panel.x(), top, panel.width(), rowHeight());
}

int SharedMediaBox::itemAt(QPoint point) const {
	if (point.y() < _listTop || point.y() >= _listTop + viewportHeight()) {
		return -1;
	}
	const auto x = point.x() - panelRect().x();
	const auto column = grid() ? x / rowHeight() : 0;
	const auto row = (point.y() - _listTop + _scroll) / rowHeight();
	const auto index = row * perRow() + column;
	return x >= 0 && column < perRow() && index < int(_items.size()) && itemRect(index).contains(point)
		? index
		: -1;
}

void SharedMediaBox::paintContent(QPainter &p, QRect panel) {
	if (_items.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * st::forwardRowHeight),
			Qt::AlignCenter,
			(_kind == SharedKind::CommonGroups) ? u"No groups in common."_q : u"Nothing here yet."_q);
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), viewportHeight());
	const auto left = panel.x() + st::forwardPadding.left();
	const auto first = _scroll / rowHeight() * perRow();
	const auto last = std::min(int(_items.size()), ((_scroll + viewportHeight()) / rowHeight() + 1) * perRow());
	for (auto i = first; i < last; ++i) {
		const auto rect = itemRect(i);
		if (rect.bottom() < _listTop || rect.top() > _listTop + viewportHeight()) {
			continue;
		}
		auto &item = _items[i];
		if (grid()) {
			requestPreview(item, qRound(rect.width() * devicePixelRatioF()));
			const auto &image = item.preview.isNull() ? item.thumb : item.preview;
			if (image.isNull()) {
				p.fillRect(rect, st::windowBgOver);
				if (!item.video && item.message && item.message->media && !item.message->media->cached) {
					st::menuIconDownload.paintInCenter(p, rect);
				}
			} else {
				auto hq = PainterHighQualityEnabler(p);
				p.drawImage(rect, image, Ui::Telezap::CoverSourceRect(image.size(), rect.size()));
			}
			if (item.video) {
				auto hq = PainterHighQualityEnabler(p);
				const auto r = 18;
				const auto c = rect.center();
				p.setPen(Qt::NoPen);
				p.setBrush(QColor(0, 0, 0, 120));
				p.drawEllipse(c, r, r);
				p.setBrush(QColor(255, 255, 255));
				p.drawPolygon(QPolygonF({ QPointF(c.x() - 5, c.y() - 8), QPointF(c.x() - 5, c.y() + 8), QPointF(c.x() + 9, c.y()) }));
			}
			if (i == _over) {
				p.fillRect(rect, QColor(0, 0, 0, 40));
			}
			continue;
		}
		const auto h = rect.height();
		if (i == _over) {
			p.fillRect(rect, st::windowBgOver);
		}
		const auto size = st::forwardPhotoSize;
		if (_kind == SharedKind::CommonGroups) {
			Ui::Telezap::PaintInitialsUserpic(p, left, rect.y() + (h - size) / 2, size, item.id, item.title);
		} else {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::activeButtonBg);
			const auto shape = QRect(left, rect.y() + (h - size) / 2, size, size);
			if (_kind == SharedKind::Voice) {
				p.drawEllipse(shape);
			} else {
				p.drawRoundedRect(shape, 6, 6);
			}
			const auto &icon = (_kind == SharedKind::Files)
				? st::sharedIconFile
				: (_kind == SharedKind::Links)
				? st::sharedIconLink
				: st::sharedIconVoice;
			icon.paint(p, shape.x() + (size - icon.width()) / 2, shape.y() + (size - icon.height()) / 2, width());
		}
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto available = panel.right() - st::forwardPadding.right() - textLeft;
		if (item.subtitle.isEmpty()) {
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(textLeft, rect.y() + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, st::semiboldFont->elided(item.title, available));
		} else {
			const auto top = rect.y() + (h - st::semiboldFont->height - st::normalFont->height - 2) / 2;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(textLeft, top + st::semiboldFont->ascent, st::semiboldFont->elided(item.title, available));
			p.setFont(st::normalFont);
			p.setPen((_kind == SharedKind::Links) ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(textLeft, top + st::semiboldFont->height + 2 + st::normalFont->ascent, st::normalFont->elided(item.subtitle, available));
		}
	}
	p.restore();
}

void SharedMediaBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = itemAt(e->pos());
	if (_over != over) {
		_over = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void SharedMediaBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void SharedMediaBox::mousePressEvent(QMouseEvent *e) {
	const auto index = itemAt(e->pos());
	if (index < 0) {
		LayerPanel::mousePressEvent(e);
		return;
	}
	const auto &item = _items[index];
	if (_kind == SharedKind::CommonGroups) {
		const auto id = item.id;
		close();
		_openChatRequests.fire_copy(id);
	} else if (_kind == SharedKind::Media && item.message && item.message->media) {
		_viewRequests.fire_copy(*item.message);
	} else {
		const auto id = item.id;
		close();
		_showRequests.fire_copy(id);
	}
}

void SharedMediaBox::scrollBy(int delta) {
	const auto max = std::max(contentHeight() - viewportHeight(), 0);
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		if (_scroll >= max - rowHeight() * 2 && !_exhausted) {
			loadMore();
		}
		update();
	}
}

void SharedMediaBox::wheelEvent(QWheelEvent *e) {
	scrollBy(e->pixelDelta().isNull() ? -e->angleDelta().y() / 2 : -e->pixelDelta().y());
}

} // namespace Window
