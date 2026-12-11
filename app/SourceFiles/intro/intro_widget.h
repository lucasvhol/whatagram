// SPDX-License-Identifier: GPL-3.0-or-later
//
// First-launch setup wizard & link-a-device screen (modeled on Telegram
// Desktop's intro & settings components).
#pragma once

#include <QtCore/QDate>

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
class InputField;
class Radiobutton;
class RadiobuttonGroup;
class LinkButton;
class RoundButton;
class ToggleRow;

namespace Whatagram {
class MessageLayoutCards;
} // namespace Whatagram
} // namespace Ui

namespace Window {
class SoundPackSelector;
} // namespace Window

namespace Dialogs {
class CategoryEditor;
} // namespace Dialogs

namespace Window::Theme {
class ThemeFamilyCards;
} // namespace Window::Theme

namespace Intro {

enum class Stage {
	Welcome = 0,
	Auth = 1,
	Sync = 2,
	MakeItYours = 3,
	ChatYourWay = 4,
	Layout = 5, // the side menu's items and the chat categories
	StayConnected = 6,
	Complete = 7,
};

[[nodiscard]] bool OnboardingCompleted();
void SetOnboardingCompleted(bool completed);
[[nodiscard]] Stage SavedOnboardingStage();
void SetSavedOnboardingStage(Stage stage);

class WallpaperPatternCards;

// The festive row's description on `today` (what it does, what is
// paused, or which season comes next).
[[nodiscard]] QString FestiveDescription(QDate today);

class Widget final : public Ui::RpWidget {
public:
	explicit Widget(QWidget *parent);
	~Widget() override;

	void setStage(Stage stage);
	[[nodiscard]] Stage stage() const { return _stage; }

	void setQr(const QString &code);
	void setStatus(const QString &status);
	void setSyncProgress(int percent, int chatCount);
	void setAuthError(const QString &error);
	// "Link with phone number instead": the code to type on the phone.
	void setPairCode(const QString &code);
	// Inline phone pairing or QR toggle.
	void showQrMode();
	void showPhoneEntryMode();
	[[nodiscard]] bool pairCodeShown() const;
	[[nodiscard]] bool phoneEntryShown() const { return _phoneEntryMode; }

	[[nodiscard]] rpl::producer<> phoneLinkClicks() const;
	[[nodiscard]] rpl::producer<QString> phonePairingSubmits() const;
	[[nodiscard]] rpl::producer<> phonePairingCancelled() const;
	[[nodiscard]] rpl::producer<> retryClicks() const;
	[[nodiscard]] rpl::producer<> completed() const;

	// Steps 3-6's chrome and content as laid out now (tests compare it
	// between steps): widget coordinates.
	struct PrefsGeometry {
		QRect header;
		QRect footer;
		QRect back;
		QRect skip;
		QRect primary;
		QRect viewport;
		QRect content;
	};
	[[nodiscard]] PrefsGeometry prefsGeometry() const;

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
	void layoutPreferences();
	// Places the current step's controls `width` wide from `left`, from
	// `top` down, and returns the height they take.
	int layoutPreferencesStage(int left, int width, int top);
	void refreshPreferencesUi();
	void submitInlinePhone();
	[[nodiscard]] bool isPersonalizationStage() const;
	void paintAuthTarget(
		QPainter &p,
		const QRect &box,
		bool showPair,
		const QString &pairCode);
	void paintWelcome(QPainter &p);
	void paintAuth(QPainter &p);
	void paintSync(QPainter &p);
	void paintPersonalizationChrome(QPainter &p);
	void paintComplete(QPainter &p);
	// The page under the header slides over to the next one (the
	// animation style's own slide), Back sliding the other way.
	void slideToStage(Stage stage);
	[[nodiscard]] QRect slideArea(Stage from, Stage to) const;

	Stage _stage = Stage::Welcome;
	QImage _qr;
	QString _status;
	QString _authError;
	QString _pairCode;
	QString _fadePairCode;
	int _qrRemainingSecs = 0;
	QTimer _qrExpiryTimer;
	int _syncPercent = 0;
	int _syncChatCount = 0;
	bool _syncAutoAdvanced = false;
	QTimer _syncAdvanceTimer;
	bool _fadingOutPair = false;
	bool _phoneEntryMode = false;
	bool _linkOver = false;
	bool _refreshOver = false;
	mutable QRect _linkRect;
	mutable QRect _refreshRect;
	Ui::InfiniteRadialAnimation _spinner;
	Ui::Animations::Simple _modeFade;
	Ui::Animations::Simple _linkHoverAnim;
	rpl::event_stream<> _phoneLinkClicks;
	rpl::event_stream<QString> _phonePairingSubmits;
	rpl::event_stream<> _phonePairingCancelled;
	rpl::event_stream<> _retryClicks;
	rpl::event_stream<> _completed;

	// Inline phone pairing inputs.
	object_ptr<Ui::InputField> _countryCode = { nullptr };
	object_ptr<Ui::InputField> _phoneNumber = { nullptr };

	// Shared navigation controls.
	object_ptr<Ui::RoundButton> _primaryButton = { nullptr };
	object_ptr<Ui::RoundButton> _backButton = { nullptr };
	object_ptr<Ui::LinkButton> _skipLink = { nullptr };

	// Scrollable Personalization container & step widgets.
	object_ptr<Ui::ElasticScroll> _prefsScroll = { nullptr };
	QPointer<Ui::RpWidget> _prefsInner;
	QPointer<Window::Theme::ThemeFamilyCards> _themeCards;
	QPointer<WallpaperPatternCards> _patternCards;
	QPointer<Ui::Whatagram::MessageLayoutCards> _layoutCards;
	QPointer<Ui::ToggleRow> _seasonal;
	QPointer<Ui::ToggleRow> _categoryBar;
	QPointer<Ui::RpWidget> _menuCard;
	std::shared_ptr<Ui::RadiobuttonGroup> _downloadGroup;
	std::vector<QPointer<Ui::Radiobutton>> _downloadOptions;
	QPointer<Ui::ToggleRow> _taskbarBadge;
	QPointer<Dialogs::CategoryEditor> _categoryEditor;
	QPointer<Ui::RpWidget> _categoryPreview;
	QPointer<Ui::RpWidget> _slide;
	QPointer<Ui::ToggleRow> _sendWithEnter;
	QPointer<Ui::ToggleRow> _capitalize;
	QPointer<Window::SoundPackSelector> _soundSelector;
	QPointer<Ui::ToggleRow> _desktopNotify;
	QPointer<Ui::ToggleRow> _soundNotify;
	QPointer<Ui::ToggleRow> _showText;
	QPointer<Ui::RpWidget> _notificationPreview;

	// Painted over the steps' controls, kept by layoutPreferencesStage().
	struct SectionHeader {
		QRect rect;
		QString title;
		QString description;
	};
	std::vector<SectionHeader> _sectionHeaders;
	QRect _categoryHint;
	QRect _prefsContent;
};

} // namespace Intro
