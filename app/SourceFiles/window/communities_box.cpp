// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/communities_box.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "window/feedback.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kMaxVisible = 8;
constexpr auto kHeaderHeight = 48;
constexpr auto kGroupIndent = 22;
constexpr auto kGroupPhoto = 34;

} // namespace

CommunitiesBox::CommunitiesBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Communities"_q)
, _core(core)
, _create(this, rpl::single(u"New community"_q), st::defaultBoxButton)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	_done->setClickedCallback([=] { close(); });
	_create->setClickedCallback([=] {
		_createRequests.fire({});
		close();
	});
	_core->chatsChanged() | rpl::on_next([=] {
		refresh();
		relayout();
	}, lifetime());
	_core->pictureChanged() | rpl::on_next([=] {
		update();
	}, lifetime());
	// SY S7: list again when stale (and retry a failure) as it opens.
	_core->refreshCommunities();
	refresh();
	relayout();
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

rpl::producer<QString> CommunitiesBox::opens() const {
	return _opens.events();
}

rpl::producer<> CommunitiesBox::createRequests() const {
	return _createRequests.events();
}

rpl::producer<std::pair<QString, QString>> CommunitiesBox::groupRequests() const {
	return _groupRequests.events();
}

rpl::producer<QString> CommunitiesBox::overviewRequests() const {
	return _overviewRequests.events();
}

int CommunitiesBox::preferredWidth() const {
	return st::forwardWidth + 40;
}

void CommunitiesBox::refresh() {
	_rows.clear();
	auto current = QString();
	const auto all = _core->communityGroups();
	const auto status = _core->communitiesStatus();
	if (!all.empty() || status != 0) {
		_retrying = false;
	}
	_state = Ui::Whatagram::CommunitiesViewState(status, !all.empty(), _retrying);
	for (const auto &group : all) {
		if (group.community != current) {
			current = group.community;
			_rows.push_back({
				.header = true,
				.community = group.community,
				.title = group.communityName.isEmpty() ? u"Community"_q : group.communityName,
			});
		}
		if (group.group.isEmpty()) {
			// A community with no visible group yet (SY S7).
			_rows.push_back({
				.community = group.community,
				.title = Ui::Whatagram::CommunityNoGroupsText(group.subgroupsKnown),
				.placeholder = true,
			});
			continue;
		}
		auto status = QString();
		if (group.announcements) {
			status = u"Announcements"_q;
		} else if (group.members > 0) {
			status = (group.members == 1) ? u"1 member"_q : u"%1 members"_q.arg(group.members);
		}
		_rows.push_back({
			.community = group.community,
			.group = group.group,
			.title = group.announcements
				? u"Announcements"_q
				: group.subject.isEmpty() ? u"Group"_q : group.subject,
			.status = group.announcements ? QString() : status,
			.joined = group.joined,
		});
	}
	_scroll = std::clamp(_scroll, 0, std::max(int(_rows.size()) - kMaxVisible, 0));
	_over = -1;
}

bool CommunitiesBox::failedTextContains(QPoint point) const {
	const auto panel = panelRect();
	return QRect(panel.x() + 20, _listTop, panel.width() - 40, 2 * st::forwardRowHeight).contains(point);
}

int CommunitiesBox::visibleRows() const {
	return std::min(int(_rows.size()), kMaxVisible);
}

int CommunitiesBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	auto y = top + std::max(visibleRows(), 2) * st::forwardRowHeight + 22;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	_create->moveToLeft(left - st::forwardPadding.left() + 10, y);
	y += _done->height() + 10;
	return y - top;
}

QRect CommunitiesBox::actionRect(int index) const {
	const auto &row = _rows[index];
	const auto panel = panelRect();
	const auto text = row.header ? u"New group"_q : row.joined ? u"Open"_q : u"Join"_q;
	const auto w = st::semiboldFont->width(text);
	const auto top = _listTop + (index - _scroll) * st::forwardRowHeight;
	return QRect(panel.right() + 1 - st::forwardPadding.right() - w, top, w, st::forwardRowHeight);
}

int CommunitiesBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / st::forwardRowHeight;
	return (index < visibleRows()) ? (index + _scroll) : -1;
}

