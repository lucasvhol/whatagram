// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/message_info_box.h"

#include "ui/box_chrome.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QtEvents>

namespace Window {
namespace {

QString When(int64_t ts) {
	if (ts <= 0) {
		return {};
	}
	const auto date = QDateTime::fromSecsSinceEpoch(ts);
	const auto today = QDate::currentDate();
	const auto time = Ui::Whatagram::MessageTime(ts);
	if (date.date() == today) {
		return u"Today, "_q + time;
	} else if (date.date() == today.addDays(-1)) {
		return u"Yesterday, "_q + time;
	}
	return QLocale().toString(date.date(), QLocale::ShortFormat) + u", "_q + time;
}

} // namespace

// Sections (Read / Played / Delivered) with one row per recipient.
class MessageInfoList final : public Ui::RpWidget {
public:
	MessageInfoList(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, const QString &id)
	: RpWidget(parent)
	, _core(core)
	, _chat(chat)
	, _id(id) {
		reload();
		_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &change) {
			if (change.chat == _chat && (change.ids.isEmpty() || change.ids.contains(_id))) {
				reload();
			}
		}, lifetime());
	}

	void reload() {
		_read.clear();
		_played.clear();
		_delivered.clear();
		_summary = _core->receiptSummary(_chat, _id);
		for (const auto &receipt : _core->messageReceipts(_chat, _id)) {
			auto name = _core->chatTitle(receipt.participant);
			if (name.isEmpty()) {
				name = Ui::Whatagram::FallbackTitle(receipt.participant);
			}
			if (receipt.played > 0) {
				_played.push_back({ receipt.participant, name, receipt.played });
			}
			if (receipt.read > 0 || receipt.played > 0) {
				_read.push_back({ receipt.participant, name, receipt.read > 0 ? receipt.read : receipt.played });
			} else if (receipt.delivered > 0) {
				_delivered.push_back({ receipt.participant, name, receipt.delivered });
			}
		}
		if (width() > 0) {
			resizeToWidth(width());
		}
		update();
	}

protected:
	int resizeGetHeight(int newWidth) override {
		auto h = 0;
		for (const auto *section : { &_read, &_played, &_delivered }) {
			if (section == &_played && section->empty()) {
				continue;
			}
			h += st::settingsSectionHeight + std::max(int(section->size()), 1) * st::forwardRowHeight;
		}
		if (_summary.isGroup && _summary.membershipKnown && _summary.applicableRecipients > _summary.deliveredCount) {
			h += st::settingsSectionHeight + st::forwardRowHeight;
		}
		return h;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		auto y = 0;
		const auto &padding = st::forwardPadding;
		const auto readTitle = (_summary.isGroup && _summary.membershipKnown && _summary.applicableRecipients > 0)
			? u"Read by (%1 of %2)"_q.arg(_read.size()).arg(_summary.applicableRecipients)
			: u"Read by"_q;
		const auto sections = {
			std::pair{ &_read, readTitle },
			std::pair{ &_played, u"Played by"_q },
			std::pair{ &_delivered, u"Delivered to"_q },
		};
		for (const auto &[rows, title] : sections) {
			if (rows == &_played && rows->empty()) {
				continue; // only voice notes are played
			}
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(padding.left(), y + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, title);
			y += st::settingsSectionHeight;
			if (rows->empty()) {
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(QRect(padding.left(), y, width() - padding.left() - padding.right(), st::forwardRowHeight), Qt::AlignVCenter, QString(QChar(0x2014)));
				y += st::forwardRowHeight;
				continue;
			}
			for (const auto &row : *rows) {
				const auto h = st::forwardRowHeight;
				const auto size = st::forwardPhotoSize;
				Ui::Whatagram::PaintInitialsUserpic(p, padding.left(), y + (h - size) / 2, size, row.jid, row.name);
				const auto left = padding.left() + size + st::forwardPhotoSkip;
				const auto available = width() - left - padding.right();
				p.setFont(st::semiboldFont);
				p.setPen(st::windowBoldFg);
				p.drawText(left, y + h / 2 - 2, st::semiboldFont->elided(row.name, available));
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(left, y + h / 2 + st::normalFont->ascent, When(row.ts));
				y += h;
			}
		}
		if (_summary.isGroup && _summary.membershipKnown && _summary.applicableRecipients > _summary.deliveredCount) {
			const auto awaiting = _summary.applicableRecipients - _summary.deliveredCount;
			p.setFont(st::semiboldFont);
			p.setPen(st::windowActiveTextFg);
			p.drawText(padding.left(), y + (st::settingsSectionHeight - st::semiboldFont->height) / 2 + st::semiboldFont->ascent, u"Awaiting delivery"_q);
			y += st::settingsSectionHeight;
			p.setFont(st::normalFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				QRect(padding.left(), y, width() - padding.left() - padding.right(), st::forwardRowHeight),
				Qt::AlignVCenter,
				awaiting == 1 ? u"1 participant"_q : u"%1 participants"_q.arg(awaiting));
		}
	}

private:
	struct Row {
		QString jid;
		QString name;
		int64_t ts = 0;
	};
	not_null<Bridge::Core*> _core;
	QString _chat;
	QString _id;
	Bridge::Core::ReceiptSummary _summary;
	std::vector<Row> _read;
	std::vector<Row> _played;
	std::vector<Row> _delivered;
};

MessageInfoBox::MessageInfoBox(QWidget *parent, not_null<Bridge::Core*> core, const QString &chat, const QString &id)
: RpWidget(parent)
, _scroll(this)
, _close(this, st::infoBoxClose) {
	_list = _scroll->setOwnedWidget(object_ptr<MessageInfoList>(_scroll.data(), core, chat, id));
	_list->show();
	_close->setClickedCallback([=] { close(); });
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

QRect MessageInfoBox::panelRect() const {
	const auto w = std::min(st::forwardWidth, width() - 2 * st::forwardMargin);
	const auto content = _list ? _list->height() : 0;
	const auto h = std::min(st::forwardTitleHeight + content + st::forwardRadius, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void MessageInfoBox::resizeEvent(QResizeEvent *e) {
	if (_list) {
		_list->resizeToWidth(std::min(st::forwardWidth, width() - 2 * st::forwardMargin));
	}
	const auto panel = panelRect();
	const auto top = panel.y() + st::forwardTitleHeight;
	_scroll->setGeometry(panel.x(), top, panel.width(), panel.bottom() + 1 - st::forwardRadius - top);
	_close->moveToLeft(panel.right() + 1 - _close->width(), panel.y());
}

void MessageInfoBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto panel = panelRect();
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::forwardTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + st::forwardPadding.left(),
		panel.y() + (st::forwardTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		u"Message Info"_q);
}

void MessageInfoBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void MessageInfoBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void MessageInfoBox::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
