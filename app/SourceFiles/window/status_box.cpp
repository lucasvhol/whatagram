// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/status_box.h"
#include "media/audio_output.h"
#include "window/viewer_helpers.h"

#include "core/application.h"
#include "window/confirm_box.h"
#include "window/forward_box.h"
#include "window/settings_box.h"
#include "history/emoji_panel.h"
#include "history/send_files.h"
#include "window/feedback.h"
#include "ui/fade.h"
#include "ui/image/image_prepare.h"
#include "ui/thumbnail_blur.h"
#include "ui/ui_utility.h"
#include "ui/helpers.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/popup_menu.h"
#include "ui/qt_object_factory.h"
#include "styles/style_whatagram.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtGui/QImageReader>
#include <QtCore/QBuffer>
#include <QtCore/QDateTime>
#include <QtCore/QLocale>
#include <QtCore/QMimeData>
#include <QtCore/QHash>
#include <QtGui/QtEvents>
#include <QtCore/QMimeDatabase>
#include <QtCore/QRegularExpression>
#include <QtCore/QSettings>
#include <QtGui/QDesktopServices>
#include <QtGui/QShortcut>
#include <QtGui/QPainterPath>
#include <array>
#include <QtMultimedia/QAudioOutput>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoSink>
#include <QtMultimedia/QVideoFrame>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QToolTip>
#include <cmath>

