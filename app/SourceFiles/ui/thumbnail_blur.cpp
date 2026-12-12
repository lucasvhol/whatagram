// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/thumbnail_blur.h"

#include <QtCore/QtGlobal>

#include <algorithm>
#include <vector>

namespace Ui::Whatagram {
namespace {

// One horizontal box-blur pass, then transposed by the caller.
void BoxBlurRows(QImage &image, int radius) {
	const auto width = image.width();
	const auto height = image.height();
	auto line = std::vector<QRgb>(width);
	const auto window = 2 * radius + 1;
	for (auto y = 0; y != height; ++y) {
		auto row = reinterpret_cast<QRgb*>(image.scanLine(y));
		std::copy(row, row + width, line.begin());
		auto a = 0, r = 0, g = 0, b = 0;
		const auto at = [&](int x) { return line[std::clamp(x, 0, width - 1)]; };
		for (auto x = -radius; x <= radius; ++x) {
			const auto c = at(x);
			a += qAlpha(c); r += qRed(c); g += qGreen(c); b += qBlue(c);
		}
		for (auto x = 0; x != width; ++x) {
			row[x] = qRgba(r / window, g / window, b / window, a / window);
			const auto out = at(x - radius);
			const auto in = at(x + radius + 1);
			a += qAlpha(in) - qAlpha(out);
			r += qRed(in) - qRed(out);
			g += qGreen(in) - qGreen(out);
			b += qBlue(in) - qBlue(out);
		}
	}
}

} // namespace

bool ShouldBlurThumbnail(const QImage &thumbnail) {
	return !thumbnail.isNull()
		&& std::max(thumbnail.width(), thumbnail.height()) <= kBlurThumbnailMaxSide;
}

QImage BlurThumbnail(const QImage &thumbnail) {
	if (thumbnail.isNull()) {
		return {};
	}
	auto image = thumbnail.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	const auto radius = std::max(1, std::max(image.width(), image.height()) / 24);
	// Three box passes in each direction approximate a gaussian.
	for (auto pass = 0; pass != 3; ++pass) {
		BoxBlurRows(image, radius);
	}
	image = image.transformed(QTransform(0, 1, 1, 0, 0, 0));
	for (auto pass = 0; pass != 3; ++pass) {
		BoxBlurRows(image, radius);
	}
	return image.transformed(QTransform(0, 1, 1, 0, 0, 0));
}

} // namespace Ui::Whatagram
