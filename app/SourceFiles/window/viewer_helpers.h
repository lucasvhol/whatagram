// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared geometry, clipboard/save, and metadata painting helpers for
// MediaView and PhotoView.
#pragma once

#include "base/basic_types.h"

#include <QtCore/QPointF>
#include <QtCore/QPointer>
#include <QtCore/QRect>
#include <QtCore/QSize>
#include <QtCore/QString>

#include <functional>

class QImage;
class QPainter;
class QWidget;

namespace Window::Viewer {

// Fits `contentSize` inside `bounds` while keeping aspect ratio.
// When `allowUpscaleTwoX` is true (profile photos), small images may scale up to 2x.
[[nodiscard]] QRect FitRect(
	const QRect &bounds,
	const QSize &contentSize,
	bool allowUpscaleTwoX = false);

// Fits `contentSize` inside `bounds` at any scale (fullscreen video).
[[nodiscard]] QRect FillRect(const QRect &bounds, const QSize &contentSize);

[[nodiscard]] double FitScale(const QRect &fitRect, const QSize &contentSize);

[[nodiscard]] QRect RectForZoom(
	const QRect &viewRect,
	const QSize &contentSize,
	double zoom,
	const QPointF &pan);

void CopyImage(QWidget *toastParent, const QImage &image);

// Prompts (if AskDownloadPath()) and writes via `writeToPath`, guarding `owner`
// with QPointer across the nested QFileDialog event loop.
void SaveMedia(
	QPointer<QWidget> owner,
	QWidget *toastParent,
	const QString &defaultFileName,
	bool isVideo,
	const std::function<bool(const QString &path)> &writeToPath);

// Paints the bottom-left / header avatar, title, and subtitle metadata using
// semantic mediaview* palette tokens.
void PaintMetadata(
	QPainter &p,
	const QRect &area,
	const QString &avatarId,
	const QString &title,
	const QString &subtitle,
	qreal opacity = 1.);

} // namespace Window::Viewer
