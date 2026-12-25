// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/rp_widget.h"
#include "window/sound.h"

#include <optional>
#include <vector>

namespace Window {

class SoundPackSelector final : public Ui::RpWidget {
public:
	SoundPackSelector(
		QWidget *parent,
		bool includeCustom = true,
		Fn<void()> onChanged = {});
	~SoundPackSelector() override;

	[[nodiscard]] int naturalHeight() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void hideEvent(QHideEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;

private:
	struct Item {
		SoundPack pack;
		QString title;
		bool previewable = true;
	};
	void choose(SoundPack pack);
	void togglePreview(SoundPack pack);
	[[nodiscard]] QRect rowRect(int index) const;
	[[nodiscard]] QRect previewRect(int index) const;
	[[nodiscard]] int rowAt(QPoint pos) const;
	[[nodiscard]] bool overPreviewAt(int index, QPoint pos) const;

	std::vector<Item> _items;
	Fn<void()> _onChanged;
	std::optional<SoundPack> _previewing;
	int _overRow = -1;
	bool _overPreview = false;
	int _pressedRow = -1;
	bool _pressedPreview = false;
};

} // namespace Window
