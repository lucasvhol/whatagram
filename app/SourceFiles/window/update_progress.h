// SPDX-License-Identifier: GPL-3.0-or-later
//
// The card shown while an update downloads: a progress bar that stays until
// the installer starts. It takes no clicks and sits where messages appear.
#pragma once

#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace Window {

class UpdateProgress final : public Ui::RpWidget {
public:
	UpdateProgress(
		not_null<QWidget*> parent,
		const QString &version,
		rpl::producer<int> bottomInset);

	// `total` <= 0: the size is not known, only the received part is shown.
	void setProgress(qint64 received, qint64 total);
	void setInstalling();

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	void setState(const QString &details, const QString &percent, double ratio);
	void updatePosition();
	void keepOnTop();

	const QString _version;
	QString _title;
	QString _details;
	QString _percent;
	double _ratio = 0.;
	int _bottomInset = 0;
	Ui::Animations::Simple _animation;
};

} // namespace Window
