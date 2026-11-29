// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_box.h"

#include "core/application.h"
#include "window/media_view.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/qt_object_factory.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QSettings>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxVisible = 7;
constexpr auto kStatusChat = "status@broadcast";
constexpr auto kShowTime = crl::time(5000); // a photo or a short text
constexpr auto kTextTimePerChar = crl::time(40); // longer texts stay longer

[[nodiscard]] QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

[[nodiscard]] std::vector<Bridge::Message> Statuses(not_null<Bridge::Core*> core) {
	auto result = core->messagesBefore(QString::fromLatin1(kStatusChat), std::nullopt, 1000);
	const auto since = QDateTime::currentSecsSinceEpoch() - 86400;
	std::erase_if(result, [&](const Bridge::Message &m) {
		return m.ts < since
			|| m.kind == Bridge::Kind::Revoked
			|| m.kind == Bridge::Kind::Unsupported;
	});
	return result; // oldest first
}

[[nodiscard]] QString Ago(int64_t ts) {
	const auto minutes = (QDateTime::currentSecsSinceEpoch() - ts) / 60;
	if (minutes < 1) {
		return u"just now"_q;
	} else if (minutes < 60) {
		return u"%1 min ago"_q.arg(minutes);
	}
	return QLocale().toString(QDateTime::fromSecsSinceEpoch(ts).time(), QLocale::ShortFormat);
}

// WhatsApp's text statuses come on a colored background.
[[nodiscard]] QColor TextBackground(const QString &id) {
	static const QColor colors[] = {
		QColor(0x54, 0x6E, 0x7A), QColor(0x8E, 0x24, 0xAA), QColor(0x00, 0x89, 0x7B),
		QColor(0xC6, 0x28, 0x28), QColor(0x30, 0x3F, 0x9F), QColor(0xEF, 0x6C, 0x00),
		QColor(0x2E, 0x7D, 0x32), QColor(0xAD, 0x14, 0x57),
	};
	return colors[qHash(id) % (sizeof(colors) / sizeof(colors[0]))];
}

} // namespace

StatusBox::StatusBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Status"_q)
, _core(core)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] { close(); });
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &changed) {
		if (changed.chat == QString::fromLatin1(kStatusChat)) {
			refresh();
			relayout();
			update();
		}
	}, lifetime());
	refresh();
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

void StatusBox::refresh() {
	_rows.clear();
	for (const auto &status : Statuses(_core)) {
		const auto sender = status.fromMe ? QString() : status.sender;
		auto i = ranges::find(_rows, sender, &Row::sender);
		if (i == _rows.end()) {
			auto name = status.fromMe ? u"My status"_q : _core->chatTitle(sender);
			if (name.isEmpty()) {
				name = status.senderName.isEmpty() ? Ui::Telezap::FallbackTitle(sender) : status.senderName;
			}
			_rows.push_back({ .sender = sender, .name = name, .mine = status.fromMe });
			i = _rows.end() - 1;
		}
		++i->count;
		i->newest = std::max(i->newest, status.ts);
		i->unseen = i->unseen || (!status.fromMe && !StatusViewer::Seen(status.id));
	}
	// Ours first, then unseen ones, newest first.
	std::sort(_rows.begin(), _rows.end(), [](const Row &a, const Row &b) {
		if (a.mine != b.mine) {
			return a.mine;
		} else if (a.unseen != b.unseen) {
			return a.unseen;
		}
		return a.newest > b.newest;
	});
	_scroll = std::clamp(_scroll, 0, std::max(int(_rows.size()) - kMaxVisible, 0));
	_over = -1;
}

int StatusBox::visibleRows() const {
	return std::min(int(_rows.size()), kMaxVisible);
}

int StatusBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top;
	y += std::max(visibleRows(), 2) * st::forwardRowHeight;
	y += 22;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

int StatusBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / st::forwardRowHeight;
	return (index < visibleRows()) ? (index + _scroll) : -1;
}

