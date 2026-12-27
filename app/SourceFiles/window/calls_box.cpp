// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/calls_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/fallback_title.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QTimer>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kLimit = 500;
constexpr auto kFilterBar = 46;
constexpr auto kHeaderHeight = 30;
constexpr auto kRowHeight = 60;
constexpr auto kPhoto = 42;
constexpr auto kButton = 40;

// Sizes are written at 100%: the interface scale grows them.
[[nodiscard]] int Px(int size) {
	return style::ConvertScale(size);
}

[[nodiscard]] QString FilterLabel(int index) {
	return index ? u"Missed"_q : u"All"_q;
}

[[nodiscard]] bool CanCall(const QString &chat) {
	return chat.endsWith(u"@s.whatsapp.net"_q) || chat.endsWith(u"@g.us"_q);
}

} // namespace

class CallsList final : public Ui::RpWidget {
public:
	explicit CallsList(QWidget *parent) : RpWidget(parent) {
		setMouseTracking(true);
	}

	// `missedOnly`: what `calls` were asked for.
	void setCalls(const std::vector<Bridge::SearchHit> &calls, bool missedOnly) {
		_rows.clear();
		_missedOnly = missedOnly;
		_over = _pressed = {};
		auto top = 0;
		auto day = QString();
		for (const auto &hit : calls) {
			const auto call = Bridge::ParseCallEntry(hit.text);
			const auto missed = call.missed && !hit.fromMe;
			const auto title = Ui::Whatagram::DayTitle(hit.ts);
			const auto last = _rows.empty() ? nullptr : &_rows.back();
			if (title != day) {
				day = title;
				_rows.push_back({ .header = title, .top = top, .height = Px(kHeaderHeight) });
				top += Px(kHeaderHeight);
			} else if (last
				&& last->hit.chat == hit.chat
				&& last->hit.fromMe == hit.fromMe
				&& last->call.title == call.title) {
				// Tries in a row are one entry (tdesktop): the newest, and
				// how many there were.
				++last->count;
				continue;
			}
			_rows.push_back({
				.hit = hit,
				.call = call,
				.missed = missed,
				.top = top,
				.height = Px(kRowHeight),
			});
			top += Px(kRowHeight);
		}
		_contentHeight = top + Px(8);
		resizeToWidth(width());
		update();
	}

	void setMinHeight(int height) {
		_minHeight = height;
		resizeToWidth(width());
	}

	[[nodiscard]] rpl::producer<std::pair<QString, QString>> chosen() const {
		return _chosen.events();
	}
	[[nodiscard]] rpl::producer<std::pair<QString, bool>> callRequests() const {
		return _callRequests.events();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		return std::max(_contentHeight, _minHeight);
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		if (_rows.empty()) {
			paintEmpty(p);
			return;
		}
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (row.top >= e->rect().bottom() + 1 || row.top + row.height <= e->rect().top()) {
				continue;
			} else if (!row.header.isEmpty()) {
				p.setFont(st::semiboldFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					QRect(st::forwardPadding.left(), row.top + Px(4), width() - 2 * st::forwardPadding.left(), row.height - Px(4)),
					Qt::AlignVCenter | Qt::AlignLeft,
					row.header);
			} else {
				paintRow(p, row, i);
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		setOver(hitTest(e->pos()));
	}
	void leaveEventHook(QEvent *e) override {
		setOver({});
	}
	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() == Qt::LeftButton) {
			_pressed = hitTest(e->pos());
		}
	}
	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto pressed = std::exchange(_pressed, Hit());
		if (e->button() != Qt::LeftButton || pressed.row < 0 || pressed != hitTest(e->pos())) {
			return;
		}
		// By value: the box closes, and the list can go with it.
		const auto row = _rows[pressed.row];
		if (pressed.button) {
			_callRequests.fire({ row.hit.chat, row.call.video });
		} else {
			_chosen.fire({ row.hit.chat, row.hit.id });
		}
	}

