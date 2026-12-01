// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/background.h"

#include "core/application.h"
#include "window/theme.h"
#include "styles/style_telezap.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSettings>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>

namespace Window::Background {
namespace {

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QString ImagePath() {
	return Core::DataDir() + u"/background.img"_q;
}

// Created on first use: a QPixmap must not exist before QGuiApplication
// (a global one aborts the process at load time).
struct CacheEntry {
	QPixmap scaled;
	QSize scaledFor;
	qreal scaledRatio = 0.;
	int scaledNight = -1;
	Mode scaledMode = Mode::Plain;
};

struct State {
	State() {
		style::PaletteChanged() | rpl::on_next([this] {
			rendered.clear();
		}, lifetime);
	}
	std::optional<Mode> cached;
	QImage source; // the chosen image, loaded once
	std::vector<CacheEntry> rendered;
	rpl::lifetime lifetime;
};

State &S() {
	static auto state = State();
	return state;
}

void Invalidate() {
	S().rendered.clear();
}

QPixmap Render(QSize size, qreal ratio) {
	auto image = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	auto p = QPainter(&image);
	const auto rect = QRect(QPoint(), size);
	if (CurrentMode() == Mode::Image && !S().source.isNull()) {
		// Cover the area, centered (tdesktop fills the same way).
		const auto scaled = S().source.scaled(
			size * ratio,
			Qt::KeepAspectRatioByExpanding,
			Qt::SmoothTransformation);
		p.drawImage(
			QRectF(rect),
			scaled,
			QRectF(
				(scaled.width() - size.width() * ratio) / 2,
				(scaled.height() - size.height() * ratio) / 2,
				size.width() * ratio,
				size.height() * ratio));
	} else {
		// Telezap's gradient: rich Telegram-style multi-stop backdrop.
		const auto night = Theme::NightMode();
		auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
		if (const auto plain = Theme::ChatBackground()) {
			gradient.setColorAt(0., *plain);
			gradient.setColorAt(1., *plain);
		} else if (night && Theme::Current() == Theme::Kind::Green) {
			gradient.setColorAt(0., QColor(0x0b, 0x18, 0x16));
			gradient.setColorAt(0.5, QColor(0x11, 0x26, 0x22));
			gradient.setColorAt(1., QColor(0x0a, 0x16, 0x14));
		} else if (night) {
			gradient.setColorAt(0., QColor(0x0e, 0x19, 0x24));
			gradient.setColorAt(0.5, QColor(0x15, 0x27, 0x37));
			gradient.setColorAt(1., QColor(0x0d, 0x18, 0x22));
		} else {
			gradient.setColorAt(0., QColor(0xd6, 0xe7, 0xce));
			gradient.setColorAt(0.5, QColor(0xc2, 0xdc, 0xce));
			gradient.setColorAt(1., QColor(0xd0, 0xe0, 0xe9));
		}
		p.fillRect(rect, gradient);
		if (!Theme::ChatBackground()) {
			auto glow = QRadialGradient(
				QPointF(rect.width() * 0.5, rect.height() * 0.42),
				std::max(rect.width(), rect.height()) * 0.65);
			glow.setColorAt(0., night ? QColor(255, 255, 255, 10) : QColor(255, 255, 255, 24));
			glow.setColorAt(1., QColor(0, 0, 0, night ? 28 : 0));
			p.fillRect(rect, glow);
		}
	}
	p.end();
	return QPixmap::fromImage(std::move(image));
}

} // namespace

Mode CurrentMode() {
	if (!S().cached) {
		const auto value = Settings().value(u"ui/background"_q, u"gradient"_q).toString();
		S().cached = (value == u"plain"_q)
			? Mode::Plain
			: (value == u"image"_q && QFile::exists(ImagePath()))
			? Mode::Image
			: Mode::Gradient;
		if (*S().cached == Mode::Image) {
			auto reader = QImageReader(ImagePath());
			reader.setAutoTransform(true);
			S().source = reader.read();
		}
	}
	return *S().cached;
}

void SetMode(Mode mode) {
	auto settings = Settings();
	settings.setValue(u"ui/background"_q, (mode == Mode::Plain)
		? u"plain"_q
		: (mode == Mode::Image)
		? u"image"_q
		: u"gradient"_q);
	S().cached = std::nullopt;
	S().source = QImage();
	Invalidate();
}

bool SetImage(const QString &path) {
	auto reader = QImageReader(path);
	reader.setAutoTransform(true);
	auto image = reader.read();
	if (image.isNull()) {
		return false;
	}
	// Keep a bounded copy (large photos would only cost memory).
	if (std::max(image.width(), image.height()) > 2560) {
		image = image.scaled(2560, 2560, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	}
	if (!image.save(ImagePath(), "PNG")) {
		return false;
	}
	SetMode(Mode::Image);
	return true;
}

bool HasImage() {
	return QFile::exists(ImagePath());
}

void PaintPreview(QPainter &p, QRect rect, Mode mode) {
	if (mode == Mode::Plain) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(rect, *plain);
		} else {
			p.fillRect(rect, st::historyBg);
		}
		return;
	}
	if (mode == Mode::Image) {
		static auto preview = QImage();
		static auto previewFor = QDateTime();
		const auto info = QFileInfo(ImagePath());
		if (!info.exists()) {
			p.fillRect(rect, st::windowBgOver);
			return;
		}
		if (preview.isNull() || previewFor != info.lastModified()) {
			auto reader = QImageReader(ImagePath());
			reader.setAutoTransform(true);
			preview = reader.read().scaled(rect.size() * 2, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
			previewFor = info.lastModified();
		}
		const auto scaled = preview.scaled(rect.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		p.drawImage(rect, scaled, QRect(
			(scaled.width() - rect.width()) / 2,
			(scaled.height() - rect.height()) / 2,
			rect.width(),
			rect.height()));
		return;
	}
	const auto night = Theme::NightMode();
	auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
	if (const auto plain = Theme::ChatBackground()) {
		gradient.setColorAt(0., *plain);
		gradient.setColorAt(1., *plain);
	} else if (night && Theme::Current() == Theme::Kind::Green) {
		gradient.setColorAt(0., QColor(0x0c, 0x1a, 0x18));
		gradient.setColorAt(0.5, QColor(0x10, 0x22, 0x1f));
		gradient.setColorAt(1., QColor(0x0b, 0x17, 0x16));
	} else if (night) {
		gradient.setColorAt(0., QColor(0x0f, 0x1b, 0x27));
		gradient.setColorAt(0.5, QColor(0x13, 0x23, 0x30));
		gradient.setColorAt(1., QColor(0x0e, 0x1a, 0x24));
	} else {
		gradient.setColorAt(0., QColor(0xd8, 0xe7, 0xd0));
		gradient.setColorAt(0.5, QColor(0xc4, 0xdc, 0xcf));
		gradient.setColorAt(1., QColor(0xd2, 0xe1, 0xe8));
	}
	p.fillRect(rect, gradient);
}

void Paint(QPainter &p, QRect viewport, QRect clip) {
	const auto mode = CurrentMode();
	if (mode == Mode::Plain) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(clip, *plain);
		} else {
			p.fillRect(clip, st::historyBg);
		}
		return;
	}
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	const auto night = int(Theme::Current());
	auto &cache = S().rendered;
	auto it = std::find_if(cache.begin(), cache.end(), [&](const CacheEntry &entry) {
		return entry.scaledFor == viewport.size()
			&& entry.scaledRatio == ratio
			&& entry.scaledNight == night
			&& entry.scaledMode == mode;
	});
	if (it == cache.end()) {
		if (cache.size() >= 3) {
			cache.erase(cache.begin());
		}
		cache.push_back({
			.scaled = Render(viewport.size(), ratio),
			.scaledFor = viewport.size(),
			.scaledRatio = ratio,
			.scaledNight = night,
			.scaledMode = mode,
		});
		it = cache.end() - 1;
	}
	const auto source = clip.translated(-viewport.topLeft());
	p.drawPixmap(clip, it->scaled, QRectF(
		source.x() * ratio,
		source.y() * ratio,
		source.width() * ratio,
		source.height() * ratio).toRect());
}

} // namespace Window::Background
