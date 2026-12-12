// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/community_group_preview.h"

#include "bridge/bridge.h"
#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "window/communities_model.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtGui/QtEvents>

namespace Window {
namespace {

constexpr auto kHeaderSkip = 18;
constexpr auto kTitleSkip = 12;
constexpr auto kButtonsSkip = 22;
constexpr auto kButtonsBottom = 10;
constexpr auto kDescriptionLines = 8;

[[nodiscard]] QString Tr(const char *text) {
	return QCoreApplication::translate("Whatagram", text);
}

} // namespace

CommunityGroupPreview::CommunityGroupPreview(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &community,
	const QString &communityName,
	const QString &group,
	const QString &title,
	int members,
	Fn<void()> join)
: RpWidget(parent)
, _core(core)
, _group(group)
, _title(title)
, _communityName(communityName)
, _members(members)
, _join(std::move(join))
, _cancel(this, rpl::single(Tr("Cancel")), st::defaultBoxButton) {
	refreshButton();
	_cancel->setClickedCallback([=] { close(); });
	_core->syncStatus() | rpl::on_next([=](const Bridge::SyncStatus &status) {
		if (status.kind == u"community_preview"_q
			&& status.text.section(QChar('\t'), 0, 0) == _group) {
			applyPreview(status.text, status.ok);
		}
	}, lifetime());
	_core->previewCommunityGroup(community, group);
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void CommunityGroupPreview::applyPreview(const QString &text, bool ok) {
	_loading = false;
	_failed = !ok;
	if (ok) {
		// "group\tmembers\tapproval\tdescription"; the description keeps its tabs.
		_members = std::max(_members, text.section(QChar('\t'), 1, 1).toInt());
		_approval = (text.section(QChar('\t'), 2, 2) == u"1"_q);
		const auto description = text.section(QChar('\t'), 3).trimmed();
		_description.setText(st::boxTextStyle, description, kDefaultTextOptions);
	}
	refreshButton();
	resizeEvent(nullptr);
	update();
}

void CommunityGroupPreview::refreshButton() {
	// tdesktop ConfirmInviteBox labels.
	const auto label = _approval ? Tr("Request to Join") : Tr("Join Group");
	_confirm.create(this, rpl::single(label), st::defaultBoxButton);
	_confirm->setClickedCallback([=] {
		const auto callback = _join;
		close();
		if (callback) {
			callback();
		}
	});
	_confirm->show();
	resizeEvent(nullptr);
}

QString CommunityGroupPreview::subtitle() const {
	const auto group = Tr("Group in %1").arg(Communities::CommunityTitle(_communityName));
	return (_members > 0)
		? group + u" · "_q + Communities::MembersCount(_members)
		: group;
}

int CommunityGroupPreview::textWidth() const {
	return std::min(st::forwardWidth, width() - 2 * st::forwardMargin)
		- st::forwardPadding.left()
		- st::forwardPadding.right();
}

int CommunityGroupPreview::descriptionHeight() const {
	const auto line = st::boxTextStyle.font->height;
	if (_loading || _failed || _description.isEmpty()) {
		// One line: "Loading…", the failure note or "No description".
		return line + (_approval ? line + 8 : 0);
	}
	return std::min(_description.countHeight(textWidth()), kDescriptionLines * line)
		+ (_approval ? line + 8 : 0);
}

QRect CommunityGroupPreview::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	// tdesktop ConfirmInviteBox: the photo, title and members centred.
	const auto h = st::communityPreviewPhotoTop
		+ st::communityPreviewPhotoSize
		+ kTitleSkip
		+ st::forwardTitleFont->height
		+ 4
		+ st::normalFont->height
		+ kHeaderSkip
		+ descriptionHeight()
		+ kButtonsSkip
		+ (_confirm ? _confirm->height() : _cancel->height())
		+ kButtonsBottom;
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void CommunityGroupPreview::resizeEvent(QResizeEvent *e) {
	if (!_confirm) {
		return;
	}
	const auto panel = panelRect();
	const auto top = panel.bottom() + 1 - kButtonsBottom - _confirm->height();
	_confirm->moveToLeft(panel.right() + 1 - 10 - _confirm->width(), top);
	_cancel->moveToLeft(_confirm->x() - _cancel->width() - 6, top);
}

void CommunityGroupPreview::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius);
	const auto left = panel.x() + st::forwardPadding.left();
	const auto width = textWidth();
	auto top = panel.y() + st::communityPreviewPhotoTop;
	const auto photo = st::communityPreviewPhotoSize;
	Ui::Whatagram::PaintInitialsUserpic(p, panel.x() + (panel.width() - photo) / 2, top, photo, _group, _title);
	top += photo + kTitleSkip;
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(QRect(left, top, width, st::forwardTitleFont->height), Qt::AlignHCenter | Qt::AlignTop,
		st::forwardTitleFont->elided(_title, width));
	top += st::forwardTitleFont->height + 4;
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(QRect(left, top, width, st::normalFont->height), Qt::AlignHCenter | Qt::AlignTop,
		st::normalFont->elided(subtitle(), width));
	top += st::normalFont->height + kHeaderSkip;
	const auto line = st::boxTextStyle.font->height;
	if (_loading || _failed || _description.isEmpty()) {
		p.setFont(st::boxTextStyle.font);
		p.setPen(st::windowSubTextFg);
		const auto note = _loading
			? Tr("Loading…")
			: _failed
			? Tr("Couldn't load the group's details.")
			: Tr("No description.");
		p.drawText(left, top + st::boxTextStyle.font->ascent, note);
		top += line;
	} else {
		p.setPen(st::boxTextFg);
		_description.draw(p, {
			.position = { left, top },
			.outerWidth = this->width(),
			.availableWidth = width,
			.elisionLines = kDescriptionLines,
		});
		top += std::min(_description.countHeight(width), kDescriptionLines * line);
	}
	if (_approval) {
		top += 8;
		p.setFont(st::boxTextStyle.font);
		p.setPen(st::windowSubTextFg);
		p.drawText(left, top + st::boxTextStyle.font->ascent,
			st::boxTextStyle.font->elided(Tr("An admin must approve your request."), width));
	}
}

void CommunityGroupPreview::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void CommunityGroupPreview::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && _confirm) {
		_confirm->clicked(Qt::KeyboardModifiers(), Qt::LeftButton);
	}
}

void CommunityGroupPreview::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
