// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "base/object_ptr.h"
#include "ui/rp_widget.h"

#include <QtCore/QByteArray>
#include <QtCore/QPointer>
#include <QtCore/QString>

#include <utility>
#include <vector>

namespace Ui {
class ElasticScroll;
class RoundButton;
} // namespace Ui

namespace Window {

class SettingsPage;

enum class MediaDeviceKind {
	AudioOutput,
	AudioInput,
	Camera,
};

class ChooseMediaDeviceBox final : public Ui::RpWidget {
public:
	ChooseMediaDeviceBox(
		QWidget *parent,
		MediaDeviceKind kind,
		const QString &title,
		Fn<void()> onChosen);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	void rebuildList();
	void close();

	MediaDeviceKind _kind;
	QString _title;
	Fn<void()> _onChosen;
	object_ptr<Ui::ElasticScroll> _scroll;
	QPointer<SettingsPage> _list;
	object_ptr<Ui::RoundButton> _close;
};

} // namespace Window
