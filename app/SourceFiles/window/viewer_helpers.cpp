// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/viewer_helpers.h"

#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "ui/helpers.h"
#include "window/feedback.h"
#include "window/settings_box.h"

#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QImage>
#include <QtGui/QPainter>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QWidget>

namespace Window::Viewer {

QRect FitRect(const QRect &bounds, const QSize &contentSize, bool allowUpscaleTwoX) {
	if (contentSize.isEmpty() || bounds.isEmpty()) {
		return QRect();
	}
	auto shown = QSize();
	if (!allowUpscaleTwoX
		&& contentSize.width() <= bounds.width()
		&& contentSize.height() <= bounds.height()) {
		shown = contentSize;
	} else {
		shown = contentSize.scaled(bounds.size(), Qt::KeepAspectRatio);
		if (allowUpscaleTwoX && shown.width() > contentSize.width() * 2) {
			shown = contentSize * 2;
		}
	}
	return QRect(
		bounds.x() + (bounds.width() - shown.width()) / 2,
		bounds.y() + (bounds.height() - shown.height()) / 2,
		shown.width(),
		shown.height());
}

QRect FillRect(const QRect &bounds, const QSize &contentSize) {
	if (contentSize.isEmpty() || bounds.isEmpty()) {
		return QRect();
	}
	const auto shown = contentSize.scaled(bounds.size(), Qt::KeepAspectRatio);
	return QRect(
		bounds.x() + (bounds.width() - shown.width()) / 2,
		bounds.y() + (bounds.height() - shown.height()) / 2,
		shown.width(),
		shown.height());
}

double FitScale(const QRect &fitRect, const QSize &contentSize) {
	if (contentSize.isEmpty() || fitRect.isEmpty()) {
		return 1.;
	}
	return double(fitRect.width()) / std::max(contentSize.width(), 1);
}

QRect RectForZoom(
		const QRect &viewRect,
		const QSize &contentSize,
		double zoom,
		const QPointF &pan) {
	if (zoom <= 0. || contentSize.isEmpty()) {
		return QRect();
	}
	const auto size = QSizeF(contentSize) * zoom;
	const auto center = QPointF(viewRect.center()) + pan;
	return QRectF(center - QPointF(size.width() / 2., size.height() / 2.), size).toRect();
}

void CopyImage(QWidget *toastParent, const QImage &image) {
	if (image.isNull()) {
		return;
	}
	QGuiApplication::clipboard()->setImage(image);
	ShowFeedbackToast(toastParent, u"Photo copied to clipboard."_q, FeedbackCategory::Clipboard);
}

void SaveMedia(
		QPointer<QWidget> owner,
		QWidget *toastParent,
		const QString &defaultFileName,
		bool isVideo,
		const std::function<bool(const QString &path)> &writeToPath) {
	const auto customDir = DownloadPath();
	const auto folder = !customDir.isEmpty()
		? customDir
		: QStandardPaths::writableLocation(isVideo
			? QStandardPaths::MoviesLocation
			: QStandardPaths::PicturesLocation);
	const auto initial = folder + u'/' + defaultFileName;
	const auto parentToast = QPointer<QWidget>(toastParent);
	const auto path = AskDownloadPath()
		? QFileDialog::getSaveFileName(owner.data(), u"Save as"_q, initial)
		: initial;
	if (!owner || path.isEmpty()) {
		return;
	}
	if (!writeToPath(path)) {
		ShowFeedbackToast(
			parentToast.data(),
			u"Could not save the file."_q,
			FeedbackCategory::Storage,
			FeedbackSeverity::Warning);
		return;
	}
	ShowFeedbackToast(
		parentToast.data(),
		u"Saved to "_q + QFileInfo(path).fileName(),
		FeedbackCategory::Storage);
}

void PaintMetadata(
		QPainter &p,
		const QRect &area,
		const QString &avatarId,
		const QString &title,
		const QString &subtitle,
		qreal opacity) {
	if (area.isEmpty() || opacity <= 0.01) {
		return;
	}
	p.save();
	p.setOpacity(p.opacity() * opacity);
	const auto avatarSize = int(st::mediaViewAvatarSize);
	const auto avatarY = area.y() + (area.height() - avatarSize) / 2;
	Ui::Whatagram::PaintInitialsUserpic(p, area.x(), avatarY, avatarSize, avatarId, title);
	const auto textX = area.x() + avatarSize + st::mediaViewAvatarSkip;
	const auto maxTextW = std::max(area.right() + 1 - textX, 60);
	const auto hasSub = !subtitle.isEmpty();
	const auto totalH = st::mediaViewTitleFont->height
		+ (hasSub ? (2 + st::normalFont->height) : 0);
	const auto topY = area.y() + (area.height() - totalH) / 2;
	p.setFont(st::mediaViewTitleFont);
	p.setPen(st::mediaviewControlFg);
	p.drawText(
		textX,
		topY + st::mediaViewTitleFont->ascent,
		st::mediaViewTitleFont->elided(title, maxTextW));
	if (hasSub) {
		p.setFont(st::normalFont);
		p.setPen(st::mediaviewPlaybackProgressFg);
		p.drawText(
			textX,
			topY + st::mediaViewTitleFont->height + 2 + st::normalFont->ascent,
			st::normalFont->elided(subtitle, maxTextW));
	}
	p.restore();
}

} // namespace Window::Viewer
