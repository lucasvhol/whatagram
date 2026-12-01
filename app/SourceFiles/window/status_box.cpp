// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_box.h"

#include "core/application.h"
#include "window/confirm_box.h"
#include "window/forward_box.h"
#include "window/settings_box.h"
#include "history/send_files.h"
#include "window/feedback.h"
#include "ui/fade.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/qt_object_factory.h"
#include "styles/style_telezap.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QMimeData>
#include <QtCore/QSettings>
#include <QtGui/QtEvents>
#include <QtCore/QMimeDatabase>
#include <QtCore/QRegularExpression>
#include <QtGui/QDesktopServices>
#include <QtGui/QShortcut>
#include <QtGui/QPainterPath>
#include <array>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoSink>
#include <QtMultimedia/QVideoFrame>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <cmath>

namespace Window {
namespace {

constexpr auto kMaxVisible = 7;
constexpr auto kStatusChat = "status@broadcast";
constexpr auto kShowTime = crl::time(5000); // a photo or a short text
constexpr auto kTextTimePerChar = crl::time(40); // longer texts stay longer

[[nodiscard]] QSettings Settings() {
	return QSettings(Core::DataDir() + u"/settings.ini"_q, QSettings::IniFormat);
}

QString StatusChat() {
	return QString::fromLatin1(kStatusChat);
}

std::vector<StatusAuthor> CollectStatusAuthors(not_null<Bridge::Core*> core, bool showMuted) {
	auto rows = std::vector<StatusAuthor>{ { .name = u"My status"_q, .mine = true } };
	const auto muted = core->statusMuted();
	for (const auto &status : core->activeStatuses()) {
		auto i = status.fromMe ? rows.begin() : ranges::find(rows, status.sender, &StatusAuthor::sender);
		if (i == rows.end()) {
			auto name = core->chatTitle(status.sender);
			if (name.isEmpty()) {
				name = status.senderName.isEmpty() ? Ui::Telezap::FallbackTitle(status.sender) : status.senderName;
			}
			rows.push_back({ .sender = status.sender, .name = name });
			i = rows.end() - 1;
		}
		const auto unseen = !status.fromMe && !StatusViewer::Seen(status.id);
		i->segments.push_back(unseen);
		i->unseen += unseen ? 1 : 0;
		++i->count;
		i->newest = std::max(i->newest, status.ts);
	}
	std::sort(rows.begin() + 1, rows.end(), [](const auto &a, const auto &b) {
		return std::pair(a.unseen > 0, a.newest) > std::pair(b.unseen > 0, b.newest);
	});
	const auto split = std::stable_partition(rows.begin() + 1, rows.end(), [&](const StatusAuthor &row) {
		return !muted.contains(row.sender);
	});
	if (split != rows.end()) {
		const auto index = split - rows.begin();
		if (!showMuted) {
			rows.erase(split, rows.end());
		}
		rows.insert(rows.begin() + index, StatusAuthor{ .name = u"Muted updates"_q, .mutedHeader = true });
	}
	rows.insert(rows.begin() + 1, StatusAuthor{ .name = u"Add status"_q, .add = true });
	return rows;
}

QFont StatusFont(int font) {
	auto result = st::normalFont->f;
	switch (font) {
	case 2: result.setFamily(u"Segoe Script"_q); break;
	case 6:
	case 9: result.setBold(true); break;
	case 7:
	case 8: result.setFamily(u"Georgia"_q); break;
	case 10: result.setFamily(u"Consolas"_q); result.setBold(true); break;
	default: break;
	}
	return result;
}

void PaintAuthor(QPainter &p, not_null<Bridge::Core*> core, const StatusAuthor &row, int x, int y, int size) {
	const auto jid = row.mine ? core->myJid() : row.sender;
	const auto bounds = QRect(x, y, size, size);
	if (row.add || row.mutedHeader) {
		p.setFont(st::semiboldFont);
		p.setPen(st::windowActiveTextFg);
		p.drawText(bounds, Qt::AlignCenter, row.add ? u"+"_q : u"▾"_q);
	} else if (const auto image = QImage::fromData(core->pictureBytes(jid)); !image.isNull()) {
		auto path = QPainterPath();
		path.addEllipse(bounds);
		p.save();
		p.setClipPath(path);
		p.drawImage(bounds, image, Ui::Telezap::CoverSourceRect(image.size(), bounds.size()));
		p.restore();
	} else {
		Ui::Telezap::PaintInitialsUserpic(p, x, y, size, jid, row.name);
	}
	PaintStatusRing(p, QRectF(bounds).adjusted(-2.5, -2.5, 2.5, 2.5), row.segments);
}

class StatusComposerBox final : public LayerPanel {
public:
	StatusComposerBox(QWidget *parent, not_null<Bridge::Core*> core)
	: LayerPanel(parent, u"New Status"_q)
	, _core(core)
	, _field(this, st::groupDescriptionField, Ui::InputField::Mode::MultiLine, rpl::single(u"Write a status…"_q))
	, _mediaBtn(this, rpl::single(u"Add Photo / Video / Audio"_q), st::defaultBoxButton)
	, _post(this, rpl::single(u"Post Status"_q), st::defaultBoxButton)
	, _cancel(this, rpl::single(u"Cancel"_q), st::defaultBoxButton) {
		setMouseTracking(true);
		setAcceptDrops(true);
		_field->setMaxLength(700);
		_field->changes() | rpl::on_next([=] {
			refreshState();
			update();
		}, lifetime());
		_field->heightChanges() | rpl::on_next([=] { relayout(); }, lifetime());
		_mediaBtn->setClickedCallback([=] {
			if (_media) {
				clearMedia();
			} else {
				chooseMedia();
			}
		});
		_post->setClickedCallback([=] { submit(); });
		_cancel->setClickedCallback([=] { close(); });
		connect(&_privacyTimer, &QTimer::timeout, this, [=] {
			const auto p = _core->statusPrivacy();
			if (p != _privacy) {
				_privacy = p;
				refreshState();
				update();
			}
		});
		_privacyTimer.start(800);
		_privacy = _core->statusPrivacy();
		refreshState();
		relayout();
		show();
		raise();
		Ui::Telezap::FadeInLayer(this);
		_field->setFocus();
	}

protected:
	void dragEnterEvent(QDragEnterEvent *e) override {
		if (e->mimeData()->hasUrls()) {
			e->acceptProposedAction();
		}
	}

	void dropEvent(QDropEvent *e) override {
		for (const auto &url : e->mimeData()->urls()) {
			if (url.isLocalFile()) {
				loadMediaPath(url.toLocalFile());
				break;
			}
		}
	}

