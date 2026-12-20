// SPDX-License-Identifier: GPL-3.0-or-later
//
// Category strip presentation follows Telegram Desktop's profile tabs.
// See https://github.com/telegramdesktop/tdesktop/blob/0daf093773c00f0b6d499df536ec555edc17b67c/LEGAL
#include "window/shared_media/shared_media_widget.h"

#include "ui/abstract_button.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "styles/style_shared_media.h"

#include "styles/palette.h"
namespace Window::SharedMedia {

class CategoryTabs::Tab final : public Ui::AbstractButton {
public:
	Tab(QWidget *parent, SharedKind kind, QString label)
	: AbstractButton(parent)
	, kind(kind)
	, _label(std::move(label)) {
		setIsPageTab(true);
		setFocusPolicy(Qt::StrongFocus);
		setAccessibleName(_label);
	}

	void setActive(bool active) {
		if (_active != active) {
			_active = active;
			update();
		}
	}

	const SharedKind kind;

protected:
	void onStateChanged(State was, StateChangeSource source) override {
		update();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		const auto inner = rect().marginsRemoved(st::sharedMediaTabsPadding);
		if (_active || isOver() || hasFocus()) {
			auto quality = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(_active ? st::sharedMediaTabsBgActive : st::sharedMediaTabsBgHover);
			p.drawRoundedRect(inner, inner.height() / 2., inner.height() / 2.);
		}
		p.setFont(st::sharedMediaTabsFont);
		p.setPen(_active ? st::sharedMediaTabsFgActive : st::sharedMediaTabsFg);
		p.drawText(inner, Qt::AlignCenter, st::sharedMediaTabsFont->elided(_label, inner.width()));
		if (_active) {
			const auto width = std::min(st::sharedMediaTabsFont->width(_label), inner.width());
			const auto height = st::sharedMediaTabIndicatorHeight;
			p.fillRect(QRect(inner.center().x() - width / 2, inner.bottom() - 2 * height,
				width, height), st::sharedMediaTabIndicator);
		}
	}

private:
	const QString _label;
	bool _active = false;
};

CategoryTabs::CategoryTabs(QWidget *parent) : RpWidget(parent) {
	resize(0, st::sharedMediaTabsHeight);
	const auto categories = std::array{
		std::pair{ SharedKind::Media, u"Media"_q },
		std::pair{ SharedKind::Files, u"Files"_q },
		std::pair{ SharedKind::Links, u"Links"_q },
		std::pair{ SharedKind::Voice, u"Voice"_q },
		std::pair{ SharedKind::Audio, u"Music"_q },
		std::pair{ SharedKind::Gifs, u"GIFs"_q },
	};
	for (const auto &[kind, label] : categories) {
		const auto tab = Ui::CreateChild<Tab>(this, kind, label);
		tab->setClickedCallback([=] { _requests.fire_copy(kind); });
		_tabs.push_back(tab);
	}
}

void CategoryTabs::setActive(SharedKind kind) {
	const auto primary = (kind == SharedKind::Photos || kind == SharedKind::Videos)
		? SharedKind::Media
		: kind;
	for (const auto tab : _tabs) {
		tab->setActive(tab->kind == primary);
	}
}

rpl::producer<SharedKind> CategoryTabs::requests() const {
	return _requests.events();
}

void CategoryTabs::paintEvent(QPaintEvent *e) {
	// A line under the strip sets the tabs apart from the content.
	auto p = QPainter(this);
	p.fillRect(0, height() - st::lineWidth, width(), st::lineWidth, st::shadowFg);
}

void CategoryTabs::resizeEvent(QResizeEvent *e) {
	const auto count = int(_tabs.size());
	for (auto i = 0; i < count; ++i) {
		const auto left = i * width() / count;
		const auto right = (i + 1) * width() / count;
		_tabs[i]->setGeometry(left, 0, right - left, height());
	}
}

} // namespace Window::SharedMedia
