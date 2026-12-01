// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/photo_view.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "window/feedback.h"
#include "ui/widgets/buttons.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QStandardPaths>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QtEvents>
#include <QtWidgets/QFileDialog>

namespace Window {
namespace {

constexpr auto kMinZoom = 0.25;
constexpr auto kMaxZoom = 6.;
constexpr auto kZoomStep = 1.25;

} // namespace

PhotoView::PhotoView(QWidget *parent, not_null<Bridge::Core*> core, const QString &jid, const QString &title)
: RpWidget(parent)
, _jid(jid)
, _title(title)
, _copyButton(this, st::mediaViewCopy)
, _saveButton(this, st::mediaViewSave)
, _closeButton(this, st::mediaViewClose) {
	setMouseTracking(true);
	_copyButton->setClickedCallback([=] { copy(); });
	_copyButton->setToolTip(u"Copy Photo (Ctrl+C)"_q);
	_saveButton->setClickedCallback([=] { save(); });
	_saveButton->setToolTip(u"Save As (Ctrl+S)"_q);
	_closeButton->setClickedCallback([=] { close(); });
	_closeButton->setToolTip(u"Close (Esc)"_q);
	const auto cachedFull = core->cachedFullPicture(jid);
	if (!cachedFull.isEmpty()) {
		_image = QImage::fromData(cachedFull);
		_full = !_image.isNull();
	}
	if (_image.isNull()) {
		_image = QImage::fromData(core->pictureBytes(jid));
	}
	core->fullPictures() | rpl::on_next([=](const Bridge::FullPicture &picture) {
		if (picture.jid != jid) {
			return;
		}
		auto full = QImage::fromData(picture.bytes);
		if (!full.isNull()) {
			_image = std::move(full);
			_full = true;
		} else if (!_full) {
			_failed = true;
		}
		resizeEvent(nullptr);
		update();
	}, lifetime());
	core->fetchFullPicture(jid);
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

void PhotoView::resizeEvent(QResizeEvent *e) {
	auto right = 0;
	const auto hasImage = !_image.isNull();
	_copyButton->setVisible(hasImage);
	_saveButton->setVisible(hasImage);
	for (const auto button : {
		_closeButton.data(),
		_saveButton.data(),
		_copyButton.data(),
	}) {
		if (button->isHidden()) {
			continue;
		}
		button->moveToRight(right, 0);
		right += button->width();
	}
	update();
}

QRect PhotoView::fitRect() const {
	if (_image.isNull()) {
		return QRect();
	}
	const auto area = rect().marginsRemoved(QMargins(40, st::mediaViewBarHeight + 12, 40, 40));
	const auto scaled = _image.size().scaled(area.size(), Qt::KeepAspectRatio);
	// Never blown up past twice its size (a small photo stays sharp).
	const auto shown = (scaled.width() > _image.width() * 2) ? (_image.size() * 2) : scaled;
	return QRect(
		area.x() + (area.width() - shown.width()) / 2,
		area.y() + (area.height() - shown.height()) / 2,
		shown.width(),
		shown.height());
}

double PhotoView::fitScale() const {
	return _image.isNull() ? 1. : (double(fitRect().width()) / std::max(_image.width(), 1));
}

QRect PhotoView::imageRect() const {
	if (_image.isNull()) {
		return QRect();
	}
	if (_zoom <= 0.) {
		return fitRect();
	}
	const auto size = QSizeF(_image.size()) * _zoom;
	const auto center = QPointF(rect().center()) + _pan;
	return QRectF(center - QPointF(size.width() / 2., size.height() / 2.), size).toRect();
}

void PhotoView::setZoom(double zoom, QPointF around) {
	if (_image.isNull()) {
		return;
	}
	const auto before = (_zoom > 0.) ? imageRect() : fitRect();
	const auto fs = fitScale();
	zoom = std::clamp(zoom, kMinZoom, kMaxZoom);
	if (std::abs(zoom - fs) < 0.02) {
		_zoom = 0.;
		_pan = {};
		update();
		return;
	}
	const auto old = (_zoom > 0.) ? _zoom : fs;
	const auto ratio = zoom / old;
	const auto center = QPointF(before.center());
	const auto newCenter = around + (center - around) * ratio;
	_zoom = zoom;
	_pan = newCenter - QPointF(rect().center());
	update();
}

void PhotoView::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::mediaViewBg);
	auto hq = PainterHighQualityEnabler(p);
	if (!_image.isNull()) {
		p.drawImage(imageRect(), _image);
	}
	{
		auto grad = QLinearGradient(0, 0, 0, 76);
		grad.setColorAt(0., QColor(0, 0, 0, 175));
		grad.setColorAt(1., QColor(0, 0, 0, 0));
		p.fillRect(0, 0, width(), 76, grad);
	}
	Ui::Telezap::PaintInitialsUserpic(p, 16, 11, 34, _jid, _title);
	const auto maxTitle = std::max(width() - 220, 120);
	p.setFont(st::mediaViewTitleFont);
	p.setPen(st::mediaViewFg);
	p.drawText(60, 12 + st::mediaViewTitleFont->ascent, st::mediaViewTitleFont->elided(_title, maxTitle));
	if (_image.isNull() || (!_full && !_failed)) {
		p.setFont(st::normalFont);
		p.setPen(QColor(255, 255, 255, 175));
		p.drawText(
			QRect(60, 12 + st::mediaViewTitleFont->height + 1, maxTitle, st::normalFont->height),
			Qt::AlignLeft | Qt::AlignVCenter,
			_image.isNull()
				? (_failed ? u"No profile photo, or it is hidden."_q : u"Loading\u2026"_q)
				: u"Loading full photo\u2026"_q);
	}
}