	void mouseMoveEvent(QMouseEvent *e) override {
		const auto over = hitTarget(e->pos());
		if (over != _over) {
			_over = over;
			setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
			update();
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		if (e->button() != Qt::LeftButton) {
			return;
		}
		if (const auto hit = hitTarget(e->pos()); hit >= 0) {
			if (hit < int(kColors.size())) {
				_color = hit;
				update();
			} else if (hit < int(kColors.size() + kFonts.size())) {
				_font = hit - int(kColors.size());
				update();
			} else if (hit == kClearMediaHit) {
				clearMedia();
			}
			return;
		}
		LayerPanel::mousePressEvent(e);
	}

	void keyPressEvent(QKeyEvent *e) override {
		if ((e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter)
			&& (e->modifiers() & Qt::ControlModifier)) {
			submit();
			return;
		}
		LayerPanel::keyPressEvent(e);
	}

private:
	static constexpr auto kColors = std::array<uint32_t, 6>{
		0xff17694e, 0xff1c6092, 0xff633c86, 0xff933e53, 0xff635039, 0xff283546,
	};
	static constexpr auto kFonts = std::array{ 0, 6, 2, 10 };
	static constexpr auto kClearMediaHit = 1000;

	[[nodiscard]] bool isTextMode() const { return !_media.has_value(); }
	[[nodiscard]] bool canCaption() const {
		return isTextMode() || (_media->kind == Bridge::Kind::Image || _media->kind == Bridge::Kind::Video);
	}

	void refreshState() {
		const auto ready = !_privacy.isEmpty()
			&& !_preparing
			&& (_media || !_field->getLastText().trimmed().isEmpty());
		_post->setDisabled(!ready);
		_field->setVisible(canCaption());
		_mediaBtn->setText(rpl::single(_media ? u"Remove Media"_q : u"Add Media…"_q));
	}

	void clearMedia() {
		_media.reset();
		_thumb = {};
		_mediaError.clear();
		refreshState();
		relayout();
	}

	void chooseMedia() {
		const auto path = QFileDialog::getOpenFileName(
			this,
			u"Choose status media"_q,
			{},
			u"Media (*.jpg *.jpeg *.png *.webp *.bmp *.mp4 *.mov *.webm *.mkv *.avi *.mp3 *.m4a *.aac *.ogg *.opus *.wav *.flac)"_q);
		if (!path.isEmpty()) {
			loadMediaPath(path);
		}
	}

	void loadMediaPath(const QString &path) {
		_preparing = true;
		_mediaError.clear();
		_mediaBtn->setDisabled(true);
		refreshState();
		update();
		History::PrepareBatchAsync(this, History::PendingFromPaths({ path }), true, [=](auto items, auto errors) {
			_preparing = false;
			_mediaBtn->setDisabled(false);
			if (items.empty() || items.front().kind == Bridge::Kind::Document) {
				_mediaError = errors.isEmpty() ? u"Choose a photo, video, or audio file."_q : errors.front();
			} else {
				_media = std::move(items.front());
				_thumb = QImage::fromData(_media->thumbnail);
			}
			refreshState();
			relayout();
		});
	}

	void submit() {
		if (_privacy.isEmpty() || _preparing) {
			return;
		}
		const auto text = canCaption() ? _field->getLastText().trimmed() : QString();
		if (!_media && text.isEmpty()) {
			_field->showError();
			return;
		}
		_core->publishStatus(text, kColors[_color], kFonts[_font], _media ? &*_media : nullptr);
		ShowFeedbackToast(parentWidget(), u"Posting status…"_q);
		close();
	}

	int layoutContent(int left, int top, int width) override {
		auto y = top;
		// Audience pill.
		_audienceRect = QRect(left, y, width, 28);
		y += 36;
		// Live canvas preview card.
		_canvasRect = QRect(left, y, width, 152);
		y += _canvasRect.height() + 12;
		// Swatches and font selector row (text mode).
		_swatchesTop = y;
		if (isTextMode()) {
			y += 34;
		}
		if (canCaption()) {
			_field->resizeToWidth(width);
			_field->moveToLeft(left, y);
			y += _field->height() + 14;
		} else {
			y += 8;
		}
		const auto right = left + width + st::forwardPadding.right();
		_mediaBtn->moveToLeft(left - st::forwardPadding.left() + 10, y);
		_post->moveToLeft(right - 10 - _post->width(), y);
		_cancel->moveToLeft(_post->x() - _cancel->width(), y);
		y += _post->height() + 10;
		return y - top;
	}

	[[nodiscard]] QRect swatchRect(int index) const {
		return QRect(_canvasRect.x() + index * 32, _swatchesTop + 2, 24, 24);
	}
	[[nodiscard]] QRect fontChipRect(int index) const {
		const auto w = 44;
		const auto total = int(kFonts.size()) * (w + 4) - 4;
		const auto startX = _canvasRect.right() + 1 - total;
		return QRect(startX + index * (w + 4), _swatchesTop + 1, w, 26);
	}
	[[nodiscard]] QRect clearMediaRect() const {
		return QRect(_canvasRect.right() - 28, _canvasRect.y() + 8, 22, 22);
	}

	[[nodiscard]] int hitTarget(QPoint pos) const {
		if (_media && clearMediaRect().contains(pos)) {
			return kClearMediaHit;
		}
		if (isTextMode()) {
			for (auto i = 0; i != int(kColors.size()); ++i) {
				if (swatchRect(i).marginsAdded({ 2, 2, 2, 2 }).contains(pos)) {
					return i;
				}
			}
			for (auto i = 0; i != int(kFonts.size()); ++i) {
				if (fontChipRect(i).contains(pos)) {
					return int(kColors.size()) + i;
				}
			}
		}
		return -1;
	}

	void paintContent(QPainter &p, QRect panel) override {
		auto hq = PainterHighQualityEnabler(p);
		// Audience pill.
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		p.drawRoundedRect(_audienceRect, 8, 8);
		p.setFont(st::normalFont);
		p.setPen(_privacy.isEmpty() ? st::attentionButtonFg : st::windowSubTextFg);
		const auto audienceText = _privacy.isEmpty()
			? u"Open Status privacy on your phone to sync your audience."_q
			: u"Audience: "_q + _privacy;
		p.drawText(
			_audienceRect.adjusted(10, 0, -10, 0),
			Qt::AlignVCenter | Qt::AlignLeft,
			st::normalFont->elided(audienceText, std::max(_audienceRect.width() - 20, 0)));

		// Live canvas card.
		auto clip = QPainterPath();
		clip.addRoundedRect(_canvasRect, 12, 12);
		p.save();
		p.setClipPath(clip);
		if (isTextMode()) {
			const auto base = QColor::fromRgba(kColors[_color]);
			auto grad = QLinearGradient(_canvasRect.topLeft(), _canvasRect.bottomRight());
			grad.setColorAt(0., base.lighter(115));
			grad.setColorAt(1., base.darker(115));
			p.fillRect(_canvasRect, grad);
			const auto previewText = _field->getLastText().trimmed();
			auto font = StatusFont(kFonts[_font]);
			font.setPixelSize(previewText.size() > 80 ? 15 : 20);
			p.setFont(font);
			p.setPen(previewText.isEmpty() ? QColor(255, 255, 255, 130) : QColor(255, 255, 255));
			p.drawText(
				_canvasRect.adjusted(18, 14, -18, -14),
				Qt::AlignCenter | Qt::TextWordWrap,
				previewText.isEmpty() ? u"Type a status or drop media here"_q : previewText);
		} else {
			p.fillRect(_canvasRect, QColor(0x14, 0x1a, 0x20));
			if (!_thumb.isNull()) {
				p.drawImage(_canvasRect, _thumb, Ui::Telezap::CoverSourceRect(_thumb.size(), _canvasRect.size()));
			} else {
				p.setFont(st::semiboldFont);
				p.setPen(Qt::white);
				p.drawText(_canvasRect.adjusted(16, 0, -16, 0), Qt::AlignCenter | Qt::TextWordWrap,
					_preparing ? u"Preparing media…"_q : _media->fileName);
			}
		}
		p.restore();
		if (_media) {
			const auto clr = clearMediaRect();
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(0, 0, 0, 150));
			p.drawEllipse(clr);
			p.setPen(QPen(Qt::white, 1.8, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(clr.center() + QPoint(-4, -4), clr.center() + QPoint(4, 4));
			p.drawLine(clr.center() + QPoint(-4, 4), clr.center() + QPoint(4, -4));
		}
		if (!_mediaError.isEmpty()) {
			p.setFont(st::normalFont);
			p.setPen(st::attentionButtonFg);
			p.drawText(_canvasRect.adjusted(12, 0, -12, -8), Qt::AlignHCenter | Qt::AlignBottom, _mediaError);
		}
		if (isTextMode()) {
			// Swatches.
			for (auto i = 0; i != int(kColors.size()); ++i) {
				const auto r = swatchRect(i);
				p.setPen(Qt::NoPen);
				p.setBrush(QColor::fromRgba(kColors[i]));
				p.drawEllipse(r);
				if (i == _color) {
					p.setPen(QPen(Qt::white, 2.));
					p.setBrush(Qt::NoBrush);
					p.drawEllipse(r.adjusted(2, 2, -2, -2));
				}
			}
			// Font chips.
			static constexpr auto kFontNames = std::array{ "Aa", "Bold", "Script", "Mono" };
			for (auto i = 0; i != int(kFonts.size()); ++i) {
				const auto r = fontChipRect(i);
				const auto active = (i == _font);
				p.setPen(Qt::NoPen);
				p.setBrush(active ? st::windowActiveTextFg : st::windowBgOver);
				p.drawRoundedRect(r, 7, 7);
				auto f = StatusFont(kFonts[i]);
				f.setPixelSize(11);
				p.setFont(f);
				p.setPen(active ? st::windowFgActive : st::windowBoldFg);
				p.drawText(r, Qt::AlignCenter, QString::fromLatin1(kFontNames[i]));
			}
		}
	}

	const not_null<Bridge::Core*> _core;
	object_ptr<Ui::InputField> _field;
	object_ptr<Ui::RoundButton> _mediaBtn;
	object_ptr<Ui::RoundButton> _post;
	object_ptr<Ui::RoundButton> _cancel;
	std::optional<Bridge::Core::OutgoingMedia> _media;
	QImage _thumb;
	QString _mediaError;
	QString _privacy;
	QTimer _privacyTimer;
	QRect _audienceRect;
	QRect _canvasRect;
	int _swatchesTop = 0;
	int _color = 0;
	int _font = 0;
	int _over = -1;
	bool _preparing = false;
};

void ShowStatusComposer(QWidget *parent, not_null<Bridge::Core*> core) {
	Ui::CreateChild<StatusComposerBox>(parent, core);
}

[[nodiscard]] QString Ago(int64_t ts) {
	const auto minutes = (QDateTime::currentSecsSinceEpoch() - ts) / 60;
	if (minutes < 1) {
		return u"just now"_q;
	} else if (minutes < 60) {
		return u"%1 min ago"_q.arg(minutes);
	}
	return QLocale().toString(QDateTime::fromSecsSinceEpoch(ts).time(), QLocale::ShortFormat);
}

// WhatsApp's text statuses come on a colored background.
[[nodiscard]] QColor TextBackground(const QString &id) {
	static const QColor colors[] = {
		QColor(0x54, 0x6E, 0x7A), QColor(0x8E, 0x24, 0xAA), QColor(0x00, 0x89, 0x7B),
		QColor(0xC6, 0x28, 0x28), QColor(0x30, 0x3F, 0x9F), QColor(0xEF, 0x6C, 0x00),
		QColor(0x2E, 0x7D, 0x32), QColor(0xAD, 0x14, 0x57),
	};
	return colors[qHash(id) % (sizeof(colors) / sizeof(colors[0]))];
}

} // namespace

bool HasUnseenStatuses(not_null<Bridge::Core*> core) {
	const auto muted = core->statusMuted();
	return ranges::any_of(core->activeStatuses(), [&](const Bridge::Message &status) {
		return !status.fromMe && !muted.contains(status.sender) && !StatusViewer::Seen(status.id);
	});
}

std::map<QString, std::vector<bool>> StatusRings(not_null<Bridge::Core*> core) {
	auto result = std::map<QString, std::vector<bool>>();
	for (const auto &status : core->activeStatuses()) {
		if (!status.fromMe) {
			result[status.sender].push_back(!StatusViewer::Seen(status.id));
		}
	}
	return result;
}

void PaintStatusRing(QPainter &p, QRectF rect, const std::vector<bool> &unseen) {
	if (unseen.empty()) {
		return;
	}
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setBrush(Qt::NoBrush);
	const auto slot = 5760. / unseen.size();
	const auto gap = std::min(70., slot * .18);
	for (auto i = 0; i != int(unseen.size()); ++i) {
		p.setPen(QPen(unseen[i] ? st::windowActiveTextFg->c : st::windowSubTextFg->c, 2.));
		if (unseen.size() == 1) {
			p.drawEllipse(rect);
		} else {
			p.drawArc(rect, int(1440 - (i + 1) * slot + gap / 2), std::max(int(slot - gap), 1));
		}
	}
	p.restore();
}

StatusBox::StatusBox(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Status"_q)
, _core(core)
, _done(this, rpl::single(u"Close"_q), st::defaultBoxButton) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_core->statusSeenChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->chatsChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &) { update(); }, lifetime());
	_done->setClickedCallback([=] { close(); });
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &changed) {
		if (changed.chat == QString::fromLatin1(kStatusChat)) {
			refresh();
			relayout();
			update();
		}
	}, lifetime());
	refresh();
	relayout();
	show();
	raise();
	Ui::Telezap::FadeInLayer(this);
	setFocus();
}

