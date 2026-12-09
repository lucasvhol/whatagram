// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/join_requests_box.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxVisible = 7;

[[nodiscard]] QString AskedWhen(int64_t at) {
	if (at <= 0) {
		return QString();
	}
	const auto when = QDateTime::fromSecsSinceEpoch(at);
	return (when.date() == QDate::currentDate())
		? u"Asked today at "_q + QLocale().toString(when.time(), QLocale::ShortFormat)
		: u"Asked on "_q + QLocale().toString(when.date(), QLocale::ShortFormat);
}

} // namespace

JoinRequestsBox::JoinRequestsBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat)
: LayerPanel(parent, u"Pending Requests"_q)
, _core(core)
, _chat(chat)
, _approveAll(this, rpl::single(u"Approve all"_q), st::defaultBoxButton)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] { close(); });
	_approveAll->setClickedCallback([=] {
		auto all = QStringList();
		for (const auto &row : _rows) {
			all.push_back(row.jid);
		}
		answer(all, true);
	});
	_approveAll->hide();
	_core->joinRequests() | rpl::on_next([=](const Bridge::JoinRequests &requests) {
		if (requests.chat == _chat) {
			apply(requests);
		}
	}, lifetime());
	_core->fetchJoinRequests(_chat);
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void JoinRequestsBox::apply(const Bridge::JoinRequests &requests) {
	_loading = false;
	_rows.clear();
	for (const auto &[jid, at] : requests.requests) {
		auto name = _core->chatTitle(jid);
		_rows.push_back({
			jid,
			name.isEmpty() ? Ui::Whatagram::FallbackTitle(jid) : name,
			AskedWhen(at),
		});
	}
	_scroll = std::clamp(_scroll, 0, std::max(int(_rows.size()) - kMaxVisible, 0));
	_over = -1;
	_approveAll->setVisible(_rows.size() > 1);
	relayout();
	update();
}

void JoinRequestsBox::answer(const QStringList &members, bool approve) {
	if (members.isEmpty()) {
		return;
	}
	// Shown answered at once; the server's list follows.
	std::erase_if(_rows, [&](const Row &row) {
		return members.contains(row.jid);
	});
	_approveAll->setVisible(_rows.size() > 1);
	_core->answerJoinRequests(_chat, members, approve);
	relayout();
	update();
}

int JoinRequestsBox::visibleRows() const {
	return std::min(int(_rows.size()), kMaxVisible);
}

int JoinRequestsBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top;
	y += std::max(visibleRows(), 2) * st::forwardRowHeight;
	y += 22;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	_approveAll->moveToLeft(right - 10 - _done->width() - 8 - _approveAll->width(), y);
	y += _done->height() + 10;
	return y - top;
}

QRect JoinRequestsBox::approveRect(int index) const {
	const auto panel = panelRect();
	const auto w = st::semiboldFont->width(u"Approve"_q);
	const auto top = _listTop + (index - _scroll) * st::forwardRowHeight;
	return QRect(panel.right() + 1 - st::forwardPadding.right() - w, top, w, st::forwardRowHeight);
}

QRect JoinRequestsBox::dismissRect(int index) const {
	const auto approve = approveRect(index);
	const auto w = st::semiboldFont->width(u"Dismiss"_q);
	return QRect(approve.x() - 16 - w, approve.y(), w, approve.height());
}

int JoinRequestsBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / st::forwardRowHeight;
	return (index < visibleRows()) ? (index + _scroll) : -1;
}

void JoinRequestsBox::paintContent(QPainter &p, QRect panel) {
	const auto h = st::forwardRowHeight;
	const auto left = panel.x() + st::forwardPadding.left();
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * h),
			Qt::AlignCenter,
			_loading ? u"Loading\u2026"_q : u"No pending requests."_q);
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
		Ui::Whatagram::PaintInitialsUserpic(p, left, top + (h - size) / 2, size, row.jid, row.name);
		const auto dismiss = dismissRect(i);
		const auto approve = approveRect(i);
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto available = dismiss.x() - 12 - textLeft;
		const auto twoLines = !row.when.isEmpty();
		const auto nameTop = twoLines
			? (top + h / 2 - st::semiboldFont->height)
			: (top + (h - st::semiboldFont->height) / 2);
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(textLeft, nameTop + st::semiboldFont->ascent, st::semiboldFont->elided(row.name, available));
		if (twoLines) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(textLeft, top + h / 2 + st::normalFont->ascent, st::normalFont->elided(row.when, available));
		}
		const auto baseline = top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(dismiss.x(), baseline, u"Dismiss"_q);
		p.setPen(st::windowActiveTextFg);
		p.drawText(approve.x(), baseline, u"Approve"_q);
	}
	p.restore();
}

void JoinRequestsBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	if (_over != over) {
		_over = over;
		update();
	}
	const auto onButton = (over >= 0)
		&& (approveRect(over).contains(e->pos()) || dismissRect(over).contains(e->pos()));
	setCursor(onButton ? style::cur_pointer : style::cur_default);
}

void JoinRequestsBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void JoinRequestsBox::mousePressEvent(QMouseEvent *e) {
	const auto index = rowAt(e->pos());
	if (index >= 0 && approveRect(index).contains(e->pos())) {
		answer({ _rows[index].jid }, true);
		return;
	} else if (index >= 0 && dismissRect(index).contains(e->pos())) {
		answer({ _rows[index].jid }, false);
		return;
	}
	LayerPanel::mousePressEvent(e);
}

void JoinRequestsBox::wheelEvent(QWheelEvent *e) {
	const auto max = std::max(int(_rows.size()) - kMaxVisible, 0);
	const auto delta = (e->angleDelta().y() > 0) ? -1 : 1;
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		update();
	}
}

} // namespace Window
