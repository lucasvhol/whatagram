// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/send_files_box.h"

#include "history/schedule_box.h"
#include "ui/qt_object_factory.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_telezap.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QFileInfo>
#include <QtGui/QImageReader>
#include <QtGui/QtEvents>

namespace History {
namespace {

constexpr auto kListedFiles = 5;

} // namespace

SendFilesBox::SendFilesBox(
	QWidget *parent,
	std::vector<PendingFile> files,
	const QString &caption)
: RpWidget(parent)
, _files(std::move(files))
, _caption(
	this,
	st::sendFilesCaption,
	Ui::InputField::Mode::MultiLine,
	rpl::single(u"Add a caption..."_q))
, _send(this, rpl::single(u"Send"_q), st::defaultActiveButton)
, _cancel(this, rpl::single(u"Cancel"_q), st::defaultLightButton)
, _schedule(this, rpl::single(u"Schedule"_q), st::defaultLightButton) {
	const auto images = ranges::count_if(_files, [](const PendingFile &f) {
		return f.isImage() || f.isVideo();
	});
	if (images > 0) {
		_compress.create(this, u"Send as photos and videos (not files)"_q, true);
		_compress->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
	}
	if (_files.size() == 1 && _files.front().isImage()) {
		if (!_files.front().image.isNull()) {
			_preview = _files.front().image;
		} else {
			auto reader = QImageReader(_files.front().path);
			reader.setAutoTransform(true);
			// Decode at preview size: large photos load fast.
			const auto size = reader.size();
			if (size.isValid()) {
				reader.setScaledSize(size.scaled(
					st::sendFilesWidth * 2,
					st::sendFilesPreviewMax * 2,
					Qt::KeepAspectRatio));
			}
			_preview = reader.read();
		}
	}
	_caption->setSubmitSettings(Ui::InputField::SubmitSettings::Enter);
	_caption->setText(caption);
	_caption->submits() | rpl::on_next([=] { confirm(); }, lifetime());
	_caption->cancelled() | rpl::on_next([=] { close(); }, lifetime());
	_caption->heightChanges() | rpl::on_next([=] {
		resizeEvent(nullptr);
		update();
	}, lifetime());
	_send->setClickedCallback([=] { confirm(); });
	_cancel->setClickedCallback([=] { close(); });
	_schedule->setClickedCallback([=] {
		Ui::CreateChild<ScheduleBox>(parentWidget(), [=](int64_t at) { confirmAt(at); });
	});

	setGeometry(parent->rect());
	show();
	raise();
	_caption->setFocus();
	auto cursor = _caption->textCursor();
	cursor.movePosition(QTextCursor::End);
	_caption->setTextCursor(cursor);
}

const std::vector<PendingFile> &SendFilesBox::files() const {
	return _files;
}

rpl::producer<SendFilesResult> SendFilesBox::confirmed() const {
	return _confirmed.events();
}

QString SendFilesBox::title() const {
	const auto count = int(_files.size());
	const auto asMedia = !_compress || _compress->checked();
	const auto photos = asMedia && ranges::all_of(_files, &PendingFile::isImage);
	const auto videos = asMedia && ranges::all_of(_files, &PendingFile::isVideo);
	if (count == 1) {
		return photos ? u"Send photo"_q : videos ? u"Send video"_q : u"Send file"_q;
	}
	return (photos ? u"Send %1 photos"_q : videos ? u"Send %1 videos"_q : u"Send %1 files"_q).arg(count);
}

int SendFilesBox::previewHeight() const {
	if (!_preview.isNull()) {
		const auto width = st::sendFilesWidth - st::sendFilesPadding.left() - st::sendFilesPadding.right();
		return _preview.size().scaled(width, st::sendFilesPreviewMax, Qt::KeepAspectRatio).height();
	}
	const auto lines = std::min(int(_files.size()), kListedFiles)
		+ ((int(_files.size()) > kListedFiles) ? 1 : 0);
	return lines * st::sendFilesRowHeight;
}

QRect SendFilesBox::panelRect() const {
	const auto &padding = st::sendFilesPadding;
	auto h = st::sendFilesTitleHeight
		+ previewHeight()
		+ padding.bottom()
		+ (_compress ? (_compress->heightNoMargins() + padding.bottom()) : 0)
		+ _caption->height()
		+ padding.bottom()
		+ _send->height()
		+ padding.bottom();
	const auto w = std::min(st::sendFilesWidth, width() - 2 * st::forwardMargin);
	h = std::min(h, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

void SendFilesBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto &padding = st::sendFilesPadding;
	const auto inner = panel.width() - padding.left() - padding.right();
	auto y = panel.y() + st::sendFilesTitleHeight + previewHeight() + padding.bottom();
	if (_compress) {
		_compress->resizeToNaturalWidth(inner);
		_compress->moveToLeft(panel.x() + padding.left(), y);
		y += _compress->heightNoMargins() + padding.bottom();
	}
	_caption->resizeToWidth(inner);
	_caption->moveToLeft(panel.x() + padding.left(), y);
	y += _caption->height() + padding.bottom();
	_send->moveToLeft(panel.right() + 1 - padding.right() - _send->width(), y);
	_cancel->moveToLeft(_send->x() - st::sendFilesButtonSkip - _cancel->width(), y);
	_schedule->moveToLeft(panel.x() + padding.left(), y);
}

void SendFilesBox::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::layerBg);
	const auto panel = panelRect();
	const auto &padding = st::sendFilesPadding;
	{
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::boxBg);
		p.drawRoundedRect(panel, st::forwardRadius, st::forwardRadius);
	}
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::sendFilesTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		title());

	const auto top = panel.y() + st::sendFilesTitleHeight;
	const auto inner = panel.width() - padding.left() - padding.right();
	if (!_preview.isNull()) {
		const auto size = _preview.size().scaled(inner, st::sendFilesPreviewMax, Qt::KeepAspectRatio);
		const auto rect = QRect(
			panel.x() + padding.left() + (inner - size.width()) / 2,
			top,
			size.width(),
			size.height());
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRoundedRect(rect, st::msgMediaRadius, st::msgMediaRadius);
		p.setClipPath(path);
		p.drawImage(rect, _preview);
		p.setClipping(false);
		return;
	}
	// A list of names, like tdesktop's file rows.
	auto y = top;
	const auto shown = std::min(int(_files.size()), kListedFiles);
	for (auto i = 0; i != shown; ++i) {
		const auto &file = _files[i];
		const auto size = st::sendFilesIconSize;
		const auto icon = QRect(panel.x() + padding.left(), y + (st::sendFilesRowHeight - size) / 2, size, size);
		{
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::msgInReplyBarColor);
			p.drawEllipse(icon);
		}
		auto ext = QFileInfo(file.displayName()).suffix().toUpper().left(4);
		p.setFont(st::msgFileIconFont);
		p.setPen(st::windowFgActive);
		p.drawText(icon, Qt::AlignCenter, ext.isEmpty() ? u"FILE"_q : ext);
		const auto left = icon.right() + 1 + 12;
		p.setFont(st::msgFileNameFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			left,
			y + (st::sendFilesRowHeight - st::msgFileNameFont->height) / 2 + st::msgFileNameFont->ascent,
			st::msgFileNameFont->elided(file.displayName(), panel.right() - padding.right() - left));
		y += st::sendFilesRowHeight;
	}
	if (int(_files.size()) > kListedFiles) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			panel.x() + padding.left(),
			y + (st::sendFilesRowHeight - st::normalFont->height) / 2 + st::normalFont->ascent,
			u"and %1 more"_q.arg(int(_files.size()) - kListedFiles));
	}
}

void SendFilesBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
	}
}

void SendFilesBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if (e->key() == Qt::Key_Enter || e->key() == Qt::Key_Return) {
		confirm();
	}
}

void SendFilesBox::confirm() {
	confirmAt(0);
}

void SendFilesBox::confirmAt(int64_t at) {
	_confirmed.fire({
		.caption = _caption->getLastText().trimmed(),
		.compress = !_compress || _compress->checked(),
		.scheduleAt = at,
	});
	close();
}

void SendFilesBox::close() {
	hide();
	deleteLater();
}

} // namespace History