void StatusBox::refresh() {
	_rows = CollectStatusAuthors(_core, _showMuted);
	_selected = std::min(_selected, int(_rows.size()) - 1);
	_hover.clear();
	_ripple.reset();
	_pressed = -1;
	relayout();
	update();
}

int StatusBox::visibleRows() const {
	return std::min(int(_rows.size()), kMaxVisible);
}

int StatusBox::layoutContent(int left, int top, int width) {
	_listTop = top;
	const auto maxScroll = std::max(int(_rows.size()) - kMaxVisible, 0);
	_scroll = std::clamp(_scroll, 0, maxScroll);
	auto y = top;
	y += std::max(visibleRows(), 2) * st::forwardRowHeight;
	y += 22;
	const auto right = left + width + st::forwardPadding.right();
	_done->moveToLeft(right - 10 - _done->width(), y);
	y += _done->height() + 10;
	return y - top;
}

int StatusBox::rowAt(QPoint point) const {
	const auto panel = panelRect();
	if (point.x() < panel.x() || point.x() > panel.right() || point.y() < _listTop) {
		return -1;
	}
	const auto index = (point.y() - _listTop) / st::forwardRowHeight;
	return (index < visibleRows()) ? (index + _scroll) : -1;
}

void StatusBox::paintContent(QPainter &p, QRect panel) {
	const auto h = st::forwardRowHeight;
	const auto left = panel.x() + st::forwardPadding.left();
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(panel.x(), _listTop, panel.width(), 2 * h),
			Qt::AlignCenter,
			u"No status updates in the last 24 hours."_q);
		return;
	}
	p.save();
	p.setClipRect(panel.x(), _listTop, panel.width(), visibleRows() * h);
	for (auto i = _scroll; i < std::min(int(_rows.size()), _scroll + kMaxVisible); ++i) {
		const auto &row = _rows[i];
		const auto top = _listTop + (i - _scroll) * h;
		if (const auto over = _selected == i ? 1. : _hover.value(i); over > 0.) {
			p.fillRect(panel.x(), top, panel.width(), h, anim::color(st::boxBg, st::windowBgOver, over));
		}
		_ripple.paint(p, i, panel.x(), top, width());
		const auto size = st::forwardPhotoSize;
		const auto photoTop = top + (h - size) / 2;
		PaintAuthor(p, _core, row, left, photoTop, size);
		const auto textLeft = left + size + st::forwardPhotoSkip;
		const auto available = panel.right() - st::forwardPadding.right() - textLeft;
		p.setFont(st::semiboldFont);
		p.setPen(st::windowBoldFg);
		p.drawText(textLeft, top + h / 2 - st::semiboldFont->height + st::semiboldFont->ascent,
			st::semiboldFont->elided(row.name, available));
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		const auto info = !row.count ? QString() : (row.count == 1 ? u"1 update"_q : u"%1 updates"_q.arg(row.count))
			+ u" · "_q + Ago(row.newest);
		p.drawText(textLeft, top + h / 2 + st::normalFont->ascent, st::normalFont->elided(info, available));
	}
	p.restore();
	if (int(_rows.size()) > kMaxVisible) {
		const auto areaH = visibleRows() * h;
		const auto barH = std::max(24, areaH * kMaxVisible / int(_rows.size()));
		const auto maxS = int(_rows.size()) - kMaxVisible;
		const auto barY = _listTop + (maxS > 0 ? (_scroll * (areaH - barH) / maxS) : 0);
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::scrollBarBg);
		p.drawRoundedRect(QRect(panel.right() - 6, barY + 2, 4, barH - 4), 2, 2);
	}
}

