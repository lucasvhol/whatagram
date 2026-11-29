// SPDX-License-Identifier: GPL-3.0-or-later
//
// "Send files" confirmation (a reduced tdesktop SendFilesBox): a preview of
// what is about to be sent, a caption field, and whether photos are
// compressed or sent as files. Shown as a dimmed overlay over the window.
#pragma once

#include "history/send_files.h"
#include "ui/rp_widget.h"
#include "base/object_ptr.h"

namespace Ui {
class InputField;
class Checkbox;
class RoundButton;
} // namespace Ui

namespace History {

struct SendFilesResult {
	QString caption;
	bool compress = true;
	int64_t scheduleAt = 0; // unix seconds; 0: now
};

class SendFilesBox final : public Ui::RpWidget {
public:
	SendFilesBox(QWidget *parent, std::vector<PendingFile> files, const QString &caption);

	[[nodiscard]] const std::vector<PendingFile> &files() const;
	[[nodiscard]] rpl::producer<SendFilesResult> confirmed() const;

protected:
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] QRect panelRect() const;
	[[nodiscard]] int previewHeight() const;
	[[nodiscard]] QString title() const;
	void confirm();
	void close();

	const std::vector<PendingFile> _files;
	QImage _preview; // a single photo
	object_ptr<Ui::Checkbox> _compress = { nullptr };
	object_ptr<Ui::InputField> _caption;
	object_ptr<Ui::RoundButton> _send;
	object_ptr<Ui::RoundButton> _cancel;
	object_ptr<Ui::RoundButton> _schedule;
	void confirmAt(int64_t at);
	rpl::event_stream<SendFilesResult> _confirmed;
};

} // namespace History
