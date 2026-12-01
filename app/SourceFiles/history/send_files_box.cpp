// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/send_files_box.h"

#include "ui/box_chrome.h"
#include "ui/helpers.h"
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
#include <crl/crl.h>
#include <QtGui/QImageReader>
#include <QtGui/QtEvents>
#include <QtWidgets/QFileDialog>

namespace History {
namespace {

constexpr auto kMaxVisibleRows = 5;

QString FormatSize(qint64 bytes) {
	if (bytes < 1024) {
		return u"%1 B"_q.arg(bytes);
	} else if (bytes < 1024 * 1024) {
		return u"%1 KB"_q.arg(bytes / 1024., 0, 'f', 0);
	}
	return u"%1 MB"_q.arg(bytes / (1024. * 1024.), 0, 'f', 1);
}

QString FormatDuration(int secs) {
	if (secs <= 0) {
		return {};
	}
	return u"%1:%2"_q.arg(secs / 60).arg(secs % 60, 2, 10, QChar('0'));
}

QImage ReadScaledImage(const PendingFile &file, int maxW, int maxH) {
	if (!file.image.isNull()) {
		return file.image.scaled(maxW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	}
	auto reader = QImageReader(file.path);
	reader.setAutoTransform(true);
	const auto size = reader.size();
	if (size.isValid()) {
		reader.setScaledSize(size.scaled(maxW, maxH, Qt::KeepAspectRatio));
	}
	return reader.read();
}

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
, _schedule(this, rpl::single(u"Schedule"_q), st::defaultLightButton)
, _addMore(this, rpl::single(u"+ Add"_q), st::defaultLightButton) {
	setMouseTracking(true);
	loadPreviewsFrom(0);
	updateControls();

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
	_addMore->setClickedCallback([=] { addMoreFiles(); });

	setGeometry(parent->rect());
	show();
	raise();
	_caption->setFocus();
	auto cursor = _caption->textCursor();
	cursor.movePosition(QTextCursor::End);
	_caption->setTextCursor(cursor);
}

void SendFilesBox::loadPreviewsFrom(int startIndex) {
	const auto singleVisual = (_files.size() == 1)
		&& (_files.front().isImage() || _files.front().isVideo());
	const auto targetW = singleVisual ? (st::sendFilesWidth * 2) : (st::sendFilesIconSize * 2);
	const auto targetH = singleVisual ? (st::sendFilesPreviewMax * 2) : (st::sendFilesIconSize * 2);
	_previews.resize(_files.size());
	for (auto i = startIndex; i < int(_files.size()); ++i) {
		const auto &file = _files[i];
		if (!file.isImage() && !file.isVideo() && !file.isAudio()) {
			continue;
		}
		_previews[i].loading = true;
		const auto done = [=, path = file.path, key = file.image.cacheKey()](QImage frame, int duration) {
			if ((_files.size() == 1) != singleVisual && singleVisual) {
				return;
			}
			for (auto index = 0; index != int(_files.size()); ++index) {
				if (_files[index].path == path && _files[index].image.cacheKey() == key) {
					auto &preview = _previews[index];
					if (!frame.isNull() && (preview.thumb.isNull() || frame.width() >= preview.thumb.width())) {
						preview.thumb = frame;
					}
					preview.durationSecs = duration;
					preview.loading = false;
				}
			}
			resizeEvent(nullptr);
			update();
		};
		if (file.isImage()) {
			const auto guard = QPointer<SendFilesBox>(this);
			crl::async([=, file = file] {
				auto image = ReadScaledImage(file, targetW, targetH);
				crl::on_main([=, image = std::move(image)] {
					if (guard) {
						done(image, 0);
					}
				});
			});
		} else {
			ProbeMediaAsync(this, file.path, [=](QImage frame, int duration) {
				done(frame.isNull() ? QImage() : frame.scaled(targetW, targetH, Qt::KeepAspectRatio, Qt::SmoothTransformation), duration);
			});
		}
	}
}

void SendFilesBox::updateControls() {
	const auto visuals = ranges::count_if(_files, [](const PendingFile &f) {
		return f.isImage() || f.isVideo();
	});
	const auto audios = ranges::count_if(_files, &PendingFile::isAudio);
	const auto wasChecked = _compress ? _compress->checked() : true;
	const auto wasAudioAsFile = _audioAsFile && _audioAsFile->checked();
	_compress.destroy();
	_audioAsFile.destroy();
	if (visuals > 0) {
		const auto label = (visuals >= 2)
			? u"Group as album (compressed media)"_q
			: u"Send as compressed photo / video"_q;
		_compress.create(this, label, wasChecked);
		_compress->show();
		_compress->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
	}
	if (audios > 0) {
		_audioAsFile.create(this, u"Send audio as file"_q, wasAudioAsFile);
		_audioAsFile->show();
		_audioAsFile->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
	}
	_scroll = std::clamp(_scroll, 0, maxScroll());
}

void SendFilesBox::addMoreFiles() {
	const auto paths = QFileDialog::getOpenFileNames(this, u"Add Files"_q);
	auto extra = PendingFromPaths(paths);
	if (extra.empty()) {
		return;
	}
	const auto wasSingle = (_files.size() == 1);
	const auto start = int(_files.size());
	_files.insert(_files.end(), std::make_move_iterator(extra.begin()), std::make_move_iterator(extra.end()));
	loadPreviewsFrom(wasSingle ? 0 : start);
	updateControls();
	resizeEvent(nullptr);
	update();
}

void SendFilesBox::removeAt(int index) {
	if (index < 0 || index >= int(_files.size())) {
		return;
	}
	_files.erase(_files.begin() + index);
	if (_files.empty()) {
		close();
		return;
	}
	_previews.erase(_previews.begin() + index);
	if (_files.size() == 1) {
		loadPreviewsFrom(0);
	}
	updateControls();
	resizeEvent(nullptr);
	update();
}

void SendFilesBox::moveUp(int index) {
	if (index <= 0 || index >= int(_files.size())) {
		return;
	}
	std::swap(_files[index], _files[index - 1]);
	std::swap(_previews[index], _previews[index - 1]);
	update();
}

void SendFilesBox::moveDown(int index) {
	if (index < 0 || index + 1 >= int(_files.size())) {
		return;
	}
	std::swap(_files[index], _files[index + 1]);
	std::swap(_previews[index], _previews[index + 1]);
	update();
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
	const auto photos = ranges::count_if(_files, &PendingFile::isImage);
	const auto videos = ranges::count_if(_files, &PendingFile::isVideo);
	const auto audios = ranges::count_if(_files, &PendingFile::isAudio);
	if (count == 1) {
		if (asMedia && photos == 1) return u"Send photo"_q;
		if (asMedia && videos == 1) return u"Send video"_q;
		if (audios == 1 && (!_audioAsFile || !_audioAsFile->checked())) return u"Send audio"_q;
		return u"Send file"_q;
	}
	if (asMedia && photos == count) return u"Send %1 photos"_q.arg(count);
	if (asMedia && videos == count) return u"Send %1 videos"_q.arg(count);
	if (asMedia && photos + videos >= 2 && photos + videos == count) {
		return u"Send album (%1 items)"_q.arg(count);
	}
	return u"Send %1 files"_q.arg(count);
}

int SendFilesBox::maxPreviewHeight() const {
	const auto &padding = st::sendFilesPadding;
	const auto chrome = st::sendFilesTitleHeight
		+ padding.bottom()
		+ (_compress ? (_compress->heightNoMargins() + padding.bottom()) : 0)
		+ (_audioAsFile ? (_audioAsFile->heightNoMargins() + padding.bottom()) : 0)
		+ _caption->height()
		+ padding.bottom()
		+ _send->height()
		+ padding.bottom();
	const auto available = height() - 2 * st::forwardMargin - chrome;
	return std::clamp(available, 0, st::sendFilesPreviewMax);
}

int SendFilesBox::previewHeight() const {
	const auto cap = maxPreviewHeight();
	if (_files.size() == 1 && !_previews.empty() && !_previews.front().thumb.isNull()
		&& (_files.front().isImage() || _files.front().isVideo())) {
		const auto width = st::sendFilesWidth - st::sendFilesPadding.left() - st::sendFilesPadding.right();
		return std::min(_previews.front().thumb.size().scaled(width, cap, Qt::KeepAspectRatio).height(), cap);
	}
	const auto rows = std::min(int(_files.size()), kMaxVisibleRows);
	return std::min(rows * st::sendFilesRowHeight, cap);
}

int SendFilesBox::maxScroll() const {
	const auto singleThumb = (_files.size() == 1 && !_previews.empty() && !_previews.front().thumb.isNull()
		&& (_files.front().isImage() || _files.front().isVideo()));
	if (singleThumb) {
		return 0;
	}
	const auto total = int(_files.size()) * st::sendFilesRowHeight;
	return std::max(total - previewHeight(), 0);
}

QRect SendFilesBox::panelRect() const {
	const auto &padding = st::sendFilesPadding;
	auto h = st::sendFilesTitleHeight
		+ previewHeight()
		+ padding.bottom()
		+ (_compress ? (_compress->heightNoMargins() + padding.bottom()) : 0)
		+ (_audioAsFile ? (_audioAsFile->heightNoMargins() + padding.bottom()) : 0)
		+ _caption->height()
		+ padding.bottom()
		+ _send->height()
		+ padding.bottom();
	const auto w = std::min(st::sendFilesWidth, width() - 2 * st::forwardMargin);
	h = std::min(h, height() - 2 * st::forwardMargin);
	return QRect((width() - w) / 2, (height() - h) / 2, w, h);
}

QRect SendFilesBox::listRect() const {
	const auto panel = panelRect();
	const auto &padding = st::sendFilesPadding;
	return QRect(
		panel.x() + padding.left(),
		panel.y() + st::sendFilesTitleHeight,
		panel.width() - padding.left() - padding.right(),
		previewHeight());
}

QRect SendFilesBox::actionRect(int row, RowAction action) const {
	const auto area = listRect();
	const auto y = area.y() + row * st::sendFilesRowHeight - _scroll;
	const auto btnSize = 24;
	const auto cy = y + (st::sendFilesRowHeight - btnSize) / 2;
	const auto right = area.right() + 1;
	if (action == RowAction::Remove) {
		return QRect(right - btnSize, cy, btnSize, btnSize);
	}
	if (action == RowAction::MoveDown) {
		return QRect(right - btnSize * 2 - 4, cy, btnSize, btnSize);
	}
	if (action == RowAction::MoveUp) {
		return QRect(right - btnSize * 3 - 8, cy, btnSize, btnSize);
	}
	return {};
}

void SendFilesBox::resizeEvent(QResizeEvent *e) {
	const auto panel = panelRect();
	const auto &padding = st::sendFilesPadding;
	const auto inner = panel.width() - padding.left() - padding.right();
	_addMore->moveToLeft(
		panel.right() + 1 - padding.right() - _addMore->width(),
		panel.y() + (st::sendFilesTitleHeight - _addMore->height()) / 2);
	auto y = panel.y() + st::sendFilesTitleHeight + previewHeight() + padding.bottom();
	if (_compress) {
		_compress->resizeToNaturalWidth(inner);
		_compress->moveToLeft(panel.x() + padding.left(), y);
		y += _compress->heightNoMargins() + padding.bottom();
	}
	if (_audioAsFile) {
		_audioAsFile->resizeToNaturalWidth(inner);
		_audioAsFile->moveToLeft(panel.x() + padding.left(), y);
		y += _audioAsFile->heightNoMargins() + padding.bottom();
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
	const auto panel = panelRect();
	const auto &padding = st::sendFilesPadding;
	Ui::Telezap::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::sendFilesTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::sendFilesTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		st::forwardTitleFont->elided(title(), std::max(_addMore->x() - panel.x() - padding.left() - 8, 60)));

	const auto area = listRect();
	if (_files.size() == 1 && !_previews.empty() && !_previews.front().thumb.isNull()
		&& (_files.front().isImage() || _files.front().isVideo())) {
		const auto &thumb = _previews.front().thumb;
		const auto size = thumb.size().scaled(area.size(), Qt::KeepAspectRatio);
		const auto dest = QRect(
			area.x() + (area.width() - size.width()) / 2,
			area.y(),
			size.width(),
			size.height());
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRoundedRect(dest, st::msgMediaRadius, st::msgMediaRadius);
		p.setClipPath(path);
		p.drawImage(dest, thumb);
		if (_files.front().isVideo()) {
			const auto c = dest.center();
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 130));
			p.drawEllipse(c, 22, 22);
			p.setBrush(Qt::white);
			p.drawPolygon(QPolygon({
				QPoint(c.x() - 6, c.y() - 10),
				QPoint(c.x() + 10, c.y()),
				QPoint(c.x() - 6, c.y() + 10),
			}));
			const auto dur = FormatDuration(_previews.front().durationSecs);
			const auto info = dur.isEmpty() ? FormatSize(_files.front().byteSize()) : (dur + u" · "_q + FormatSize(_files.front().byteSize()));
			const auto w = st::msgDateFont->width(info) + 14;
			const auto h = st::msgDateFont->height + 6;
			const auto pill = QRect(dest.x() + 8, dest.y() + 8, w, h);
			p.setBrush(QColor(0, 0, 0, 130));
			p.drawRoundedRect(pill, h / 2., h / 2.);
			p.setFont(st::msgDateFont);
			p.setPen(Qt::white);
			p.drawText(pill, Qt::AlignCenter, info);
		}
		p.setClipping(false);
		return;
	}