namespace Window {
namespace {

class StatusEmojiButton final : public Ui::IconButton {
public:
	using IconButton::IconButton;

protected:
	void paintEvent(QPaintEvent *e) override {
		if (isOver() || isDown()) {
			auto p = QPainter(this);
			auto hq = PainterHighQualityEnabler(p);
			auto bg = st::mediaviewControlFg->c;
			bg.setAlpha(isDown() ? 45 : 28);
			p.setPen(Qt::NoPen);
			p.setBrush(bg);
			p.drawEllipse(rect().adjusted(2, 2, -2, -2));
		}
		IconButton::paintEvent(e);
		auto p = QPainter(this);
		auto hq = PainterHighQualityEnabler(p);
		auto pen = QPen((isOver() || isDown())
			? st::mediaviewControlFg->c
			: st::mediaviewPlaybackProgressFg->c);
		pen.setWidthF(st::historyEmojiCircleLine);
		p.setPen(pen);
		p.setBrush(Qt::NoBrush);
		const auto size = st::historyEmojiCircle;
		const auto center = QPointF(width() / 2., height() / 2.);
		p.drawEllipse(
			center,
			(size - st::historyEmojiCircleLine) / 2.,
			(size - st::historyEmojiCircleLine) / 2.);
	}
};

constexpr auto kStatusChat = "status@broadcast";
constexpr auto kShowTime = crl::time(5000); // a photo or a short text
constexpr auto kSlideDuration = crl::time(260); // from one person to another
constexpr auto kTextTimePerChar = crl::time(40); // longer texts stay longer

QString StatusChat() {
	return QString::fromLatin1(kStatusChat);
}

std::vector<StatusAuthor> CollectStatusAuthors(not_null<Bridge::Core*> core) {
	const auto &snapshot = core->statuses();
	auto rows = std::vector<StatusAuthor>{{ .sender = snapshot.owner, .name = u"My status"_q }};
	auto bySender = QHash<QString, size_t>();
	for (const auto &status : snapshot.items) {
		auto index = size_t(0);
		if (!status.fromMe) {
			auto i = bySender.find(status.sender);
			if (i == bySender.end()) {
				auto name = core->chatTitle(status.sender);
				if (name.isEmpty()) {
					name = status.senderName.isEmpty()
						? Ui::Whatagram::FallbackTitle(status.sender)
						: status.senderName;
				}
				i = bySender.insert(status.sender, rows.size());
				rows.push_back({ .sender = status.sender, .name = std::move(name) });
			}
			index = i.value();
		}
		auto &row = rows[index];
		const auto unseen = !status.fromMe && !snapshot.viewed.contains(status.id);
		row.segments.push_back(unseen);
		row.unseen += unseen ? 1 : 0;
		++row.count;
		row.newest = std::max(row.newest, status.ts);
	}
	for (auto i = rows.begin() + 1; i != rows.end(); ++i) {
		i->section = snapshot.muted.contains(i->sender)
			? StatusSection::Muted
			: i->unseen ? StatusSection::Recent : StatusSection::Viewed;
	}
	std::sort(rows.begin() + 1, rows.end(), [](const auto &a, const auto &b) {
		return std::tuple(a.section, -a.newest, a.sender)
			< std::tuple(b.section, -b.newest, b.sender);
	});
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

void PaintAuthor(QPainter &p, const QImage &image, const StatusAuthor &row, QRect bounds, const QString &ownName) {
	if (!image.isNull()) {
		auto path = QPainterPath();
		path.addEllipse(bounds);
		p.save();
		p.setClipPath(path);
		p.drawImage(bounds, image, Ui::Whatagram::CoverSourceRect(image.size(), bounds.size()));
		p.restore();
	} else {
		// "My status" is a label, not a name to take initials from.
		const auto mine = (row.section == StatusSection::Mine);
		Ui::Whatagram::PaintInitialsUserpic(p, bounds.x(), bounds.y(), bounds.width(), row.sender, mine ? ownName : row.name);
	}
	const auto gap = st::statusRingGap;
	PaintStatusRing(p, QRectF(bounds).adjusted(-gap, -gap, gap, gap), row.segments);
}
class StatusComposerBox final : public LayerPanel {
public:
	StatusComposerBox(QWidget *parent, not_null<Bridge::Core*> core)
	: LayerPanel(parent, u"New status"_q)
	, _core(core)
	, _field(this, st::groupDescriptionField, Ui::InputField::Mode::MultiLine, rpl::single(u"Write a status…"_q))
	, _mediaBtn(this, rpl::single(u"Add photo / video / audio"_q), st::defaultBoxButton)
	, _post(this, rpl::single(u"Post status"_q), st::defaultBoxButton)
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
		_core->statusesChanged() | rpl::on_next([=] {
			const auto &audience = _core->statuses().audience;
			if (audience != _privacy) {
				_privacy = audience;
				refreshState();
				update();
			}
		}, lifetime());
		_privacy = _core->statuses().audience;
		refreshState();
		relayout();
		show();
		raise();
		Ui::Whatagram::FadeInLayer(this);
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
		_mediaBtn->setText(rpl::single(_media ? u"Remove media"_q : u"Add media…"_q));
	}

	void clearMedia() {
		_media.reset();
		_thumb = {};
		_mediaError.clear();
		refreshState();
		relayout();
	}

	void chooseMedia() {
		const auto guard = QPointer<StatusComposerBox>(this);
		const auto path = QFileDialog::getOpenFileName(
			this,
			u"Choose status media"_q,
			{},
			u"Media (*.jpg *.jpeg *.png *.webp *.bmp *.mp4 *.mov *.webm *.mkv *.avi *.mp3 *.m4a *.aac *.ogg *.opus *.wav *.flac)"_q);
		if (guard && !path.isEmpty()) {
			loadMediaPath(path);
		}
	}

	void loadMediaPath(const QString &path) {
		const auto generation = ++_mediaGeneration;
		_preparing = true;
		_mediaError.clear();
		_mediaBtn->setDisabled(true);
		refreshState();
		update();
		History::PrepareBatchAsync(this, History::PendingFromPaths({ path }), true, [=](auto items, auto errors) {
			if (generation != _mediaGeneration) {
				return;
			}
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
				p.drawImage(_canvasRect, _thumb, Ui::Whatagram::CoverSourceRect(_thumb.size(), _canvasRect.size()));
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
	QRect _audienceRect;
	QRect _canvasRect;
	int _swatchesTop = 0;
	int _color = 0;
	int _font = 0;
	int _mediaGeneration = 0;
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
	const auto when = QDateTime::fromSecsSinceEpoch(ts);
	const auto time = QLocale().toString(when.time(), QLocale::ShortFormat);
	// A status lives for a day, so many are from yesterday.
	return (when.date() < QDate::currentDate()) ? u"Yesterday, "_q + time : time;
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
	const auto &snapshot = core->statuses();
	const auto now = QDateTime::currentSecsSinceEpoch();
	return ranges::any_of(snapshot.items, [&](const Bridge::Message &status) {
		// An expired status can't be opened (or marked viewed) any more.
		return !status.fromMe && !snapshot.muted.contains(status.sender)
			&& !snapshot.viewed.contains(status.id)
			&& status.expiresAt > now;
	});
}

bool HasStatuses(not_null<Bridge::Core*> core, const QString &sender) {
	const auto now = QDateTime::currentSecsSinceEpoch();
	return ranges::any_of(core->statuses().items, [&](const Bridge::Message &status) {
		return !status.fromMe && status.sender == sender && status.expiresAt > now;
	});
}

std::map<QString, std::vector<bool>> StatusRings(not_null<Bridge::Core*> core) {
	auto result = std::map<QString, std::vector<bool>>();
	const auto &snapshot = core->statuses();
	const auto now = QDateTime::currentSecsSinceEpoch();
	for (const auto &status : snapshot.items) {
		if (!status.fromMe && status.expiresAt > now) {
			result[status.sender].push_back(!snapshot.viewed.contains(status.id));
		}
	}
	// WhatsApp: the chat list rings a photo only while something is left
	// to see; once everything is viewed (or muted) the ring goes away.
	for (auto i = result.begin(); i != result.end();) {
		if (snapshot.muted.contains(i->first) || ranges::find(i->second, true) == end(i->second)) {
			i = result.erase(i);
		} else {
			++i;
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
	const auto gap = std::min(96., slot * .24);
	for (auto i = 0; i != int(unseen.size()); ++i) {
		p.setPen(QPen(unseen[i] ? st::windowActiveTextFg->c : st::dialogsTextFg->c,
			st::statusRingWidth, Qt::SolidLine, Qt::RoundCap));
		if (unseen.size() == 1) {
			p.drawEllipse(rect);
		} else {
			p.drawArc(rect, int(1440 - (i + 1) * slot + gap / 2), std::max(int(slot - gap), 1));
		}
	}
	p.restore();
}

StatusList::StatusList(
		Ui::ElasticScroll *scroll,
		QWidget *overlayParent,
		not_null<Bridge::Core*> core,
		Place place)
: RpWidget(scroll)
, _scroll(scroll)
, _overlayParent(overlayParent)
, _core(core)
, _place(place)
, _add(this, st::infoBoxClose) {
	setObjectName(u"statusList"_q);
	setAccessibleName(u"Status updates"_q);
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	const auto addIcon = (_place == Place::Popup) ? &st::statusAddIcon : &st::menuIconAddMembers;
	_add->setIconOverride(addIcon, addIcon);
	_add->setAccessibleName(u"Add status"_q);
	_add->setFocusPolicy(Qt::TabFocus);
	_add->setClickedCallback([=] { ShowStatusComposer(_overlayParent, _core); });
	connect(qApp, &QApplication::focusChanged, this, [=](QWidget *old, QWidget *now) {
		if (old == this || now == this || old == _add.data() || now == _add.data()) {
			update();
		}
	});
	_scroll->sizeValue() | rpl::on_next([=](QSize size) {
		resizeToWidth(size.width());
	}, lifetime());
	_core->statusesChanged() | rpl::on_next([=] { refresh(); }, lifetime());
	_core->pictureChanged() | rpl::on_next([=](const QString &jid) {
		_avatars.remove(jid);
		update();
	}, lifetime());
	refresh();
}

int StatusList::rowsHeight() const {
	return _tops.empty() ? 0 : _tops.back();
}

rpl::producer<> StatusList::rowsHeightChanges() const {
	return _rowsHeightChanges.events();
}

QRect StatusList::rowRect(int row) const {
	const auto band = (_place == Place::Popup && _rows[row].heading) ? st::infoDividerHeight : 0;
	const auto top = _tops[row] + band;
	return QRect(0, top, width(), _tops[row + 1] - top);
}

int StatusList::resizeGetHeight(int newWidth) {
	// In the popup, right under its close button.
	_add->moveToRight((_place == Place::Popup) ? 0 : st::dialogsPadding.right(),
		(st::dialogsRowHeight - _add->height()) / 2,
		newWidth);
	return _tops.empty() ? _scroll->height() : std::max(_tops.back(), _scroll->height());
}

void StatusList::refresh() {
	const auto oldHeight = rowsHeight();
	const auto oldTop = _scroll->scrollTop();
	const auto first = _tops.empty() || oldTop >= _tops.back()
		? -1
		: int(ranges::upper_bound(_tops, oldTop) - _tops.begin()) - 1;
	const auto offset = first < 0 ? 0 : oldTop - _tops[first];
	const auto previous = std::move(_rows);
	_rows.clear();
	_tops = { 0 };
	const auto append = [&](StatusAuthor row) {
		const auto rowHeight = !row.heading
			? st::dialogsRowHeight
			: (_place == Place::Popup)
			? (st::infoDividerHeight + st::infoSectionHeader)
			: st::settingsSectionHeight;
		_rows.push_back(std::move(row));
		_tops.push_back(_tops.back() + rowHeight);
	};
	auto authors = CollectStatusAuthors(_core);
	append(std::move(authors.front()));
	const auto addSection = [&](StatusSection section, const QString &label) {
		const auto begin = ranges::find(authors.begin() + 1, authors.end(), section, &StatusAuthor::section);
		if (begin == authors.end()) {
			return;
		}
		const auto end = ranges::find_if(begin, authors.end(), [&](const auto &author) {
			return author.section != section;
		});
		append({ .name = label, .count = int(end - begin), .section = section, .heading = true });
		if (section != StatusSection::Muted || _showMuted) {
			for (auto i = begin; i != end; ++i) {
				append(std::move(*i));
			}
		}
	};
	addSection(StatusSection::Recent, u"Recent updates"_q);
	addSection(StatusSection::Viewed, u"Viewed updates"_q);
	addSection(StatusSection::Muted, u"Muted updates"_q);
	if (_rows.back().section != StatusSection::Muted) {
		_showMuted = false;
		_disclosure.stop();
	}
	if (_rows.size() == 1) {
		append({ .name = u"No status updates in the last 24 hours."_q, .section = StatusSection::Empty });
	}
	const auto restore = [&](int index) {
		if (index < 0 || index >= int(previous.size())) {
			return -1;
		}
		const auto &old = previous[index];
		const auto same = ranges::find_if(_rows, [&](const auto &row) {
			if (old.heading || old.section == StatusSection::Mine || old.section == StatusSection::Empty) {
				return old.heading == row.heading && old.section == row.section;
			}
			return !row.heading && old.sender == row.sender && row.section != StatusSection::Mine;
		});
		if (same != _rows.end()) {
			return int(same - _rows.begin());
		}
		if (!_showMuted && old.section == StatusSection::Muted) {
			const auto header = ranges::find_if(_rows, [](const auto &row) {
				return row.heading && row.section == StatusSection::Muted;
			});
			if (header != _rows.end()) {
				return int(header - _rows.begin());
			}
		}
		return std::min(index, int(_rows.size()) - 1);
	};
	_selected = restore(_selected);
	while (_selected >= 0 && !selectable(_selected)) {
		--_selected;
	}
	const auto anchor = restore(first);
	_pressed = -1;
	_hover.reset();
	_ripple.reset();
	resizeToWidth(_scroll->width());
	if (anchor >= 0) {
		_scroll->scrollToY(_tops[anchor] + std::min(offset, _tops[anchor + 1] - _tops[anchor] - 1));
	}
	if (underMouse()) {
		updateHover(mapFromGlobal(QCursor::pos()));
	} else {
		setCursor(style::cur_default);
	}
	update();
	if (rowsHeight() != oldHeight) {
		_rowsHeightChanges.fire({});
	}
}

bool StatusList::selectable(int row) const {
	return row >= 0 && row < int(_rows.size())
		&& _rows[row].section != StatusSection::Empty
		&& (!_rows[row].heading || _rows[row].section == StatusSection::Muted);
}

int StatusList::rowAt(QPoint point) const {
	if (!rect().contains(point) || point.y() >= _tops.back()) {
		return -1;
	}
	const auto row = int(ranges::upper_bound(_tops, point.y()) - _tops.begin()) - 1;
	return (selectable(row) && rowRect(row).contains(point)) ? row : -1;
}

void StatusList::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto popup = (_place == Place::Popup);
	const auto &bg = popup ? st::boxBg : st::dialogsBg;
	const auto &bgOver = popup ? st::windowBgOver : st::dialogsBgOver;
	const auto &nameFg = popup ? st::windowBoldFg : st::dialogsNameFg;
	const auto &textFg = popup ? st::windowSubTextFg : st::dialogsTextFg;
	p.fillRect(e->rect(), bg);
	// The popup's rows line up with its title.
	const auto left = popup ? st::forwardPadding.left() : st::dialogsPadding.left();
	const auto right = width() - (popup ? st::forwardPadding.right() : st::dialogsPadding.right());
	const auto photoSkip = st::forwardPhotoSkip;
	const auto first = std::max(0, int(ranges::upper_bound(_tops, e->rect().top()) - _tops.begin()) - 1);
	for (auto i = first; i < int(_rows.size()) && _tops[i] <= e->rect().bottom(); ++i) {
		const auto rect = rowRect(i);
		const auto top = rect.y();
		const auto h = rect.height();
		const auto &row = _rows[i];
		if (top > _tops[i]) {
			p.fillRect(0, _tops[i], width(), top - _tops[i], st::boxDividerBg);
		}
		const auto over = (_selected == i && hasFocus()) ? 1. : _hover.value(i);
		if (over > 0.) {
			p.fillRect(0, top, width(), h, anim::color(bg, bgOver, over));
		}
		const auto rippleColor = (popup ? st::windowBgRipple : st::dialogsRippleBg)->c;
		_ripple.paint(p, i, 0, top, width(), &rippleColor);
		if (row.heading) {
			const auto muted = row.section == StatusSection::Muted;
			const auto &icon = st::statusDisclosure;
			const auto label = muted ? row.name + u" · "_q + QString::number(row.count) : row.name;
			const auto available = std::max(0, right - left - (muted ? icon.width() + left : 0));
			p.setFont(st::semiboldFont);
			p.setPen(popup ? st::windowActiveTextFg : st::dialogsTextFg);
			p.drawText(QRect(left, top, available, h), Qt::AlignVCenter, st::semiboldFont->elided(label, available));
			if (muted) {
				p.save();
				auto hq = PainterHighQualityEnabler(p);
				p.translate(right - icon.width() / 2., top + h / 2.);
				p.rotate(180. * _disclosure.value(_showMuted ? 1. : 0.));
				icon.paint(p, -icon.width() / 2, -icon.height() / 2, width());
				p.restore();
			}
			continue;
		}
		if (row.section == StatusSection::Empty) {
			p.setFont(st::normalFont);
			p.setPen(textFg);
			p.drawText(QRect(left, top, std::max(0, right - left), h),
				Qt::AlignCenter | Qt::TextWordWrap, row.name);
			continue;
		}
		const auto size = st::dialogsPhotoSize;
		const auto bounds = QRect(left, top + (h - size) / 2, size, size);
		auto image = _avatars.object(row.sender);
		if (!image) {
			image = new QImage(QImage::fromData(_core->pictureBytes(row.sender)));
			_avatars.insert(row.sender, image);
		}
		PaintAuthor(p, *image, row, bounds, _core->cachedProfile().name);
		const auto textLeft = popup ? (bounds.right() + 1 + photoSkip) : st::dialogsNameLeft;
		const auto mine = row.section == StatusSection::Mine;
		if (mine && _add->hasFocus()) {
			p.save();
			auto hq = PainterHighQualityEnabler(p);
			p.setPen(Qt::NoPen);
			p.setBrush(bgOver);
			p.drawEllipse(_add->geometry());
			p.restore();
		}
		const auto available = std::max(0, (mine ? _add->x() : right) - textLeft);
		const auto subtitle = row.count
			? (row.count == 1 ? u"1 update"_q : u"%1 updates"_q.arg(row.count))
				+ u" · "_q + Ago(row.newest)
			: u"Add a status update"_q;
		p.setFont(st::semiboldFont);
		p.setPen(nameFg);
		p.drawText(textLeft, top + h / 2 - st::semiboldFont->descent,
			st::semiboldFont->elided(row.name, available));
		p.setFont(st::normalFont);
		p.setPen(textFg);
		p.drawText(textLeft, top + h / 2 + st::normalFont->ascent,
			st::normalFont->elided(subtitle, available));
	}
}

void StatusList::updateHover(QPoint point) {
	const auto over = rowAt(point);
	_hover.setOver(over >= 0 ? std::optional(over) : std::nullopt, [=] { update(); });
	setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
}

void StatusList::mouseMoveEvent(QMouseEvent *e) {
	updateHover(e->pos());
}

void StatusList::leaveEventHook(QEvent *) {
	_hover.clear([=] { update(); });
}

void StatusList::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (const auto index = rowAt(e->pos()); index >= 0) {
		setFocus(Qt::MouseFocusReason);
		_selected = _pressed = index;
		const auto rect = rowRect(index);
		_ripple.start(index, rect.size(), e->pos() - rect.topLeft(), [=] { update(); });
		update();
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
	if (!selectable(index)) {
		return;
	}
	const auto row = _rows[index];
	if (row.heading) {
		const auto from = _disclosure.value(_showMuted ? 1. : 0.);
		_showMuted = !_showMuted;
		_disclosure.start([=] { update(); }, from, _showMuted ? 1. : 0.,
			180, anim::easeOutCirc);
		refresh();
	} else if (row.section == StatusSection::Mine && !row.count) {
		ShowStatusComposer(_overlayParent, _core);
	} else {
		Ui::CreateChild<StatusViewer>(_overlayParent, _core,
			row.section == StatusSection::Mine ? QString() : row.sender);
	}
}

void StatusList::keyPressEvent(QKeyEvent *e) {
	const auto key = e->key();
	if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
		activate(std::max(_selected, 0));
	} else if (key == Qt::Key_Up || key == Qt::Key_Down) {
		const auto step = key == Qt::Key_Up ? -1 : 1;
		for (auto next = _selected < 0 ? 0 : _selected + step;
			next >= 0 && next < int(_rows.size());
			next += step) {
			if (selectable(next)) {
				_selected = next;
				_scroll->scrollToY(_tops[next], _tops[next + 1]);
				update();
				break;
			}
		}
	} else {
		RpWidget::keyPressEvent(e);
	}
}

StatusLayer::StatusLayer(QWidget *parent, not_null<Bridge::Core*> core)
: LayerPanel(parent, u"Status"_q)
, _scroll(this, st::dialogsScrollArea)
, _close(this, st::infoBoxClose) {
	setObjectName(u"statusLayer"_q);
	_list = _scroll->setOwnedWidget(object_ptr<StatusList>(
		_scroll.data(),
		parent,
		core,
		StatusList::Place::Popup));
	_list->show();
	_close->setAccessibleName(u"Close status"_q);
	_close->setClickedCallback([=] { dismiss(); });
	setCloseShown(false); // the one above also lets go of the list
	const auto escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
	escape->setContext(Qt::WidgetWithChildrenShortcut);
	connect(escape, &QShortcut::activated, this, [=] { dismiss(); });
	_list->rowsHeightChanges() | rpl::on_next([=] { relayout(); }, lifetime());
	relayout();
	show();
	Ui::Whatagram::FadeInLayer(this);
	focusList();
}

void StatusLayer::focusList() {
	raise();
	_list->setFocus(Qt::ShortcutFocusReason);
}

void StatusLayer::dismiss() {
	_list->clearFocus();
	close();
}

int StatusLayer::layoutContent(int left, int top, int width) {
	const auto panelWidth = std::max(0, width + st::forwardPadding.left() + st::forwardPadding.right());
	// As tall as the list, up to a limit or the window's own height.
	const auto available = height() - 2 * st::forwardMargin - st::forwardTitleHeight - st::forwardRadius;
	const auto viewport = std::max(
		std::min({ _list->rowsHeight(), available, int(st::statusPopupMaxHeight) }),
		0);
	const auto x = left - st::forwardPadding.left();
	_scroll->setGeometry(x, top, panelWidth, viewport);
	_close->moveToLeft(x + panelWidth - _close->width(), top - st::forwardTitleHeight);
	return viewport + st::forwardRadius;
}

StatusViewer::StatusViewer(
	QWidget *parent,
	not_null<Bridge::Core*> core,
	const QString &sender,
	Range range)
: RpWidget(parent)
, _core(core)
, _range(range)
, _close(this, st::mediaViewClose)
, _menu(this, st::statusMore)
, _mute(this, st::statusVolume)
, _download(this, st::statusDownload)
, _previousButton(this, st::statusPrevious)
, _nextButton(this, st::statusNext)
, _react(object_ptr<StatusEmojiButton>(this, st::statusReact))
, _send(this, st::statusSend)
, _reply(this, st::statusReplyField, rpl::single(u"Reply to status\u2026"_q)) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setGeometry(parent->rect());
	loadAudioSettings();

	_close->setClickedCallback([=] { close(); });
	_close->setToolTip(u"Close (Esc)"_q);
	_menu->setAccessibleName(u"Status options"_q);
	_menu->setToolTip(u"Status options"_q);
	_menu->setClickedCallback([=] { showMenu(); });
	_mute->setAccessibleName(u"Mute or unmute status audio"_q);
	_mute->setClickedCallback([=] { toggleAudioMute(); });
	_mute->installEventFilter(this);
	_download->setAccessibleName(u"Save status"_q);
	_download->setToolTip(u"Save as (Ctrl+S)"_q);
	_download->setClickedCallback([=] { save(); });
	_previousButton->setAccessibleName(u"Previous status"_q);
	_previousButton->setToolTip(u"Previous (Left)"_q);
	_previousButton->setClickedCallback([=] { previous(); });
	_nextButton->setAccessibleName(u"Next status"_q);
	_nextButton->setToolTip(u"Next (Right)"_q);
	_nextButton->setClickedCallback([=] { next(); });
	_react->setAccessibleName(u"Emoji and reactions"_q);
	_react->setToolTip(u"Emoji & reactions"_q);
	_send->setAccessibleName(u"Send reply"_q);
	_send->setToolTip(u"Send reply"_q);

	_reply->installEventFilter(this);
	_reply->changes() | rpl::on_next([=] { updateSendState(); }, lifetime());
	updateSendState();
	const auto send = [=] {
		if (_index < int(_items.size()) && !_reply->getLastText().trimmed().isEmpty()) {
			_core->replyStatus(_items[_index].id, _reply->getLastText());
			_reply->setText(QString());
			closeEmojiPicker();
			setFocus();
		}
	};
	_send->setClickedCallback(send);
	_reply->submits() | rpl::on_next(send, lifetime());
	_react->setClickedCallback([=] { toggleEmojiPicker(); });

	_text = new QLabel(this);
	_text->setAlignment(Qt::AlignCenter);
	_text->setTextFormat(Qt::RichText);
	_text->setWordWrap(true);
	_text->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
	_text->installEventFilter(this);
	connect(_text, &QLabel::linkHovered, this, [=](const QString &url) { _hoveredLink = url; });
	connect(_text, &QLabel::linkActivated, this, [](const QString &url) { QDesktopServices::openUrl(QUrl(url)); });

	const auto exit = new QShortcut(QKeySequence(Qt::Key_Escape), this);
	exit->setContext(Qt::WidgetWithChildrenShortcut);
	connect(exit, &QShortcut::activated, this, [=] { close(); });

	_timer.setSingleShot(true);
	connect(&_timer, &QTimer::timeout, this, [=] { next(); });
	_tick.setInterval(33);
	connect(&_tick, &QTimer::timeout, this, [=] {
		// Only what moves: the rest is repainted with everything under it.
		const auto r = contentRect();
		update(QRect(r.x(), r.y(), r.width(), 14));
		if (_loading) {
			update(loadingRect());
		} else if (hasAudio() && _items[_index].kind != Bridge::Kind::Video) {
			update(wavesRect());
		}
	});

	_owner = _core->statuses().owner;
	_core->statusesChanged() | rpl::on_next([=] { reconcile(); }, lifetime());
	// A finished download arrives as a change of that status message: show
	// the full photo or video at once instead of the blurry thumbnail
	// until the next list refresh.
	_core->messagesChanged() | rpl::on_next([=](const Bridge::MessagesChanged &event) {
		if (_closing || !_loading || event.chat != StatusChat() || _index >= int(_items.size())) {
			return;
		}
		if (event.ids.isEmpty() || event.ids.contains(_items[_index].id)) {
			reconcile();
		}
	}, lifetime());
	_core->mediaFailed() | rpl::on_next([=](const Bridge::MediaFailed &event) {
		if (!_closing && _loading && event.chat == StatusChat()
			&& _index < int(_items.size()) && event.id == _items[_index].id) {
			failed();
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
	_core->pictureChanged() | rpl::on_next([=] {
		_cardStale = true;
		update();
	}, lifetime());
	updateAudioControls();
	RpWidget::show();
	raise();
	Ui::Whatagram::FadeInLayer(this);
	setFocus();
	_sender = (sender == _owner) ? QString() : sender;
	_order = playableAuthors();
	setAuthor(_sender);
}

StatusViewer::~StatusViewer() {
	_closing = true;
	_timer.stop();
	_tick.stop();
	_popupMenu.reset();
	closeEmojiPicker();
	stopPlayback();
	Ui::Whatagram::ReleaseVideoFrame(_videoFrame);
}

void StatusViewer::loadAudioSettings() {
	const auto settings = Core::SettingsFile();
	_volume = std::clamp(settings.value(u"status/volume"_q, 1.).toDouble(), 0., 1.);
	_muted = settings.value(u"status/muted"_q, false).toBool();
}

void StatusViewer::saveAudioSettings() const {
	auto settings = Core::SettingsFile();
	settings.setValue(u"status/volume"_q, _volume);
	settings.setValue(u"status/muted"_q, _muted);
}

bool StatusViewer::hasAudio() const {
	if (_index >= int(_items.size())) {
		return false;
	}
	const auto kind = _items[_index].kind;
	return kind == Bridge::Kind::Video
		|| kind == Bridge::Kind::Voice
		|| kind == Bridge::Kind::Audio;
}

void StatusViewer::updateAudioControls() {
	const auto audio = hasAudio();
	_mute->setVisible(audio);
	_mute->setIconOverride(
		_muted ? &st::mediaViewVolumeOffIcon : nullptr,
		_muted ? &st::mediaViewVolumeOffIcon : nullptr);
	_mute->setToolTip(_muted ? u"Unmute audio (M)"_q : u"Mute audio (M)"_q);
	if (_audio) {
		_audio->setVolume(float(_volume));
		_audio->setMuted(_muted);
	}
}

void StatusViewer::toggleAudioMute() {
	_muted = !_muted;
	if (!_muted && _volume <= 0.) {
		_volume = 0.5;
	}
	updateAudioControls();
	saveAudioSettings();
	update();
}

void StatusViewer::setAudioVolumeAt(int x) {
	const auto r = volumeSliderRect();
	if (r.isEmpty()) {
		return;
	}
	_volume = std::clamp(double(x - r.x()) / std::max(r.width(), 1), 0., 1.);
	_muted = (_volume <= 0.);
	updateAudioControls();
	saveAudioSettings();
	update();
}

void StatusViewer::leaveEventHook(QEvent *e) {
	if (_volumeOver && !_adjustingVolume) {
		_volumeOver = false;
		update();
	}
	RpWidget::leaveEventHook(e);
}

bool StatusViewer::eventFilter(QObject *watched, QEvent *e) {
	if (watched == _mute.data() && e->type() == QEvent::Enter && !_volumeOver) {
		_volumeOver = true;
		update();
	}
	if (watched == _reply && (e->type() == QEvent::FocusIn || e->type() == QEvent::FocusOut)) {
		QTimer::singleShot(0, this, [=] {
			updatePause();
			update();
		});
	} else if (watched == _text
		&& (e->type() == QEvent::MouseButtonPress || e->type() == QEvent::MouseButtonRelease)) {
		const auto me = static_cast<QMouseEvent*>(e);
		if (me->button() == Qt::LeftButton && _hoveredLink.isEmpty()) {
			const auto mappedPos = _text->mapTo(this, me->position());
			auto forwarded = QMouseEvent(
				me->type(),
				mappedPos,
				me->globalPosition(),
				me->button(),
				me->buttons(),
				me->modifiers());
			if (e->type() == QEvent::MouseButtonPress) {
				mousePressEvent(&forwarded);
			} else {
				mouseReleaseEvent(&forwarded);
			}
			return true;
		}
	}
	return RpWidget::eventFilter(watched, e);
}

void StatusViewer::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	if (_index < int(_items.size()) && _arrowsFit != StatusArrowsFit(width(), metrics())) {
		updateArrows();
	}
	layoutControls();
}

void StatusViewer::updateArrows() {
	_arrowsFit = StatusArrowsFit(width(), metrics());
	const auto authors = _arrowsFit ? playableAuthors() : std::vector<QString>();
	const auto reachable = [&](int step) {
		const auto at = _index + step;
		return _arrowsFit
			&& ((at >= 0 && at < int(_items.size())) || StatusNeighbour(_order, authors, _sender, step));
	};
	_previousButton->setVisible(reachable(-1));
	_nextButton->setVisible(reachable(1));
}

namespace {

// Sizes of the viewer follow the interface scale.
[[nodiscard]] int Px(int value) {
	return style::ConvertScale(value);
}

} // namespace

StatusMetrics StatusViewer::metrics() const {
	const auto scaled = [](int value) { return style::ConvertScale(value); };
	const auto base = StatusMetrics();
	return {
		.top = scaled(base.top),
		.bottom = scaled(base.bottom),
		.margin = scaled(base.margin),
		.arrows = scaled(base.arrows),
		.arrowsFrom = scaled(base.arrowsFrom),
		.minWidth = scaled(base.minWidth),
		.minHeight = scaled(base.minHeight),
		.maxWidth = scaled(base.maxWidth),
		.closeSize = st::mediaViewClose.width,
	};
}

QRect StatusViewer::contentRect() const {
	const auto shift = _slide.animating() ? int(std::lround(_slideBy * (1. - _slide.value(1.)))) : 0;
	return StatusFrame(size(), _shape, metrics()).translated(shift, 0);
}

QSize StatusViewer::largestMedia() const {
	return StatusLargestFrame(size(), metrics()) * style::DevicePixelRatio();
}

void StatusViewer::setShape(QSize media) {
	if (media.isEmpty() || _shape == media) {
		return;
	}
	const auto was = contentRect();
	_shape = media;
	_cardStale = true;
	if (contentRect() != was) {
		layoutControls();
		update();
	}
}

void StatusViewer::setImage(QImage image) {
	_image = std::move(image);
	_cardStale = true;
	setShape(_image.size());
}

QRect StatusViewer::loadingRect() const {
	return QRect(contentRect().center() - QPoint(20, 20), QSize(40, 40));
}

QRect StatusViewer::wavesRect() const {
	return QRect(contentRect().center() - QPoint(90, 70), QSize(180, 140));
}

QRect StatusViewer::volumeSliderRect() const {
	const auto r = contentRect();
	// A narrow frame keeps the place for the name until it is wanted.
	if (!hasAudio() || (r.width() < style::ConvertScale(420) && !_volumeOver && !_adjustingVolume)) {
		return QRect();
	}
	const auto size = QSize(Px(56), Px(20));
	return QRect(QPoint(_mute->x() - size.width() - Px(6), _mute->y() + (_mute->height() - size.height()) / 2), size);
}

QRect StatusViewer::retryRect() const {
	if (!_failed) {
		return QRect();
	}
	const auto r = contentRect();
	return QRect(r.center().x() - Px(70), r.center().y() + Px(24), Px(140), Px(34));
}

QRect StatusViewer::viewersRect() const {
	if (_index >= int(_items.size()) || !_items[_index].fromMe) {
		return QRect();
	}
	const auto r = contentRect();
	return QRect(r.center().x() - Px(68), r.bottom() + Px(8), Px(136), Px(36));
}

QRect StatusViewer::composerRect() const {
	if (_index >= int(_items.size()) || _items[_index].fromMe) {
		return QRect();
	}
	const auto r = contentRect();
	const auto width = std::min(r.width(), Px(560));
	return QRect(r.x() + (r.width() - width) / 2, r.bottom() + Px(8), width, Px(40));
}

int StatusViewer::feedbackBottomInset() const {
	return height() - (contentRect().bottom() + Px(8));
}

void StatusViewer::updateSendState() {
	if (!_send || !_reply) {
		return;
	}
	const auto hasText = !_reply->getLastText().trimmed().isEmpty();
	_send->setDisabled(!hasText);
	_send->setIconOverride(
		hasText ? nullptr : &st::statusSendDisabled,
		hasText ? nullptr : &st::statusSendDisabled);
	_send->setCursor(hasText ? style::cur_pointer : style::cur_default);
}

void StatusViewer::closeEmojiPicker() {
	if (!_emojiPopup) {
		return;
	}
	_emojiPopup.reset();
	_popup = false;
	updatePause();
}

void StatusViewer::toggleEmojiPicker() {
	if (_emojiPopup) {
		closeEmojiPicker();
		return;
	}
	if (_index >= int(_items.size()) || _items[_index].fromMe) {
		return;
	}
	const auto id = _items[_index].id;
	const auto panelW = std::min(History::EmojiPanel::NaturalWidth() + 16, std::max(width() - 24, 240));
	const auto reactBarH = 44;
	const auto panelH = std::min(300, std::max(height() - 160, 180));
	const auto totalH = reactBarH + panelH;

	_emojiPopup = base::make_unique_q<Ui::RpWidget>(this);
	auto *popup = _emojiPopup.get();
	popup->resize(panelW, totalH);
	popup->paintRequest() | rpl::on_next([popup, reactBarH] {
		auto p = QPainter(popup);
		auto hq = PainterHighQualityEnabler(p);
		p.setBrush(st::boxBg);
		p.setPen(QPen(st::shadowFg, 1.));
		p.drawRoundedRect(popup->rect().adjusted(0, 0, -1, -1), st::forwardRadius, st::forwardRadius);
		p.fillRect(10, reactBarH - 1, popup->width() - 20, 1, st::menuSeparatorFg);
	}, popup->lifetime());

	const auto reactions = std::array{
		u"\U0001F44D"_q,
		u"\u2764\uFE0F"_q,
		u"\U0001F602"_q,
		u"\U0001F62E"_q,
		u"\U0001F622"_q,
		u"\U0001F64F"_q,
	};
	const auto btnW = (panelW - 16) / int(reactions.size());
	for (auto i = 0; i != int(reactions.size()); ++i) {
		const auto emoji = reactions[i];
		auto *btn = Ui::CreateChild<Ui::AbstractButton>(popup);
		btn->setGeometry(8 + i * btnW, 4, btnW, reactBarH - 8);
		btn->setCursor(style::cur_pointer);
		btn->setToolTip(u"Quick reaction"_q);
		btn->paintRequest() | rpl::on_next([btn, emoji] {
			auto p = QPainter(btn);
			if (btn->isOver() || btn->isDown()) {
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(st::windowBgOver);
				p.drawRoundedRect(btn->rect(), 8, 8);
			}
			auto f = p.font();
			f.setPixelSize(20);
			p.setFont(f);
			p.setPen(st::boxTextFg);
			p.drawText(btn->rect(), Qt::AlignCenter, emoji);
		}, btn->lifetime());
		btn->setClickedCallback([=] {
			_core->reactStatus(id, emoji);
			closeEmojiPicker();
		});
		btn->show();
	}

	auto *panel = Ui::CreateChild<History::EmojiPanel>(popup);
	panel->refreshRecent();
	panel->setGeometry(8, reactBarH + 4, panelW - 16, panelH - 12);
	panel->chosen() | rpl::on_next([=](EmojiPtr emoji) {
		if (!emoji || !_reply) {
			return;
		}
		History::RememberEmoji(emoji);
		_reply->textCursor().insertText(emoji->text());
		_reply->setFocus();
	}, popup->lifetime());
	panel->show();

	const auto cr = composerRect();
	const auto x = std::clamp(cr.right() + 1 - panelW, 8, std::max(width() - panelW - 8, 8));
	const auto y = std::max(8, cr.top() - totalH - 8);
	popup->move(x, y);
	popup->show();
	popup->raise();
	_popup = true;
	updatePause();
}

void StatusViewer::layoutControls() {
	if (!_menu || !_text) {
		return;
	}
	_close->moveToRight(0, 0);
	const auto r = contentRect();
	_menu->move(r.right() - _menu->width() - Px(6), r.top() + Px(20));
	_download->move(_menu->x() - _download->width() - Px(2), r.top() + Px(20));
	_mute->move(_download->x() - _mute->width() - Px(2), r.top() + Px(20));
	_text->setGeometry(r.adjusted(Px(24), Px(68), -Px(24), -Px(20)));
	// These two stay put: the next click lands on the same place.
	const auto middle = metrics().top + StatusLargestFrame(size(), metrics()).height() / 2;
	const auto side = (metrics().arrows - _nextButton->width()) / 2;
	_previousButton->move(side, middle - _previousButton->height() / 2);
	_nextButton->move(width() - side - _nextButton->width(), middle - _nextButton->height() / 2);
	const auto cr = composerRect().isEmpty() ? QRect(r.left(), r.bottom() + Px(8), r.width(), Px(40)) : composerRect();
	_send->move(cr.right() + 1 - Px(4) - _send->width(), cr.y() + (cr.height() - _send->height()) / 2);
	_react->move(_send->x() - Px(2) - _react->width(), cr.y() + (cr.height() - _react->height()) / 2);
	const auto replyW = std::max(1, _react->x() - cr.x() - Px(4));
	_reply->setGeometry(cr.x() + Px(2), cr.y() + (cr.height() - Px(36)) / 2, replyW, Px(36));
	if (_emojiPopup && _emojiPopup->isVisible()) {
		const auto x = std::clamp(cr.right() + 1 - _emojiPopup->width(), 8, std::max(width() - _emojiPopup->width() - 8, 8));
		const auto y = std::max(8, cr.top() - _emojiPopup->height() - 8);
		_emojiPopup->move(x, y);
		_emojiPopup->raise();
	}
}

std::vector<QString> StatusViewer::playableAuthors() const {
	// Ours (kept under no sender) are played on their own.
	if (_range == Range::OneContact || _sender.isEmpty()) {
		return { _sender };
	}
	auto out = std::vector<QString>();
	const auto authors = CollectStatusAuthors(_core);
	const auto includeMuted = ranges::any_of(authors, [&](const StatusAuthor &a) {
		return a.section == StatusSection::Muted && a.sender == _sender;
	});
	for (const auto &author : authors) {
		if (author.section == StatusSection::Mine
			|| (author.section == StatusSection::Muted && !includeMuted)) {
			continue;
		}
		out.push_back(author.sender);
	}
	return out;
}

void StatusViewer::setAuthor(const QString &sender, bool startAtEnd) {
	_sender = sender;
	_items.clear();
	const auto &snapshot = _core->statuses();
	for (const auto &item : snapshot.items) {
		if (sender.isEmpty() ? item.fromMe : (!item.fromMe && item.sender == sender)) {
			_items.push_back(item);
		}
	}
	if (_items.empty()) {
		close();
		return;
	}
	if (startAtEnd) {
		showAt(int(_items.size()) - 1);
		return;
	}
	const auto unseen = ranges::find_if(_items, [&](const Bridge::Message &item) {
		return !item.fromMe && !snapshot.viewed.contains(item.id);
	});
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
	if (_loading && _index < int(_items.size()) && _index != index) {
		// Skipped before its media loaded: it was still opened. Marked once
		// showAt is done, since the change notification reconciles _items.
		QTimer::singleShot(0, this, [core = _core, id = _items[_index].id] {
			core->markStatusViewed(id, SendStatusViewReceipts());
		});
	}
	++_generation;
	_timer.stop();
	stopPlayback();
	_ready = false;
	_popupMenu.reset();
	closeEmojiPicker();
	_popup = false;
	_adjustingVolume = false;
	_saveWhenReady = false;
	_index = index;
	_videoImage = _backdrop = {};
	_videoStale = false;
	_cardStale = true;
	Ui::Whatagram::ReleaseVideoFrame(_videoFrame);
	_ready = _failed = _loading = _held = false;
	_downloadProgress = 0.;
	_reply->setText(QString());
	const auto &item = _items[_index];
	const auto visual = item.media && (item.kind == Bridge::Kind::Image || item.kind == Bridge::Kind::Video);
	_image = visual ? QImage::fromData(item.media->thumbnail) : QImage();
	_shape = visual ? StatusMediaShape({ item.media->width, item.media->height }, _image.size()) : QSize();
	_title = item.fromMe ? u"My status"_q : _core->chatTitle(item.sender);
	if (_title.isEmpty()) {
		_title = !item.senderName.isEmpty() ? item.senderName : Ui::Whatagram::FallbackTitle(item.sender);
	}
	_duration = item.kind == Bridge::Kind::Text
		? int(std::max(kShowTime, crl::time(item.text.size()) * kTextTimePerChar))
		: int(kShowTime);
	_remaining = _duration;
	_text->setVisible(item.kind == Bridge::Kind::Text);
	if (item.kind == Bridge::Kind::Text) {
		auto font = StatusFont(item.statusFont);
		font.setPixelSize(item.text.size() > 120 ? 20 : item.text.size() > 40 ? 26 : 34);
		_text->setFont(font);
		const auto color = item.statusTextColor ? QColor::fromRgba(item.statusTextColor) : st::mediaviewControlFg->c;
		_text->setStyleSheet(u"color: %1; background: transparent;"_q.arg(color.name()));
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
	_reply->setVisible(!item.fromMe);
	_react->setVisible(!item.fromMe);
	_send->setVisible(!item.fromMe);
	_download->setVisible(item.media.has_value());
	updateArrows();
	updateAudioControls();
	refreshViewers();
	layoutControls();
	load();
}

void StatusViewer::refreshViewers() {
	const auto &current = _items[_index];
	if (current.fromMe) {
		const auto receipts = _core->messageReceipts(StatusChat(), current.id);
		_viewerCount = int(ranges::count_if(receipts, [](const auto &receipt) {
			return receipt.read > 0 || receipt.played > 0;
		}));
	} else {
		_viewerCount = 0;
	}
}

void StatusViewer::reconcile() {
	if (_closing || _index >= int(_items.size())) {
		return;
	}
	const auto &snapshot = _core->statuses();
	if (_owner != snapshot.owner) {
		close();
		return;
	}
	const auto previous = _items[_index];
	auto items = std::vector<Bridge::Message>();
	for (const auto &item : snapshot.items) {
		if (_sender.isEmpty() ? item.fromMe : (!item.fromMe && item.sender == _sender)) {
			items.push_back(item);
		}
	}
	const auto match = ranges::find(items, previous.id, &Bridge::Message::id);
	if (match == items.end()) {
		const auto nextItem = ranges::find_if(items, [&](const auto &item) {
			return std::pair(item.ts, item.seq) > std::pair(previous.ts, previous.seq);
		});
		const auto index = int(nextItem - items.begin());
		_items = std::move(items);
		if (index < int(_items.size())) {
			showAt(index);
		} else {
			_index = int(_items.size());
			next();
		}
		return;
	}
	_index = int(match - items.begin());
	_items = std::move(items);
	refreshViewers();
	const auto &media = _items[_index].media;
	if (_loading && media && media->cached && (!previous.media || !previous.media->cached)) {
		load();
	}
	update();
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
	updateTickTimer();
	const auto generation = _generation;
	// Downloaded in the background since the list was read: open it now.
	auto device = item.media->cached ? nullptr : _core->openMediaStream(StatusChat(), item.id);
	if (!item.media->cached && !device) {
		_core->downloadMedia(StatusChat(), item.id);
		// A request made while connecting (or offline for a moment) fails
		// and nothing asks again: ask every few seconds while this status
		// is still loading; the core joins a download already running.
		const auto id = item.id;
		for (auto i = 1; i <= 10; ++i) {
			QTimer::singleShot(i * 2500, this, [=] {
				if (_generation == generation && _loading && !_closing
					&& _index < int(_items.size()) && _items[_index].id == id
					&& _items[_index].media && !_items[_index].media->cached) {
					_core->downloadMedia(StatusChat(), id);
				}
			});
		}
		QTimer::singleShot(30000, this, [=] {
			if (_generation == generation && _loading && !_player && !_stream) {
				failed();
			}
		});
		return;
	}
	if (!device) {
		device = _core->openMediaStream(StatusChat(), item.id);
	}
	if (!device) {
		failed();
		return;
	}
	if (item.kind == Bridge::Kind::Image) {
		// Shown at once, as Telegram shows a story: a status photo is small,
		// so it is decoded here rather than queued behind the shared
		// background pool (where it waited, blurry, every time), and the
		// last few stay decoded for reopening.
		const auto target = largestMedia();
		const auto key = item.id + u'@' + QString::number(target.width()) + u'x' + QString::number(target.height());
		static auto decoded = std::vector<std::pair<QString, QImage>>();
		if (const auto i = ranges::find(decoded, key, &std::pair<QString, QImage>::first); i != decoded.end()) {
			setImage(i->second);
			ready();
			return;
		}
		if (device->size() <= 4 * 1024 * 1024) {
			auto bytes = device->readAll();
			auto buffer = QBuffer(&bytes);
			buffer.open(QIODevice::ReadOnly);
			auto reader = QImageReader(&buffer);
			reader.setAutoTransform(true);
			const auto size = reader.size();
			if (size.isValid()) {
				const auto rotated = (reader.transformation() & QImageIOHandler::TransformationRotate90);
				const auto box = rotated ? target.transposed() : target;
				const auto scaled = size.scaled(box, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
				if (scaled.width() < size.width() && scaled.height() < size.height()) {
					reader.setScaledSize(scaled);
				}
			}
			auto image = reader.read();
			if (!image.isNull()) {
				decoded.emplace_back(key, image);
				if (decoded.size() > 6) {
					decoded.erase(decoded.begin());
				}
				setImage(std::move(image));
				ready();
				return;
			}
			device = _core->openMediaStream(StatusChat(), item.id);
			if (!device) {
				failed();
				return;
			}
		}
		Ui::Whatagram::ReadMediaPreview(this, std::move(device), largestMedia(), true, [=](QImage image) {
			if (_generation == generation && !_closing) {
				if (image.isNull()) {
					failed();
				} else {
					setImage(std::move(image));
					ready();
				}
			}
		});
		return;
	}
	_stream = std::move(device);
	_player = new QMediaPlayer(this);
	_audio = new QAudioOutput(_player);
	Media::ApplyOutputDevice(_audio);
	_player->setAudioOutput(_audio);
	updateAudioControls();
	if (item.kind == Bridge::Kind::Video) {
		// A photo with music is a video with one still frame, which the
		// player may never hand over while the music plays: decode a sharp
		// frame from the file right away (shown until real frames come),
		// and count the status as loaded once it plays.
		if (auto still = _core->openMediaStream(StatusChat(), item.id)) {
			Ui::Whatagram::ReadVideoPreview(this, std::move(still), item.media->mime, largestMedia(), [=](QImage image) {
				if (_generation == generation && !_closing && !image.isNull() && !_videoFrame.isValid()) {
					setImage(std::move(image));
					update(contentRect());
				}
			});
		}
		connect(_player, &QMediaPlayer::positionChanged, this, [=](qint64 position) {
			if (_generation == generation && !_closing && position > 250) {
				ready();
			}
		});
		const auto sink = new QVideoSink(_player);
		_player->setVideoSink(sink);
		connect(sink, &QVideoSink::videoFrameChanged, this, [=](const QVideoFrame &frame) {
			if (_generation == generation && !_closing && frame.isValid()) {
				_videoFrame = frame;
				_videoStale = _cardStale = true;
				if (_videoImage.isNull()) {
					// Its true shape, whatever the sender stated.
					_videoStale = false;
					_videoImage = _videoFrame.toImage();
					setShape(_videoImage.size());
				}
				ready();
				update(contentRect());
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
		if (_generation == generation && status == QMediaPlayer::EndOfMedia && !_closing) {
			QTimer::singleShot(0, this, [=] { if (generation == _generation) next(); });
		}
	});
	connect(_player, &QMediaPlayer::errorOccurred, this, [=](QMediaPlayer::Error, const QString &) {
		if (_generation == generation && !_closing) {
			failed();
		}
	});
	_player->setSourceDevice(_stream.get(), Ui::Whatagram::MediaHintUrl(item.media->mime));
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
	const auto id = _items[_index].id;
	_core->markStatusViewed(id, SendStatusViewReceipts());
	updatePause();
	update();
	if (std::exchange(_saveWhenReady, false)) {
		const auto generation = _generation;
		QTimer::singleShot(0, this, [=] {
			if (generation == _generation && !_closing) {
				save();
			}
		});
	}
}

void StatusViewer::failed() {
	_loading = false;
	_failed = true;
	_timer.stop();
	updateTickTimer();
	update();
	// Opened is seen, even when the media can't load: otherwise it stays
	// "new" (ring and dot) with no way to clear it.
	if (!_closing && _index < int(_items.size())) {
		_core->markStatusViewed(_items[_index].id, SendStatusViewReceipts());
	}
}

void StatusViewer::updateTickTimer() {
	const auto active = !_closing
		&& !_failed
		&& (_loading || (_ready && !_paused && !_held && !_popup && !(_reply && _reply->hasFocus())));
	if (active) {
		if (!_tick.isActive()) {
			_tick.start();
		}
	} else if (_tick.isActive()) {
		_tick.stop();
	}
}

void StatusViewer::updatePause() {
	if (!_ready || _failed || _closing) {
		updateTickTimer();
		return;
	}
	const auto pause = _paused || _held || _popup || (_reply && _reply->hasFocus());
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
	updateTickTimer();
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
	} else if (const auto after = StatusNeighbour(_order, playableAuthors(), _sender, 1)) {
		moveToAuthor(*after, 1);
	} else {
		close();
	}
}

void StatusViewer::previous() {
	if (_closing) {
		return;
	}
	if (_index > 0) {
		showAt(_index - 1);
	} else if (const auto before = StatusNeighbour(_order, playableAuthors(), _sender, -1)) {
		moveToAuthor(*before, -1);
	} else if (!_items.empty()) {
		showAt(0);
	}
}

void StatusViewer::moveToAuthor(const QString &sender, int step) {
	const auto shown = [&] {
		const auto r = contentRect();
		return r.united(composerRect()).united(viewersRect());
	};
	const auto to = QString(sender); // may be inside _order
	const auto animated = isVisible() && !anim::Disabled() && !_items.empty() && !graphicsEffect();
	auto from = QPixmap();
	const auto was = shown().intersected(rect());
	if (animated) {
		closeEmojiPicker();
		_grabbing = true;
		from = Ui::GrabWidget(this, was);
		_grabbing = false;
	}
	_slide.stop();
	setAuthor(to, step < 0);
	if (!animated || _closing) {
		return;
	}
	_slideFrom = std::move(from);
	_slideFromAt = was.topLeft();
	// Side by side on their way: the two never overlap.
	_slideBy = step * ((was.width() + shown().width()) / 2 + style::ConvertScale(24));
	_slide.start([=] {
		if (!_slide.animating()) {
			_slideFrom = QPixmap();
		}
		layoutControls();
		update();
	}, 0., 1., kSlideDuration, anim::easeOutCirc);
	layoutControls();
	update();
}

void StatusViewer::close() {
	if (_closing) {
		return;
	}
	_closing = true;
	_timer.stop();
	_tick.stop();
	_popupMenu.reset();
	closeEmojiPicker();
	stopPlayback();
	Ui::Whatagram::FadeOutLayer(this);
}

void StatusViewer::showMenu() {
	const auto item = _items[_index];
	const auto generation = _generation;
	_popupMenu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	if (item.media) {
		_popupMenu->addAction(u"Save as…"_q, [=] { save(); }, &st::menuIconDownload);
	}
	_popupMenu->addAction(u"Forward…"_q, [=] {
		const auto box = Ui::CreateChild<ForwardBox>(this, _core);
		_paused = true;
		box->chosen() | rpl::on_next(crl::guard(this, [=](const QString &chat) {
			if (!_closing && generation == _generation) {
				_core->forward(StatusChat(), item.id, { chat });
			}
		}), box->lifetime());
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
				[=] {
					if (!_closing && generation == _generation) {
						_core->revokeStatus(item.id);
					}
				});
			QObject::connect(box, &QObject::destroyed, this, [=] {
				_paused = false;
				updatePause();
			});
		}, &st::menuIconDelete);
	} else {
		const auto muted = _core->statuses().muted.contains(item.sender);
		_popupMenu->addAction(muted ? u"Unmute status updates"_q : u"Mute status updates"_q, [=] { _core->muteStatus(item.sender, !muted); }, muted ? &st::menuIconUnmute : &st::menuIconMute);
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
			_popupMenu->addAction((name.isEmpty() ? Ui::Whatagram::FallbackTitle(receipt.participant) : name) + u" \u00B7 "_q + Ago(when), [] {});
		}
	}
	if (_popupMenu->empty()) {
		_popupMenu->addAction(u"No views yet"_q, [] {})->setEnabled(false);
	}
	_popup = true;
	updatePause();
	_popupMenu->setDestroyedCallback(crl::guard(this, [=] { _popup = false; updatePause(); }));
	const auto vr = viewersRect();
	_popupMenu->popup(mapToGlobal(QPoint(vr.x(), vr.y())));
}

void StatusViewer::save() {
	if (_index >= int(_items.size()) || !_items[_index].media) {
		return;
	}
	const auto item = _items[_index];
	auto device = _core->openMediaStream(StatusChat(), item.id);
	if (!device) {
		_saveWhenReady = _loading;
		ShowFeedbackToast(
			this,
			_loading ? u"It will be saved once it is downloaded."_q : u"The file is not downloaded yet."_q,
			FeedbackCategory::Storage,
			_loading ? FeedbackSeverity::RoutineInfo : FeedbackSeverity::Warning);
		return;
	}
	const auto video = (item.kind == Bridge::Kind::Video);
	const auto suffix = QMimeDatabase().mimeTypeForName(item.media->mime.section(u';', 0, 0)).preferredSuffix();
	const auto ext = !suffix.isEmpty()
		? suffix
		: video
		? u"mp4"_q
		: (item.kind == Bridge::Kind::Image)
		? u"jpg"_q
		: u"ogg"_q;
	_popup = true;
	updatePause();
	const auto guard = QPointer<StatusViewer>(this);
	const auto generation = _generation;
	const auto stream = std::shared_ptr<QIODevice>(std::move(device));
	Viewer::SaveMedia(
		this,
		this,
		u"status_%1.%2"_q
			.arg(QDateTime::currentDateTime().toString(u"yyyyMMdd_HHmmss"_q))
			.arg(ext),
		video,
		[=](const QString &path) { return Ui::Whatagram::CopyDeviceToFile(*stream, path); });
	if (!guard || _closing || generation != _generation) {
		return;
	}
	_popup = false;
	updatePause();
}

void StatusViewer::paintBackdrop(QPainter &p, QSize size, const QImage &media) {
	if (_backdrop.isNull()) {
		_backdrop = Images::Blur(media.scaled(
			QSize(48, 48),
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation
		).convertToFormat(QImage::Format_RGB32)); // with alpha its edges go dark
	}
	const auto cover = _backdrop.size().scaled(size, Qt::KeepAspectRatioByExpanding);
	p.drawImage(QRect(QPoint((size.width() - cover.width()) / 2, (size.height() - cover.height()) / 2), cover), _backdrop);
	p.fillRect(QRect(QPoint(), size), QColor(0, 0, 0, 96));
}

void StatusViewer::refreshCard() {
	const auto size = contentRect().size();
	const auto ratio = style::DevicePixelRatio();
	if (!_cardStale && _card.size() == size * ratio) {
		return;
	}
	_cardStale = false;
	if (std::exchange(_videoStale, false)) {
		// toImage() also turns the frame upright (phones record rotated).
		if (auto image = _videoFrame.toImage(); !image.isNull()) {
			_videoImage = std::move(image);
		}
	}
	if (_card.size() != size * ratio) {
		_card = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	}
	_card.setDevicePixelRatio(ratio);
	const auto &item = _items[_index];
	const auto full = QRect(QPoint(), size);
	{
		auto p = QPainter(&_card);
		auto hq = PainterHighQualityEnabler(p);
		const auto visual = (item.kind == Bridge::Kind::Image) || (item.kind == Bridge::Kind::Video);
		p.fillRect(full, visual
			? st::mediaviewVideoBg->c
			: item.statusBackground
			? QColor::fromRgba(item.statusBackground)
			: TextBackground(item.id));
		if (const auto &media = !_videoImage.isNull() ? _videoImage : _image; visual && !media.isNull()) {
			const auto rect = StatusMediaRect(size, media.size());
			if (rect != full) {
				paintBackdrop(p, size, media);
			}
			// Not here yet: its tiny thumbnail, blurred as in the chats.
			p.drawImage(rect, Ui::Whatagram::ShouldBlurThumbnail(media)
				? Ui::Whatagram::BlurThumbnail(media)
				: media);
		} else if (item.kind == Bridge::Kind::Voice || item.kind == Bridge::Kind::Audio) {
			const auto photo = style::ConvertScale(96);
			Ui::Whatagram::PaintInitialsUserpic(
				p,
				(size.width() - photo) / 2,
				size.height() / 2 - style::ConvertScale(56) - photo,
				photo,
				item.fromMe ? _owner : item.sender,
				_title);
		}
		const auto shade = [&](QRect rect, QColor color, bool down) {
			auto clear = color;
			clear.setAlpha(0);
			auto gradient = QLinearGradient(rect.topLeft(), rect.bottomLeft());
			gradient.setColorAt(0., down ? clear : color);
			gradient.setColorAt(1., down ? color : clear);
			p.fillRect(rect, gradient);
		};
		if (visual) {
			// The name and the buttons stay readable over a bright picture.
			shade(QRect(0, 0, size.width(), std::min(style::ConvertScale(112), size.height())), QColor(0, 0, 0, 150), false);
		}
		if (item.kind != Bridge::Kind::Text && !item.text.isEmpty()) {
			const auto width = std::min(size.width() - 28, style::ConvertScale(640));
			const auto flags = int(Qt::AlignHCenter | Qt::AlignBottom | Qt::TextWordWrap);
			const auto room = QRect((size.width() - width) / 2, size.height() / 2, width, size.height() / 2 - 14);
			const auto text = QFontMetrics(st::normalFont->f).boundingRect(room, flags, item.text);
			const auto height = std::min(text.height(), room.height()) + style::ConvertScale(56);
			auto bottom = st::mediaviewCaptionBg->c;
			bottom.setAlpha(std::max(bottom.alpha(), 210));
			shade(QRect(0, size.height() - height, size.width(), height), bottom, true);
			p.setFont(st::normalFont);
			p.setPen(st::mediaviewCaptionFg);
			p.setClipRect(QRect(0, room.y(), size.width(), size.height() - room.y()));
			p.drawText(room, flags, item.text);
		}
	}
	if (_corners[0].isNull()) {
		_corners = Images::CornersMask(st::statusFrameRadius);
	}
	_card = Images::Round(std::move(_card), _corners);
	_card.setDevicePixelRatio(ratio);
}

void StatusViewer::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	if (!_grabbing) {
		p.fillRect(e->rect(), st::mediaviewBg);
	}
	if (_index >= int(_items.size())) {
		return;
	}
	const auto &item = _items[_index];
	const auto content = contentRect();
	auto hq = PainterHighQualityEnabler(p);
	if (_slide.animating() && !_grabbing && !_slideFrom.isNull()) {
		const auto gone = _slide.value(1.);
		p.setOpacity(1. - gone);
		p.drawPixmap(_slideFromAt - QPoint(int(std::lround(_slideBy * gone)), 0), _slideFrom);
		p.setOpacity(1.);
	}
	for (const auto button : { _previousButton.data(), _nextButton.data() }) {
		if (!_grabbing && !button->isHidden()) {
			const auto size = st::statusNext.rippleAreaSize;
			p.setPen(Qt::NoPen);
			p.setBrush(st::mediaviewControlBg);
			p.drawEllipse(QRect(button->pos() + st::statusNext.rippleAreaPosition, QSize(size, size)));
		}
	}
	refreshCard();
	p.drawImage(content.topLeft(), _card);
	if (_loading || _failed) {
		p.setPen(st::mediaviewControlFg);
		p.setFont(st::normalFont);
		if (_loading) {
			p.setPen(QPen(st::mediaviewControlFg->c, 3));
			const auto ring = loadingRect().adjusted(4, 4, -4, -4);
			const auto sweep = _downloadProgress > 0. ? int(5760 * std::clamp(_downloadProgress, 0., 1.)) : 1440;
			p.drawArc(ring, int((crl::now() % 1000) * 5760 / 1000), sweep);
		} else {
			p.drawText(content, Qt::AlignCenter, u"Could not load this status."_q);
			if (const auto r = retryRect(); !r.isEmpty()) {
				p.setPen(Qt::NoPen);
				auto pillBg = st::mediaviewControlBg->c;
				pillBg.setAlpha(std::max(pillBg.alpha(), 170));
				p.setBrush(pillBg);
				p.drawRoundedRect(r, r.height() / 2., r.height() / 2.);
				p.setFont(st::semiboldFont);
				p.setPen(st::mediaviewControlFg);
				p.drawText(r, Qt::AlignCenter, u"Retry"_q);
			}
		}
	} else if (item.kind == Bridge::Kind::Voice || item.kind == Bridge::Kind::Audio) {
		const auto bars = item.media ? item.media->waveform : QByteArray();
		const auto center = content.center();
		const auto ratio = progress();
		for (auto i = 0; i != 28; ++i) {
			const auto sample = bars.isEmpty() ? 22 + ((i * 23 + i * i * 5) % 48) : int(uchar(bars[i * bars.size() / 28]));
			const auto height = std::max(3, sample / 2);
			p.setPen(QPen(
				i < int(28 * ratio) ? st::mediaviewPlaybackActive->c : st::mediaviewPlaybackInactiveOver->c,
				3,
				Qt::SolidLine,
				Qt::RoundCap));
			p.drawLine(center.x() + (i - 14) * 6, center.y() - height / 2, center.x() + (i - 14) * 6, center.y() + height / 2);
		}
	}

	const auto count = int(_items.size());
	const auto slot = double(std::max(content.width() - 16, 1)) / count;
	const auto gap = std::min(4., slot * .18);
	auto trackColor = st::mediaviewControlFg->c;
	trackColor.setAlpha(100);
	for (auto i = 0; i != count; ++i) {
		const auto bar = QRectF(content.x() + 8 + i * slot, content.y() + 8, slot - gap, 3);
		p.fillRect(bar, trackColor);
		auto filled = bar;
		filled.setWidth(bar.width() * (i < _index ? 1. : i == _index ? progress() : 0.));
		p.fillRect(filled, st::mediaviewControlFg);
	}
	const auto photo = int(st::statusFramePhoto);
	const auto photoTop = _menu->y() + (_menu->height() - photo) / 2;
	Ui::Whatagram::PaintInitialsUserpic(p, content.x() + 12, photoTop, photo, item.fromMe ? _owner : item.sender, _title);
	const auto slider = volumeSliderRect();
	const auto buttons = !slider.isEmpty()
		? slider.x()
		: hasAudio()
		? _mute->x()
		: item.media
		? _download->x()
		: _menu->x();
	const auto textLeft = content.x() + 12 + photo + 10;
	const auto textWidth = std::max(buttons - 8 - textLeft, 0);
	const auto textTop = photoTop + (photo - st::semiboldFont->height - st::normalFont->height) / 2;
	p.setFont(st::semiboldFont);
	p.setPen(st::mediaviewControlFg);
	p.drawText(textLeft, textTop + st::semiboldFont->ascent, st::semiboldFont->elided(_title, textWidth));
	p.setFont(st::normalFont);
	p.setPen(st::mediaviewPlaybackProgressFg);
	p.drawText(textLeft, textTop + st::semiboldFont->height + st::normalFont->ascent, st::normalFont->elided(item.deleted
		? (Ago(item.ts) + u" \u00B7 Deleted"_q)
		: Ago(item.ts), textWidth));

	if (const auto vRect = volumeSliderRect(); !vRect.isEmpty()) {
		const auto vTrack = QRect(vRect.x(), vRect.center().y() - 2, vRect.width(), 4);
		const auto vRatio = _muted ? 0. : std::clamp(_volume, 0., 1.);
		p.setPen(Qt::NoPen);
		p.setBrush(st::mediaviewPlaybackInactive);
		p.drawRoundedRect(vTrack, 2, 2);
		p.setBrush(st::mediaviewPlaybackActive);
		p.drawRoundedRect(QRect(vTrack.x(), vTrack.y(), int(vTrack.width() * vRatio), vTrack.height()), 2, 2);
		p.drawEllipse(QPoint(vTrack.x() + int(vTrack.width() * vRatio), vTrack.center().y()), 5, 5);
	}
	if (const auto vr = viewersRect(); !vr.isEmpty()) {
		p.setPen(Qt::NoPen);
		auto pillBg = st::mediaviewControlBg->c;
		pillBg.setAlpha(std::max(pillBg.alpha(), 145));
		p.setBrush(pillBg);
		p.drawRoundedRect(vr, vr.height() / 2., vr.height() / 2.);
		p.setFont(st::semiboldFont);
		p.setPen(st::mediaviewControlFg);
		p.drawText(vr, Qt::AlignCenter, u"Seen by %1"_q.arg(_viewerCount));
	}
	if (const auto cr = composerRect(); !cr.isEmpty()) {
		p.setPen(QPen(
			(_reply && _reply->hasFocus())
				? st::mediaviewTextLinkFg->c
				: st::mediaviewPlaybackInactiveOver->c,
			(_reply && _reply->hasFocus()) ? 1.5 : 1.0));
		auto pillBg = st::mediaviewMenuBg->c;
		pillBg.setAlpha(std::max(pillBg.alpha(), 230));
		p.setBrush(pillBg);
		p.drawRoundedRect(QRectF(cr).adjusted(0.5, 0.5, -0.5, -0.5), cr.height() / 2., cr.height() / 2.);
	}
}

void StatusViewer::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	if (_emojiPopup && _emojiPopup->isVisible()) {
		if (!_emojiPopup->geometry().contains(pos)) {
			closeEmojiPicker();
		}
		return;
	}
	if (const auto cr = composerRect(); !cr.isEmpty() && cr.contains(pos)) {
		if (_reply) {
			_reply->setFocus();
		}
		return;
	}
	if (const auto vRect = volumeSliderRect(); !vRect.isEmpty() && vRect.contains(pos)) {
		_adjustingVolume = true;
		setAudioVolumeAt(pos.x());
		return;
	}
	if (const auto r = retryRect(); !r.isEmpty() && r.contains(pos)) {
		showAt(_index);
		return;
	}
	if (const auto vr = viewersRect(); !vr.isEmpty() && vr.contains(pos)) {
		showViewers();
		return;
	}
	if (_previousButton->isHidden() && !_nextButton->isHidden() && _previousButton->geometry().contains(pos)) {
		// One click too many on "previous": the first status stays open.
		return;
	}
	if (!contentRect().contains(pos)) {
		close();
		return;
	}
	_held = true;
	_pressedAt = crl::now();
	updatePause();
}

void StatusViewer::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e->pos();
	if (_volumeOver && !_adjustingVolume
		&& !volumeSliderRect().united(_mute->geometry()).marginsAdded({ 4, 8, 4, 8 }).contains(pos)) {
		_volumeOver = false;
		update();
	}
	if (_adjustingVolume) {
		setAudioVolumeAt(pos.x());
		QToolTip::showText(e->globalPosition().toPoint(), u"Volume: %1%"_q.arg(int(std::lround((_muted ? 0. : _volume) * 100.))), this);
		return;
	}
	const auto overInteractive = (!volumeSliderRect().isEmpty() && volumeSliderRect().contains(pos))
		|| (!retryRect().isEmpty() && retryRect().contains(pos))
		|| (!viewersRect().isEmpty() && viewersRect().contains(pos));
	setCursor(overInteractive ? style::cur_pointer : style::cur_default);
}

void StatusViewer::mouseReleaseEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	if (_adjustingVolume) {
		_adjustingVolume = false;
		return;
	}
	if (!_held) {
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
	case Qt::Key_Escape:
		if (_emojiPopup && _emojiPopup->isVisible()) {
			closeEmojiPicker();
		} else {
			close();
		}
		break;
	case Qt::Key_Left: previous(); break;
	case Qt::Key_Right: next(); break;
	case Qt::Key_Space: _paused = !_paused; updatePause(); break;
	case Qt::Key_S:
		if (e->modifiers() & Qt::ControlModifier) {
			save();
		}
		break;
	case Qt::Key_M:
		if (hasAudio()) {
			toggleAudioMute();
		}
		break;
	case Qt::Key_Up:
		if (hasAudio()) {
			_volume = std::clamp(_volume + 0.1, 0., 1.);
			_muted = false;
			updateAudioControls();
			saveAudioSettings();
			update();
		}
		break;
	case Qt::Key_Down:
		if (hasAudio()) {
			_volume = std::clamp(_volume - 0.1, 0., 1.);
			_muted = (_volume <= 0.);
			updateAudioControls();
			saveAudioSettings();
			update();
		}
		break;
	default: RpWidget::keyPressEvent(e);
	}
}

} // namespace Window