void CommunitiesBox::paintContent(QPainter &p, QRect panel) {
	const auto h = st::forwardRowHeight;
	const auto left = panel.x() + st::forwardPadding.left();
	if (_rows.empty()) {
		const auto failed = (_state == Ui::Whatagram::CommunitiesState::Failed);
		p.setFont(st::normalFont);
		p.setPen(failed ? st::windowActiveTextFg : st::windowSubTextFg);
		p.drawText(
			QRect(panel.x() + 20, _listTop, panel.width() - 40, 2 * h),
			Qt::AlignCenter | Qt::TextWordWrap,
			Ui::Whatagram::CommunitiesEmptyText(_state));
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), visibleRows() * h);
	for (auto i = _scroll; i < std::min(int(_rows.size()), _scroll + kMaxVisible); ++i) {
		const auto &row = _rows[i];
		const auto top = _listTop + (i - _scroll) * h;
		if (row.header) {
			// The community: its photo and name, a line above all but the first.
			if (i > 0) {
				p.fillRect(panel.x(), top, panel.width(), 1, st::shadowFg);
			}
			const auto size = st::forwardPhotoSize;
			Ui::Whatagram::PaintInitialsUserpic(p, left, top + (h - size) / 2, size, row.community, row.title);
			const auto textLeft = left + size + st::forwardPhotoSkip;
			const auto action = actionRect(i);
			p.setFont(st::semiboldFont);
			p.setPen(st::windowBoldFg);
			p.drawText(
				textLeft,
				top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				st::semiboldFont->elided(row.title, action.x() - 12 - textLeft));
			// GRP-02: community admins add groups here.
			p.setPen(st::windowActiveTextFg);
			p.drawText(
				action.x(),
				top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
				u"New group"_q);
			continue;
		}
		if (row.placeholder) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(left + kGroupIndent, top + (h - st::normalFont->height) / 2 + st::normalFont->ascent, row.title);
			continue;
		}
		if (i == _over) {
			p.fillRect(panel.x(), top, panel.width(), h, st::windowBgOver);
		}
		const auto photoLeft = left + kGroupIndent;
		Ui::Whatagram::PaintInitialsUserpic(p, photoLeft, top + (h - kGroupPhoto) / 2, kGroupPhoto, row.group, row.title);
		const auto action = actionRect(i);
		const auto textLeft = photoLeft + kGroupPhoto + st::forwardPhotoSkip;
		const auto textWidth = action.x() - 12 - textLeft;
		const auto twoLines = !row.status.isEmpty();
		const auto nameTop = twoLines
			? top + h / 2 - st::semiboldFont->height + 1
			: top + (h - st::semiboldFont->height) / 2;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(textLeft, nameTop + st::semiboldFont->ascent, st::semiboldFont->elided(row.title, textWidth));
		if (twoLines) {
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(textLeft, top + h / 2 + 2 + st::normalFont->ascent, st::normalFont->elided(row.status, textWidth));
		}
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			action.x(),
			top + (h - st::semiboldFont->height) / 2 + st::semiboldFont->ascent,
			row.joined ? u"Open"_q : u"Join"_q);
	}
	p.restore();
}

void CommunitiesBox::mouseMoveEvent(QMouseEvent *e) {
	auto over = rowAt(e->pos());
	if (over >= 0 && ((_rows[over].header && !actionRect(over).contains(e->pos())) || _rows[over].placeholder)) {
		over = -1;
	}
	if (_rows.empty() && _state == Ui::Whatagram::CommunitiesState::Failed && failedTextContains(e->pos())) {
		setCursor(style::cur_pointer);
		return;
	}
	if (_over != over) {
		_over = over;
		update();
	}
	const auto header = (rowAt(e->pos()) >= 0) && _rows[rowAt(e->pos())].header;
	setCursor((over >= 0 || header) ? style::cur_pointer : style::cur_default);
}

void CommunitiesBox::leaveEventHook(QEvent *e) {
	_over = -1;
	update();
}

void CommunitiesBox::mousePressEvent(QMouseEvent *e) {
	const auto index = rowAt(e->pos());
	if (_rows.empty() && _state == Ui::Whatagram::CommunitiesState::Failed && failedTextContains(e->pos())) {
		_retrying = true;
		_state = Ui::Whatagram::CommunitiesState::Loading;
		_core->refreshCommunities();
		update();
		return;
	}
	if (index >= 0 && _rows[index].placeholder) {
		return;
	}
	if (index >= 0 && _rows[index].header && !actionRect(index).contains(e->pos())) {
		const auto community = _rows[index].community;
		_overviewRequests.fire_copy(community);
		close();
		return;
	}
	if (index >= 0 && _rows[index].header && actionRect(index).contains(e->pos())) {
		const auto row = _rows[index];
		_groupRequests.fire({ row.community, row.title });
		close();
		return;
	}
	if (index >= 0 && !_rows[index].header) {
		const auto row = _rows[index];
		if (row.joined) {
			_opens.fire_copy(row.group);
			close();
		} else if (actionRect(index).contains(e->pos())) {
			_core->joinCommunityGroup(row.community, row.group);
			ShowFeedbackToast(parentWidget(), u"Joining “%1”…"_q.arg(row.title));
		} else {
			// Only Join joins; elsewhere the community's overview opens.
			_overviewRequests.fire_copy(row.community);
			close();
		}
		return;
	}
	LayerPanel::mousePressEvent(e);
}

void CommunitiesBox::wheelEvent(QWheelEvent *e) {
	const auto max = std::max(int(_rows.size()) - kMaxVisible, 0);
	const auto delta = (e->angleDelta().y() > 0) ? -1 : 1;
	const auto scroll = std::clamp(_scroll + delta, 0, max);
	if (_scroll != scroll) {
		_scroll = scroll;
		update();
	}
}

} // namespace Window
