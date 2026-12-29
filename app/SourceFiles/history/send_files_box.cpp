// SPDX-License-Identifier: GPL-3.0-or-later
#include "history/send_files_box.h"

#include "history/auto_capitalize.h"
#include "history/draft_highlighter.h"
#include "settings/settings_preferences.h"
#include <QtGui/QGuiApplication>
#include <QtGui/QInputMethod>
#include "media/audio_output.h"

#include "ui/box_button.h"
#include "ui/box_chrome.h"
#include "ui/helpers.h"
#include "history/schedule_box.h"
#include "ui/qt_object_factory.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QFileInfo>
#include <QtCore/QUrl>
#include <crl/crl.h>
#include <QtGui/QImageReader>
#include <QtGui/QtEvents>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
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
	const QString &caption,
	const std::vector<QString> &names)
: RpWidget(parent)
, _files(std::move(files))
, _caption(
	this,
	st::sendFilesCaption,
	Ui::InputField::Mode::MultiLine,
	rpl::single(u"Add a caption…"_q))
, _send(Ui::Whatagram::MakeBoxButton(this, u"Send"_q, Ui::Whatagram::BoxButton::Main))
, _cancel(Ui::Whatagram::MakeBoxButton(this, u"Cancel"_q))
, _schedule(Ui::Whatagram::MakeBoxButton(this, u"Schedule"_q))
, _addMore(Ui::Whatagram::MakeBoxButton(this, u"+ Add"_q))
, _close(this, st::infoBoxClose) {
	_close->setAccessibleName(u"Close"_q);
	_close->setClickedCallback([=] { close(); });
	setMouseTracking(true);
	loadPreviewsFrom(0);
	updateControls();

	_caption->setSubmitSettings(Ui::InputField::SubmitSettings::Enter);
	Ui::Whatagram::LimitToLines(_caption.get(), st::sendFilesCaption, 4);
	_caption->setText(caption);
	// D4: captions capitalize like the composer (after setText, which is
	// never capitalized).
	new AutoCapitalizer(
		_caption->rawTextEdit(),
		[] { return Window::CapitalizeFirstLetter(); },
		[] { return QGuiApplication::inputMethod()->locale(); });
	SetupDraftHighlighter(_caption.get(), [=] { return names; });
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
	Ui::Whatagram::KeepAtEnd(_caption.get());
}

SendFilesBox::~SendFilesBox() {
	stopVideoPreview();
}

