// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/thumbnail_blur.h"

#include <QtCore/QHash>
#include <QtCore/QString>
#include <QtCore/QtGlobal>
#include <QtGui/QPainter>
#include <QtGui/QRadialGradient>

#include <algorithm>
#include <cmath>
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

QImage PlaceholderBlur(const QString &seed, QColor base) {
	constexpr auto kVariants = 24;
	constexpr auto kWidth = 16;
	constexpr auto kHeight = 12;
	const auto variant = int(qHash(seed) % kVariants);
	static auto cache = QHash<quint64, QImage>();
	const auto key = (quint64(base.rgba()) << 8) | quint64(variant);
	if (const auto i = cache.constFind(key); i != cache.cend()) {
		return *i;
	}
	if (cache.size() > 4 * kVariants) {
		cache.clear(); // a theme switch or two
	}
	// A few soft blobs a little lighter and darker than the base, slightly
	// off its hue: reads as an out-of-focus photo, not as a pattern.
	auto image = QImage(kWidth, kHeight, QImage::Format_ARGB32_Premultiplied);
	image.fill(base);
	auto random = quint32(variant * 2654435761u + 0x9E3779B9u);
	const auto next = [&] {
		random ^= random << 13;
		random ^= random >> 17;
		random ^= random << 5;
		return (random % 1000) / 1000.;
	};
	const auto dark = base.lightnessF() < 0.5;
	{
		auto p = QPainter(&image);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(Qt::NoPen);
		for (auto blob = 0; blob != 4; ++blob) {
			const auto center = QPointF(next() * kWidth, next() * kHeight);
			const auto radius = (0.35 + 0.4 * next()) * kWidth;
			auto color = base.toHsl();
			const auto shift = (next() - 0.5) * (dark ? 0.16 : 0.12);
			const auto hue = color.hslHueF() < 0 ? 0.55 : color.hslHueF();
			color.setHslF(
				std::fmod(hue + (next() - 0.5) * 0.12 + 1., 1.),
				std::clamp(color.hslSaturationF() + 0.08 + next() * 0.1, 0., 1.),
				std::clamp(color.lightnessF() + shift, 0., 1.));
			auto gradient = QRadialGradient(center, radius);
			auto inner = color.toRgb();
			inner.setAlphaF(0.9);
			auto outer = inner;
			outer.setAlpha(0);
			gradient.setColorAt(0., inner);
			gradient.setColorAt(1., outer);
			p.setBrush(gradient);
			p.drawEllipse(center, radius, radius);
		}
	}
	image = BlurThumbnail(image);
	cache.insert(key, image);
	return image;
}

} // namespace Ui::Whatagram
