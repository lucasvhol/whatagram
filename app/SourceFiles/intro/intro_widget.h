// SPDX-License-Identifier: GPL-3.0-or-later
//
// First-launch setup wizard & link-a-device screen (modeled on Telegram
// Desktop's intro & settings components).
#pragma once

#include "base/object_ptr.h"
#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "ui/effects/radial_animation.h"

#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <rpl/event_stream.h>

#include <vector>

namespace Ui {
class Checkbox;
class ElasticScroll;
class IconButton;
class LinkButton;
class Radiobutton;
class RadiobuttonGroup;
class RoundButton;

namespace Telezap {
class MessageLayoutCards;
} // namespace Telezap
} // namespace Ui

namespace Window::Theme {
class ThemeFamilyCards;
} // namespace Window::Theme

namespace Intro {

enum class Stage {
	Welcome = 0,
	Auth = 1,
	Sync = 2,
	Preferences = 3,
	Complete = 4,
};

[[nodiscard]] bool OnboardingCompleted();
void SetOnboardingCompleted(bool completed);
[[nodiscard]] Stage SavedOnboardingStage();
void SetSavedOnboardingStage(Stage stage);

class Widget final : public Ui::RpWidget {
public:
	explicit Widget(QWidget *parent);

	void setStage(Stage stage);
	[[nodiscard]] Stage stage() const { return _stage; }

	void setQr(const QString &code);
	void setStatus(const QString &status);
	void setSyncProgress(int percent, int chatCount);
	void setAuthError(const QString &error);
	// "Link with phone number instead": the code to type on the phone.
	void setPairCode(const QString &code);
	// The link under the steps was clicked (QR mode: ask for the number;
	// code mode: back to the QR code).
	[[nodiscard]] rpl::producer<> phoneLinkClicks() const;
	[[nodiscard]] rpl::producer<> retryClicks() const;
	[[nodiscard]] rpl::producer<> completed() const;
	void showQrMode();
	[[nodiscard]] bool pairCodeShown() const;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	void buildPreferencesScroll();
	void syncSpinner();
	void updateControlsVisibility();
	void layoutControls();
	void refreshPreferencesUi();
	void paintAuthTarget(
		QPainter &p,
		const QRect &box,
		bool showPair,
		const QString &pairCode);
	void paintWelcome(QPainter &p);
	void paintAuth(QPainter &p);
	void paintSync(QPainter &p);
	void paintPreferencesChrome(QPainter &p);
	void paintComplete(QPainter &p);

	Stage _stage = Stage::Welcome;
	QImage _qr;
	QString _status;
	QString _authError;
	QString _pairCode;
	QString _fadePairCode;
	int _syncPercent = 0;
	int _syncChatCount = 0;
	bool _syncAutoAdvanced = false;
	QTimer _syncAdvanceTimer;
	bool _fadingOutPair = false;
	bool _linkOver = false;
	mutable QRect _linkRect;
	Ui::InfiniteRadialAnimation _spinner;
	Ui::Animations::Simple _modeFade;
	Ui::Animations::Simple _linkHoverAnim;
	rpl::event_stream<> _phoneLinkClicks;
	rpl::event_stream<> _retryClicks;
	rpl::event_stream<> _completed;

	// Shared navigation controls.
	object_ptr<Ui::RoundButton> _primaryButton = { nullptr };
	object_ptr<Ui::RoundButton> _backButton = { nullptr };
	object_ptr<Ui::LinkButton> _skipLink = { nullptr };

	// Scrollable Preferences container & children.
	object_ptr<Ui::ElasticScroll> _prefsScroll = { nullptr };
	QPointer<Ui::RpWidget> _prefsInner;
	QPointer<Window::Theme::ThemeFamilyCards> _themeCards;
	QPointer<Ui::Telezap::MessageLayoutCards> _layoutCards;
	std::shared_ptr<Ui::RadiobuttonGroup> _packGroup;
	QPointer<Ui::Radiobutton> _packTg;
	QPointer<Ui::Radiobutton> _packDay;
	QPointer<Ui::Radiobutton> _packNight;
	std::vector<QPointer<Ui::IconButton>> _packPreviews;
	QPointer<Ui::Checkbox> _desktopNotify;
	QPointer<Ui::Checkbox> _soundNotify;
};

} // namespace Intro