void SendFilesBox::loadPreviewsFrom(int startIndex) {
	const auto singleVisual = (_files.size() == 1)
		&& (_files.front().isImage() || _files.front().isVideo());
	// Large enough for a tile: the list of files can turn into tiles.
	const auto targetW = singleVisual ? (st::sendFilesWidth * 2) : st::sendFilesWidth;
	const auto targetH = singleVisual ? (st::sendFilesPreviewMax * 2) : st::sendFilesWidth;
	_previews.resize(_files.size());
	for (auto i = startIndex; i < int(_files.size()); ++i) {
		const auto &file = _files[i];
		if (!file.isImage() && !file.isVideo() && !file.isAudio()) {
			continue;
		}
		_previews[i].loading = true;
		const auto done = crl::guard(this, [=, path = file.path, key = file.image.cacheKey()](QImage frame, int duration) {
			for (auto index = 0; index != int(_files.size()); ++index) {
				if (_files[index].path == path && _files[index].image.cacheKey() == key) {
					auto &preview = _previews[index];
					if (!frame.isNull() && (preview.thumb.isNull() || frame.width() >= preview.thumb.width())) {
						preview.thumb = frame;
					}
					if (duration > 0) {
						preview.durationSecs = duration;
					}
					preview.loading = false;
				}
			}
			resizeEvent(nullptr);
			update();
		});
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
	const auto wasViewOnce = _viewOnce && _viewOnce->checked();
	const auto wasHd = _hd && _hd->checked();
	_hd.destroy();
	_compress.destroy();
	_audioAsFile.destroy();
	_viewOnce.destroy();
	if (visuals > 0) {
		const auto label = (visuals >= 2)
			? u"Group as album (compressed media)"_q
			: u"Send as compressed photo / video"_q;
		_compress.create(this, label, wasChecked);
		_compress->show();
		_compress->checkedChanges() | rpl::on_next([=] {
			// Tiles or a list, of different heights.
			_scroll = std::clamp(_scroll, 0, maxScroll());
			resizeEvent(nullptr);
			update();
		}, lifetime());
	}
	// WhatsApp's HD: photos sent larger and sharper (videos go as they are).
	const auto photos = ranges::count_if(_files, &PendingFile::isImage);
	if (photos > 0) {
		_hd.create(this, u"HD quality"_q, wasHd);
		_hd->show();
		_hd->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
		if (_compress) {
			_hd->setDisabled(!_compress->checked());
			_compress->checkedChanges() | rpl::on_next([=](bool media) {
				_hd->setDisabled(!media);
			}, _hd->lifetime());
		}
	}
	// WhatsApp's view once: one photo or video, sent as media.
	if (_files.size() == 1 && visuals == 1) {
		_viewOnce.create(this, u"View once (the recipient can open it once)"_q, wasViewOnce);
		_viewOnce->show();
		_viewOnce->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
		if (_compress) {
			_viewOnce->setDisabled(!_compress->checked());
			_compress->checkedChanges() | rpl::on_next([=](bool media) {
				_viewOnce->setDisabled(!media);
				if (!media) {
					_viewOnce->setChecked(false);
				}
			}, _viewOnce->lifetime());
		}
	}
	if (audios > 0) {
		_audioAsFile.create(this, u"Send audio as file"_q, wasAudioAsFile);
		_audioAsFile->show();
		_audioAsFile->checkedChanges() | rpl::on_next([=] { update(); }, lifetime());
	}
	_scroll = std::clamp(_scroll, 0, maxScroll());
}

void SendFilesBox::addMoreFiles() {
	const auto paths = QFileDialog::getOpenFileNames(this, u"Add files"_q);
	auto extra = PendingFromPaths(paths);
	if (extra.empty()) {
		return;
	}
	stopVideoPreview();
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
	stopVideoPreview();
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
		+ padding.top()
		+ padding.bottom()
		+ (_compress ? (_compress->heightNoMargins() + padding.bottom()) : 0)
		+ (_audioAsFile ? (_audioAsFile->heightNoMargins() + padding.bottom()) : 0)
		+ (_viewOnce ? (_viewOnce->heightNoMargins() + padding.bottom()) : 0)
		+ (_hd ? (_hd->heightNoMargins() + padding.bottom()) : 0)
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
		const auto width = std::min(st::sendFilesWidth, this->width() - 2 * st::forwardMargin)
			- st::sendFilesPadding.left()
			- st::sendFilesPadding.right();
		return std::min(_previews.front().thumb.size().scaled(width, cap, Qt::KeepAspectRatio).height(), cap);
	}
	if (gridShown()) {
		return std::min(contentHeight(), cap);
	}
	const auto rows = std::min(int(_files.size()), kMaxVisibleRows);
	return std::min(rows * st::sendFilesRowHeight, cap);
}

bool SendFilesBox::gridShown() const {
	return (_files.size() > 1)
		&& _compress
		&& _compress->checked()
		&& ranges::all_of(_files, [](const PendingFile &file) {
			return file.isImage() || file.isVideo();
		});
}

int SendFilesBox::gridColumns() const {
	return std::min(int(_files.size()), 3);
}

int SendFilesBox::gridTile() const {
	const auto &padding = st::sendFilesPadding;
	const auto panel = std::min(st::sendFilesWidth, width() - 2 * st::forwardMargin);
	const auto inner = panel - padding.left() - padding.right();
	const auto columns = gridColumns();
	return std::max((inner - (columns - 1) * st::sendFilesTileSkip) / columns, 1);
}

int SendFilesBox::contentHeight() const {
	const auto count = int(_files.size());
	if (!gridShown()) {
		return count * st::sendFilesRowHeight;
	}
	const auto columns = gridColumns();
	const auto rows = (count + columns - 1) / columns;
	return rows * gridTile() + (rows - 1) * st::sendFilesTileSkip;
}

