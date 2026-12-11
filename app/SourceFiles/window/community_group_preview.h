// SPDX-License-Identifier: GPL-3.0-or-later
//
// ZF11: the preview of a community group you're not in. Clicking such a
// group shows who it is (photo, name, members, description, whether an
// admin approves new members); only its button joins or sends the request.
#pragma once

#include "ui/rp_widget.h"
#include "ui/text/text.h"
#include "base/object_ptr.h"

namespace Bridge {
class Core;
} // namespace Bridge

namespace Ui {
class RoundButton;
} // namespace Ui

namespace Window {

class CommunityGroupPreview final : public Ui::RpWidget {
public:
	CommunityGroupPreview(
		QWidget *parent,
		not_null<Bridge::Core*> core,
		const QString &community,
		const QString &communityName,
		const QString &group,
		const QString &title,
		int members,
		Fn<void()> join);

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] int textWidth() const;
	[[nodiscard]] int descriptionHeight() const;
	[[nodiscard]] QString subtitle() const;
	void applyPreview(const QString &text, bool ok);
	void refreshButton();
	void close();

	const not_null<Bridge::Core*> _core;
	const QString _group;
	const QString _title;
	const QString _communityName;
	int _members = 0;
	bool _loading = true;
	bool _failed = false;
	bool _approval = false;
	Ui::Text::String _description;
	Fn<void()> _join;
	object_ptr<Ui::RoundButton> _confirm = { nullptr };
	object_ptr<Ui::RoundButton> _cancel;
};

} // namespace Window
