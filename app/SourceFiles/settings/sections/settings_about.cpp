// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "settings/settings_page.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QUrl>
#include <QtGui/QDesktopServices>

namespace Window {

void SettingsBox::buildAboutPage(not_null<SettingsPage*> raw) {
	raw->addWidgets({ new SettingsFooterWidget(raw) }, 340, 30);
	raw->addDivider();
	raw->addHeader(u"Application"_q);
	const auto version = QCoreApplication::applicationVersion();
	raw->addRow(&st::menuIconInfo, u"Version"_q, [version] {
		return version.isEmpty() ? u"1.8.3"_q : version;
	}, [] {});
	raw->addRow(&st::menuIconSync, u"Updates"_q, nullptr, [=] {
		checkForUpdates();
	});
	raw->addRow(&st::menuIconLink, u"GitHub repository"_q, nullptr, [] {
		QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram"_q));
	});
	raw->addDivider();
	raw->addHeader(u"Acknowledgments and licenses"_q);
	raw->addDescription(
		u"Whatagram is a native WhatsApp desktop client inspired by Telegram Desktop's UI primitives (GPL-3.0-or-later). "
		"Built with Qt 6, lib_ui, and whatsapp-rust."_q);
	raw->addRow(&st::settingsIconFiles, u"License (GPL-3.0)"_q, nullptr, [] {
		QDesktopServices::openUrl(QUrl(u"https://github.com/lucasvhol/whatagram/blob/main/LICENSE"_q));
	});
}

} // namespace Window
