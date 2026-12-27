// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/update_progress.h"

#include "base/event_filter.h"
#include "ui/fade.h"
#include "ui/painter.h"
#include "window/feedback.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_widgets.h"

#include <algorithm>
#include <cmath>

namespace Window {
namespace {

// Unscaled sizes.
constexpr auto kCardWidth = 320;
constexpr auto kCardRadius = 12;
constexpr auto kCardPadding = 14;
constexpr auto kBarHeight = 6;
constexpr auto kBarSkip = 10;
constexpr auto kEdgeSkip = 12;
// Room for a short message ("Copied") between the card and the edge.
constexpr auto kToastClearance = 36;
// Clear the top bar, as the messages do.
constexpr auto kTopClearance = 56;
// The shadow's reach and how far it is moved down (they do not scale).
constexpr auto kShadowSpread = 12;
constexpr auto kShadowOffset = 3;
constexpr auto kShadow = kShadowSpread + kShadowOffset + 1;
constexpr auto kFillDuration = crl::time(250);

[[nodiscard]] int Scaled(int value) {
	return style::ConvertScale(value);
}

[[nodiscard]] QString Megabytes(qint64 bytes) {
	return QString::number(bytes / (1024. * 1024.), 'f', 1);
}

} // namespace

UpdateProgress::UpdateProgress(
	not_null<QWidget*> parent,
	const QString &version,
	rpl::producer<int> bottomInset)
: RpWidget(parent)
, _version(version)
, _title(u"Downloading Whatagram %1"_q.arg(version))
, _details(u"Starting…"_q) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	setAccessibleName(_title);
	std::move(bottomInset) | rpl::on_next([=](int inset) {
		_bottomInset = inset;
		updatePosition();
	}, lifetime());
	base::install_event_filter(this, parent, [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::Resize) {
			updatePosition();
		}
		return base::EventFilterResult::Continue;
	});
	style::PaletteChanged() | rpl::on_next([=] { update(); }, lifetime());
	updatePosition();
	setProperty(Ui::Whatagram::kOverlayProperty, true);
	show();
	raise();
}

void UpdateProgress::setProgress(qint64 received, qint64 total) {
	if (total <= 0) {
		setState(u"%1 MB"_q.arg(Megabytes(received)), QString(), 0.);
		return;
	}
	const auto ratio = std::clamp(double(received) / total, 0., 1.);
	setState(
		u"%1 of %2 MB"_q.arg(Megabytes(received), Megabytes(total)),
		u"%1%"_q.arg(int(std::floor(ratio * 100.))),
		ratio);
}

void UpdateProgress::setInstalling() {
	_title = u"Installing Whatagram %1"_q.arg(_version);
	setAccessibleName(_title);
	setState(u"Whatagram will reopen by itself."_q, QString(), 1.);
}

void UpdateProgress::setState(
		const QString &details,
		const QString &percent,
		double ratio) {
	_details = details;
	_percent = percent;
	setAccessibleDescription(percent.isEmpty() ? details : (percent + u", "_q + details));
	const auto from = _animation.value(_ratio);
	_ratio = ratio;
	if (anim::Disabled()) {
		_animation.stop();
	} else if (from != ratio) {
		_animation.start([=] { update(); }, from, ratio, kFillDuration);
	}
	keepOnTop();
	update();
}

void UpdateProgress::keepOnTop() {
	// Settings or a box opened after the card would cover it.
	const auto &siblings = parentWidget()->children();
	for (auto i = siblings.crbegin(); i != siblings.crend(); ++i) {
		if ((*i)->isWidgetType()) {
			if (*i != this) {
				raise();
			}
			return;
		}
	}
}

void UpdateProgress::updatePosition() {
	const auto parent = parentWidget()->size();
	const auto edge = Scaled(kEdgeSkip);
	const auto cardWidth = std::min(Scaled(kCardWidth), parent.width() - 2 * edge);
	const auto cardHeight = 2 * Scaled(kCardPadding)
		+ st::semiboldFont->height
		+ Scaled(kBarSkip)
		+ Scaled(kBarHeight)
		+ Scaled(kBarSkip)
		+ st::normalFont->height;
	const auto position = CurrentFeedbackPosition();
	const auto top = (position == FeedbackPosition::TopCenter)
		|| (position == FeedbackPosition::TopLeft)
		|| (position == FeedbackPosition::TopRight);
	const auto left = (position == FeedbackPosition::BottomLeft)
		|| (position == FeedbackPosition::TopLeft);
	const auto right = (position == FeedbackPosition::BottomRight)
		|| (position == FeedbackPosition::TopRight);
	const auto x = left
		? edge
		: right
		? (parent.width() - cardWidth - edge)
		: ((parent.width() - cardWidth) / 2);
	const auto clearance = edge + Scaled(kToastClearance);
	const auto y = top
		? (kTopClearance + clearance)
		: std::max(parent.height() - _bottomInset - clearance - cardHeight, edge);
	setGeometry(QRect(x, y, cardWidth, cardHeight).marginsAdded(
		{ kShadow, kShadow, kShadow, kShadow }));
}

void UpdateProgress::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto card = rect().marginsRemoved({ kShadow, kShadow, kShadow, kShadow });
	const auto radius = Scaled(kCardRadius);
	p.setPen(Qt::NoPen);
	// A step per pixel: over a white chat list the box shadow's four wide
	// steps show as bands.
	p.setBrush(QColor(0, 0, 0, 4));
	for (auto i = kShadowSpread; i > 0; --i) {
		p.drawRoundedRect(
			card.marginsAdded({ i, i, i, i }).translated(0, kShadowOffset),
			radius + i,
			radius + i);
	}
	p.setBrush(st::boxBg);
	p.drawRoundedRect(card, radius, radius);

	const auto padding = Scaled(kCardPadding);
	const auto inner = card.marginsRemoved({ padding, padding, padding, padding });
	auto y = inner.y();
	const auto percentWidth = _percent.isEmpty() ? 0 : st::semiboldFont->width(_percent);
	p.setFont(st::semiboldFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		inner.x(),
		y + st::semiboldFont->ascent,
		st::semiboldFont->elided(
			_title,
			inner.width() - (percentWidth ? percentWidth + padding : 0)));
	if (percentWidth) {
		p.setPen(st::windowActiveTextFg);
		p.drawText(
			inner.x() + inner.width() - percentWidth,
			y + st::semiboldFont->ascent,
			_percent);
	}
	y += st::semiboldFont->height + Scaled(kBarSkip);

	const auto bar = QRectF(inner.x(), y, inner.width(), Scaled(kBarHeight));
	const auto round = bar.height() / 2.;
	auto track = st::windowBgActive->c;
	track.setAlphaF(track.alphaF() * 0.2);
	p.setPen(Qt::NoPen);
	p.setBrush(track);
	p.drawRoundedRect(bar, round, round);
	if (const auto ratio = _animation.value(_ratio); ratio > 0.) {
		p.setBrush(st::windowBgActive);
		p.drawRoundedRect(
			QRectF(bar.topLeft(), QSizeF(std::max(bar.width() * ratio, bar.height()), bar.height())),
			round,
			round);
	}
	y += Scaled(kBarHeight) + Scaled(kBarSkip);

	p.setFont(st::normalFont);
	p.setPen(st::windowSubTextFg);
	p.drawText(
		inner.x(),
		y + st::normalFont->ascent,
		st::normalFont->elided(_details, inner.width()));
}

} // namespace Window
