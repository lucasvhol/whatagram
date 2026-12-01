// SPDX-License-Identifier: GPL-3.0-or-later
//
// Search in the open chat (tdesktop's in-chat search): a field over the
// top bar, "3 of 17", and arrows to step to older / newer matches.
#pragma once

#include "ui/rp_widget.h"
#include "ui/effects/animations.h"
#include "base/object_ptr.h"

#include <QtCore/QTimer>

namespace Ui {
class InputField;
class IconButton;
} // namespace Ui

namespace History {

class ChatSearchBar final : public Ui::RpWidget {
public:
	explicit ChatSearchBar(QWidget *parent);

	void activate();
	void showAnimated();
	void hideAnimated();
	void setQuery(const QString &query);
	// Matches for the current query, newest first.
	void setResults(std::vector<QString> ids);

	[[nodiscard]] rpl::producer<QString> queries() const;
	// The match to show (message id).
	[[nodiscard]] rpl::producer<QString> jumps() const;
	[[nodiscard]] rpl::producer<> closes() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	void step(int delta);

	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::IconButton> _up;
	object_ptr<Ui::IconButton> _down;
	object_ptr<Ui::IconButton> _close;
	QTimer _debounce;
	std::vector<QString> _results;
	int _current = -1;
	bool _searched = false;
	Ui::Animations::Simple _shownAnimation;
	bool _shown = false;
	QRect _targetGeometry;
	rpl::event_stream<QString> _queries;
	rpl::event_stream<QString> _jumps;
	rpl::event_stream<> _closes;
};

} // namespace History