void StatusBox::paintContent(QPainter &p, QRect panel) {
	const auto h = st::forwardRowHeight;
	const auto left = panel.x() + st::forwardPadding.left();
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * h),
			Qt::AlignCenter,
			u"No status updates in the last 24 hours."_q);
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), visibleRows() * h);
	for (auto i = _scroll; i < std::min(int(_rows.size()), _scroll + kMaxVisible); ++i) {
		const auto &row = _rows[i];
		const auto top = _listTop + (i - _scroll) * h;
		if (i == _over) {
			p.fillRect(panel.x(), top, panel.width(), h, st::windowBgOver);
		}
		const auto size = st::forwardPhotoSize;
		const auto photoTop = top + (h - size) / 2;
		Ui::Telezap::PaintInitialsUserpic(p, left, photoTop, size, row.sender, row.name);
		{
			// WhatsApp's ring: green until seen, grey after.
			auto hq = PainterHighQualityEnabler(p);
			p.setBrush(Qt::NoBrush);
			p.setPen(QPen(row.unseen ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 2.));
			p.drawEllipse(QRectF(left - 2.5, photoTop - 2.5, size + 5., size + 5.));
		}
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto available = panel.right() - st::forwardPadding.right() - textLeft;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(textLeft, top + h / 2 - st::semiboldFont->height + st::semiboldFont->ascent,
			st::semiboldFont->elided(row.name, available));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto info = (row.count == 1 ? u"1 update"_q : u"%1 updates"_q.arg(row.count))
			+ u" · "_q + Ago(row.newest);
		p.drawText(textLeft, top + h / 2 + st::normalFont->ascent, st::normalFont->elided(info, available));
	}
	p.restore();
}

void StatusBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		update();
	}
	setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
}

void StatusBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void StatusBox::mousePressEvent(QMouseEvent *e) {
	const auto index = rowAt(e->pos());
	if (index >= 0) {
		const auto sender = _rows[index].sender;
		const auto viewer = Ui::CreateChild<StatusViewer>(parentWidget(), _core, sender);
		QObject::connect(viewer, &QObject::destroyed, this, [=] {
			refresh();
			update();
		});
		return;
	}
	LayerPanel::mousePressEvent(e);
}

void StatusBox::wheelEvent(QWheelEvent *e) {
	const auto max = std::max(int(_rows.size()) - kMaxVisible, 0);
	const auto delta = (e->angleDelta().y() > 0) ? -1 : 1;
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		update();
	}
}

StatusList::StatusList(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &changed) {
		if (changed.chat == QString::fromLatin1(kStatusChat)) {
			refresh();
		}
	}, lifetime());
	refresh();
}

void StatusList::refresh() {
	_rows.clear();
	for (const auto &status : Statuses(_core)) {
		const auto sender = status.fromMe ? QString() : status.sender;
		auto i = ranges::find(_rows, sender, &Row::sender);
		if (i == _rows.end()) {
			auto name = status.fromMe ? u"My status"_q : _core->chatTitle(sender);
			if (name.isEmpty()) {
				name = status.senderName.isEmpty() ? Ui::Telezap::FallbackTitle(sender) : status.senderName;
			}
			_rows.push_back({ .sender = sender, .name = name, .mine = status.fromMe });
			i = _rows.end() - 1;
		}
		++i->count;
		i->newest = std::max(i->newest, status.ts);
		i->unseen = i->unseen || (!status.fromMe && !StatusViewer::Seen(status.id));
	}
	std::sort(_rows.begin(), _rows.end(), [](const Row &a, const Row &b) {
		if (a.mine != b.mine) {
			return a.mine;
		} else if (a.unseen != b.unseen) {
			return a.unseen;
		}
		return a.newest > b.newest;
	});
	_over = -1;
	update();
}

int StatusList::rowAt(QPoint point) const {
	const auto index = (point.y() + _scroll) / st::dialogsRowHeight;
	return (point.y() >= 0 && index < int(_rows.size())) ? index : -1;
}

void StatusList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::dialogsBg);
	const auto h = st::dialogsRowHeight;
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect().marginsRemoved({ 20, 0, 20, 0 }), Qt::AlignCenter | Qt::TextWordWrap, u"No status updates in the last 24 hours."_q);
		return;
	}
	const auto left = st::dialogsPadding.left();
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto top = i * h - _scroll;
		if (top + h <= 0 || top >= height()) {
			continue;
		}
		const auto &row = _rows[i];
		if (i == _over) {
			p.fillRect(0, top, width(), h, st::dialogsBgOver);
		}
		const auto size = st::dialogsPhotoSize;
		const auto photoTop = top + (h - size) / 2;
		Ui::Telezap::PaintInitialsUserpic(p, left, photoTop, size, row.sender, row.name);
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setBrush(Qt::NoBrush);
			p.setPen(QPen(row.unseen ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 2.));
			p.drawEllipse(QRectF(left - 2.5, photoTop - 2.5, size + 5., size + 5.));
		}
		const auto textLeft = left + size + st::dialogsPadding.left();
		const auto available = width() - textLeft - st::dialogsPadding.left();
		p.setFont(st::semiboldFont);
		p.setPen(st::dialogsNameFg);
		p.drawText(textLeft, top + h / 2 - st::semiboldFont->height + st::semiboldFont->ascent,
			st::semiboldFont->elided(row.name, available));
		p.setFont(st::normalFont);
		p.setPen(st::dialogsTextFg);
		const auto info = (row.count == 1 ? u"1 update"_q : u"%1 updates"_q.arg(row.count))
			+ u" \u00B7 "_q + Ago(row.newest);
		p.drawText(textLeft, top + h / 2 + st::normalFont->ascent, st::normalFont->elided(info, available));
	}
}