QRect SendFilesBox::itemRect(int index) const {
	const auto area = listRect();
	if (!gridShown()) {
		return QRect(
			area.x(),
			area.y() + index * st::sendFilesRowHeight - _scroll,
			area.width(),
			st::sendFilesRowHeight);
	}
	const auto tile = gridTile();
	const auto step = tile + st::sendFilesTileSkip;
	const auto columns = gridColumns();
	return QRect(
		area.x() + (index % columns) * step,
		area.y() + (index / columns) * step - _scroll,
		tile,
		tile);
}

int SendFilesBox::maxScroll() const {
	const auto singleThumb = (_files.size() == 1 && !_previews.empty() && !_previews.front().thumb.isNull()
		&& (_files.front().isImage() || _files.front().isVideo()));
	if (singleThumb) {
		return 0;
	}
	return std::max(contentHeight() - previewHeight(), 0);
}

QRect SendFilesBox::panelRect() const {
	const auto &padding = st::sendFilesPadding;
	auto h = st::sendFilesTitleHeight
		+ padding.top()
		+ previewHeight()
		+ padding.bottom()
		+ (_compress ? (_compress->heightNoMargins() + padding.bottom()) : 0)
		+ (_audioAsFile ? (_audioAsFile->heightNoMargins() + padding.bottom()) : 0)
		+ (_viewOnce ? (_viewOnce->heightNoMargins() + padding.bottom()) : 0)
		+ (_hd ? (_hd->heightNoMargins() + padding.bottom()) : 0)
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
		panel.y() + st::sendFilesTitleHeight + padding.top(),
		panel.width() - padding.left() - padding.right(),
		previewHeight());
}

