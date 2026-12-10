// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"

#include <QtGui/QColor>

#include <cstdint>
#include <vector>

namespace Window {

class StorageChartWidget final : public Ui::RpWidget {
public:
	struct Slice {
		int category = 0;
		QString label;
		int64_t bytes = 0;
		int64_t files = 0;
		QColor color;
		bool selected = true;
	};

	explicit StorageChartWidget(QWidget *parent);

	void setSlices(std::vector<Slice> slices, bool loading = false);
	[[nodiscard]] static QColor CategoryColor(int category);
	[[nodiscard]] static QString CategoryLabel(int category);

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;

private:
	std::vector<Slice> _slices;
	bool _loading = true;
};

} // namespace Window
