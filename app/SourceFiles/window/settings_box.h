// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings: a dimmed overlay box (a compact stand-in for tdesktop's
// settings section) with appearance, notification and startup options.
#pragma once

#include "ui/rp_widget.h"
#include "base/object_ptr.h"

#include <functional>
#include <memory>
#include <vector>

namespace Ui {
class Checkbox;
class Radiobutton;
class RadiobuttonGroup;
class RoundButton;
} // namespace Ui

namespace Window {

struct SettingsCallbacks {
	std::function<bool()> nativeNotifications;
	std::function<void(bool)> setNativeNotifications;
	std::function<bool()> hasTray;
	std::function<void()> showBlocked;
	std::function<void()> showPrivacy;
};

// Persisted options read elsewhere.
[[nodiscard]] bool NotificationPreview();
[[nodiscard]] int SavedScale(); // percent; 0 = automatic

class SettingsBox final : public Ui::RpWidget {
public:
	SettingsBox(QWidget *parent, SettingsCallbacks callbacks);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	struct Section {
		QString title;
		int top = 0;
	};
	[[nodiscard]] QRect panelRect() const;
	void layout();
	void restart();
	void close();

	SettingsCallbacks _callbacks;
	object_ptr<Ui::Checkbox> _night;
	std::shared_ptr<Ui::RadiobuttonGroup> _scaleGroup;
	std::vector<object_ptr<Ui::Radiobutton>> _scales;
	object_ptr<Ui::RoundButton> _restart;
	std::shared_ptr<Ui::RadiobuttonGroup> _backgroundGroup;
	std::vector<object_ptr<Ui::Radiobutton>> _backgrounds;
	object_ptr<Ui::RoundButton> _chooseImage;
	// Auto-download: photos, voice, videos, files; private chats then groups.
	std::vector<object_ptr<Ui::Checkbox>> _downloads;
	object_ptr<Ui::Checkbox> _telegramStyle;
	object_ptr<Ui::Checkbox> _preview;
	object_ptr<Ui::Checkbox> _linkPreviews;
	object_ptr<Ui::RoundButton> _blocked;
	object_ptr<Ui::Checkbox> _autostart = { nullptr };
	object_ptr<Ui::RoundButton> _done;
	std::vector<Section> _sections;
	int _contentHeight = 0;
	int _scaleAtStart = 0;
};

} // namespace Window
