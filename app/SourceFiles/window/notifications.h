// SPDX-License-Identifier: GPL-3.0-or-later
//
// Telegram-style notifications: Whatagram's own popups in the screen's
// bottom-right corner (tdesktop window/notifications_manager_default.cpp,
// reduced): userpic, name, preview, a close button, and Reply which opens a
// field to answer without switching to the app. Up to three stack upwards;
// each fades out after a few seconds unless hovered or being replied in.
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"
#include "window/notification_content.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>

class QGraphicsOpacityEffect;

#include <functional>
#include <vector>

namespace Ui {
class IconButton;
class InputField;
class RoundButton;
} // namespace Ui

namespace Window {

struct NotificationData {
	QString chat;
	QString title;
	QString text;
	// The same with the sender's names hidden (NotificationContent).
	QString namelessTitle;
	QString namelessText;
};

class NotificationPopup;

class Notifications final {
public:
	struct Callbacks {
		std::function<void(const QString &chat)> open;
		std::function<void(const QString &chat, const QString &text)> reply;
	};
	explicit Notifications(Callbacks callbacks);
	~Notifications();

	void show(const NotificationData &data);
	// New title or text for the chat's open popup, if any (nothing else
	// changes: no new popup, its timer runs on).
	void refresh(const NotificationData &data);
	// Settings got more private: open popups stop showing what they no
	// longer may (names, message text), at once.
	void restrict(const NotificationPolicy &policy);
	void clear();
	// Debug: an image of the newest popup.
	[[nodiscard]] QPixmap grabNewest() const;

private:
	friend class NotificationPopup;
	void relayout();
	void closed(NotificationPopup *popup);

	Callbacks _callbacks;
	std::vector<QPointer<NotificationPopup>> _popups; // newest last
};

class NotificationPopup final : public Ui::RpWidget {
public:
	NotificationPopup(not_null<Notifications*> manager, const NotificationData &data);

	[[nodiscard]] const QString &chat() const;
	[[nodiscard]] const NotificationData &data() const {
		return _data;
	}
	[[nodiscard]] QRect cardRect() const;
	[[nodiscard]] int cardHeight() const;
	void update(const NotificationData &data);
	void refresh(const NotificationData &data);
	void moveToSlot(QPoint bottomRight);
	void fadeOut();

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;

private:
	void startHideTimer();
	void startReply();
	void sendReply();
	void layoutHeight();
	void applyPosition();

	const not_null<Notifications*> _manager;
	NotificationData _data;
	object_ptr<Ui::IconButton> _close;
	object_ptr<Ui::RoundButton> _replyButton;
	QGraphicsOpacityEffect *_replyOpacityEffect = nullptr;
	object_ptr<Ui::InputField> _field = { nullptr };
	QTimer _hide;
	Ui::Animations::Simple _fadeAnimation;
	Ui::Animations::Simple _moveAnimation;
	Ui::Animations::Simple _replyOpacity;
	QPoint _targetPos;
	QPoint _moveFrom;
	double _slideX = 0.;
	bool _positioned = false;
	bool _fadingIn = true;
	bool _replying = false;
	bool _replyShown = false; // hovered: the button and its backdrop
};

} // namespace Window