void StatusBox::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	}
}

void StatusBox::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void StatusBox::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto index = rowAt(e->pos());
	if (index >= 0) {
		_pressed = index;
		const auto panel = panelRect();
		const auto top = _listTop + (index - _scroll) * st::forwardRowHeight;
		_ripple.start(
			index,
			QSize(panel.width(), st::forwardRowHeight),
			e->pos() - QPoint(panel.x(), top),
			[=] { update(); });
		return;
	}
	LayerPanel::mousePressEvent(e);
}

void StatusBox::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == rowAt(e->pos())) {
		activate(pressed);
	}
}

void StatusBox::activate(int index) {
	if (index < 0 || index >= int(_rows.size())) {
		return;
	}
	const auto row = _rows[index];
	if (row.mutedHeader) {
		_showMuted = !_showMuted;
		refresh();
	} else if (row.add || (row.mine && !row.count)) {
		ShowStatusComposer(parentWidget(), _core);
	} else {
		Ui::CreateChild<StatusViewer>(parentWidget(), _core, row.sender);
	}
}

void StatusBox::wheelEvent(QWheelEvent *e) {
	const auto maxScroll = std::max(int(_rows.size()) - kMaxVisible, 0);
	const auto next = std::clamp(_scroll + (e->angleDelta().y() > 0 ? -1 : 1), 0, maxScroll);
	if (next != _scroll) {
		_scroll = next;
		update();
	}
}

void StatusBox::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
		activate(std::max(_selected, 0));
	} else if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) {
		const auto maxScroll = std::max(int(_rows.size()) - kMaxVisible, 0);
		_selected = std::clamp(_selected + (e->key() == Qt::Key_Up ? -1 : 1), 0, int(_rows.size()) - 1);
		_scroll = std::clamp(_scroll, std::min(std::max(_selected - kMaxVisible + 1, 0), maxScroll), std::min(_selected, maxScroll));
		update();
	} else {
		LayerPanel::keyPressEvent(e);
	}
}

StatusList::StatusList(QWidget *parent, not_null<Bridge::Core*> core)
: RpWidget(parent)
, _core(core) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	_core->statusSeenChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->chatsChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &) { update(); }, lifetime());
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &changed) {
		if (changed.chat == QString::fromLatin1(kStatusChat)) {
			refresh();
		}
	}, lifetime());
	refresh();
}

void StatusList::refresh() {
	_rows = CollectStatusAuthors(_core, _showMuted);
	_selected = std::min(_selected, int(_rows.size()) - 1);
	_hover.clear();
	_ripple.reset();
	_pressed = -1;
	_scroll = std::clamp(_scroll, 0, maxScroll());
	update();
}

int StatusList::rowAt(QPoint point) const {
	const auto index = (point.y() + _scroll) / st::dialogsRowHeight;
	return (point.y() >= 0 && index < int(_rows.size())) ? index : -1;
}

