// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/settings_box.h"

#include "core/application.h"
#include "settings/settings_page.h"
#include "settings/settings_preferences.h"
#include "styles/palette.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/widgets/popup_menu.h"
#include "intro/notification_preview.h"
#include "settings/widgets/settings_previews.h"
#include "window/feedback.h"
#include "window/sound.h"
#include "window/tray.h"

#include <QtCore/QDateTime>
#include <QtCore/QTimer>
#include <QtGui/QCursor>
#include <QtGui/QPainterPath>

namespace Window {
namespace {

QString SoundPackSummary() {
	if (!NotificationSound()) {
		return u"Off"_q;
	}
	switch (CurrentSoundPack()) {
	case SoundPack::WhatagramDay: return u"Ocean"_q;
	case SoundPack::WhatagramNight: return u"Ethereal"_q;
	case SoundPack::Telegram: return u"Telegram"_q;
	case SoundPack::Custom: return u"Custom"_q;
	}
	return u"Telegram"_q;
}

// The corner of a taskbar: the tray's Whatagram icon with its badge, the
// clock, and above the icon the tooltip in the chosen style, with the real
// unread count (a few, when nothing is unread, so the styles still differ).
class TrayTooltipPreview final : public Ui::RpWidget {
public:
	TrayTooltipPreview(QWidget *parent, Fn<std::pair<int, bool>()> unread)
	: RpWidget(parent)
	, _unread(std::move(unread)) {
		resize(style::ConvertScale(396), style::ConvertScale(104));
		SettingsChanges() | rpl::on_next([=] { update(); }, lifetime());
		// The count and the clock move on while the page is open.
		auto timer = new QTimer(this);
		timer->callOnTimeout(this, [=] { update(); });
		timer->start(5000);
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		const auto s = [](int px) { return style::ConvertScale(px); };
		auto [count, muted] = _unread ? _unread() : std::pair{ 0, false };
		if (count <= 0) {
			count = 3;
			muted = false;
		}
		const auto text = TrayTooltipText(count, TrayTooltip());

		// The desktop's corner, and the taskbar along its bottom.
		const auto area = QRect(s(4), s(4), width() - s(8), height() - s(8));
		auto clip = QPainterPath();
		clip.addRoundedRect(area, s(10), s(10));
		p.setClipPath(clip);
		p.fillRect(area, st::windowBgOver);
		const auto barHeight = s(40);
		const auto bar = QRect(area.x(), area.bottom() + 1 - barHeight, area.width(), barHeight);
		auto barBg = st::windowFg->c;
		barBg.setAlphaF(0.07);
		p.fillRect(bar, barBg);
		auto line = st::windowFg->c;
		line.setAlphaF(0.10);
		p.fillRect(QRect(bar.x(), bar.y(), bar.width(), 1), line);

		// Right to left: the clock, the Whatagram icon, the overflow arrow.
		const auto now = QDateTime::currentDateTime();
		const auto clockTime = QLocale().toString(now.time(), QLocale::ShortFormat);
		const auto clockDate = QLocale().toString(now.date(), QLocale::ShortFormat);
		const auto &small = st::msgDateFont;
		const auto clockWidth = std::max(small->width(clockTime), small->width(clockDate));
		const auto clockRight = bar.right() + 1 - s(14);
		const auto clockTop = bar.y() + (bar.height() - 2 * small->height) / 2;
		p.setFont(small);
		p.setPen(st::windowFg);
		p.drawText(QRect(clockRight - clockWidth, clockTop, clockWidth, small->height), Qt::AlignRight, clockTime);
		p.drawText(QRect(clockRight - clockWidth, clockTop + small->height, clockWidth, small->height), Qt::AlignRight, clockDate);

		const auto iconSize = s(20);
		const auto ratio = devicePixelRatioF();
		auto icon = TrayIconImage(int(std::ceil(iconSize * ratio)), count, muted);
		icon.setDevicePixelRatio(ratio);
		const auto iconRect = QRect(
			clockRight - clockWidth - s(18) - iconSize,
			bar.y() + (bar.height() - iconSize) / 2,
			iconSize,
			iconSize);
		// Pointed at: the hover highlight Windows draws behind it.
		auto hover = st::windowFg->c;
		hover.setAlphaF(0.08);
		p.setPen(Qt::NoPen);
		p.setBrush(hover);
		p.drawRoundedRect(iconRect.marginsAdded({ s(6), s(6), s(6), s(6) }), s(4), s(4));
		p.drawImage(iconRect, icon);

		const auto chevronX = iconRect.x() - s(6) - s(16);
		const auto chevronY = bar.y() + bar.height() / 2;
		p.setPen(QPen(st::windowSubTextFg->c, s(1) * 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.setBrush(Qt::NoBrush);
		p.drawPolyline(QPolygonF({
			QPointF(chevronX + s(4), chevronY + s(2)),
			QPointF(chevronX + s(8), chevronY - s(2)),
			QPointF(chevronX + s(12), chevronY + s(2)),
		}));

		// The tooltip, over the icon and inside the corner.
		const auto &font = st::normalFont;
		const auto padding = QMargins(s(9), s(5), s(9), s(6));
		const auto tipWidth = font->width(text) + padding.left() + padding.right();
		const auto tipHeight = font->height + padding.top() + padding.bottom();
		const auto tipLeft = std::clamp(
			iconRect.center().x() - tipWidth / 2,
			area.x() + s(8),
			area.right() + 1 - s(8) - tipWidth);
		const auto tip = QRect(tipLeft, bar.y() - s(10) - tipHeight, tipWidth, tipHeight);
		p.setPen(QPen(st::tooltipBorderFg->c, 1.));
		p.setBrush(st::tooltipBg);
		p.drawRoundedRect(QRectF(tip).adjusted(0.5, 0.5, -0.5, -0.5), s(5), s(5));
		p.setFont(font);
		p.setPen(st::tooltipFg);
		p.drawText(tip.marginsRemoved(padding), Qt::AlignLeft | Qt::AlignVCenter, text);
	}

private:
	Fn<std::pair<int, bool>()> _unread;

};

} // namespace

void SettingsBox::buildNotificationsPage(not_null<SettingsPage*> raw) {
	using SettingsInternal::SetBool;
	using SettingsInternal::Settings;

	raw->addHeader(u"Notifications for chats"_q);
	raw->addToggle(&st::menuIconProfile, u"Private chats"_q, [] { return NotifyPrivateChats(); }, [](bool on) {
		SetBool(u"notifications/private"_q, on);
	});
	raw->addToggle(&st::menuIconGroups, u"Groups"_q, [] { return NotifyGroups(); }, [](bool on) {
		SetBool(u"notifications/groups"_q, on);
	});
	raw->addToggle(&st::menuIconFave, u"Reactions to your messages"_q, [] { return NotifyReactions(); }, [](bool on) {
		SetBool(u"notifications/reactions"_q, on);
	});
	raw->setLastEntryId(u"notifications.reactions"_q);
	raw->addDescription(u"Muted chats stay quiet either way; mute or unmute one from its menu."_q);
	if (Core::Accounts().size() > 1) {
		raw->addDivider();
		raw->addHeader(u"Accounts"_q);
		raw->addToggle(&st::menuIconAddAccount, u"Notifications from all accounts"_q, [] { return NotifyAllAccounts(); }, [=](bool on) {
			SetBool(u"notifications/all_accounts"_q, on);
			if (_callbacks.allAccountsChanged) {
				_callbacks.allAccountsChanged(on);
			}
		});
		raw->setLastEntryId(u"notifications.all_accounts"_q);
		raw->addDescription(u"Your other accounts stay connected, so their new messages notify you and show in the main menu. When off, other accounts connect only when you switch to them (from the next launch)."_q);
	}
	raw->addDivider();
	raw->addHeader(u"On this computer"_q);
	raw->addToggle(&st::menuIconNotifications, u"Desktop notifications"_q, [] { return DesktopNotifications(); }, [](bool on) {
		SetBool(u"notifications/desktop"_q, on);
	});
	raw->setLastEntryId(u"notifications.desktop"_q);
	raw->addToggle(&st::menuIconDockBounce, u"Flash the taskbar icon"_q, [] { return FlashTaskbar(); }, [](bool on) {
		SetBool(u"notifications/flash"_q, on);
	});
	raw->addToggle(&st::menuIconUnmute, u"Allow sound"_q, [] { return NotificationSound(); }, [=](bool on) {
		SetBool(u"notifications/sound"_q, on);
		rebuild();
	});
	raw->addRow(&st::menuIconSoundOn, u"Sounds"_q, [] { return SoundPackSummary(); }, [=] {
		showPage(Page::Sounds, true);
	});
	raw->addDivider();
	raw->addHeader(u"Notification preview"_q);
	raw->addDescription(u"What a notification shows when a message arrives."_q);
	const auto notification = new Intro::NotificationPreview(raw);
	notification->resizeToWidth(style::ConvertScale(396));
	raw->addWidgets({ notification }, 396, 0);
	raw->addToggle(nullptr, u"Show sender name"_q, [] { return NotifyShowName(); }, [](bool on) {
		SetBool(u"notifications/show_name"_q, on);
	});
	raw->addToggle(nullptr, u"Show message text"_q, [] { return NotificationPreview(); }, [](bool on) {
		SetNotificationPreview(on);
	});
	raw->setLastEntryId(u"notifications.preview"_q);
	raw->addDivider();
	raw->addHeader(u"Badge counter"_q);
	raw->setLastEntryId(u"notifications.badge"_q);
	raw->addDescription(u"The unread count on Whatagram's window and taskbar button."_q);
	raw->addWidgets({ new BadgeCounterPreview(raw, [=] {
		// As the window counts it (MainWindow::updateUnread).
		const auto totals = _core->unreadTotals(BadgeCountsMessages());
		const auto count = totals.unmuted + (BadgeIncludesMuted() ? totals.muted : 0);
		return count
			? std::pair{ count, totals.unmuted == 0 }
			: std::pair{ totals.muted, true };
	}) }, 396, 0);
	const auto badgeChanged = [=] {
		if (_callbacks.badgeChanged) {
			_callbacks.badgeChanged();
		}
	};
	raw->addToggle(nullptr, u"Include muted chats"_q, [] { return BadgeIncludesMuted(); }, [=](bool on) {
		SetBool(u"badge/muted"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Count unread messages"_q, [] { return BadgeCountsMessages(); }, [=](bool on) {
		SetBool(u"badge/messages"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Show the count in the window title"_q, [] { return TitleCounter(); }, [=](bool on) {
		SetBool(u"badge/title"_q, on);
		badgeChanged();
	});
	raw->addToggle(nullptr, u"Show the count on the taskbar icon"_q, [] { return TaskbarCounter(); }, [=](bool on) {
		SetBool(u"badge/taskbar"_q, on);
		badgeChanged();
	});
	raw->addDivider();
	const auto hasTray = _callbacks.hasTray && _callbacks.hasTray();
	if (hasTray) {
		// What hovering the tray icon says while messages are unread.
		raw->addHeader(u"Tray icon tooltip"_q);
		raw->setLastEntryId(u"notifications.tray_tooltip"_q);
		raw->addDescription(u"What appears when you point at Whatagram in the system tray. The count follows your badge counter settings; with nothing unread, only the name is shown."_q);
		raw->addWidgets({ new TrayTooltipPreview(raw, _callbacks.trayUnread) }, 396, 0);
		for (const auto &[style, text] : {
				std::pair{ TrayTooltipStyle::Unread, u"Name and unread count"_q },
				std::pair{ TrayTooltipStyle::Count, u"Name and count in parentheses"_q },
				std::pair{ TrayTooltipStyle::NameOnly, u"Name only"_q } }) {
			raw->addRadio(text, [style = style] { return TrayTooltip() == style; }, [=, style = style] {
				SetTrayTooltip(style);
				badgeChanged();
			});
		}
		raw->addDivider();
	}
	raw->addHeader(u"Notification style"_q);
	raw->addToggle(nullptr, u"Use Windows notifications"_q, [=] {
		return _callbacks.nativeNotifications();
	}, [=](bool native) {
		_callbacks.setNativeNotifications(native);
		rebuild();
	}, hasTray);
	if (!hasTray || !_callbacks.nativeNotifications()) {
		raw->addHeader(u"Location on the screen"_q);
		raw->setLastEntryId(u"notifications.corner"_q);
		raw->addCorners([] { return NotifyCorner(); }, [](int corner) {
			auto settings = Settings();
			settings.setValue(u"notifications/corner"_q, corner);
			NotifySettingsChanged();
		});
		raw->addHeader(u"Maximum shown at once"_q);
		raw->addSlider({ 1, 2, 3, 4, 5 }, [] { return NotifyMaxShown(); }, [](int count) {
			auto settings = Settings();
			settings.setValue(u"notifications/count"_q, count);
			NotifySettingsChanged();
		}, false);
	}
	raw->addDivider();
	raw->addHeader(u"In-app messages"_q);
	raw->addRow(&st::settingsIconPosition, u"Position"_q, [] {
		return FeedbackPositionName(CurrentFeedbackPosition());
	}, [=] {
		_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto current = CurrentFeedbackPosition();
		for (auto i = 0; i <= int(FeedbackPosition::TopRight); ++i) {
			const auto position = FeedbackPosition(i);
			_menu->addAction(FeedbackPositionName(position), [=] {
				SetFeedbackPosition(position);
				NotifySettingsChanged();
				update();
				ShowFeedbackToast(this, u"Messages appear here now."_q);
			}, (position == current) ? &st::menuIconChecked : nullptr);
		}
		_menu->popup(QCursor::pos());
	});
	raw->addToggle(nullptr, u"See-through"_q, [] { return FeedbackTranslucent(); }, [=](bool on) {
		SetFeedbackTranslucent(on);
		NotifySettingsChanged();
		ShowFeedbackToast(this, on ? u"Messages are see-through."_q : u"Messages are solid."_q);
	});
	raw->addDescription(u"Errors and confirmations show here for a few seconds. Clicks always pass through them to what is underneath."_q);
}

} // namespace Window
