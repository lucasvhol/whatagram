// SPDX-License-Identifier: GPL-3.0-or-later
#include "intro/intro_layout.h"

#include "ui/painter.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"

#include <QtGui/QFontMetrics>

#include <algorithm>

namespace Intro {
namespace {

// The free space above content that fits, out of all of it (40 / 60).
constexpr auto kTopBias = 0.4;
// The same for the pages with one centred column.
constexpr auto kPageTopBias = 0.45;
constexpr auto kLeastSkip = 1. / 3;

[[nodiscard]] QRect DescriptionRect(int width, const QString &description) {
	return QFontMetrics(st::normalFont->f).boundingRect(
		QRect(0, 0, std::max(width, 1), 100000),
		Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
		description);
}

} // namespace

std::vector<int> StackPageRows(
		int available,
		int margin,
		const std::vector<PageRow> &rows) {
	auto heights = 0;
	auto skips = 0;
	for (auto i = 0; i != int(rows.size()); ++i) {
		heights += rows[i].height;
		skips += i ? rows[i].skip : 0;
	}
	const auto room = available - 2 * margin;
	const auto factor = (skips > 0)
		? std::clamp((room - heights) / double(skips), kLeastSkip, 1.)
		: 1.;
	const auto free = room - heights - int(skips * factor);
	auto y = margin + ((free > 0) ? int(free * kPageTopBias) : 0);
	auto result = std::vector<int>();
	result.reserve(rows.size());
	for (auto i = 0; i != int(rows.size()); ++i) {
		y += i ? int(rows[i].skip * factor) : 0;
		result.push_back(y);
		y += rows[i].height;
	}
	return result;
}

int QrCardSide(
		int available,
		int margin,
		const std::vector<PageRow> &others,
		int least,
		int most) {
	auto left = available - 2 * margin;
	for (const auto &row : others) {
		left -= row.height + row.skip;
	}
	return std::clamp(left, least, most);
}

PrefsChrome ComputePrefsChrome(QSize size) {
	const auto margin = st::introPrefsMargin;
	const auto columnW = std::max(
		std::min(st::introPrefsWidth, size.width() - 2 * margin),
		0);
	const auto columnX = (size.width() - columnW) / 2;
	const auto headerH = st::introPrefsHeaderHeight;
	const auto footerH = st::introPrefsFooterHeight;

	auto result = PrefsChrome();
	result.column = QRect(columnX, 0, columnW, size.height());
	result.header = QRect(columnX, 0, columnW, headerH);
	result.progress = QRect(
		columnX,
		st::introPrefsProgressTop,
		columnW,
		st::normalFont->height);
	result.title = QRect(
		columnX,
		st::introPrefsTitleTop,
		columnW,
		st::introTitleFont->height);
	result.subtitle = QRect(
		columnX,
		result.title.y() + result.title.height() + st::introPrefsSubtitleSkip,
		columnW,
		st::normalFont->height);
	result.viewport = QRect(
		0,
		headerH,
		size.width(),
		std::max(size.height() - headerH - footerH, 0));
	result.footer = QRect(
		columnX,
		size.height() - footerH,
		columnW,
		footerH);
	return result;
}

int PrefsContentWidth(Stage stage, const PrefsChrome &chrome) {
	// The per-step override point. The column is already the wide one
	// (introPrefsWidth), so Make it yours's theme cards fill it like the
	// other steps' controls and every edge lines up.
	Q_UNUSED(stage);
	return chrome.column.width();
}

int BalancedContentTop(int natural, int viewport) {
	const auto margin = st::introPrefsContentMargin;
	const auto free = viewport - natural - 2 * margin;
	return (free > 0) ? (margin + int(free * kTopBias)) : margin;
}

int BalancedContentHeight(int natural, int viewport) {
	return std::max(natural + 2 * st::introPrefsContentMargin, viewport);
}

PrefsFooter ComputePrefsFooter(
		QRect footer,
		QSize back,
		int backInset,
		QSize skip,
		QSize primary) {
	const auto centered = [&](QSize size) {
		return footer.y() + (footer.height() - size.height()) / 2;
	};
	auto result = PrefsFooter();
	result.back = QRect(QPoint(footer.x() - backInset, centered(back)), back);
	result.primary = QRect(
		QPoint(footer.x() + footer.width() - primary.width(), centered(primary)),
		primary);
	result.skip = QRect(
		QPoint(
			result.primary.x() - st::introPrefsSkipGap - skip.width(),
			centered(skip)),
		skip);
	return result;
}

void PaintStepProgress(QPainter &p, QRect rect, int current, int count) {
	auto hq = PainterHighQualityEnabler(p);
	const auto segment = st::introPrefsProgressSegment;
	const auto gap = st::introPrefsProgressGap;
	const auto barH = st::introPrefsProgressHeight;
	const auto radius = barH / 2.;
	const auto top = rect.y() + (rect.height() - barH) / 2;
	auto x = rect.x();
	p.setPen(Qt::NoPen);
	// Done and current in the accent (the current one longer), upcoming
	// in a faint secondary color.
	for (auto i = 0; i != count; ++i) {
		const auto upcoming = (i > current);
		const auto w = (i == current)
			? st::introPrefsProgressCurrent
			: segment;
		p.setOpacity(upcoming ? 0.35 : 1.);
		p.setBrush(upcoming ? st::windowSubTextFg : st::windowActiveTextFg);
		p.drawRoundedRect(QRect(x, top, w, barH), radius, radius);
		x += w + gap;
	}
	p.setOpacity(1.);

	const auto labelLeft = x - gap + st::introPrefsProgressLabelSkip;
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(labelLeft, rect.y(), std::max(rect.right() + 1 - labelLeft, 0), rect.height()),
		Qt::AlignLeft | Qt::AlignVCenter,
		u"Step %1 of %2"_q.arg(current + 1).arg(count));
}

int SectionHeaderHeight(int width, const QString &description) {
	auto result = st::introPrefsHeaderSkip;
	if (!description.isEmpty()) {
		result += st::introPrefsSectionDescSkip
			+ DescriptionRect(width, description).height();
	}
	return result;
}

void PaintSectionHeader(
		QPainter &p,
		QRect rect,
		const QString &title,
		const QString &description) {
	p.setFont(st::semiboldFont);
	p.setPen(st::windowActiveTextFg);
	p.drawText(
		rect.x(),
		rect.y() + st::semiboldFont->ascent,
		st::semiboldFont->elided(title, rect.width()));
	if (description.isEmpty()) {
		return;
	}
	const auto top = rect.y()
		+ st::semiboldFont->height
		+ st::introPrefsSectionDescSkip;
	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		QRect(rect.x(), top, rect.width(), DescriptionRect(rect.width(), description).height()),
		Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
		description);
}

} // namespace Intro