void PhotoView::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto target = imageRect();
	if (_zoom > 0. && target.contains(e->pos())) {
		_panning = true;
		_panStart = e->pos();
		_panFrom = _pan;
		setCursor(style::cur_pointer);
		return;
	}
	if (target.isEmpty() || (!target.contains(e->pos()) && e->pos().y() > st::mediaViewBarHeight)) {
		close();
	}
}

void PhotoView::mouseMoveEvent(QMouseEvent *e) {
	if (_panning) {
		_pan = _panFrom + QPointF(e->pos() - _panStart);
		update();
	}
}

void PhotoView::mouseReleaseEvent(QMouseEvent *e) {
	if (_panning) {
		_panning = false;
		setCursor(style::cur_default);
	}
}

void PhotoView::mouseDoubleClickEvent(QMouseEvent *e) {
	if (_image.isNull() || !imageRect().contains(e->pos())) {
		return;
	}
	const auto fs = fitScale();
	if (_zoom > 0.) {
		_zoom = 0.;
		_pan = {};
		update();
	} else {
		setZoom(fs < 1. ? 1. : fs * 2., QPointF(e->pos()));
	}
}

void PhotoView::wheelEvent(QWheelEvent *e) {
	const auto delta = e->angleDelta().y();
	if (!delta || _image.isNull()) {
		return;
	}
	const auto current = (_zoom > 0.) ? _zoom : fitScale();
	setZoom(delta > 0 ? current * kZoomStep : current / kZoomStep, e->position());
}

void PhotoView::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if (key == Qt::Key_Escape) {
		close();
	} else if (key == Qt::Key_Plus || key == Qt::Key_Equal) {
		const auto current = (_zoom > 0.) ? _zoom : fitScale();
		setZoom(current * kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_Minus) {
		const auto current = (_zoom > 0.) ? _zoom : fitScale();
		setZoom(current / kZoomStep, QPointF(rect().center()));
	} else if (key == Qt::Key_0) {
		_zoom = 0.;
		_pan = {};
		update();
	} else if (e->matches(QKeySequence::Copy)) {
		copy();
	} else if (e->matches(QKeySequence::Save)) {
		save();
	}
}

void PhotoView::copy() {
	if (!_image.isNull()) {
		QGuiApplication::clipboard()->setImage(_image);
		ShowFeedbackToast(parentWidget(), u"Photo copied to clipboard."_q, FeedbackCategory::Clipboard);
	}
}

void PhotoView::save() {
	if (_image.isNull()) {
		return;
	}
	const auto dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
	const auto path = QFileDialog::getSaveFileName(
		this,
		u"Save Profile Photo"_q,
		dir + u"/"_q + (_title.isEmpty() ? u"profile"_q : _title) + u".png"_q,
		u"Images (*.png *.jpg)"_q);
	if (!path.isEmpty() && _image.save(path)) {
		ShowFeedbackToast(parentWidget(), u"Saved."_q, FeedbackCategory::Storage);
	}
}

void PhotoView::close() {
	Ui::Telezap::FadeOutLayer(this);
}

} // namespace Window