private:
	struct Row {
		QString header; // a day, or a call:
		Bridge::SearchHit hit;
		Bridge::CallEntry call;
		bool missed = false;
		int count = 1;
		int top = 0;
		int height = 0;
	};
	struct Hit {
		int row = -1;
		bool button = false;
		friend bool operator==(const Hit&, const Hit&) = default;
	};

	[[nodiscard]] QRect buttonRect(const Row &row) const {
		return QRect(
			width() - st::forwardPadding.right() - Px(kButton) + Px(8),
			row.top + (row.height - Px(kButton)) / 2,
			Px(kButton),
			Px(kButton));
	}

	[[nodiscard]] Hit hitTest(QPoint point) const {
		for (auto i = 0; i != int(_rows.size()); ++i) {
			const auto &row = _rows[i];
			if (row.header.isEmpty()
				&& point.x() >= 0
				&& point.x() < width()
				&& point.y() >= row.top
				&& point.y() < row.top + row.height) {
				return { i, CanCall(row.hit.chat) && buttonRect(row).contains(point) };
			}
		}
		return {};
	}

	void setOver(Hit over) {
		if (_over != over) {
			_over = over;
			setCursor((over.row >= 0) ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void paintRow(QPainter &p, const Row &row, int index) {
		const auto over = (_over.row == index);
		if (over) {
			p.fillRect(0, row.top, width(), row.height, st::windowBgOver);
		}
		const auto title = row.hit.chatTitle.isEmpty()
			? Ui::Whatagram::FallbackTitle(row.hit.chat)
			: row.hit.chatTitle;
		auto left = st::forwardPadding.left();
		Ui::Whatagram::PaintInitialsUserpic(p, left, row.top + (row.height - Px(kPhoto)) / 2, Px(kPhoto), row.hit.chat, title);
		left += Px(kPhoto) + Px(12);

		auto right = width() - st::forwardPadding.right();
		if (CanCall(row.hit.chat)) {
			const auto button = buttonRect(row);
			if (over && _over.button) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgRipple);
				p.drawEllipse(button);
			}
			const auto &icon = row.call.video ? st::menuIconVideoCall : st::menuIconPhone;
			icon.paint(
				p,
				button.x() + (button.width() - icon.width()) / 2,
				button.y() + (button.height() - icon.height()) / 2,
				width());
			right = button.x() - Px(8);
		}
		const auto time = Ui::Whatagram::MessageTime(row.hit.ts);
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto timeWidth = st::normalFont->width(time);
		const auto nameTop = row.top + (row.height - st::semiboldFont->height - st::normalFont->height - Px(3)) / 2;
		p.drawText(right - timeWidth, row.top + (row.height - st::normalFont->height) / 2 + st::normalFont->ascent, time);
		right -= timeWidth + Px(12);

		const auto count = (row.count > 1) ? u" (%1)"_q.arg(row.count) : QString();
		p.setFont(st::semiboldFont);
		p.setPen(row.missed ? st::attentionButtonFg : st::boxTitleFg);
		p.drawText(
			left,
			nameTop + st::semiboldFont->ascent,
			st::semiboldFont->elided(title, std::max(right - left - st::semiboldFont->width(count), 0)) + count);

		const auto infoTop = nameTop + st::semiboldFont->height + Px(3);
		const auto &arrow = row.hit.fromMe
			? st::msgCallArrowOut
			: row.call.missed
			? st::msgCallArrowMissed
			: st::msgCallArrowIn;
		arrow.paint(p, left, infoTop + (st::normalFont->height - arrow.height()) / 2, width());
		const auto textLeft = left + arrow.width() + Px(6);
		const auto duration = Bridge::CallDuration(row.call.seconds);
		const auto info = row.call.title
			+ (duration.isEmpty() ? QString() : (u", "_q + duration));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			textLeft,
			infoTop + st::normalFont->ascent,
			st::normalFont->elided(info, std::max(right - textLeft, 0)));
	}

	void paintEmpty(QPainter &p) {
		const auto &icon = st::menuIconPhone;
		const auto center = QPoint(width() / 2, height() / 2 - Px(40));
		{
			auto hq = PainterHighQualityEnabler(p);
			auto bg = st::windowBgActive->c;
			bg.setAlpha(28);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawEllipse(center, Px(30), Px(30));
		}
		icon.paint(p, center.x() - icon.width() / 2, center.y() - icon.height() / 2, width(), st::windowActiveTextFg->c);
		const auto text = QRect(Px(32), center.y() + Px(44), std::max(width() - Px(64), 0), st::semiboldFont->height + Px(4));
		p.setFont(st::semiboldFont);
		p.setPen(st::boxTitleFg);
		p.drawText(text, Qt::AlignCenter, _missedOnly ? u"No missed calls"_q : u"No calls yet"_q);
		if (!_missedOnly) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				text.translated(0, text.height() + 2),
				Qt::AlignCenter,
				u"Your voice and video calls show here."_q);
		}
	}

	std::vector<Row> _rows;
	bool _missedOnly = false;
	int _contentHeight = 0;
	int _minHeight = 0;
	Hit _over;
	Hit _pressed;
	rpl::event_stream<std::pair<QString, QString>> _chosen;
	rpl::event_stream<std::pair<QString, bool>> _callRequests;
};