void StatusList::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		update();
	}
	setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
}

void StatusList::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void StatusList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto index = rowAt(e->pos()); index >= 0) {
		const auto viewer = Ui::CreateChild<StatusViewer>(window(), _core, _rows[index].sender);
		QObject::connect(viewer, &QObject::destroyed, this, [=] { refresh(); });
	}
}

void StatusList::wheelEvent(QWheelEvent *e) {
	const auto max = std::max(int(_rows.size()) * st::dialogsRowHeight - height(), 0);
	_scroll = std::clamp(_scroll - e->angleDelta().y() / 2, 0, max);
	update();
}

StatusViewer::StatusViewer(QWidget *parent, not_null<Bridge::Core*> core, const QString &sender)
: RpWidget(parent)
, _core(core)
, _sender(sender) {
	for (auto &status : Statuses(core)) {
		if (sender.isEmpty() ? status.fromMe : (!status.fromMe && status.sender == sender)) {
			_items.push_back(std::move(status));
		}
	}
	_timer.setSingleShot(true);
	connect(&_timer, &QTimer::timeout, [=] { next(); });
	_tick.setInterval(33);
	connect(&_tick, &QTimer::timeout, [=] { update(); });
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &update) {
		if (update.chat != QString::fromLatin1(kStatusChat)
			|| _index >= int(_items.size())
			|| !update.ids.contains(_items[_index].id)) {
			return;
		}
		// The photo finished downloading.
		auto rows = _core->messagesById(update.chat, { _items[_index].id });
		if (!rows.empty()) {
			_items[_index] = std::move(rows.front());
			loadImage();
			this->update();
		}
	}, lifetime());
	setGeometry(parent->rect());
	RpWidget::show();
	raise();
	setFocus();
	// Start at the first one not seen yet (WhatsApp).
	auto first = 0;
	while (first < int(_items.size()) - 1 && Seen(_items[first].id)) {
		++first;
	}
	showAt(first);
}

bool StatusViewer::Seen(const QString &id) {
	return Settings().value(u"status_seen/"_q + id, false).toBool();
}

QRect StatusViewer::contentRect() const {
	const auto h = height() - 48;
	const auto w = std::min(h * 9 / 16, width() - 48);
	return QRect((width() - w) / 2, 24, w, h);
}

void StatusViewer::showAt(int index) {
	if (index < 0 || index >= int(_items.size())) {
		close();
		return;
	}
	_index = index;
	const auto &item = _items[index];
	if (!item.fromMe) {
		auto settings = Settings();
		settings.setValue(u"status_seen/"_q + item.id, true);
	}
	loadImage();
	_started = crl::now();
	if (item.kind == Bridge::Kind::Video) {
		_timer.stop(); // a video plays when clicked
		_tick.stop();
	} else {
		const auto time = (item.kind == Bridge::Kind::Text)
			? std::max(kShowTime, crl::time(item.text.size()) * kTextTimePerChar)
			: kShowTime;
		_timer.start(int(time));
		_tick.start();
	}
	update();
}

void StatusViewer::loadImage() {
	_image = QImage();
	if (_index >= int(_items.size())) {
		return;
	}
	const auto &item = _items[_index];
	if (!item.media) {
		return;
	}
	if (item.media->cached && item.kind == Bridge::Kind::Image) {
		_image = QImage::fromData(_core->mediaBytes(QString::fromLatin1(kStatusChat), item.id));
	}
	if (_image.isNull() && !item.media->thumbnail.isEmpty()) {
		_image = QImage::fromData(item.media->thumbnail);
		if (item.kind == Bridge::Kind::Image && !item.media->cached) {
			_core->downloadMedia(QString::fromLatin1(kStatusChat), item.id);
		}
	}
}

void StatusViewer::next() {
	showAt(_index + 1);
}

void StatusViewer::previous() {
	showAt(std::max(_index - 1, 0));
}

void StatusViewer::close() {
	if (_closing) {
		return;
	}
	_closing = true;
	_timer.stop();
	_tick.stop();
	deleteLater();
}

