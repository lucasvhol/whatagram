// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/photo_view.h"

#include "ui/fade.h"
#include "ui/painter.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

namespace Window {

PhotoView::PhotoView(QWidget *parent, not_null<Bridge::Core*> core, const QString &jid, const QString &title)
: RpWidget(parent)
, _title(title) {
	_image = QImage::fromData(core->pictureBytes(jid));
	core->fullPictures() | rpl::on_next([=](const Bridge::FullPicture &picture) {
		if (picture.jid != jid) {
			return;
		}
		auto full = QImage::fromData(picture.bytes);
		if (!full.isNull()) {
			_image = std::move(full);
			_full = true;
		} else {
			_failed = true;
		}
		update();
	}, lifetime());
	core->fetchFullPicture(jid);
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

void PhotoView::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), QColor(0, 0, 0, 230));
	auto hq = PainterHighQualityEnabler(p);
	const auto area = rect().marginsRemoved(QMargins(40, 60, 40, 40));
	if (!_image.isNull()) {
		const auto size = _image.size().scaled(area.size(), Qt::KeepAspectRatio);
		// Never blown up past twice its size (a small photo stays sharp).
		const auto shown = (size.width() > _image.width() * 2) ? (_image.size() * 2) : size;
		p.drawImage(
			QRect(
				area.x() + (area.width() - shown.width()) / 2,
				area.y() + (area.height() - shown.height()) / 2,
				shown.width(),
				shown.height()),
			_image);
	}
	p.setFont(st::semiboldFont);
	p.setPen(Qt::white);
	p.drawText(QRect(0, 18, width(), st::semiboldFont->height), Qt::AlignCenter, _title);
	if (_image.isNull() || (!_full && !_failed)) {
		p.setFont(st::normalFont);
		p.setPen(QColor(255, 255, 255, 170));
		p.drawText(
			QRect(0, height() - 32, width(), st::normalFont->height),
			Qt::AlignCenter,
			_image.isNull() ? (_failed ? u"No profile photo, or it is hidden."_q : u"Loading\u2026"_q) : u"Loading the full photo\u2026"_q);
	}
}

void PhotoView::mousePressEvent(QMouseEvent *e) {
	close();
}

void PhotoView::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	}
}

void PhotoView::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
