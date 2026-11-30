// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/helpers.h"

#include <QtGui/QPainterPath>
#include <map>

#include "ui/painter.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QIODevice>
#include <QtCore/QPointer>
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <crl/crl_async.h>
#include <crl/crl_on_main.h>

namespace Ui::Telezap {

QRectF CoverSourceRect(QSize source, QSize target) {
	const auto scale = std::max(target.width() / double(source.width()), target.height() / double(source.height()));
	const auto crop = QSizeF(target) / scale;
	return QRectF(QPointF((source.width() - crop.width()) / 2, (source.height() - crop.height()) / 2), crop);
}

void ReadMediaPreview(
		QObject *context,
		std::unique_ptr<QIODevice> stream,
		QSize target,
		bool contain,
		std::function<void(QImage)> done) {
	if (!stream || target.isEmpty()) {
		done({});
		return;
	}
	auto guard = QPointer<QObject>(context);
	stream->moveToThread(nullptr);
	crl::async([guard, stream = std::move(stream), target, contain, done = std::move(done)] {
		auto reader = QImageReader(stream.get());
		reader.setAutoTransform(true);
		const auto size = reader.size();
		if (size.isValid()) {
			const auto side = std::max(target.width(), target.height());
			if (size.width() > side || size.height() > side) {
				reader.setScaledSize(size.scaled(QSize(side, side), Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
			}
		}
		auto image = reader.read();
		if (!image.isNull()) {
			if (contain) {
				image = image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
			} else {
				auto cropped = QImage(target, QImage::Format_ARGB32_Premultiplied);
				cropped.fill(Qt::transparent);
				{
					auto painter = QPainter(&cropped);
					painter.setRenderHint(QPainter::SmoothPixmapTransform);
					painter.drawImage(cropped.rect(), image, CoverSourceRect(image.size(), target));
				}
				image = std::move(cropped);
			}
		}
		crl::on_main([guard, done, image = std::move(image)]() mutable {
			if (guard) {
				done(std::move(image));
			}
		});
	});
}

int ColorIndex(const QString &id) {
	auto h = uint32_t(2166136261u);
	for (const auto ch : id) {
		h ^= ch.unicode();
		h *= 16777619u;
	}
	return int(h % 8);
}

QColor UserpicBg(int index) {
	const style::color *colors[] = {
		&st::historyPeer1UserpicBg, &st::historyPeer2UserpicBg,
		&st::historyPeer3UserpicBg, &st::historyPeer4UserpicBg,
		&st::historyPeer5UserpicBg, &st::historyPeer6UserpicBg,
		&st::historyPeer7UserpicBg, &st::historyPeer8UserpicBg,
	};
	return (*colors[index & 7])->c;
}

QColor NameFg(int index) {
	const style::color *colors[] = {
		&st::historyPeer1NameFg, &st::historyPeer2NameFg,
		&st::historyPeer3NameFg, &st::historyPeer4NameFg,
		&st::historyPeer5NameFg, &st::historyPeer6NameFg,
		&st::historyPeer7NameFg, &st::historyPeer8NameFg,
	};
	return (*colors[index & 7])->c;
}

namespace {

QString Initials(const QString &title) {
	auto result = QString();
	const auto words = title.split(QChar(' '), Qt::SkipEmptyParts);
	for (const auto &word : words) {
		for (const auto ch : word) {
			if (ch.isLetterOrNumber()) {
				result += ch.toUpper();
				break;
			}
		}
		if (result.size() == 2) {
			break;
		}
	}
	return result;
}

} // namespace

namespace {

struct Userpic {
	QImage image; // decoded picture, empty when there is none
	bool loaded = false;
	std::map<int, QPixmap> scaled; // per device-pixel size, circle-cropped
};

UserpicSource Source;
std::map<QString, Userpic> Userpics;

const QPixmap *CircleUserpic(const QString &id, int size, qreal ratio) {
	if (!Source.bytes || id.isEmpty()) {
		return nullptr;
	}
	auto &entry = Userpics[id];
	if (!entry.loaded) {
		entry.loaded = true;
		const auto bytes = Source.bytes(id);
		if (!bytes.isEmpty()) {
			entry.image.loadFromData(bytes);
		}
		// Asks the core either way: it skips fresh pictures (checked daily).
		if (Source.request) {
			Source.request(id);
		}
	}
	if (entry.image.isNull()) {
		return nullptr;
	}
	const auto pixels = int(size * ratio);
	auto i = entry.scaled.find(pixels);
	if (i == entry.scaled.end()) {
		auto circle = QImage(pixels, pixels, QImage::Format_ARGB32_Premultiplied);
		circle.fill(Qt::transparent);
		{
			auto q = QPainter(&circle);
			q.setRenderHint(QPainter::Antialiasing);
			q.setRenderHint(QPainter::SmoothPixmapTransform);
			auto path = QPainterPath();
			path.addEllipse(QRectF(0, 0, pixels, pixels));
			q.setClipPath(path);
			q.drawImage(
				QRect(0, 0, pixels, pixels),
				entry.image.scaled(pixels, pixels, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
		}
		auto pixmap = QPixmap::fromImage(std::move(circle));
		pixmap.setDevicePixelRatio(ratio);
		i = entry.scaled.emplace(pixels, std::move(pixmap)).first;
	}
	return &i->second;
}

} // namespace

void SetUserpicSource(UserpicSource source) {
	Source = std::move(source);
	Userpics.clear();
}

void ForgetUserpic(const QString &jid) {
	const auto i = Userpics.find(jid);
	if (i != Userpics.end()) {
		// Reload the bytes, but do not ask the core again.
		auto &entry = i->second;
		entry.scaled.clear();
		entry.image = QImage();
		const auto bytes = Source.bytes ? Source.bytes(jid) : QByteArray();
		if (!bytes.isEmpty()) {
			entry.image.loadFromData(bytes);
		}
	}
}

QString TtlText(int64_t secs) {
	if (secs <= 0) {
		return u"Off"_q;
	} else if (secs % 86400 == 0) {
		const auto days = secs / 86400;
		return (days == 1) ? u"24 hours"_q : u"%1 days"_q.arg(days);
	} else if (secs % 3600 == 0) {
		return u"%1 hours"_q.arg(secs / 3600);
	}
	return u"%1 minutes"_q.arg(std::max<int64_t>(secs / 60, 1));
}

void PaintTtlBadge(QPainter &p, QRect photo, int64_t secs) {
	if (secs <= 0) {
		return;
	}
	const auto text = (secs % 86400 == 0 && secs >= 2 * 86400)
		? u"%1d"_q.arg(secs / 86400)
		: (secs % 3600 == 0)
		? u"%1h"_q.arg(secs / 3600)
		: u"%1m"_q.arg(std::max<int64_t>(secs / 60, 1));
	auto font = st::semiboldFont->f;
	font.setPixelSize(std::max(photo.width() / 5, 8));
	const auto metrics = QFontMetrics(font);
	const auto size = std::max(photo.width() * 2 / 5, metrics.horizontalAdvance(text) + 6);
	const auto badge = QRect(photo.right() + 2 - size, photo.bottom() + 2 - size, size, size);
	PainterHighQualityEnabler hq(p);
	p.setPen(QPen(st::windowBg, 2));
	p.setBrush(st::windowActiveTextFg);
	p.drawEllipse(badge);
	p.setFont(font);
	p.setPen(st::windowFgActive);
	p.drawText(badge, Qt::AlignCenter, text);
}

void PaintSendFailed(QPainter &p, int x, int y, int size) {
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::attentionButtonFg);
	p.drawEllipse(x, y, size, size);
	auto font = st::semiboldFont->f;
	font.setPixelSize(std::max(size - 4, 6));
	font.setBold(true);
	p.setFont(font);
	p.setPen(st::windowFgActive);
	p.drawText(QRect(x, y, size, size), Qt::AlignCenter, u"!"_q);
}

void PaintInitialsUserpic(
		QPainter &p,
		int x,
		int y,
		int size,
		const QString &id,
		const QString &title) {
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	if (const auto pixmap = CircleUserpic(id, size, ratio)) {
		p.drawPixmap(x, y, *pixmap);
		return;
	}
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(UserpicBg(ColorIndex(id)));
	p.drawEllipse(x, y, size, size);

	auto font = st::semiboldFont->f;
	font.setPixelSize(size * 2 / 5);
	p.setFont(font);
	p.setPen(st::historyPeerUserpicFg);
	p.drawText(QRect(x, y, size, size), Qt::AlignCenter, Initials(title));
}

QString FallbackTitle(const QString &jid) {
	const auto user = jid.section('@', 0, 0);
	return (jid.endsWith(u"@s.whatsapp.net"_q) && !user.isEmpty())
		? ('+' + user)
		: user;
}

QString DialogDate(int64_t ts) {
	if (ts <= 0) {
		return QString();
	}
	const auto when = QDateTime::fromSecsSinceEpoch(ts).toLocalTime();
	const auto now = QDateTime::currentDateTime();
	const auto days = when.date().daysTo(now.date());
	const auto locale = QLocale::system();
	if (days == 0) {
		return locale.toString(when.time(), QLocale::ShortFormat);
	} else if (days > 0 && days < 7) {
		return locale.dayName(when.date().dayOfWeek(), QLocale::ShortFormat);
	}
	return locale.toString(when.date(), QLocale::ShortFormat);
}

QString MessageTime(int64_t ts) {
	return QLocale::system().toString(
		QDateTime::fromSecsSinceEpoch(ts).toLocalTime().time(),
		QLocale::ShortFormat);
}

QString DayTitle(int64_t ts) {
	const auto date = QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date();
	const auto locale = QLocale::system();
	return (date.year() == QDate::currentDate().year())
		? locale.toString(date, u"MMMM d"_q)
		: locale.toString(date, u"MMMM d, yyyy"_q);
}

int64_t DayKey(int64_t ts) {
	return QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date().toJulianDay();
}

} // namespace Ui::Telezap
