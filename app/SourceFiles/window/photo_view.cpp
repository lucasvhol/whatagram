// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/photo_view.h"

#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "window/viewer_helpers.h"
#include "ui/widgets/buttons.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtGui/QtEvents>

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
	core->pictureChanged() | rpl::on_next([=](const QString &changedJid) {
		if (changedJid == jid) {
			update();
		}
	}, lifetime());
	core->fetchFullPicture(jid);
	setGeometry(parent->rect());
	show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
}

void PhotoView::resizeEvent(QResizeEvent *e) {
	_closeButton->moveToRight(0, 0);
	const auto hasImage = !_image.isNull();
	_copyButton->setVisible(hasImage);
	_saveButton->setVisible(hasImage);
	auto right = 8;
	const auto bottom = 8;
	for (const auto button : {
		_saveButton.data(),
		_copyButton.data(),
	}) {
		if (button->isHidden()) {
			continue;
		}
		button->moveToRight(right, height() - bottom - button->height());
		right += button->width();
	}
	update();
}

QRect PhotoView::fitRect() const {
	const auto area = rect().marginsRemoved(QMargins(40, 24, 40, st::mediaViewBarHeight + 28));
	return Viewer::FitRect(area, _image.size(), true);
}

double PhotoView::fitScale() const {
	return Viewer::FitScale(fitRect(), _image.size());
}

QRect PhotoView::imageRect() const {
	if (_image.isNull()) {
		return QRect();
	}
	return (_zoom <= 0.) ? fitRect() : Viewer::RectForZoom(rect(), _image.size(), _zoom, _pan);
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
	p.fillRect(rect(), st::mediaviewBg);
	auto hq = PainterHighQualityEnabler(p);
	if (!_image.isNull()) {
		p.drawImage(imageRect(), _image);
	}
	const auto scrimH = 88;
	auto grad = QLinearGradient(0, height() - scrimH, 0, height());
	auto edge = st::mediaviewControlBg->c;
	edge.setAlpha(std::max(edge.alpha(), 170));
	auto clear = edge;
	clear.setAlpha(0);
	grad.setColorAt(0., clear);
	grad.setColorAt(1., edge);
	p.fillRect(0, height() - scrimH, width(), scrimH, grad);
	const auto subtitle = (_image.isNull() || (!_full && !_failed))
		? (_image.isNull()
			? (_failed ? u"No profile photo, or it is hidden."_q : u"Loading\u2026"_q)
			: u"Loading full photo\u2026"_q)
		: QString();
	const auto metaW = std::max(width() - 160, 120);
	Viewer::PaintMetadata(
		p,
		QRect(16, height() - st::mediaViewBarHeight - 8, metaW, st::mediaViewBarHeight),
		_jid,
		_title,
		subtitle);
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
	if (target.isEmpty() || (!target.contains(e->pos()) && e->pos().y() < height() - st::mediaViewBarHeight - 8)) {
		close();
	}
}

void PhotoView::mouseMoveEvent(QMouseEvent *e) {
	if (_panning) {
		_pan = _panFrom + QPointF(e->pos() - _panStart);
		update();
		return;
	}
	setCursor((_zoom > 0. && imageRect().contains(e->pos())) ? style::cur_pointer : style::cur_default);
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
	Viewer::CopyImage(parentWidget(), _image);
}

void PhotoView::save() {
	if (_image.isNull()) {
		return;
	}
	const auto name = (_title.isEmpty() ? u"profile"_q : _title) + u".png"_q;
	const auto image = _image;
	Viewer::SaveMedia(
		this,
		parentWidget(),
		name,
		false,
		[image](const QString &path) { return image.save(path); });
}

void PhotoView::close() {
	Ui::Whatagram::FadeOutLayer(this);
}

} // namespace Window