CallsBox::CallsBox(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core)
, _scroll(this)
, _close(this, st::infoBoxClose) {
	setMouseTracking(true);
	_list = _scroll->setOwnedWidget(object_ptr<CallsList>(_scroll.data()));
	_list->show();
	_list->chosen() | rpl::on_next([=](std::pair<QString, QString> target) {
		close();
		_chosen.fire_copy(target);
	}, lifetime());
	_list->callRequests() | rpl::on_next([=](std::pair<QString, bool> request) {
		close();
		_callRequests.fire_copy(request);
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
	_core->pictureChanged() | rpl::on_next([=] {
		_list->update();
	}, lifetime());
	_close->setClickedCallback([=] { close(); });
	reload();
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

rpl::producer<std::pair<QString, QString>> CallsBox::chosen() const {
	return _chosen.events();
}

rpl::producer<std::pair<QString, bool>> CallsBox::callRequests() const {
	return _callRequests.events();
}

void CallsBox::reload() {
	auto calls = _core->callMessages(_missedOnly, kLimit);
	const auto same = ranges::equal(calls, _calls, [](const Bridge::SearchHit &a, const Bridge::SearchHit &b) {
		return a.id == b.id && a.chat == b.chat && a.text == b.text && a.chatTitle == b.chatTitle;
	});
	// Other messages come in too: a press on a row must not be lost to them.
	if (!same || !_loaded) {
		_loaded = true;
		_calls = std::move(calls);
		_list->setCalls(_calls, _missedOnly);
	}
}

QRect CallsBox::panelRect() const {
	const auto w = std::min(st::forwardWidth + Px(60), width() - 2 * st::forwardMargin);
	const auto h = std::min(st::forwardHeight + Px(60), height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

QRect CallsBox::filterRect(int index) const {
	const auto panel = panelRect();
	auto left = panel.x() + st::forwardPadding.left();
	for (auto i = 0; i != index; ++i) {
		left += st::semiboldFont->width(FilterLabel(i)) + Px(22) + Px(6);
	}
	return QRect(
		left,
		panel.y() + st::forwardTitleHeight + Px(10),
		st::semiboldFont->width(FilterLabel(index)) + Px(22),
		Px(26));
}

int CallsBox::filterAt(QPoint point) const {
	return filterRect(0).contains(point) ? 0 : filterRect(1).contains(point) ? 1 : -1;
}

void CallsBox::updateControls() {
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight + Px(kFilterBar);
	_scroll->setGeometry(panel.x(), top, panel.width(), std::max(panel.bottom() + 1 - st::forwardRadius - top, 0));
	_list->setMinHeight(_scroll->height());
	_list->resizeToWidth(panel.width());
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
}

void CallsBox::resizeEvent(QResizeEvent *e) {
	updateControls();
}

void CallsBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"Calls"_q);
	auto hq = PainterHighQualityEnabler(p);
	p.setFont(st::semiboldFont);
	for (auto i = 0; i != 2; ++i) {
		const auto rect = filterRect(i);
		const auto active = (_missedOnly == (i == 1));
		p.setPen(Qt::NoPen);
		if (active) {
			p.setBrush(st::windowBgActive);
		} else {
			auto bg = st::windowBgOver->c;
			bg.setAlpha((_overFilter == i) ? 255 : 140);
			p.setBrush(bg);
		}
		p.drawRoundedRect(rect, rect.height() / 2., rect.height() / 2.);
		p.setPen(active ? st::windowFgActive : st::windowFg);
		p.drawText(rect, Qt::AlignCenter, FilterLabel(i));
	}
}

void CallsBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = filterAt(e->pos());
	if (_overFilter != over) {
		_overFilter = over;
		setCursor((over >= 0) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void CallsBox::leaveEventHook(QEvent *e) {
	if (_overFilter >= 0) {
		_overFilter = -1;
		update();
	}
}

void CallsBox::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	} else if (!panelRect().contains(e->pos())) {
		close();
	} else if (const auto filter = filterAt(e->pos()); filter >= 0 && _missedOnly != (filter == 1)) {
		_missedOnly = (filter == 1);
		_scroll->scrollToY(0);
		_loaded = false;
		reload();
		update();
	}
}

void CallsBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void CallsBox::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