QRect SendFilesBox::actionRect(int row, RowAction action) const {
	const auto item = itemRect(row);
	const auto btnSize = st::sendFilesTileAction;
	if (gridShown()) {
		// Remove in the corner; back and forward at the bottom.
		const auto inset = 6;
		const auto bottom = item.y() + item.height() - inset - btnSize;
		switch (action) {
		case RowAction::Remove:
			return QRect(item.x() + item.width() - inset - btnSize, item.y() + inset, btnSize, btnSize);
		case RowAction::MoveUp:
			return QRect(item.x() + inset, bottom, btnSize, btnSize);
		case RowAction::MoveDown:
			return QRect(item.x() + item.width() - inset - btnSize, bottom, btnSize, btnSize);
		case RowAction::None: break;
		}
		return {};
	}
	const auto cy = item.y() + (item.height() - btnSize) / 2;
	const auto right = item.x() + item.width();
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
	_close->moveToLeft(
		panel.right() + 1 - _close->width(),
		panel.y() + (st::sendFilesTitleHeight - _close->height()) / 2);
	_addMore->moveToLeft(
		panel.right() + 1 - _close->width() - _addMore->width(),
		panel.y() + (st::sendFilesTitleHeight - _addMore->height()) / 2);
	auto y = panel.y() + st::sendFilesTitleHeight + padding.top() + previewHeight() + padding.bottom();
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
	if (_hd) {
		_hd->resizeToNaturalWidth(inner);
		_hd->moveToLeft(panel.x() + padding.left(), y);
		y += _hd->heightNoMargins() + padding.bottom();
	}
	if (_viewOnce) {
		_viewOnce->resizeToNaturalWidth(inner);
		_viewOnce->moveToLeft(panel.x() + padding.left(), y);
		y += _viewOnce->heightNoMargins() + padding.bottom();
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
	Ui::Whatagram::PaintBoxSurface(p, rect(), panel, st::forwardRadius, st::sendFilesTitleHeight);
	p.setFont(st::forwardTitleFont);
	p.setPen(st::boxTitleFg);
	p.drawText(
		panel.x() + padding.left(),
		panel.y() + (st::sendFilesTitleHeight - st::forwardTitleFont->height) / 2 + st::forwardTitleFont->ascent,
		st::forwardTitleFont->elided(title(), std::max(_addMore->x() - panel.x() - padding.left() - 8, 60)));

	const auto area = listRect();
	if (_files.size() == 1 && !_previews.empty() && !_previews.front().thumb.isNull()
		&& (_files.front().isImage() || _files.front().isVideo())) {
		const auto dest = singleVideoDestRect();
		const auto &frame = (_files.front().isVideo() && !_videoFrame.isNull())
			? _videoFrame
			: _previews.front().thumb;
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRoundedRect(dest, st::msgMediaRadius, st::msgMediaRadius);
		p.setClipPath(path);
		p.drawImage(dest, frame);
		if (_files.front().isVideo()) {
			const auto ctrlBg = st::mediaviewControlBg->c;
			const auto ctrlFg = st::mediaviewControlFg->c;
			if (!_videoPlaying) {
				const auto c = dest.center();
				p.setPen(Qt::NoPen);
				p.setBrush(ctrlBg);
				p.drawEllipse(c, 22, 22);
				p.setBrush(ctrlFg);
				p.drawPolygon(QPolygon({
					QPoint(c.x() - 6, c.y() - 10),
					QPoint(c.x() + 10, c.y()),
					QPoint(c.x() - 6, c.y() + 10),
				}));
			}
			const auto durSecs = (_videoDurationMs > 0)
				? int(_videoDurationMs / 1000)
				: _previews.front().durationSecs;
			const auto dur = FormatDuration(durSecs);
			const auto info = dur.isEmpty()
				? FormatSize(_files.front().byteSize())
				: (dur + u" · "_q + FormatSize(_files.front().byteSize()));
			const auto w = st::msgDateFont->width(info) + 14;
			const auto h = st::msgDateFont->height + 6;
			const auto pill = QRect(dest.x() + 8, dest.y() + 8, w, h);
			p.setPen(Qt::NoPen);
			p.setBrush(ctrlBg);
			p.drawRoundedRect(pill, h / 2., h / 2.);
			p.setFont(st::msgDateFont);
			p.setPen(ctrlFg);
			p.drawText(pill, Qt::AlignCenter, info);

			if (dest.height() >= 76 && dest.width() >= 180) {
				const auto barH = 34;
				const auto bar = QRect(dest.x(), dest.bottom() + 1 - barH, dest.width(), barH);
				p.setPen(Qt::NoPen);
				p.setBrush(ctrlBg);
				p.drawRect(bar);

				const auto playRc = videoPlayButtonRect();
				p.setPen(Qt::NoPen);
				if (_overVideoPlay) {
					auto hoverBg = ctrlFg;
					hoverBg.setAlpha(45);
					p.setBrush(hoverBg);
					p.drawEllipse(playRc);
				}
				p.setBrush(ctrlFg);
				if (_videoPlaying) {
					const auto cx = playRc.center().x();
					const auto cy = playRc.center().y();
					p.drawRoundedRect(QRect(cx - 5, cy - 6, 3, 12), 1, 1);
					p.drawRoundedRect(QRect(cx + 2, cy - 6, 3, 12), 1, 1);
				} else {
					const auto c = playRc.center();
					p.drawPolygon(QPolygon({
						QPoint(c.x() - 4, c.y() - 6),
						QPoint(c.x() + 6, c.y()),
						QPoint(c.x() - 4, c.y() + 6),
					}));
				}

				const auto muteRc = videoMuteButtonRect();
				if (_overVideoMute) {
					auto hoverBg = ctrlFg;
					hoverBg.setAlpha(45);
					p.setBrush(hoverBg);
					p.drawEllipse(muteRc);
				}
				p.setPen(QPen(ctrlFg, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
				p.setBrush(ctrlFg);
				const auto mc = muteRc.center();
				p.drawPolygon(QPolygon({
					QPoint(mc.x() - 6, mc.y() - 2),
					QPoint(mc.x() - 3, mc.y() - 2),
					QPoint(mc.x() + 1, mc.y() - 5),
					QPoint(mc.x() + 1, mc.y() + 5),
					QPoint(mc.x() - 3, mc.y() + 2),
					QPoint(mc.x() - 6, mc.y() + 2),
				}));
				p.setBrush(Qt::NoBrush);
				if (_videoMuted) {
					p.drawLine(mc.x() + 3, mc.y() - 3, mc.x() + 7, mc.y() + 3);
					p.drawLine(mc.x() + 7, mc.y() - 3, mc.x() + 3, mc.y() + 3);
				} else {
					p.drawArc(mc.x() + 1, mc.y() - 4, 5, 8, -50 * 16, 100 * 16);
				}

				const auto seekRc = videoSeekBarRect();
				const auto trackY = seekRc.center().y();
				auto trackBg = ctrlFg;
				trackBg.setAlpha(85);
				p.setPen(Qt::NoPen);
				p.setBrush(trackBg);
				p.drawRoundedRect(QRect(seekRc.x(), trackY - 2, seekRc.width(), 4), 2, 2);
				const auto totalMs = (_videoDurationMs > 0)
					? _videoDurationMs
					: qint64(_previews.front().durationSecs) * 1000;
				const auto ratio = (totalMs > 0)
					? std::clamp(double(_videoPositionMs) / double(totalMs), 0.0, 1.0)
					: 0.0;
				const auto fillW = int(std::round(seekRc.width() * ratio));
				p.setBrush(ctrlFg);
				if (fillW > 0) {
					p.drawRoundedRect(QRect(seekRc.x(), trackY - 2, fillW, 4), 2, 2);
				}
				p.drawEllipse(QPoint(seekRc.x() + fillW, trackY), _overVideoSeek || _seekingVideo ? 5 : 4, _overVideoSeek || _seekingVideo ? 5 : 4);
			}
		}
		p.setClipping(false);
		return;
	}

	p.save();
	p.setClipRect(area);
	if (gridShown()) {
		paintGrid(p, area);
		p.restore();
		return;
	}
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
			p.drawImage(icon, _previews[i].thumb, Ui::Whatagram::CoverSourceRect(_previews[i].thumb.size(), icon.size()));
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
			paintActions(p, i);
		}
	}
	p.restore();
}

void SendFilesBox::paintActions(QPainter &p, int index) {
	const auto grid = gridShown();
	const auto count = int(_files.size());
	const auto draw = [&](RowAction action, const QString &glyph) {
		const auto r = actionRect(index, action);
		const auto active = (_overRow == index && _overAction == action);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(active
			? st::windowBgActive->c
			: grid
			? st::mediaviewControlBg->c
			: st::windowBgRipple->c);
		p.drawEllipse(r);
		p.setFont(st::semiboldFont);
		p.setPen(active
			? st::windowFgActive->c
			: grid
			? st::mediaviewControlFg->c
			: st::windowSubTextFg->c);
		p.drawText(r, Qt::AlignCenter, glyph);
	};
	if (index > 0) {
		draw(RowAction::MoveUp, grid ? u"\u2039"_q : u"\u25B2"_q);
	}
	if (index + 1 < count) {
		draw(RowAction::MoveDown, grid ? u"\u203A"_q : u"\u25BC"_q);
	}
	draw(RowAction::Remove, u"\u00D7"_q);
}

void SendFilesBox::paintGrid(QPainter &p, const QRect &area) {
	for (auto i = 0; i != int(_files.size()); ++i) {
		const auto tile = itemRect(i);
		if (!tile.intersects(area)) {
			continue;
		}
		const auto &preview = _previews[i];
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		path.addRoundedRect(tile, st::msgMediaRadius, st::msgMediaRadius);
		p.fillPath(path, st::windowBgOver);
		if (!preview.thumb.isNull()) {
			p.save();
			p.setClipPath(path, Qt::IntersectClip);
			p.drawImage(tile, preview.thumb, Ui::Whatagram::CoverSourceRect(preview.thumb.size(), tile.size()));
			p.restore();
		} else {
			p.setFont(st::msgFileInfoFont);
			p.setPen(st::windowSubTextFg);
			p.drawText(
				tile.adjusted(8, 0, -8, 0),
				Qt::AlignCenter,
				st::msgFileInfoFont->elided(
					preview.loading ? u"Loading…"_q : _files[i].displayName(),
					tile.width() - 16));
		}
		if (_files[i].isVideo()) {
			// Its length, or just what it is until that is known.
			const auto duration = FormatDuration(preview.durationSecs);
			const auto text = duration.isEmpty() ? u"Video"_q : duration;
			const auto pill = QRect(
				tile.x() + 6,
				tile.y() + 6,
				st::msgDateFont->width(text) + 12,
				st::msgDateFont->height + 4);
			p.setPen(Qt::NoPen);
			p.setBrush(st::mediaviewControlBg);
			p.drawRoundedRect(pill, pill.height() / 2., pill.height() / 2.);
			p.setFont(st::msgDateFont);
			p.setPen(st::mediaviewControlFg);
			p.drawText(pill, Qt::AlignCenter, text);
		}
		if (_overRow == i) {
			paintActions(p, i);
		}
	}
}

void SendFilesBox::mouseMoveEvent(QMouseEvent *e) {
	if (_seekingVideo) {
		seekVideoAt(e->pos().x());
		return;
	}
	if (isSingleVideoPreview()) {
		const auto dest = singleVideoDestRect();
		const auto overPlay = videoPlayButtonRect().contains(e->pos())
			|| (dest.contains(e->pos()) && !_videoPlaying && !videoMuteButtonRect().contains(e->pos()) && !videoSeekBarRect().contains(e->pos()));
		const auto overMute = videoMuteButtonRect().contains(e->pos());
		const auto overSeek = videoSeekBarRect().contains(e->pos());
		if (_overVideoPlay != overPlay || _overVideoMute != overMute || _overVideoSeek != overSeek) {
			_overVideoPlay = overPlay;
			_overVideoMute = overMute;
			_overVideoSeek = overSeek;
			setCursor((overPlay || overMute || overSeek) ? style::cur_pointer : style::cur_default);
			update();
		}
		return;
	}
	const auto area = listRect();
	auto row = -1;
	auto action = RowAction::None;
	if (_files.size() > 1 || (_files.size() == 1 && !_files.front().isImage() && !_files.front().isVideo())) {
		if (area.contains(e->pos())) {
			auto idx = 0;
			while (idx != int(_files.size()) && !itemRect(idx).contains(e->pos())) {
				++idx;
			}
			if (idx < int(_files.size())) {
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
	_overVideoPlay = false;
	_overVideoMute = false;
	_overVideoSeek = false;
	_hover.clear([=] { update(); });
	setCursor(style::cur_default);
}

void SendFilesBox::mousePressEvent(QMouseEvent *e) {
	if (!panelRect().contains(e->pos())) {
		close();
		return;
	}
	if (e->button() == Qt::LeftButton && isSingleVideoPreview()) {
		if (videoMuteButtonRect().contains(e->pos())) {
			toggleVideoMute();
			return;
		}
		if (videoSeekBarRect().contains(e->pos())) {
			_seekingVideo = true;
			seekVideoAt(e->pos().x());
			return;
		}
		if (singleVideoDestRect().contains(e->pos())) {
			toggleVideoPlayback();
			return;
		}
	}
	if (e->button() == Qt::LeftButton && _overRow >= 0) {
		_pressedRow = _overRow;
		_pressedAction = _overAction;
		if (!gridShown()) {
			const auto rowRect = itemRect(_overRow);
			_ripple.start(_overRow, rowRect.size(), e->pos() - rowRect.topLeft(), [=] { update(); });
		}
	}
}

void SendFilesBox::mouseReleaseEvent(QMouseEvent *e) {
	if (_seekingVideo) {
		_seekingVideo = false;
		update();
		return;
	}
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
		file.hd = _hd && _hd->checked() && file.isImage();
	}
	_confirmed.fire({
		.caption = _caption->getLastText().trimmed(),
		.compress = !_compress || _compress->checked(),
		.scheduleAt = at,
		// Scheduled sends are plain (as on the phone).
		.viewOnce = !at && _viewOnce && _viewOnce->checked() && (!_compress || _compress->checked()),
	});
	close();
}

void SendFilesBox::close() {
	stopVideoPreview();
	hide();
	deleteLater();
}

bool SendFilesBox::isSingleVideoPreview() const {
	return _files.size() == 1
		&& !_previews.empty()
		&& !_previews.front().thumb.isNull()
		&& _files.front().isVideo();
}

QRect SendFilesBox::singleVideoDestRect() const {
	const auto area = listRect();
	if (_previews.empty() || _previews.front().thumb.isNull()) {
		return area;
	}
	const auto size = _previews.front().thumb.size().scaled(area.size(), Qt::KeepAspectRatio);
	return QRect(
		area.x() + (area.width() - size.width()) / 2,
		area.y(),
		size.width(),
		size.height());
}

QRect SendFilesBox::videoPlayButtonRect() const {
	const auto dest = singleVideoDestRect();
	return QRect(dest.x() + 8, dest.bottom() + 1 - 30, 26, 26);
}

QRect SendFilesBox::videoMuteButtonRect() const {
	const auto dest = singleVideoDestRect();
	return QRect(dest.right() + 1 - 34, dest.bottom() + 1 - 30, 26, 26);
}

QRect SendFilesBox::videoSeekBarRect() const {
	const auto playRc = videoPlayButtonRect();
	const auto muteRc = videoMuteButtonRect();
	const auto left = playRc.right() + 9;
	const auto right = muteRc.left() - 8;
	return QRect(left, playRc.y(), std::max(right - left, 0), playRc.height());
}

void SendFilesBox::toggleVideoPlayback() {
	if (!isSingleVideoPreview() || _files.front().path.isEmpty()) {
		return;
	}
	if (!_videoPlayer) {
		_videoSink = new QVideoSink(this);
		_videoAudio = new QAudioOutput(this);
		Media::ApplyOutputDevice(_videoAudio);
		_videoAudio->setMuted(_videoMuted);
		_videoPlayer = new QMediaPlayer(this);
		_videoPlayer->setAudioOutput(_videoAudio);
		_videoPlayer->setVideoSink(_videoSink);
		connect(_videoSink, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
			if (!frame.isValid()) {
				return;
			}
			const auto img = frame.toImage();
			if (!img.isNull()) {
				_videoFrame = img;
				update();
			}
		});
		connect(_videoPlayer, &QMediaPlayer::positionChanged, this, [this](qint64 pos) {
			_videoPositionMs = pos;
			update();
		});
		connect(_videoPlayer, &QMediaPlayer::durationChanged, this, [this](qint64 dur) {
			_videoDurationMs = dur;
			update();
		});
		connect(_videoPlayer, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState state) {
			_videoPlaying = (state == QMediaPlayer::PlayingState);
			update();
		});
		_videoPlayer->setSource(QUrl::fromLocalFile(_files.front().path));
		_videoPlayer->play();
		return;
	}
	if (_videoPlaying) {
		_videoPlayer->pause();
	} else {
		_videoPlayer->play();
	}
}

void SendFilesBox::toggleVideoMute() {
	_videoMuted = !_videoMuted;
	if (_videoAudio) {
		_videoAudio->setMuted(_videoMuted);
	}
	update();
}

void SendFilesBox::seekVideoAt(int x) {
	if (!_videoPlayer) {
		toggleVideoPlayback();
		if (!_videoPlayer) {
			return;
		}
	}
	const auto seekRc = videoSeekBarRect();
	if (seekRc.width() <= 0) {
		return;
	}
	const auto ratio = std::clamp(double(x - seekRc.x()) / double(seekRc.width()), 0.0, 1.0);
	const auto totalMs = (_videoDurationMs > 0)
		? _videoDurationMs
		: qint64(_previews.front().durationSecs) * 1000;
	if (totalMs > 0) {
		_videoPlayer->setPosition(qint64(ratio * double(totalMs)));
	}
}

void SendFilesBox::stopVideoPreview() {
	if (_videoPlayer) {
		_videoPlayer->stop();
		_videoPlayer->setVideoSink(nullptr);
		_videoPlayer->setAudioOutput(nullptr);
		_videoPlayer->deleteLater();
		_videoPlayer = nullptr;
	}
	if (_videoSink) {
		_videoSink->deleteLater();
		_videoSink = nullptr;
	}
	if (_videoAudio) {
		_videoAudio->deleteLater();
		_videoAudio = nullptr;
	}
	_videoFrame = QImage();
	_videoPlaying = false;
	_videoPositionMs = 0;
	_videoDurationMs = 0;
	_seekingVideo = false;
}

} // namespace History