void StatusList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.fillRect(rect(), st::dialogsBg);
	const auto h = st::dialogsRowHeight;
	if (_rows.empty()) {
		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(rect().marginsRemoved({ 20, 0, 20, 0 }), Qt::AlignCenter | Qt::TextWordWrap, u"No status updates in the last 24 hours."_q);
		return;
	}
	const auto left = st::dialogsPadding.left();
	for (auto i = 0; i != int(_rows.size()); ++i) {
		const auto top = i * h - _scroll;
		if (top + h <= 0 || top >= height()) {
			continue;
		}
		const auto &row = _rows[i];
		if (const auto over = _selected == i ? 1. : _hover.value(i); over > 0.) {
			p.fillRect(0, top, width(), h, anim::color(st::dialogsBg, st::dialogsBgOver, over));
		}
		const auto rippleColor = st::dialogsRippleBg->c;
		_ripple.paint(p, i, 0, top, width(), &rippleColor);
		const auto size = st::dialogsPhotoSize;
		const auto photoTop = top + (h - size) / 2;
		PaintAuthor(p, _core, row, left, photoTop, size);
		const auto textLeft = left + size + st::dialogsPadding.left();
		const auto available = width() - textLeft - st::dialogsPadding.left();
		p.setFont(st::semiboldFont);
		p.setPen(st::dialogsNameFg);
		p.drawText(textLeft, top + h / 2 - st::semiboldFont->height + st::semiboldFont->ascent,
			st::semiboldFont->elided(row.name, available));
		p.setFont(st::normalFont);
		p.setPen(st::dialogsTextFg);
		const auto info = !row.count ? QString() : (row.count == 1 ? u"1 update"_q : u"%1 updates"_q.arg(row.count))
			+ u" \u00B7 "_q + Ago(row.newest);
		p.drawText(textLeft, top + h / 2 + st::normalFont->ascent, st::normalFont->elided(info, available));
	}
	if (const auto maxS = maxScroll(); maxS > 0 && height() > 24) {
		const auto total = int(_rows.size()) * h;
		const auto barH = std::max(24, height() * height() / std::max(total, 1));
		const auto barY = _scroll * (height() - barH) / maxS;
		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(st::scrollBarBg);
		p.drawRoundedRect(QRect(width() - 7, barY + 3, 4, barH - 6), 2, 2);
	}
}

void StatusList::mouseMoveEvent(QMouseEvent *e) {
	const auto over = rowAt(e->pos());
	const auto key = (over >= 0) ? std::optional{ over } : std::nullopt;
	if (_hover.current() != key) {
		_hover.setOver(key, [=] { update(); });
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
	}
}

void StatusList::leaveEventHook(QEvent *e) {
	_hover.clear([=] { update(); });
}

void StatusList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto index = rowAt(e->pos()); index >= 0) {
		_pressed = index;
		const auto h = st::dialogsRowHeight;
		const auto top = index * h - _scroll;
		_ripple.start(index, QSize(width(), h), e->pos() - QPoint(0, top), [=] { update(); });
	}
}

void StatusList::mouseReleaseEvent(QMouseEvent *e) {
	_ripple.stop();
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == rowAt(e->pos())) {
		activate(pressed);
	}
}

void StatusList::activate(int index) {
	if (index < 0 || index >= int(_rows.size())) {
		return;
	}
	const auto row = _rows[index];
	if (row.mutedHeader) {
		_showMuted = !_showMuted;
		refresh();
	} else if (row.add || (row.mine && !row.count)) {
		ShowStatusComposer(window(), _core);
	} else {
		Ui::CreateChild<StatusViewer>(window(), _core, row.sender);
	}
}

int StatusList::maxScroll() const {
	return std::max(int(_rows.size()) * st::dialogsRowHeight - height(), 0);
}

void StatusList::wheelEvent(QWheelEvent *e) {
	const auto next = std::clamp(_scroll - e->angleDelta().y() / 2, 0, maxScroll());
	if (next != _scroll) {
		_scroll = next;
		update();
	}
}

void StatusList::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	_scroll = std::clamp(_scroll, 0, maxScroll());
}

void StatusList::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
		activate(std::max(_selected, 0));
	} else if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) {
		_selected = std::clamp(_selected + (e->key() == Qt::Key_Up ? -1 : 1), 0, int(_rows.size()) - 1);
		const auto top = _selected * st::dialogsRowHeight;
		_scroll = std::clamp(_scroll, std::clamp(top + st::dialogsRowHeight - height(), 0, maxScroll()), std::min(top, maxScroll()));
		update();
	} else if (e->key() == Qt::Key_Escape) {
		clearFocus();
	} else {
		RpWidget::keyPressEvent(e);
	}
}


StatusViewer::StatusViewer(QWidget *parent, not_null<Bridge::Core*> core, const QString &sender)
: RpWidget(parent)
, _core(core) {
	setFocusPolicy(Qt::StrongFocus);
	setGeometry(parent->rect());
	parent->installEventFilter(this);
	_menu = new QPushButton(u"\u22EF"_q, this);
	_mute = new QPushButton(u"Mute"_q, this);
	_retry = new QPushButton(u"Retry"_q, this);
	_react = new QPushButton(u"\u263A"_q, this);
	_send = new QPushButton(u"\u27A4"_q, this);
	_viewers = new QPushButton(this);
	_reply = new QLineEdit(this);
	_reply->setPlaceholderText(u"Reply to status…"_q);
	_reply->installEventFilter(this);
	const auto buttonStyle = uR"(
		QPushButton { color: white; background: rgba(255, 255, 255, 28); border: 1px solid rgba(255, 255, 255, 36); border-radius: 17px; font-weight: 600; padding: 0 12px; }
		QPushButton:hover, QPushButton:focus { background: rgba(255, 255, 255, 48); }
		QPushButton:pressed { background: rgba(255, 255, 255, 68); }
	)"_q;
	for (const auto button : { _menu, _mute, _retry, _react, _send, _viewers }) {
		button->setStyleSheet(buttonStyle);
		button->setCursor(Qt::PointingHandCursor);
	}
	_send->setStyleSheet(uR"(
		QPushButton { color: white; background: %1; border: 0; border-radius: 17px; font-weight: 700; }
		QPushButton:hover { background: %2; }
	)"_q.arg(st::activeButtonBg->c.name(), st::activeButtonBgOver->c.name()));
	_reply->setStyleSheet(uR"(
		QLineEdit { color: white; background: rgba(25, 35, 40, 225); border: 1px solid rgba(255, 255, 255, 42); border-radius: 17px; padding: 0 14px; }
		QLineEdit:focus { border-color: %1; }
	)"_q.arg(st::windowActiveTextFg->c.name()));
	_text = new QLabel(this);
	_text->setAlignment(Qt::AlignCenter);
	_text->setTextFormat(Qt::RichText);
	_text->setWordWrap(true);
	_text->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
	connect(_text, &QLabel::linkActivated, this, [](const QString &url) { QDesktopServices::openUrl(QUrl(url)); });
	const auto exit = new QShortcut(QKeySequence(Qt::Key_Escape), this);
	exit->setContext(Qt::WidgetWithChildrenShortcut);
	connect(exit, &QShortcut::activated, this, [=] { close(); });
	connect(_menu, &QPushButton::clicked, this, [=] { showMenu(); });
	connect(_mute, &QPushButton::clicked, this, [=] {
		if (_audio) {
			_audio->setMuted(!_audio->isMuted());
			_mute->setText(_audio->isMuted() ? u"Unmute"_q : u"Mute"_q);
		}
	});
	connect(_retry, &QPushButton::clicked, this, [=] { showAt(_index); });
	const auto send = [=] {
		if (_index < int(_items.size()) && !_reply->text().trimmed().isEmpty()) {
			_core->replyStatus(_items[_index].id, _reply->text());
			_reply->clear();
			setFocus();
		}
	};
	connect(_send, &QPushButton::clicked, this, send);
	connect(_reply, &QLineEdit::returnPressed, this, send);
	connect(_react, &QPushButton::clicked, this, [=] {
		_popupMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
		const auto id = _items[_index].id;
		for (const auto &emoji : { u"👍"_q, u"❤️"_q, u"😂"_q, u"😮"_q, u"😢"_q, u"🙏"_q }) {
			_popupMenu->addAction(emoji, [=] { _core->reactStatus(id, emoji); });
		}
		_popup = true;
		updatePause();
		_popupMenu->setDestroyedCallback(crl::guard(this, [=] { _popup = false; updatePause(); }));
		_popupMenu->popup(_react->mapToGlobal(QPoint(0, -10)));
	});
	connect(_viewers, &QPushButton::clicked, this, [=] { showViewers(); });
	_timer.setSingleShot(true);
	connect(&_timer, &QTimer::timeout, this, [=] { next(); });
	_tick.setInterval(33);
	connect(&_tick, &QTimer::timeout, this, [=] { update(); });
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &event) {
		if (event.chat == StatusChat() && _index < int(_items.size())
			&& (event.ids.isEmpty() || event.ids.contains(_items[_index].id))) {
			refreshCurrent();
		}
	}, lifetime());
	_core->mediaProgress() | rpl::on_next([=](const Bridge::MediaProgress &event) {
		if (event.chat != StatusChat() || _index >= int(_items.size()) || event.id != _items[_index].id || !_loading) {
			return;
		}
		if (event.done < 0) {
			failed();
		} else {
			_downloadProgress = event.total > 0 ? double(event.done) / event.total : 0.;
			update();
		}
	}, lifetime());
	RpWidget::show();
	raise();
	setFocus();
	setAuthor(sender == core->myJid() ? QString() : sender);
	_tick.start();
}

