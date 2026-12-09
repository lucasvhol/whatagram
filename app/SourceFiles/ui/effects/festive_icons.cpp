// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/effects/festive_icons.h"

#include "ui/style/style_core.h"

#include <QtCore/QHash>
#include <QtGui/QPainter>

#include <algorithm>
#include <cmath>

namespace Ui {
namespace {

// Enough for every row of every pack at two sizes and a few colors; past
// it the cache starts over rather than growing.
constexpr auto kMaxTinted = 256;

struct MaskKey {
	QString resource;
	int size = 0;
	friend bool operator==(const MaskKey &a, const MaskKey &b) = default;
};
size_t qHash(const MaskKey &key, size_t seed = 0) {
	return qHashMulti(seed, key.resource, key.size);
}

struct TintKey {
	QString resource;
	int size = 0;
	QRgb color = 0;
	friend bool operator==(const TintKey &a, const TintKey &b) = default;
};
size_t qHash(const TintKey &key, size_t seed = 0) {
	return qHashMulti(seed, key.resource, key.size, key.color);
}

QHash<MaskKey, QImage> &Masks() {
	static auto result = QHash<MaskKey, QImage>();
	return result;
}

QHash<TintKey, QImage> &Tinted() {
	static auto result = QHash<TintKey, QImage>();
	return result;
}

[[nodiscard]] QImage LoadAlpha(const QString &path) {
	auto image = QImage(path);
	if (image.isNull()) {
		return QImage();
	}
	// The alpha channel is the shape (the glyphs are white, Android-style).
	return image.convertToFormat(QImage::Format_Alpha8);
}

[[nodiscard]] QImage BoxDown(const QImage &mask, int size) {
	// Area-averaged, as the bundled scales were made: Qt's smooth scaling
	// alone blurs a 3:2 or 5:2 reduction less evenly.
	if (mask.width() == size) {
		return mask;
	}
	auto result = QImage(size, size, QImage::Format_Alpha8);
	const auto scale = double(mask.width()) / size;
	for (auto y = 0; y != size; ++y) {
		auto *out = result.scanLine(y);
		const auto y0 = y * scale, y1 = (y + 1) * scale;
		for (auto x = 0; x != size; ++x) {
			const auto x0 = x * scale, x1 = (x + 1) * scale;
			auto sum = 0., area = 0.;
			for (auto sy = int(y0); sy < std::min(int(std::ceil(y1)), mask.height()); ++sy) {
				const auto wy = std::min(y1, sy + 1.) - std::max(y0, double(sy));
				const auto *in = mask.constScanLine(sy);
				for (auto sx = int(x0); sx < std::min(int(std::ceil(x1)), mask.width()); ++sx) {
					const auto w = wy * (std::min(x1, sx + 1.) - std::max(x0, double(sx)));
					sum += in[sx] * w;
					area += w;
				}
			}
			out[x] = uchar(std::clamp(int(std::lround(area > 0 ? sum / area : 0.)), 0, 255));
		}
	}
	return result;
}

} // namespace

QImage FestiveIconMask(const QString &resource, int deviceSize) {
	if (resource.isEmpty() || deviceSize <= 0) {
		return QImage();
	}
	const auto key = MaskKey{ resource, deviceSize };
	if (const auto i = Masks().constFind(key); i != Masks().cend()) {
		return *i;
	}
	// The smallest bundled scale at least this large; 3x for anything
	// bigger (then scaled up smoothly: past 300%).
	const auto suffix = (deviceSize <= 24)
		? u".png"_q
		: (deviceSize <= 48)
		? u"@2x.png"_q
		: u"@3x.png"_q;
	auto source = LoadAlpha(resource + suffix);
	if (source.isNull() || source.width() != source.height()) {
		source = LoadAlpha(resource + u"@3x.png"_q);
	}
	auto result = QImage();
	if (!source.isNull() && source.width() == source.height()) {
		result = (source.width() >= deviceSize)
			? BoxDown(source, deviceSize)
			: source.scaled(deviceSize, deviceSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
	}
	Masks().insert(key, result); // a broken resource is tried only once
	return result;
}

bool PaintFestiveIcon(QPainter &p, const QString &resource, QRect target, QColor color) {
	if (resource.isEmpty() || target.isEmpty()) {
		return false;
	}
	const auto ratio = style::DevicePixelRatio();
	const auto size = std::max(target.width(), target.height()) * ratio;
	const auto key = TintKey{ resource, size, color.rgba() };
	auto i = Tinted().constFind(key);
	if (i == Tinted().cend()) {
		const auto mask = FestiveIconMask(resource, size);
		if (mask.isNull()) {
			return false;
		}
		if (Tinted().size() >= kMaxTinted) {
			Tinted().clear();
		}
		auto image = QImage(mask.size(), QImage::Format_ARGB32_Premultiplied);
		image.fill(color);
		{
			auto q = QPainter(&image);
			q.setCompositionMode(QPainter::CompositionMode_DestinationIn);
			q.drawImage(0, 0, mask);
		}
		image.setDevicePixelRatio(ratio);
		i = Tinted().insert(key, std::move(image));
	}
	// Square artwork, centered in the standard icon's box. Draw into an
	// explicit logical rect so a mask cached at the same device pixel size
	// works across monitors with different devicePixelRatio values.
	const auto side = size / double(ratio);
	p.drawImage(
		QRectF(
			target.x() + (target.width() - side) / 2.,
			target.y() + (target.height() - side) / 2.,
			side,
			side),
		*i);
	return true;
}

void ClearFestiveIconCache() {
	Masks().clear();
	Tinted().clear();
}

int FestiveIconCacheSize() {
	return int(Masks().size() + Tinted().size());
}

} // namespace Ui
