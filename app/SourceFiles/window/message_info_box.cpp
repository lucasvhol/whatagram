// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/message_info_box.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtGui/QtEvents>

namespace Window {
namespace {

QString When(int64_t ts) {
	const auto date = QDateTime::fromSecsSinceEpoch(ts);
	const auto today = QDate::currentDate();
	const auto time = Ui::Telezap::MessageTime(ts);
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
	: RpWidget(parent) {
		for (const auto &receipt : core->messageReceipts(chat, id)) {
			auto name = core->chatTitle(receipt.participant);
			if (name.isEmpty()) {
				name = Ui::Telezap::FallbackTitle(receipt.participant);
			}
			if (receipt.played > 0) {
				_played.push_back({ receipt.participant, name, receipt.played });
			}
			if (receipt.read > 0) {
				_read.push_back({ receipt.participant, name, receipt.read });
			} else if (receipt.delivered > 0) {
				_delivered.push_back({ receipt.participant, name, receipt.delivered });
			}
		}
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
		return h;
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		p.fillRect(e->rect(), st::boxBg);
		auto y = 0;
		const auto &padding = st::forwardPadding;
		const auto sections = {
			std::pair{ &_read, u"Read by"_q },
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
				Ui::Telezap::PaintInitialsUserpic(p, padding.left(), y + (h - size) / 2, size, row.jid, row.name);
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
	}

private:
	struct Row {
		QString jid;
		QString name;
		int64_t ts = 0;
	};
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
	Ui::Telezap::FadeInLayer(this);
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
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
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
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
