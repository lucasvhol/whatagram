// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Status popup: everyone's updates as cards that show the photo, the
// words or the voice message itself. A card is only a preview: nothing
// counts as viewed (or tells its sender) until it is opened.
#pragma once

#include "window/status_box.h"
#include "ui/effects/ripple_animation.h"

#include <QtCore/QHash>
#include <QtCore/QSet>

namespace Ui {
class AbstractButton;
} // namespace Ui

namespace Window {

class StatusBoard final : public Ui::RpWidget {
public:
	StatusBoard(
		not_null<Ui::ElasticScroll*> scroll,
		not_null<QWidget*> overlayParent,
		not_null<Bridge::Core*> core);
	~StatusBoard() override;

	// The width that shows the largest section well, and the height of
	// everything at some width, whatever the visible area.
	[[nodiscard]] int preferredWidth() const;
	[[nodiscard]] int contentHeight(int width);
	[[nodiscard]] rpl::producer<> layoutChanges() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void focusInEvent(QFocusEvent *e) override;
	void focusOutEvent(QFocusEvent *e) override;
	void leaveEventHook(QEvent *e) override;

private:
	enum class Type { Card, Heading, Note };
	struct Item {
		Type type = Type::Card;
		StatusAuthor author; // a heading's or a note's words are its name
		std::optional<Bridge::Message> preview;
		QString key;
		QRect rect;
	};

	int resizeGetHeight(int newWidth) override;
	void refresh();
	void layoutItems(int width);
	void forgetCards();
	void activate(int index);
	void toggleMuted();
	void select(int index);
	void updateHover(QPoint point);
	void showMenu(int index, QPoint globalPosition);
	[[nodiscard]] int itemAt(QPoint point) const;
	[[nodiscard]] bool selectable(int index) const;

	void paintHeading(QPainter &p, const Item &item);
	void paintNote(QPainter &p, const Item &item);
	void paintCard(QPainter &p, const Item &item);
	[[nodiscard]] QImage composeCard(const Item &item);
	void paintNothingOfMine(QPainter &p, QRect rect, const StatusAuthor &author);
	void paintPreview(QPainter &p, QRect rect, const Bridge::Message &status);
	void paintUserpic(QPainter &p, QRect rect, const StatusAuthor &author);
	// The photo or a video's first frame; the blurry thumbnail until it is
	// read.
	[[nodiscard]] QImage picture(const Bridge::Message &status);

	const not_null<Ui::ElasticScroll*> _scroll;
	const not_null<QWidget*> _overlayParent;
	const not_null<Bridge::Core*> _core;
	const StatusGridMetrics _metrics;
	object_ptr<Ui::AbstractButton> _add;
	std::vector<Item> _items;
	int _contentHeight = 0;
	int _largestSection = 0;

	QHash<QString, QImage> _cards; // as painted, by item key
	QHash<QString, QImage> _pictures; // by status id
	QSet<QString> _reading;
	QHash<QString, QImage> _userpics; // by jid
	std::array<QImage, 4> _corners;
	QTimer _clock;

	Ui::Whatagram::HoverAnimator<QString> _hover;
	std::unique_ptr<Ui::RippleAnimation> _ripple;
	QString _rippleKey;
	Ui::Animations::Simple _disclosure;
	base::unique_qptr<Ui::PopupMenu> _menu;
	bool _showMuted = false;
	bool _keyboard = false; // the selection shows once keys move it
	int _selected = -1;
	int _pressed = -1;
	rpl::event_stream<> _layoutChanges;
};

class StatusLayer final : public LayerPanel {
public:
	StatusLayer(QWidget *parent, not_null<Bridge::Core*> core);
	void focusList();
	void dismiss();

private:
	int layoutContent(int left, int top, int width) override;
	int preferredWidth() const override;

	object_ptr<Ui::ElasticScroll> _scroll;
	object_ptr<Ui::IconButton> _close;
	QPointer<StatusBoard> _board;
};

} // namespace Window
