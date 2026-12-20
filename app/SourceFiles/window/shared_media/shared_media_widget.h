// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "window/shared_media/shared_media_types.h"
#include "ui/rp_widget.h"

namespace Window::SharedMedia {

class CategoryTabs final : public Ui::RpWidget {
public:
	explicit CategoryTabs(QWidget *parent);

	void setActive(SharedKind kind);
	[[nodiscard]] rpl::producer<SharedKind> requests() const;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;

private:
	class Tab;
	std::vector<Tab*> _tabs;
	rpl::event_stream<SharedKind> _requests;
};

} // namespace Window::SharedMedia