StatusViewer::~StatusViewer() {
	stopPlayback();
}

bool StatusViewer::Seen(const QString &id) {
	return Settings().value(u"status_seen/"_q + id, false).toBool();
}

bool StatusViewer::eventFilter(QObject *watched, QEvent *e) {
	if (watched == parentWidget() && e->type() == QEvent::Resize) {
		setGeometry(parentWidget()->rect());
	}
	if (watched == _reply && (e->type() == QEvent::FocusIn || e->type() == QEvent::FocusOut)) {
		QTimer::singleShot(0, this, [=] { updatePause(); });
	}
	return RpWidget::eventFilter(watched, e);
}

void StatusViewer::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	layoutControls();
}

QRect StatusViewer::contentRect() const {
	const auto h = std::max(height() - 88, 1);
	const auto w = std::max(1, std::min(std::max(h * 9 / 16, 320), width() - 24));
	return QRect((width() - w) / 2, 16, w, h);
}

int StatusViewer::feedbackBottomInset() const {
	return height() - (contentRect().bottom() + 8);
}

void StatusViewer::layoutControls() {
	if (!_menu || !_text) {
		return;
	}
	const auto r = contentRect();
	_menu->setGeometry(r.right() - 64, r.top() + 20, 60, 28);
	_mute->setGeometry(r.right() - 129, r.top() + 20, 60, 28);
	_retry->setGeometry(r.center().x() - 50, r.center().y() + 24, 100, 32);
	_text->setGeometry(r.adjusted(24, 68, -24, -20));
	const auto bottom = r.bottom() + 8;
	_reply->setGeometry(r.left(), bottom, std::max(1, r.width() - 132), 34);
	_react->setGeometry(r.right() - 124, bottom, 60, 34);
	_send->setGeometry(r.right() - 60, bottom, 61, 34);
	_viewers->setGeometry(r.center().x() - 62, bottom, 124, 34);
}

void StatusViewer::setAuthor(const QString &sender) {
	_sender = sender;
	_items.clear();
	for (auto &status : _core->activeStatuses()) {
		if (sender.isEmpty() ? status.fromMe : (!status.fromMe && status.sender == sender)) {
			_items.push_back(std::move(status));
		}
	}
	const auto unseen = ranges::find_if(_items, [](const Bridge::Message &item) { return !item.fromMe && !Seen(item.id); });
	showAt(unseen == _items.end() ? 0 : int(unseen - _items.begin()));
}

void StatusViewer::stopPlayback() {
	if (_player) {
		_player->disconnect(this);
		delete _player;
		_player = nullptr;
		_audio = nullptr;
	}
	_stream.reset();
}

void StatusViewer::showAt(int index) {
	if (index < 0 || index >= int(_items.size())) {
		close();
		return;
	}
	++_generation;
	stopPlayback();
	_timer.stop();
	_index = index;
	_image = {};
	_ready = _failed = _loading = _held = false;
	_downloadProgress = 0.;
	_retry->hide();
	_mute->hide();
	_reply->clear();
	const auto &item = _items[_index];
	_duration = item.kind == Bridge::Kind::Text
		? int(std::max(kShowTime, crl::time(item.text.size()) * kTextTimePerChar))
		: int(kShowTime);
	_remaining = _duration;
	_text->setVisible(item.kind == Bridge::Kind::Text);
	if (item.kind == Bridge::Kind::Text) {
		auto font = StatusFont(item.statusFont);
		font.setPixelSize(item.text.size() > 120 ? 20 : item.text.size() > 40 ? 26 : 34);
		_text->setFont(font);
		const auto color = item.statusTextColor ? QColor::fromRgba(item.statusTextColor) : QColor(Qt::white);
		_text->setStyleSheet(u"color: %1;"_q.arg(color.name()));
		auto html = QString();
		auto last = 0;
		const auto pattern = QRegularExpression(uR"(https?://[^\s<>]+)"_q, QRegularExpression::CaseInsensitiveOption);
		auto matches = pattern.globalMatch(item.text);
		while (matches.hasNext()) {
			const auto match = matches.next();
			html += item.text.mid(last, match.capturedStart() - last).toHtmlEscaped();
			const auto link = match.captured().toHtmlEscaped();
			html += uR"(<a style='color:inherit' href="%1">%1</a>)"_q.arg(link);
			last = match.capturedEnd();
		}
		html += item.text.mid(last).toHtmlEscaped();
		_text->setText(html.replace(u'\n', u"<br>"_q));
	}
	_viewers->setVisible(item.fromMe);
	_reply->setVisible(!item.fromMe);
	_react->setVisible(!item.fromMe);
	_send->setVisible(!item.fromMe);
	const auto generation = _generation;
	refreshCurrent();
	if (!_closing && _generation == generation) {
		layoutControls();
		load();
	}
}

