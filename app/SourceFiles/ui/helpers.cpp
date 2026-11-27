// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/helpers.h"

#include "ui/painter.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtGui/QPainter>

namespace Ui::Telezap {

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

void PaintInitialsUserpic(
		QPainter &p,
		int x,
		int y,
		int size,
		const QString &id,
		const QString &title) {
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
