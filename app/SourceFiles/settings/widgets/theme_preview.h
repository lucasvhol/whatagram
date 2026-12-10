// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"
#include "window/theme.h"

#include <QtGui/QPixmap>

#include <vector>

namespace Window {

// Horizontal family-grouped theme selector showing chat list, selected
// conversation, conversation background, incoming/outgoing bubbles, and accent.
class ThemePreviewWidget final : public Ui::RpWidget {
public:
	ThemePreviewWidget(
		QWidget *parent,
		std::vector<Theme::Kind> kinds,
		Fn<void(Theme::Kind)> onSelected);

	[[nodiscard]] int naturalHeight(int width) const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	struct Layout {
		int cols = 1;
		int cardW = 0;
		int cardH = 0;
		int labelH = 0;
		int gap = 0;
		int stepX = 0;
	};
	[[nodiscard]] Layout computeLayout(int width) const;
	[[nodiscard]] QRect cardRect(const Layout &l, int index) const;
	[[nodiscard]] int cardAt(QPoint pos) const;
	void invalidateCache();

	std::vector<Theme::Kind> _kinds;
	Fn<void(Theme::Kind)> _onSelected;
	std::vector<QPixmap> _cache;
	int _cachedWidth = 0;
	qreal _cachedRatio = 0.;
	int _over = -1;
	int _pressed = -1;
};

} // namespace Window