void StatusViewer::refreshCurrent() {
	if (_closing || _index >= int(_items.size())) {
		return;
	}
	const auto id = _items[_index].id;
	auto rows = _core->messagesById(StatusChat(), { id });
	if (rows.empty() || rows.front().deleted || rows.front().kind == Bridge::Kind::Revoked
		|| rows.front().ts + 86400 <= QDateTime::currentSecsSinceEpoch()) {
		_items.erase(_items.begin() + _index);
		if (_index < int(_items.size())) {
			showAt(_index);
		} else {
			next();
		}
		return;
	}
	const auto wasCached = _items[_index].media && _items[_index].media->cached;
	_items[_index] = std::move(rows.front());
	if (_items[_index].fromMe) {
		const auto receipts = _core->messageReceipts(StatusChat(), id);
		const auto count = ranges::count_if(receipts, [](const auto &receipt) { return receipt.read > 0 || receipt.played > 0; });
		_viewers->setText(u"Seen by %1"_q.arg(count));
	}
	if (!wasCached && _items[_index].media && _items[_index].media->cached && _loading) {
		load();
	}
}

void StatusViewer::load() {
	if (_closing || _index >= int(_items.size())) {
		return;
	}
	const auto &item = _items[_index];
	if (item.kind == Bridge::Kind::Text) {
		ready();
		return;
	}
	if (!item.media) {
		failed();
		return;
	}
	_loading = true;
	_image = QImage::fromData(item.media->thumbnail);
	const auto generation = _generation;
	if (!item.media->cached) {
		_core->downloadMedia(StatusChat(), item.id);
		QTimer::singleShot(30000, this, [=] {
			if (_generation == generation && _loading && !_player && !_stream) {
				failed();
			}
		});
		return;
	}
	auto device = _core->openMediaStream(StatusChat(), item.id);
	if (!device) {
		failed();
		return;
	}
	if (item.kind == Bridge::Kind::Image) {
		Ui::Telezap::ReadMediaPreview(this, std::move(device), contentRect().size() * devicePixelRatioF(), true, [=](QImage image) {
			if (_generation == generation && !_closing) {
				if (image.isNull()) {
					failed();
				} else {
					_image = std::move(image);
					ready();
				}
			}
		});
		return;
	}
	_stream = std::move(device);
	_player = new QMediaPlayer(this);
	_audio = new QAudioOutput(_player);
	_player->setAudioOutput(_audio);
	_mute->setText(u"Mute"_q);
	_mute->show();
	if (item.kind == Bridge::Kind::Video) {
		const auto sink = new QVideoSink(_player);
		_player->setVideoSink(sink);
		connect(sink, &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
			if (_generation == generation && !_closing && frame.isValid()) {
				auto image = frame.toImage();
				if (!image.isNull()) {
					_image = std::move(image);
					ready();
					update();
				}
			}
		});
	} else {
		connect(_player, &QMediaPlayer::positionChanged, this, [=](qint64 position) {
			if (_generation == generation && !_closing && position > 0) {
				ready();
			}
		});
	}
	connect(_player, &QMediaPlayer::mediaStatusChanged, this, [=](QMediaPlayer::MediaStatus status) {
		if (status == QMediaPlayer::EndOfMedia && !_closing) {
			QTimer::singleShot(0, this, [=] { if (generation == _generation) next(); });
		}
	});
	connect(_player, &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &) {
		if (_generation == generation && !_closing) {
			failed();
		}
	});
	_player->setSourceDevice(_stream.get(), Ui::Telezap::MediaHintUrl(item.media->mime));
	if (!_failed) {
		_player->play();
	}
}

void StatusViewer::ready() {
	if (_ready || _closing) {
		return;
	}
	_loading = false;
	_failed = false;
	_ready = true;
	_retry->hide();
	const auto &item = _items[_index];
	if (!item.fromMe && !Seen(item.id)) {
		auto settings = Settings();
		settings.beginGroup(u"status_seen"_q);
		const auto now = QDateTime::currentSecsSinceEpoch();
		for (const auto &id : settings.childKeys()) {
			const auto expiry = settings.value(id).toLongLong();
			if (expiry > 1 && expiry <= now) {
				settings.remove(id);
			}
		}
		settings.setValue(item.id, item.ts + 86400);
		if (SendStatusViewReceipts()) {
			_core->readStatus(item.id);
		}
		_core->notifyStatusSeen();
	}
	updatePause();
	update();
}

void StatusViewer::failed() {
	_loading = false;
	_failed = true;
	_retry->show();
	update();
}

void StatusViewer::updatePause() {
	if (!_ready || _failed || _closing) {
		return;
	}
	const auto pause = _paused || _held || _popup || _reply->hasFocus();
	if (_player) {
		if (pause) {
			_player->pause();
		} else if (_player->mediaStatus() != QMediaPlayer::EndOfMedia) {
			_player->play();
		}
	} else if (pause) {
		if (_timer.isActive()) {
			_remaining = std::max(_timer.remainingTime(), 1);
			_timer.stop();
		}
	} else if (!_timer.isActive()) {
		_timer.start(_remaining);
	}
}

double StatusViewer::progress() const {
	if (!_ready) {
		return 0.;
	}
	if (_player) {
		return _player->duration() > 0
			? std::clamp(double(_player->position()) / _player->duration(), 0., 1.)
			: 0.;
	}
	const auto remaining = _timer.isActive() ? _timer.remainingTime() : _remaining;
	return 1. - std::clamp(double(remaining) / std::max(_duration, 1), 0., 1.);
}

void StatusViewer::next() {
	if (_closing) {
		return;
	}
	if (_index + 1 < int(_items.size())) {
		showAt(_index + 1);
		return;
	}
	for (const auto &author : CollectStatusAuthors(_core, false)) {
		if (!author.mine && author.unseen && author.sender != _sender) {
			setAuthor(author.sender);
			return;
		}
	}
	close();
}

void StatusViewer::previous() {
	if (_index > 0) {
		showAt(_index - 1);
	}
}

void StatusViewer::close() {
	if (_closing) {
		return;
	}
	_closing = true;
	_timer.stop();
	_tick.stop();
	stopPlayback();
	Ui::Telezap::FadeOutLayer(this);
}

void StatusViewer::showMenu() {
	const auto item = _items[_index];
	_popupMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	if (item.media && item.media->cached) {
		_popupMenu->addAction(u"Save as…"_q, [=] { save(); }, &st::menuIconDownload);
	}
	_popupMenu->addAction(u"Forward…"_q, [=] {
		const auto box = Ui::CreateChild<ForwardBox>(parentWidget(), _core);
		_paused = true;
		box->chosen() | rpl::on_next([=](const QString &chat) {
			_core->forward(StatusChat(), item.id, { chat });
		}, box->lifetime());
		box->closed() | rpl::on_next(crl::guard(this, [=] { _paused = false; updatePause(); }), box->lifetime());
	}, &st::menuIconForward);
	if (item.fromMe) {
		_popupMenu->addAction(u"Delete status"_q, [=] {
			_paused = true;
			updatePause();
			const auto box = Ui::CreateChild<ConfirmBox>(
				this,
				u"Delete status"_q,
				u"Delete this status for its viewers?"_q,
				u"Delete"_q,
				[=] { _core->revokeStatus(item.id); });
			QObject::connect(box, &QObject::destroyed, this, [=] {
				_paused = false;
				updatePause();
			});
		}, &st::menuIconDelete);
	} else {
		const auto muted = _core->statusMuted().contains(item.sender);
		_popupMenu->addAction(muted ? u"Unmute updates"_q : u"Mute updates"_q, [=] { _core->muteStatus(item.sender, !muted); }, muted ? &st::menuIconUnmute : &st::menuIconMute);
	}
	_popup = true;
	updatePause();
	_popupMenu->setDestroyedCallback(crl::guard(this, [=] { _popup = false; updatePause(); }));
	_popupMenu->popup(_menu->mapToGlobal(QPoint(0, _menu->height())));
}

