// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "window/tray.h"

namespace Window {

void SettingsBox::buildAdvancedPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;

	const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
	if (hasTray) {
		raw->addHeader(u"System integration"_q);
		raw->addToggle(nullptr, u"Launch Whatagram when the system starts"_q, [] {
			return Tray::AutostartEnabled();
		}, [](bool on) {
			Tray::SetAutostart(on);
			NotifySettingsChanged();
		});
		raw->addToggle(nullptr, u"Launch minimized"_q, [] { return StartMinimized(); }, [](bool on) {
			SetBool(u"advanced/start_minimized"_q, on);
		});
		raw->addToggle(nullptr, u"Close to the system tray"_q, [] { return CloseToTray(); }, [](bool on) {
			SetBool(u"advanced/close_to_tray"_q, on);
		});
		raw->addDescription(u"Off: closing the window quits Whatagram."_q);
		raw->addDivider();
	}
	raw->addHeader(u"Updates"_q);
	raw->addToggle(nullptr, u"Check for updates automatically"_q, [] {
		return AutoCheckUpdates();
	}, [=](bool on) {
		SetBool(u"advanced/auto_update"_q, on);
		if (_callbacks.setAutoUpdate) {
			_callbacks.setAutoUpdate(on);
		}
	});
	raw->addButton(&st::menuIconSync, u"Check for updates"_q, [=] { checkForUpdates(); });
	raw->setLastEntryId(u"advanced.updates"_q);
}

} // namespace Window