void StatusViewer::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), QColor(0, 0, 0, 240));
	if (_index >= int(_items.size())) {
		return;
	}
	const auto &item = _items[_index];
	const auto content = contentRect();
	auto hq = PainterHighQualityEnabler(p);

	// The status itself.
	if (item.kind == Bridge::Kind::Text) {
		p.fillRect(content, TextBackground(item.id));
		auto font = st::normalFont->f;
		font.setPixelSize(item.text.size() > 120 ? 20 : item.text.size() > 40 ? 26 : 34);
		p.setFont(font);
		p.setPen(Qt::white);
		p.drawText(content.marginsRemoved(QMargins(28, 60, 28, 40)), Qt::AlignCenter | Qt::TextWordWrap, item.text);
	} else {
		p.fillRect(content, Qt::black);
		if (!_image.isNull()) {
			const auto size = _image.size().scaled(content.size(), Qt::KeepAspectRatio);
			const auto target = QRect(
				content.x() + (content.width() - size.width()) / 2,
				content.y() + (content.height() - size.height()) / 2,
				size.width(),
				size.height());
			p.drawImage(target, _image);
		}
		if (item.kind == Bridge::Kind::Video) {
			const auto c = content.center();
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 140));
			p.drawEllipse(c, 32, 32);
			p.setBrush(Qt::white);
			p.drawPolygon(QPolygon({ QPoint(c.x() - 10, c.y() - 16), QPoint(c.x() + 16, c.y()), QPoint(c.x() - 10, c.y() + 16) }));
		} else if (item.kind != Bridge::Kind::Image) {
			p.setFont(st::semiboldFont);
			p.setPen(Qt::white);
			p.drawText(content, Qt::AlignCenter, Bridge::KindLabel(item.kind));
		}
		if (!item.text.isEmpty()) {
			// The caption at the bottom, over a shade.
			const auto h = std::min(content.height() / 3, 120);
			const auto shade = QRect(content.x(), content.bottom() + 1 - h, content.width(), h);
			auto gradient = QLinearGradient(shade.topLeft(), shade.bottomLeft());
			gradient.setColorAt(0., QColor(0, 0, 0, 0));
			gradient.setColorAt(1., QColor(0, 0, 0, 200));
			p.fillRect(shade, gradient);
			p.setFont(st::normalFont);
			p.setPen(Qt::white);
			p.drawText(shade.marginsRemoved(QMargins(16, 24, 16, 16)), Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap, item.text);
		}
	}

	// Progress bars, one per status (WhatsApp's).
	const auto count = int(_items.size());
	const auto gap = 4;
	const auto barsLeft = content.x() + 8;
	const auto barsWidth = content.width() - 16;
	const auto barWidth = std::max((barsWidth - (count - 1) * gap) / std::max(count, 1), 2);
	const auto progress = !_timer.isActive()
		? ((item.kind == Bridge::Kind::Video) ? 0. : 1.)
		: std::clamp(double(crl::now() - _started) / std::max(_timer.interval(), 1), 0., 1.);
	for (auto i = 0; i != count; ++i) {
		const auto bar = QRect(barsLeft + i * (barWidth + gap), content.y() + 8, barWidth, 3);
		p.fillRect(bar, QColor(255, 255, 255, 90));
		const auto filled = (i < _index) ? 1. : (i == _index) ? progress : 0.;
		if (filled > 0.) {
			p.fillRect(QRect(bar.x(), bar.y(), int(bar.width() * filled), bar.height()), Qt::white);
		}
	}

	// Who and when.
	const auto name = item.fromMe
		? u"My status"_q
		: [&] {
			const auto title = _core->chatTitle(item.sender);
			return !title.isEmpty() ? title : !item.senderName.isEmpty() ? item.senderName : Ui::Telezap::FallbackTitle(item.sender);
		}();
	p.setFont(st::semiboldFont);
	p.setPen(Qt::white);
	p.drawText(content.x() + 16, content.y() + 22 + st::semiboldFont->ascent, name);
	p.setFont(st::normalFont);
	p.setPen(QColor(255, 255, 255, 200));
	p.drawText(content.x() + 16, content.y() + 22 + st::semiboldFont->height + st::normalFont->ascent, Ago(item.ts));
}

void StatusViewer::mousePressEvent(QMouseEvent *e) {
	const auto content = contentRect();
	if (!content.contains(e->pos())) {
		close();
		return;
	}
	const auto &item = _items[_index];
	if (e->pos().x() < content.x() + content.width() / 3) {
		previous();
	} else if (item.kind == Bridge::Kind::Video
		&& QRect(content.center() - QPoint(48, 48), QSize(96, 96)).contains(e->pos())) {
		Ui::CreateChild<MediaView>(parentWidget(), _core, QString::fromLatin1(kStatusChat), item);
	} else {
		next();
	}
}

void StatusViewer::keyPressEvent(QKeyEvent *e) {
	switch (e->key()) {
	case Qt::Key_Escape: close(); break;
	case Qt::Key_Left: previous(); break;
	case Qt::Key_Right:
	case Qt::Key_Space: next(); break;
	default: RpWidget::keyPressEvent(e);
	}
}

} // namespace Window