void StatusViewer::showViewers() {
	const auto receipts = _core->messageReceipts(StatusChat(), _items[_index].id);
	_popupMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	for (const auto &receipt : receipts) {
		const auto when = receipt.read ? receipt.read : receipt.played;
		if (when > 0) {
			const auto name = _core->chatTitle(receipt.participant);
			_popupMenu->addAction((name.isEmpty() ? Ui::Telezap::FallbackTitle(receipt.participant) : name) + u" · "_q + Ago(when), [] {});
		}
	}
	if (_popupMenu->empty()) {
		_popupMenu->addAction(u"No views yet"_q, [] {})->setEnabled(false);
	}
	_popup = true;
	updatePause();
	_popupMenu->setDestroyedCallback(crl::guard(this, [=] { _popup = false; updatePause(); }));
	_popupMenu->popup(_viewers->mapToGlobal(QPoint(0, _viewers->height())));
}

void StatusViewer::save() {
	const auto item = _items[_index];
	auto device = _core->openMediaStream(StatusChat(), item.id);
	if (!device || !item.media) {
		return;
	}
	const auto ext = QMimeDatabase().mimeTypeForName(item.media->mime.section(u';', 0, 0)).preferredSuffix();
	_popup = true;
	updatePause();
	const auto path = QFileDialog::getSaveFileName(this, u"Save status"_q, u"status"_q + (ext.isEmpty() ? QString() : u'.' + ext));
	_popup = false;
	updatePause();
	if (path.isEmpty()) {
		return;
	}
	if (!Ui::Telezap::CopyDeviceToFile(*device, path)) {
		ShowFeedbackToast(this, u"Could not save the status."_q, FeedbackCategory::Storage, FeedbackSeverity::Warning);
	}
}

void StatusViewer::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	p.fillRect(rect(), QColor(0, 0, 0, 240));
	if (_index >= int(_items.size())) {
		return;
	}
	const auto &item = _items[_index];
	const auto content = contentRect();
	auto hq = PainterHighQualityEnabler(p);
	p.fillRect(content, item.kind == Bridge::Kind::Text
		? (item.statusBackground ? QColor::fromRgba(item.statusBackground) : TextBackground(item.id))
		: QColor(Qt::black));
	if (!_image.isNull()) {
		const auto size = _image.size().scaled(content.size(), Qt::KeepAspectRatio);
		p.drawImage(QRect(content.center() - QPoint(size.width() / 2, size.height() / 2), size), _image);
	}
	if (_loading || _failed) {
		p.setPen(Qt::white);
		p.setFont(st::normalFont);
		if (_loading) {
			p.setPen(QPen(Qt::white, 3));
			const auto ring = QRect(content.center() - QPoint(16, 16), QSize(32, 32));
			const auto sweep = _downloadProgress > 0. ? int(5760 * std::clamp(_downloadProgress, 0., 1.)) : 1440;
			p.drawArc(ring, int((crl::now() % 1000) * 5760 / 1000), sweep);
		} else {
			p.drawText(content, Qt::AlignCenter, u"Could not load this status."_q);
		}
	} else if (item.kind == Bridge::Kind::Voice || item.kind == Bridge::Kind::Audio) {
		const auto bars = item.media ? item.media->waveform : QByteArray();
		const auto center = content.center();
		const auto ratio = progress();
		for (auto i = 0; i != 28; ++i) {
			const auto sample = bars.isEmpty() ? 22 + ((i * 23 + i * i * 5) % 48) : int(uchar(bars[i * bars.size() / 28]));
			const auto height = std::max(3, sample / 2);
			p.setPen(QPen(i < int(28 * ratio) ? Qt::white : QColor(145, 145, 145), 3, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(center.x() + (i - 14) * 6, center.y() - height / 2, center.x() + (i - 14) * 6, center.y() + height / 2);
		}
	}
	if (item.kind != Bridge::Kind::Text && !item.text.isEmpty()) {
		const auto shade = content.adjusted(0, content.height() * 3 / 4, 0, 0);
		auto gradient = QLinearGradient(shade.topLeft(), shade.bottomLeft());
		gradient.setColorAt(0., QColor(0, 0, 0, 0));
		gradient.setColorAt(1., QColor(0, 0, 0, 220));
		p.fillRect(shade, gradient);
		p.setFont(st::normalFont);
		p.setPen(Qt::white);
		p.drawText(shade.adjusted(14, 0, -14, -12), Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap, item.text);
	}
	const auto count = int(_items.size());
	const auto slot = double(std::max(content.width() - 16, 1)) / count;
	const auto gap = std::min(4., slot * .18);
	for (auto i = 0; i != count; ++i) {
		const auto bar = QRectF(content.x() + 8 + i * slot, content.y() + 8, slot - gap, 3);
		p.fillRect(bar, QColor(255, 255, 255, 100));
		auto filled = bar;
		filled.setWidth(bar.width() * (i < _index ? 1. : i == _index ? progress() : 0.));
		p.fillRect(filled, Qt::white);
	}
	const auto title = item.fromMe ? u"My status"_q : _core->chatTitle(item.sender);
	const auto name = !title.isEmpty() ? title : !item.senderName.isEmpty() ? item.senderName : Ui::Telezap::FallbackTitle(item.sender);
	p.setFont(st::semiboldFont);
	p.setPen(Qt::white);
	p.drawText(content.x() + 14, content.y() + 32, st::semiboldFont->elided(name, std::max(content.width() - 145, 0)));
	p.setFont(st::normalFont);
	p.drawText(content.x() + 14, content.y() + 50, Ago(item.ts));
}

void StatusViewer::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (!contentRect().contains(e->pos())) {
		close();
		return;
	}
	_held = true;
	_pressedAt = crl::now();
	updatePause();
}

void StatusViewer::mouseReleaseEvent(QMouseEvent *e) {
	if (!_held || e->button() != Qt::LeftButton) {
		return;
	}
	_held = false;
	if (contentRect().contains(e->pos()) && crl::now() - _pressedAt < 230) {
		if (e->pos().x() < contentRect().center().x()) {
			previous();
		} else {
			next();
		}
	}
	updatePause();
}

void StatusViewer::keyPressEvent(QKeyEvent *e) {
	switch (e->key()) {
	case Qt::Key_Escape: close(); break;
	case Qt::Key_Left: previous(); break;
	case Qt::Key_Right: next(); break;
	case Qt::Key_Space: _paused = !_paused; updatePause(); break;
	default: RpWidget::keyPressEvent(e);
	}
}

} // namespace Window