	p.save();
	p.setClipRect(area);
	for (auto i = 0; i != int(_files.size()); ++i) {
		const auto y = area.y() + i * st::sendFilesRowHeight - _scroll;
		if (y + st::sendFilesRowHeight <= area.y() || y >= area.bottom() + 1) {
			continue;
		}
		const auto rowRect = QRect(area.x(), y, area.width(), st::sendFilesRowHeight);
		const auto hover = _hover.value(i);
		if (hover > 0.) {
			auto bg = st::windowBgOver->c;
			bg.setAlphaF(bg.alphaF() * hover);
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawRoundedRect(rowRect, 6, 6);
		}
		_ripple.paint(p, i, rowRect.x(), rowRect.y(), width());

		const auto size = st::sendFilesIconSize;
		const auto icon = QRect(area.x() + 4, y + (st::sendFilesRowHeight - size) / 2, size, size);
		if (i < int(_previews.size()) && !_previews[i].thumb.isNull()) {
			auto hq = PainterHighQualityEnabler(p);
			auto clip = QPainterPath();
			clip.addRoundedRect(icon, 6, 6);
			p.save();
			p.setClipPath(clip);
			p.drawImage(icon, _previews[i].thumb, Ui::Telezap::CoverSourceRect(_previews[i].thumb.size(), icon.size()));
			p.restore();
		} else {
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(st::msgInReplyBarColor);
			p.drawEllipse(icon);
			auto ext = QFileInfo(_files[i].displayName()).suffix().toUpper().left(4);
			p.setFont(st::msgFileIconFont);
			p.setPen(st::windowFgActive);
			p.drawText(icon, Qt::AlignCenter, ext.isEmpty() ? u"FILE"_q : ext);
		}

		const auto actionsLeft = (hover > 0. || _overRow == i)
			? (actionRect(i, (_files.size() > 1) ? RowAction::MoveUp : RowAction::Remove).x() - 8)
			: (area.right() + 1);
		const auto textLeft = icon.right() + 1 + 10;
		const auto textWidth = std::max(actionsLeft - textLeft, 20);
		p.setFont(st::msgFileNameFont);
		p.setPen(st::windowBoldFg);
		p.drawText(
			textLeft,
			y + 6 + st::msgFileNameFont->ascent,
			st::msgFileNameFont->elided(_files[i].displayName(), textWidth));
		auto sub = FormatSize(_files[i].byteSize());
		if (_previews[i].loading) {
			sub += u" · Loading preview"_q;
		} else if (_previews[i].durationSecs > 0) {
			sub += u" · "_q + FormatDuration(_previews[i].durationSecs);
		}
		p.setFont(st::msgFileInfoFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			textLeft,
			y + 6 + st::msgFileNameFont->height + 2 + st::msgFileInfoFont->ascent,
			st::msgFileInfoFont->elided(sub, textWidth));

		if (hover > 0. || _overRow == i) {
			const auto drawBtn = [&](RowAction act, const QString &glyph, bool enabled) {
				if (!enabled) {
					return;
				}
				const auto r = actionRect(i, act);
				const auto active = (_overRow == i && _overAction == act);
				p.setPen(Qt::NoPen);
				p.setBrush(active ? st::windowBgActive : st::windowBgRipple);
				auto hq = PainterHighQualityEnabler(p);
				p.drawEllipse(r);
				p.setFont(st::semiboldFont);
				p.setPen(active ? st::windowFgActive : st::windowSubTextFg);
				p.drawText(r, Qt::AlignCenter, glyph);
			};
			if (_files.size() > 1) {
				drawBtn(RowAction::MoveUp, u"\u25B2"_q, i > 0);
				drawBtn(RowAction::MoveDown, u"\u25BC"_q, i + 1 < int(_files.size()));
			}
			drawBtn(RowAction::Remove, u"\u00D7"_q, true);
		}
	}
	p.restore();
}

void SendFilesBox::mouseMoveEvent(QMouseEvent *e) {
	const auto area = listRect();
	auto row = -1;
	auto action = RowAction::None;
	if (_files.size() > 1 || (_files.size() == 1 && !_files.front().isImage() && !_files.front().isVideo())) {
		if (area.contains(e->pos())) {
			const auto idx = (e->pos().y() - area.y() + _scroll) / st::sendFilesRowHeight;
			if (idx >= 0 && idx < int(_files.size())) {
				row = idx;
				for (const auto candidate : { RowAction::Remove, RowAction::MoveDown, RowAction::MoveUp }) {
					if ((candidate == RowAction::MoveUp && (idx == 0 || _files.size() <= 1))
						|| (candidate == RowAction::MoveDown && (idx + 1 >= int(_files.size()) || _files.size() <= 1))) {
						continue;
					}
					if (actionRect(idx, candidate).contains(e->pos())) {
						action = candidate;
						break;
					}
				}
			}
		}
	}
	if (_overRow != row || _overAction != action) {
		_overRow = row;
		_overAction = action;
		_hover.setOver((row >= 0) ? std::optional(row) : std::nullopt, [=] { update(); });
		setCursor((action != RowAction::None) ? style::cur_pointer : style::cur_default);
		update();
	}
}

void SendFilesBox::leaveEventHook(QEvent *e) {
	_overRow = -1;
	_overAction = RowAction::None;
	_hover.clear([=] { update(); });
	setCursor(style::cur_default);
}

void SendFilesBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
		return;
	}
	if (e->button() == Qt::LeftButton && _overRow >= 0) {
		_pressedRow = _overRow;
		_pressedAction = _overAction;
		const auto area = listRect();
		const auto rowRect = QRect(area.x(), area.y() + _overRow * st::sendFilesRowHeight - _scroll, area.width(), st::sendFilesRowHeight);
		_ripple.start(_overRow, rowRect.size(), e->pos() - rowRect.topLeft(), [=] { update(); });
	}
}

void SendFilesBox::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto row = std::exchange(_pressedRow, -1);
	const auto action = std::exchange(_pressedAction, RowAction::None);
	if (e->button() != Qt::LeftButton || row < 0 || row != _overRow || action != _overAction) {
		return;
	}
	if (action == RowAction::Remove) {
		removeAt(row);
	} else if (action == RowAction::MoveUp) {
		moveUp(row);
	} else if (action == RowAction::MoveDown) {
		moveDown(row);
	}
}

void SendFilesBox::wheelEvent(QWheelEvent *e) {
	const auto top = maxScroll();
	if (top <= 0) {
		return;
	}
	_scroll = std::clamp(_scroll - e->angleDelta().y() / 2, 0, top);
	update();
}

void SendFilesBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Escape) {
		close();
	} else if ((e->key() == Qt::Key_Enter || e->key() == Qt::Key_Return) && _caption->hasFocus()) {
		confirm();
	}
}

void SendFilesBox::confirm() {
	confirmAt(0);
}

void SendFilesBox::confirmAt(int64_t at) {
	for (auto &file : _files) {
		file.audioAsFile = _audioAsFile && _audioAsFile->checked() && file.isAudio();
	}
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
