// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/background.h"

#include "core/application.h"
#include "window/theme.h"
#include "ui/image/image_prepare.h"
#include "styles/style_whatagram.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSettings>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

#include <algorithm>
#include <cmath>

namespace Window::Background {
namespace {

constexpr auto kDefaultIntensity = 35;
constexpr auto kDefaultScale = 100;
// The blur works on the image fit into this many pixels: fast, and the
// lost detail is what the blur hides anyway.
constexpr auto kBlurWorkSide = 1280;
constexpr auto kBaseTileSize = 240.;

QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QString ImagePath() {
	return Core::DataDir() + u"/background.img"_q;
}

[[nodiscard]] bool IsForestTheme(Theme::Kind kind) {
	return kind == Theme::Kind::WhatsAppLight
		|| kind == Theme::Kind::WhatsAppDark
		|| kind == Theme::Kind::Green;
}

[[nodiscard]] PatternMode ResolvePattern(PatternMode mode) {
	if (mode != PatternMode::FollowTheme) {
		return mode;
	}
	switch (Theme::Current()) {
	case Theme::Kind::Christmas: return PatternMode::ChristmasDoodles;
	case Theme::Kind::NewYear: return PatternMode::NewYearDoodles;
	case Theme::Kind::Valentine: return PatternMode::ValentineDoodles;
	case Theme::Kind::Halloween: return PatternMode::HalloweenDoodles;
	default: break;
	}
	return IsForestTheme(Theme::Current())
		? PatternMode::ForestDoodles
		: PatternMode::OceanDoodles;
}

[[nodiscard]] QColor PatternTint(PatternMode effective, int intensity) {
	const auto night = Theme::NightMode();
	const auto clamped = std::clamp(intensity, 10, 100);
	// Subtle opacity: 10..34 alpha so message bubbles and timestamps stay crisp.
	const auto alpha = int(std::lround(6 + (clamped / 100.) * (night ? 26. : 30.)));
	if (effective == PatternMode::NewYearDoodles) {
		return night
			? QColor(0xf6, 0xd9, 0x8f, alpha)
			: QColor(0x2b, 0x30, 0x7a, alpha);
	}
	if (effective == PatternMode::ValentineDoodles) {
		return night
			? QColor(0xff, 0xc2, 0xd4, alpha)
			: QColor(0x9c, 0x1f, 0x4f, alpha);
	}
	if (effective == PatternMode::HalloweenDoodles) {
		return night
			? QColor(0xff, 0xb8, 0x6b, alpha)
			: QColor(0x5a, 0x2a, 0x7a, alpha);
	}
	if (effective == PatternMode::ChristmasDoodles) {
		// Warm gold on the dark pine, deep red on a light backdrop.
		return night
			? QColor(0xf3, 0xd9, 0x9a, alpha)
			: QColor(0x8a, 0x1c, 0x2b, alpha);
	}
	if (effective == PatternMode::ForestDoodles) {
		return night
			? QColor(0xc8, 0xe6, 0xd4, alpha)
			: QColor(0x1f, 0x4b, 0x38, alpha);
	}
	return night
		? QColor(0xc4, 0xdf, 0xf6, alpha)
		: QColor(0x1d, 0x42, 0x61, alpha);
}

void DrawDoodleMotif(QPainter &p, PatternMode pattern, int kind, QPointF center, qreal size) {
	p.save();
	p.translate(center);
	const auto r = size * 0.5;
	if (pattern == PatternMode::ForestDoodles) {
		switch (kind % 8) {
		case 0: { // Chat bubble
			p.drawRoundedRect(QRectF(-r, -r * 0.72, size, r * 1.28), r * 0.35, r * 0.35);
			p.drawLine(QPointF(-r * 0.4, r * 0.56), QPointF(-r * 0.65, r * 0.92));
		} break;
		case 1: { // Star
			QPainterPath star;
			for (int i = 0; i < 10; ++i) {
				const auto rad = (i % 2 == 0) ? r : r * 0.44;
				const auto ang = -M_PI / 2. + i * M_PI / 5.;
				const auto pt = QPointF(std::cos(ang) * rad, std::sin(ang) * rad);
				if (i == 0) star.moveTo(pt); else star.lineTo(pt);
			}
			star.closeSubpath();
			p.drawPath(star);
		} break;
		case 2: { // Heart
			QPainterPath heart;
			heart.moveTo(0, r * 0.75);
			heart.cubicTo(-r * 1.1, r * 0.1, -r * 0.9, -r * 0.85, 0, -r * 0.25);
			heart.cubicTo(r * 0.9, -r * 0.85, r * 1.1, r * 0.1, 0, r * 0.75);
			p.drawPath(heart);
		} break;
		case 3: { // Leaf
			QPainterPath leaf;
			leaf.moveTo(-r * 0.7, r * 0.6);
			leaf.quadTo(-r * 0.6, -r * 0.7, r * 0.75, -r * 0.7);
			leaf.quadTo(r * 0.65, r * 0.65, -r * 0.7, r * 0.6);
			p.drawPath(leaf);
			p.drawLine(QPointF(-r * 0.7, r * 0.6), QPointF(r * 0.45, -r * 0.4));
		} break;
		case 4: { // Coffee cup
			p.drawRoundedRect(QRectF(-r * 0.65, -r * 0.35, r * 1.1, r * 1.0), r * 0.2, r * 0.2);
			p.drawArc(QRectF(r * 0.25, -r * 0.15, r * 0.55, r * 0.55), -90 * 16, 180 * 16);
		} break;
		case 5: { // Musical note
			p.drawEllipse(QPointF(-r * 0.35, r * 0.45), r * 0.26, r * 0.2);
			p.drawLine(QPointF(-r * 0.1, r * 0.45), QPointF(-r * 0.1, -r * 0.65));
			p.drawLine(QPointF(-r * 0.1, -r * 0.65), QPointF(r * 0.45, -r * 0.45));
		} break;
		case 6: { // Camera
			p.drawRoundedRect(QRectF(-r * 0.85, -r * 0.5, r * 1.7, r * 1.15), r * 0.2, r * 0.2);
			p.drawEllipse(QPointF(0, r * 0.08), r * 0.34, r * 0.34);
		} break;
		default: { // Smile circle
			p.drawEllipse(QPointF(0, 0), r * 0.78, r * 0.78);
			p.drawArc(QRectF(-r * 0.42, -r * 0.2, r * 0.84, r * 0.62), 200 * 16, 140 * 16);
		} break;
		}
	} else if (pattern == PatternMode::ChristmasDoodles) {
		switch (kind % 8) {
		case 0: { // Fir tree
			QPainterPath tree;
			tree.moveTo(0, -r * 0.9);
			tree.lineTo(r * 0.45, -r * 0.25);
			tree.lineTo(r * 0.25, -r * 0.25);
			tree.lineTo(r * 0.7, r * 0.45);
			tree.lineTo(-r * 0.7, r * 0.45);
			tree.lineTo(-r * 0.25, -r * 0.25);
			tree.lineTo(-r * 0.45, -r * 0.25);
			tree.closeSubpath();
			p.drawPath(tree);
			p.drawRect(QRectF(-r * 0.12, r * 0.45, r * 0.24, r * 0.35));
		} break;
		case 1: { // Snowflake
			for (auto i = 0; i != 3; ++i) {
				p.save();
				p.rotate(i * 60.);
				p.drawLine(QPointF(0, -r * 0.85), QPointF(0, r * 0.85));
				for (const auto sign : { -1., 1. }) {
					const auto y = sign * r * 0.5;
					p.drawLine(QPointF(0, y), QPointF(-r * 0.22, y + sign * r * 0.22));
					p.drawLine(QPointF(0, y), QPointF(r * 0.22, y + sign * r * 0.22));
				}
				p.restore();
			}
		} break;
		case 2: { // Gift box
			p.drawRect(QRectF(-r * 0.7, -r * 0.3, r * 1.4, r * 1.05));
			p.drawLine(QPointF(0, -r * 0.3), QPointF(0, r * 0.75));
			p.drawLine(QPointF(-r * 0.7, r * 0.1), QPointF(r * 0.7, r * 0.1));
			p.drawEllipse(QRectF(-r * 0.5, -r * 0.7, r * 0.5, r * 0.4));
			p.drawEllipse(QRectF(0, -r * 0.7, r * 0.5, r * 0.4));
		} break;
		case 3: { // Candy cane
			QPainterPath cane;
			cane.moveTo(r * 0.1, r * 0.85);
			cane.lineTo(r * 0.1, -r * 0.35);
			cane.arcTo(QRectF(-r * 0.6, -r * 0.8, r * 0.7, r * 0.8), 0., 180.);
			cane.lineTo(-r * 0.6, -r * 0.2);
			p.drawPath(cane);
			p.drawLine(QPointF(r * 0.1, r * 0.1), QPointF(r * 0.1 - r * 0.2, r * 0.3));
			p.drawLine(QPointF(r * 0.1, r * 0.5), QPointF(r * 0.1 - r * 0.2, r * 0.7));
		} break;
		case 4: { // Star
			QPainterPath star;
			for (int i = 0; i < 10; ++i) {
				const auto rad = (i % 2 == 0) ? r : r * 0.42;
				const auto ang = -M_PI / 2. + i * M_PI / 5.;
				const auto pt = QPointF(std::cos(ang) * rad, std::sin(ang) * rad);
				if (i == 0) star.moveTo(pt); else star.lineTo(pt);
			}
			star.closeSubpath();
			p.drawPath(star);
		} break;
		case 5: { // Bell
			QPainterPath bell;
			bell.moveTo(-r * 0.7, r * 0.5);
			bell.quadTo(-r * 0.45, r * 0.3, -r * 0.45, -r * 0.15);
			bell.quadTo(-r * 0.45, -r * 0.7, 0, -r * 0.7);
			bell.quadTo(r * 0.45, -r * 0.7, r * 0.45, -r * 0.15);
			bell.quadTo(r * 0.45, r * 0.3, r * 0.7, r * 0.5);
			bell.closeSubpath();
			p.drawPath(bell);
			p.drawEllipse(QPointF(0, r * 0.68), r * 0.14, r * 0.14);
			p.drawLine(QPointF(0, -r * 0.7), QPointF(0, -r * 0.88));
		} break;
		case 6: { // Ornament ball
			p.drawEllipse(QPointF(0, r * 0.12), r * 0.68, r * 0.68);
			p.drawRect(QRectF(-r * 0.18, -r * 0.78, r * 0.36, r * 0.22));
			p.drawArc(QRectF(-r * 0.68, -r * 0.15, r * 1.36, r * 0.5), 200 * 16, 140 * 16);
		} break;
		default: { // Stocking
			QPainterPath sock;
			sock.moveTo(-r * 0.3, -r * 0.6);
			sock.lineTo(r * 0.3, -r * 0.6);
			sock.lineTo(r * 0.3, r * 0.25);
			sock.quadTo(r * 0.3, r * 0.8, -r * 0.3, r * 0.8);
			sock.lineTo(-r * 0.55, r * 0.8);
			sock.quadTo(-r * 0.85, r * 0.8, -r * 0.85, r * 0.5);
			sock.quadTo(-r * 0.85, r * 0.25, -r * 0.3, r * 0.2);
			sock.closeSubpath();
			p.drawPath(sock);
			p.drawLine(QPointF(-r * 0.3, -r * 0.35), QPointF(r * 0.3, -r * 0.35));
		} break;
		}
	} else if (pattern == PatternMode::NewYearDoodles) {
		switch (kind % 8) {
		case 0: { // Firework burst
			for (auto i = 0; i != 8; ++i) {
				const auto a = i * M_PI / 4.;
				p.drawLine(
					QPointF(std::cos(a) * r * 0.3, std::sin(a) * r * 0.3),
					QPointF(std::cos(a) * r * 0.85, std::sin(a) * r * 0.85));
			}
		} break;
		case 1: { // Champagne glass
			QPainterPath glass;
			glass.moveTo(-r * 0.35, -r * 0.85);
			glass.lineTo(r * 0.35, -r * 0.85);
			glass.quadTo(r * 0.35, r * 0.05, 0, r * 0.1);
			glass.quadTo(-r * 0.35, r * 0.05, -r * 0.35, -r * 0.85);
			p.drawPath(glass);
			p.drawLine(QPointF(0, r * 0.1), QPointF(0, r * 0.7));
			p.drawLine(QPointF(-r * 0.3, r * 0.75), QPointF(r * 0.3, r * 0.75));
			p.drawEllipse(QPointF(r * 0.05, -r * 0.45), r * 0.06, r * 0.06);
		} break;
		case 2: { // Clock at midnight
			p.drawEllipse(QPointF(0, 0), r * 0.8, r * 0.8);
			p.drawLine(QPointF(0, 0), QPointF(0, -r * 0.6));
			p.drawLine(QPointF(0, 0), QPointF(r * 0.08, -r * 0.4));
		} break;
		case 3: { // Party hat
			QPainterPath hat;
			hat.moveTo(-r * 0.55, r * 0.7);
			hat.lineTo(0, -r * 0.7);
			hat.lineTo(r * 0.55, r * 0.7);
			hat.closeSubpath();
			p.drawPath(hat);
			p.drawLine(QPointF(-r * 0.3, r * 0.05), QPointF(r * 0.25, r * 0.15));
			p.drawEllipse(QPointF(0, -r * 0.8), r * 0.12, r * 0.12);
		} break;
		case 4: { // Star
			QPainterPath star;
			for (int i = 0; i < 10; ++i) {
				const auto rad = (i % 2 == 0) ? r * 0.85 : r * 0.36;
				const auto ang = -M_PI / 2. + i * M_PI / 5.;
				const auto pt = QPointF(std::cos(ang) * rad, std::sin(ang) * rad);
				if (i == 0) star.moveTo(pt); else star.lineTo(pt);
			}
			star.closeSubpath();
			p.drawPath(star);
		} break;
		case 5: { // Confetti
			p.drawLine(QPointF(-r * 0.7, -r * 0.5), QPointF(-r * 0.45, -r * 0.65));
			p.drawLine(QPointF(r * 0.2, -r * 0.7), QPointF(r * 0.4, -r * 0.45));
			p.drawLine(QPointF(-r * 0.3, r * 0.2), QPointF(-r * 0.05, r * 0.35));
			p.drawLine(QPointF(r * 0.5, r * 0.2), QPointF(r * 0.75, r * 0.05));
			p.drawEllipse(QPointF(-r * 0.6, r * 0.65), r * 0.08, r * 0.08);
			p.drawEllipse(QPointF(r * 0.15, r * 0.7), r * 0.08, r * 0.08);
			p.drawEllipse(QPointF(0, -r * 0.15), r * 0.08, r * 0.08);
		} break;
		case 6: { // Rocket trail
			QPainterPath trail;
			trail.moveTo(-r * 0.7, r * 0.8);
			trail.quadTo(-r * 0.4, -r * 0.1, r * 0.4, -r * 0.5);
			p.drawPath(trail);
			p.drawEllipse(QPointF(r * 0.55, -r * 0.6), r * 0.14, r * 0.14);
		} break;
		default: { // Sparkle
			QPainterPath sparkle;
			sparkle.moveTo(0, -r * 0.85);
			sparkle.quadTo(0, 0, r * 0.85, 0);
			sparkle.quadTo(0, 0, 0, r * 0.85);
			sparkle.quadTo(0, 0, -r * 0.85, 0);
			sparkle.quadTo(0, 0, 0, -r * 0.85);
			p.drawPath(sparkle);
		} break;
		}
	} else if (pattern == PatternMode::ValentineDoodles) {
		const auto heart = [&](QPointF c, qreal s) {
			QPainterPath path;
			path.moveTo(c.x(), c.y() + s * 0.75);
			path.cubicTo(c.x() - s * 1.1, c.y() + s * 0.1, c.x() - s * 0.9, c.y() - s * 0.85, c.x(), c.y() - s * 0.25);
			path.cubicTo(c.x() + s * 0.9, c.y() - s * 0.85, c.x() + s * 1.1, c.y() + s * 0.1, c.x(), c.y() + s * 0.75);
			p.drawPath(path);
		};
		switch (kind % 8) {
		case 0: heart(QPointF(0, 0), r); break;
		case 1: { // Two hearts
			heart(QPointF(-r * 0.3, -r * 0.15), r * 0.6);
			heart(QPointF(r * 0.35, r * 0.25), r * 0.5);
		} break;
		case 2: { // Love letter
			p.drawRect(QRectF(-r * 0.85, -r * 0.55, r * 1.7, r * 1.1));
			p.drawLine(QPointF(-r * 0.85, -r * 0.55), QPointF(0, r * 0.1));
			p.drawLine(QPointF(r * 0.85, -r * 0.55), QPointF(0, r * 0.1));
			heart(QPointF(0, r * 0.25), r * 0.22);
		} break;
		case 3: { // Arrow through a heart
			heart(QPointF(0, 0), r * 0.7);
			p.drawLine(QPointF(-r * 0.9, r * 0.6), QPointF(r * 0.9, -r * 0.6));
			p.drawLine(QPointF(r * 0.9, -r * 0.6), QPointF(r * 0.6, -r * 0.6));
			p.drawLine(QPointF(r * 0.9, -r * 0.6), QPointF(r * 0.85, -r * 0.3));
		} break;
		case 4: { // Ring
			p.drawEllipse(QPointF(0, r * 0.25), r * 0.6, r * 0.6);
			QPainterPath gem;
			gem.moveTo(0, -r * 0.35);
			gem.lineTo(-r * 0.3, -r * 0.65);
			gem.lineTo(-r * 0.15, -r * 0.85);
			gem.lineTo(r * 0.15, -r * 0.85);
			gem.lineTo(r * 0.3, -r * 0.65);
			gem.closeSubpath();
			p.drawPath(gem);
		} break;
		case 5: { // Sparkle
			p.drawLine(QPointF(0, -r * 0.8), QPointF(0, r * 0.8));
			p.drawLine(QPointF(-r * 0.8, 0), QPointF(r * 0.8, 0));
			p.drawEllipse(QPointF(0, 0), r * 0.18, r * 0.18);
		} break;
		case 6: { // Rose: a spiral bloom on a stem
			p.drawEllipse(QPointF(0, -r * 0.35), r * 0.45, r * 0.4);
			p.drawArc(QRectF(-r * 0.22, -r * 0.55, r * 0.44, r * 0.4), 0, 270 * 16);
			p.drawLine(QPointF(0, r * 0.05), QPointF(0, r * 0.9));
			p.drawArc(QRectF(0, r * 0.25, r * 0.5, r * 0.35), 90 * 16, 180 * 16);
		} break;
		default: { // Balloon heart on a string
			heart(QPointF(0, -r * 0.2), r * 0.6);
			QPainterPath string;
			string.moveTo(0, r * 0.25);
			string.quadTo(r * 0.25, r * 0.55, 0, r * 0.9);
			p.drawPath(string);
		} break;
		}
	} else if (pattern == PatternMode::HalloweenDoodles) {
		switch (kind % 8) {
		case 0: { // Pumpkin
			p.drawEllipse(QPointF(0, r * 0.15), r * 0.85, r * 0.65);
			p.drawEllipse(QPointF(0, r * 0.15), r * 0.35, r * 0.65);
			p.drawLine(QPointF(0, -r * 0.5), QPointF(r * 0.12, -r * 0.8));
		} break;
		case 1: { // Ghost
			QPainterPath ghost;
			ghost.moveTo(-r * 0.6, r * 0.8);
			ghost.lineTo(-r * 0.6, -r * 0.2);
			ghost.arcTo(QRectF(-r * 0.6, -r * 0.8, r * 1.2, r * 1.2), 180., -180.);
			ghost.lineTo(r * 0.6, r * 0.8);
			ghost.lineTo(r * 0.3, r * 0.6);
			ghost.lineTo(0, r * 0.8);
			ghost.lineTo(-r * 0.3, r * 0.6);
			ghost.closeSubpath();
			p.drawPath(ghost);
			p.drawEllipse(QPointF(-r * 0.2, -r * 0.2), r * 0.08, r * 0.12);
			p.drawEllipse(QPointF(r * 0.2, -r * 0.2), r * 0.08, r * 0.12);
		} break;
		case 2: { // Bat
			QPainterPath bat;
			bat.moveTo(0, -r * 0.15);
			bat.quadTo(-r * 0.4, -r * 0.55, -r * 0.95, -r * 0.3);
			bat.quadTo(-r * 0.7, -r * 0.1, -r * 0.75, r * 0.2);
			bat.quadTo(-r * 0.45, 0, -r * 0.3, r * 0.25);
			bat.quadTo(-r * 0.15, r * 0.05, 0, r * 0.3);
			bat.quadTo(r * 0.15, r * 0.05, r * 0.3, r * 0.25);
			bat.quadTo(r * 0.45, 0, r * 0.75, r * 0.2);
			bat.quadTo(r * 0.7, -r * 0.1, r * 0.95, -r * 0.3);
			bat.quadTo(r * 0.4, -r * 0.55, 0, -r * 0.15);
			p.drawPath(bat);
		} break;
		case 3: { // Crescent moon
			QPainterPath moon;
			moon.addEllipse(QPointF(0, 0), r * 0.72, r * 0.72);
			QPainterPath cut;
			cut.addEllipse(QPointF(r * 0.35, -r * 0.2), r * 0.6, r * 0.6);
			p.drawPath(moon.subtracted(cut));
		} break;
		case 4: { // Spider web corner
			for (auto i = 0; i != 4; ++i) {
				const auto a = i * M_PI / 6.;
				p.drawLine(QPointF(-r * 0.8, -r * 0.8), QPointF(-r * 0.8 + std::cos(a) * r * 1.6, -r * 0.8 + std::sin(a) * r * 1.6));
			}
			for (const auto k : { 0.5, 0.9, 1.3 }) {
				p.drawArc(QRectF(-r * 0.8 - r * k, -r * 0.8 - r * k, r * 2 * k, r * 2 * k), -90 * 16, 90 * 16);
			}
		} break;
		case 5: { // Wrapped candy
			p.drawEllipse(QPointF(0, 0), r * 0.4, r * 0.3);
			QPainterPath ends;
			ends.moveTo(-r * 0.4, 0);
			ends.lineTo(-r * 0.85, -r * 0.3);
			ends.lineTo(-r * 0.85, r * 0.3);
			ends.closeSubpath();
			ends.moveTo(r * 0.4, 0);
			ends.lineTo(r * 0.85, -r * 0.3);
			ends.lineTo(r * 0.85, r * 0.3);
			ends.closeSubpath();
			p.drawPath(ends);
		} break;
		case 6: { // Witch hat
			QPainterPath hat;
			hat.moveTo(-r * 0.35, r * 0.4);
			hat.lineTo(r * 0.1, -r * 0.85);
			hat.quadTo(r * 0.2, -r * 0.4, r * 0.35, r * 0.4);
			p.drawPath(hat);
			p.drawEllipse(QPointF(0, r * 0.45), r * 0.85, r * 0.18);
		} break;
		default: { // Spider on its thread
			p.drawLine(QPointF(0, -r * 0.9), QPointF(0, -r * 0.1));
			p.drawEllipse(QPointF(0, r * 0.2), r * 0.28, r * 0.3);
			for (const auto side : { -1., 1. }) {
				for (const auto y : { 0.05, 0.25, 0.45 }) {
					p.drawLine(QPointF(side * r * 0.25, r * y), QPointF(side * r * 0.65, r * (y - 0.2)));
				}
			}
		} break;
		}
	} else {
		switch (kind % 8) {
		case 0: { // Paper plane (Telegram)
			QPainterPath plane;
			plane.moveTo(-r * 0.85, 0);
			plane.lineTo(r * 0.85, -r * 0.65);
			plane.lineTo(r * 0.3, r * 0.78);
			plane.lineTo(-r * 0.12, r * 0.22);
			plane.closeSubpath();
			p.drawPath(plane);
			p.drawLine(QPointF(-r * 0.12, r * 0.22), QPointF(r * 0.85, -r * 0.65));
		} break;
		case 1: { // Ocean wave
			QPainterPath wave;
			wave.moveTo(-r * 0.9, 0);
			wave.quadTo(-r * 0.45, -r * 0.55, 0, 0);
			wave.quadTo(r * 0.45, r * 0.55, r * 0.9, 0);
			p.drawPath(wave);
		} break;
		case 2: { // Diamond
			QPainterPath dia;
			dia.moveTo(0, -r * 0.85);
			dia.lineTo(r * 0.75, 0);
			dia.lineTo(0, r * 0.85);
			dia.lineTo(-r * 0.75, 0);
			dia.closeSubpath();
			p.drawPath(dia);
		} break;
		case 3: { // Water droplet
			QPainterPath drop;
			drop.moveTo(0, -r * 0.85);
			drop.quadTo(r * 0.85, r * 0.15, 0, r * 0.85);
			drop.quadTo(-r * 0.85, r * 0.15, 0, -r * 0.85);
			p.drawPath(drop);
		} break;
		case 4: { // Sparkle
			p.drawLine(QPointF(0, -r * 0.85), QPointF(0, r * 0.85));
			p.drawLine(QPointF(-r * 0.85, 0), QPointF(r * 0.85, 0));
			p.drawLine(QPointF(-r * 0.45, -r * 0.45), QPointF(r * 0.45, r * 0.45));
		} break;
		case 5: { // Sailboat
			QPainterPath sail;
			sail.moveTo(0, -r * 0.8);
			sail.lineTo(r * 0.65, r * 0.25);
			sail.lineTo(-r * 0.55, r * 0.25);
			sail.closeSubpath();
			p.drawPath(sail);
			p.drawLine(QPointF(-r * 0.75, r * 0.5), QPointF(r * 0.75, r * 0.5));
		} break;
		case 6: { // Concentric ripple
			p.drawEllipse(QPointF(0, 0), r * 0.8, r * 0.8);
			p.drawEllipse(QPointF(0, 0), r * 0.36, r * 0.36);
		} break;
		default: { // Crescent moon
			QPainterPath moon;
			moon.addEllipse(QPointF(0, 0), r * 0.72, r * 0.72);
			QPainterPath cut;
			cut.addEllipse(QPointF(r * 0.35, -r * 0.2), r * 0.6, r * 0.6);
			p.drawPath(moon.subtracted(cut));
		} break;
		}
	}
	p.restore();
}

void DrawBackdrop(QPainter &p, QRect rect, Mode mode, bool fullGlow) {
	if (mode == Mode::Plain) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(rect, *plain);
		} else {
			p.fillRect(rect, st::historyBg);
		}
		return;
	}
	const auto night = Theme::NightMode();
	auto gradient = QLinearGradient(rect.topLeft(), rect.bottomRight());
	if (const auto plain = Theme::ChatBackground()) {
		gradient.setColorAt(0., *plain);
		gradient.setColorAt(1., *plain);
	} else if (Theme::Current() == Theme::Kind::NewYear) {
		gradient.setColorAt(0., QColor(0x09, 0x0c, 0x18));
		gradient.setColorAt(0.55, QColor(0x10, 0x14, 0x2a));
		gradient.setColorAt(1., QColor(0x1c, 0x18, 0x30));
	} else if (Theme::Current() == Theme::Kind::Valentine) {
		gradient.setColorAt(0., QColor(0x16, 0x0c, 0x11));
		gradient.setColorAt(0.55, QColor(0x22, 0x11, 0x1a));
		gradient.setColorAt(1., QColor(0x2b, 0x0f, 0x1b));
	} else if (Theme::Current() == Theme::Kind::Halloween) {
		gradient.setColorAt(0., QColor(0x11, 0x0c, 0x16));
		gradient.setColorAt(0.55, QColor(0x1a, 0x12, 0x22));
		gradient.setColorAt(1., QColor(0x24, 0x14, 0x0a));
	} else if (Theme::Current() == Theme::Kind::Christmas) {
		// Deep pine to a hint of wine: the season without a busy backdrop.
		gradient.setColorAt(0., QColor(0x0b, 0x18, 0x13));
		gradient.setColorAt(0.55, QColor(0x10, 0x22, 0x1b));
		gradient.setColorAt(1., QColor(0x1d, 0x10, 0x14));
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
	if (fullGlow && !Theme::ChatBackground()) {
		auto glow = QRadialGradient(
			QPointF(rect.width() * 0.5, rect.height() * 0.42),
			std::max(rect.width(), rect.height()) * 0.65);
		glow.setColorAt(0., night ? QColor(255, 255, 255, 10) : QColor(255, 255, 255, 24));
		glow.setColorAt(1., QColor(0, 0, 0, night ? 28 : 0));
		p.fillRect(rect, glow);
	}
}

struct CacheEntry {
	QPixmap scaled;
	QSize scaledFor;
	qreal scaledRatio = 0.;
	int scaledTheme = -1;
	Mode scaledMode = Mode::Plain;
	PatternMode scaledPattern = PatternMode::None;
	int scaledIntensity = 0;
	int scaledScale = 0;
};

struct TileCache {
	QPixmap pixmap;
	qreal ratio = 0.;
	int theme = -1;
	PatternMode pattern = PatternMode::None;
	int intensity = 0;
	int scale = 0;
};

struct State {
	State() {
		style::PaletteChanged() | rpl::on_next([this] {
			rendered.clear();
			tile.pixmap = QPixmap();
		}, lifetime);
	}
	std::optional<Mode> cached;
	std::optional<PatternMode> cachedPattern;
	std::optional<int> cachedIntensity;
	std::optional<int> cachedScale;
	std::optional<int> cachedBlur;
	QImage source; // the chosen image, loaded once
	QImage blurred; // `source` with the user's blur, made on first use
	int blurredWith = -1;
	std::vector<CacheEntry> rendered;
	TileCache tile;
	rpl::lifetime lifetime;
};

State &S() {
	static auto state = State();
	return state;
}

void Invalidate() {
	S().rendered.clear();
	S().tile.pixmap = QPixmap();
}

// `image` blurred by `blur` (0..100), as strongly at any image size.
QImage BlurredImage(const QImage &image, int blur) {
	if (blur <= 0 || image.isNull()) {
		return image;
	}
	auto work = (std::max(image.width(), image.height()) > kBlurWorkSide)
		? image.scaled(kBlurWorkSide, kBlurWorkSide, Qt::KeepAspectRatio, Qt::SmoothTransformation)
		: image;
	work = std::move(work).convertToFormat(QImage::Format_ARGB32_Premultiplied);
	// Up to 4% of the long side: 50 px on a full-size wallpaper.
	const auto radius = std::max(
		1,
		int(std::lround(std::max(work.width(), work.height()) * 0.04 * blur / 100.)));
	return Images::BlurLargeImage(std::move(work), radius);
}

const QImage &BlurredSource() {
	auto &s = S();
	const auto blur = ImageBlur();
	if (s.blurredWith != blur) {
		s.blurred = BlurredImage(s.source, blur);
		s.blurredWith = blur;
	}
	return s.blurred;
}

QPixmap PatternTile(PatternMode effective, int intensity, int scale, qreal ratio) {
	const auto theme = int(Theme::Current());
	auto &tc = S().tile;
	if (!tc.pixmap.isNull()
		&& tc.ratio == ratio
		&& tc.theme == theme
		&& tc.pattern == effective
		&& tc.intensity == intensity
		&& tc.scale == scale) {
		return tc.pixmap;
	}
	const auto side = std::max(96, int(std::lround(kBaseTileSize * (scale / 100.))));
	auto img = QImage(QSize(side, side) * ratio, QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(ratio);
	img.fill(Qt::transparent);
	auto p = QPainter(&img);
	p.setRenderHint(QPainter::Antialiasing, true);
	auto pen = QPen(PatternTint(effective, intensity), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	constexpr auto kCols = 4;
	constexpr auto kRows = 4;
	const auto cellW = qreal(side) / kCols;
	const auto cellH = qreal(side) / kRows;
	const auto motifSize = std::min(cellW, cellH) * 0.42;
	for (int row = 0; row < kRows; ++row) {
		for (int col = 0; col < kCols; ++col) {
			const auto stagger = (row % 2) ? (cellW * 0.5) : 0.;
			const auto cx = std::fmod(col * cellW + cellW * 0.5 + stagger, qreal(side));
			const auto cy = row * cellH + cellH * 0.5;
			p.save();
			p.translate(cx, cy);
			p.rotate(((row * 7 + col * 11) % 5 - 2) * 10.);
			DrawDoodleMotif(p, effective, row * kCols + col, QPointF(0, 0), motifSize);
			p.restore();
		}
	}
	p.end();
	tc.pixmap = QPixmap::fromImage(std::move(img));
	tc.ratio = ratio;
	tc.theme = theme;
	tc.pattern = effective;
	tc.intensity = intensity;
	tc.scale = scale;
	return tc.pixmap;
}

QPixmap Render(QSize size, qreal ratio) {
	auto image = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(ratio);
	auto p = QPainter(&image);
	const auto rect = QRect(QPoint(), size);
	const auto mode = CurrentMode();
	if (mode == Mode::Image && !S().source.isNull()) {
		const auto scaled = BlurredSource().scaled(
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
		DrawBackdrop(p, rect, mode, true);
		const auto effective = EffectivePattern();
		if (effective != PatternMode::None) {
			const auto tile = PatternTile(effective, PatternIntensity(), PatternScale(), ratio);
			p.drawTiledPixmap(rect, tile);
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
			S().blurredWith = -1;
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
	S().blurred = QImage();
	S().blurredWith = -1;
	Invalidate();
}

PatternMode CurrentPattern() {
	if (!S().cachedPattern) {
		const auto value = Settings().value(u"ui/background_pattern"_q, u"follow"_q).toString();
		S().cachedPattern = (value == u"none"_q)
			? PatternMode::None
			: (value == u"forest"_q)
			? PatternMode::ForestDoodles
			: (value == u"ocean"_q)
			? PatternMode::OceanDoodles
			: (value == u"christmas"_q)
			? PatternMode::ChristmasDoodles
			: PatternMode::FollowTheme;
	}
	return *S().cachedPattern;
}

PatternMode EffectivePattern() {
	return ResolvePattern(CurrentPattern());
}

void SetPattern(PatternMode mode) {
	auto settings = Settings();
	settings.setValue(u"ui/background_pattern"_q, (mode == PatternMode::None)
		? u"none"_q
		: (mode == PatternMode::ForestDoodles)
		? u"forest"_q
		: (mode == PatternMode::OceanDoodles)
		? u"ocean"_q
		: (mode == PatternMode::ChristmasDoodles)
		? u"christmas"_q
		: u"follow"_q);
	S().cachedPattern = mode;
	Invalidate();
}

int PatternIntensity() {
	if (!S().cachedIntensity) {
		S().cachedIntensity = std::clamp(
			Settings().value(u"ui/background_pattern_intensity"_q, kDefaultIntensity).toInt(),
			10,
			100);
	}
	return *S().cachedIntensity;
}

void SetPatternIntensity(int intensity) {
	const auto clamped = std::clamp(intensity, 10, 100);
	Settings().setValue(u"ui/background_pattern_intensity"_q, clamped);
	S().cachedIntensity = clamped;
	Invalidate();
}

int PatternScale() {
	if (!S().cachedScale) {
		S().cachedScale = std::clamp(
			Settings().value(u"ui/background_pattern_scale"_q, kDefaultScale).toInt(),
			60,
			160);
	}
	return *S().cachedScale;
}

void SetPatternScale(int scale) {
	const auto clamped = std::clamp(scale, 60, 160);
	Settings().setValue(u"ui/background_pattern_scale"_q, clamped);
	S().cachedScale = clamped;
	Invalidate();
}

void ResetPatternDefaults() {
	auto settings = Settings();
	settings.setValue(u"ui/background_pattern"_q, u"follow"_q);
	settings.setValue(u"ui/background_pattern_intensity"_q, kDefaultIntensity);
	settings.setValue(u"ui/background_pattern_scale"_q, kDefaultScale);
	S().cachedPattern = PatternMode::FollowTheme;
	S().cachedIntensity = kDefaultIntensity;
	S().cachedScale = kDefaultScale;
	Invalidate();
}

int ImageBlur() {
	if (!S().cachedBlur) {
		S().cachedBlur = std::clamp(
			Settings().value(u"ui/background_blur"_q, 0).toInt(),
			0,
			100);
	}
	return *S().cachedBlur;
}

void SetImageBlur(int blur) {
	const auto clamped = std::clamp(blur, 0, 100);
	Settings().setValue(u"ui/background_blur"_q, clamped);
	S().cachedBlur = clamped;
	Invalidate();
}

bool SetImage(const QString &path) {
	auto reader = QImageReader(path);
	reader.setAutoTransform(true);
	auto image = reader.read();
	if (image.isNull()) {
		return false;
	}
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
	if (mode == Mode::Image) {
		static auto preview = QImage();
		static auto previewFor = QDateTime();
		static auto previewBlur = -1;
		const auto info = QFileInfo(ImagePath());
		if (!info.exists()) {
			p.fillRect(rect, st::windowBgOver);
			return;
		}
		if (preview.isNull() || previewFor != info.lastModified() || previewBlur != ImageBlur()) {
			auto reader = QImageReader(ImagePath());
			reader.setAutoTransform(true);
			preview = BlurredImage(
				reader.read().scaled(rect.size() * 2, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation),
				ImageBlur());
			previewFor = info.lastModified();
			previewBlur = ImageBlur();
		}
		const auto scaled = preview.scaled(rect.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
		p.drawImage(rect, scaled, QRect(
			(scaled.width() - rect.width()) / 2,
			(scaled.height() - rect.height()) / 2,
			rect.width(),
			rect.height()));
		return;
	}
	DrawBackdrop(p, rect, mode, false);
	const auto effective = EffectivePattern();
	if (effective != PatternMode::None) {
		const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
		const auto tile = PatternTile(effective, PatternIntensity(), PatternScale(), ratio);
		p.save();
		p.setClipRect(rect);
		p.drawTiledPixmap(rect, tile);
		p.restore();
	}
}

void PaintPatternPreview(
		QPainter &p,
		QRect rect,
		Mode bgMode,
		PatternMode pattern,
		int intensity,
		int scale) {
	const auto effectiveBg = (bgMode == Mode::Image) ? Mode::Gradient : bgMode;
	DrawBackdrop(p, rect, effectiveBg, false);
	const auto effective = ResolvePattern(pattern);
	if (effective == PatternMode::None) {
		return;
	}
	const auto effIntensity = (intensity >= 0) ? intensity : PatternIntensity();
	const auto effScale = (scale >= 0) ? scale : PatternScale();
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	const auto tile = PatternTile(effective, effIntensity, effScale, ratio);
	p.save();
	p.setClipRect(rect);
	p.drawTiledPixmap(rect, tile);
	p.restore();
}

void Paint(QPainter &p, QRect viewport, QRect clip) {
	const auto mode = CurrentMode();
	const auto effective = EffectivePattern();
	if (mode == Mode::Plain && effective == PatternMode::None) {
		if (const auto plain = Theme::ChatBackground()) {
			p.fillRect(clip, *plain);
		} else {
			p.fillRect(clip, st::historyBg);
		}
		return;
	}
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	const auto theme = int(Theme::Current());
	const auto intensity = PatternIntensity();
	const auto scale = PatternScale();
	auto &cache = S().rendered;
	auto it = std::find_if(cache.begin(), cache.end(), [&](const CacheEntry &entry) {
		return entry.scaledFor == viewport.size()
			&& entry.scaledRatio == ratio
			&& entry.scaledTheme == theme
			&& entry.scaledMode == mode
			&& entry.scaledPattern == effective
			&& entry.scaledIntensity == intensity
			&& entry.scaledScale == scale;
	});
	if (it == cache.end()) {
		if (cache.size() >= 3) {
			cache.erase(cache.begin());
		}
		cache.push_back({
			.scaled = Render(viewport.size(), ratio),
			.scaledFor = viewport.size(),
			.scaledRatio = ratio,
			.scaledTheme = theme,
			.scaledMode = mode,
			.scaledPattern = effective,
			.scaledIntensity = intensity,
			.scaledScale = scale,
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
