// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "ui/fallback_title.h"
#include "ui/rp_widget.h"

#include <QtCore/QString>
#include <QtCore/QByteArray>
#include <QtCore/QRect>
#include <QtGui/QColor>
#include <QtGui/QImage>

#include <functional>
#include <memory>

class QImage;
class QIODevice;
class QObject;
class QPainter;
class QUrl;

class QThread;
class QVideoFrame;

namespace style {
struct InputField;
struct TextPalette;
} // namespace style

namespace Ui {
class InputField;
} // namespace Ui

namespace Bridge {
struct Media;
} // namespace Bridge

namespace Ui::Whatagram {

// Selected text, in messages and in input fields: the theme's accent,
// translucent, so it reads on any bubble or field in every theme (the
// selected-message tints it used before were nearly the bubble color).
[[nodiscard]] QColor TextSelectionBg();
// A message text palette with that selection color.
[[nodiscard]] const style::TextPalette &WithTextSelection(const style::TextPalette &base);

// Stable 0..7 color index for an id (like tdesktop's peer color index).
[[nodiscard]] int ColorIndex(const QString &id);
[[nodiscard]] QColor UserpicBg(int index);
[[nodiscard]] QColor NameFg(int index);

// Where userpics come from: cached picture bytes, and a way to ask for a
// picture not cached yet (the core then reports it changed).
struct UserpicSource {
	// ZF7: called on a pool thread, never during paint.
	std::function<QByteArray(const QString &jid)> bytes;
	std::function<void(const QString &jid)> request;
	// GUI thread: bytes already in memory (they win over `bytes`).
	std::function<QByteArray(const QString &jid)> memory;
	// GUI thread: pictures arrived, repaint what shows them (coalesced).
	std::function<void()> repaint;
};
void SetUserpicSource(UserpicSource source);
// The picture of `jid` changed: reload it on the next paint.
void ForgetUserpic(const QString &jid);
// Starts loading a userpic ahead of its first paint (off the UI thread).
void PrewarmUserpic(const QString &jid, int size, qreal ratio = 1.);

// The contact's or group's picture when there is one, else the initials
// circle (tdesktop draws Ui::EmptyUserpic the same way).
// Disappearing messages: "Off", "24 hours", "7 days", "90 days"...
[[nodiscard]] QString TtlText(int64_t secs);
// tdesktop's auto-delete badge on a chat photo ("24h", "7d", "90d"),
// at the photo's bottom right.
void PaintTtlBadge(QPainter &p, QRect photo, int64_t secs);

// A red circle with '!' for a message that could not be sent.
void PaintSendFailed(QPainter &p, int x, int y, int size);

[[nodiscard]] QRectF CoverSourceRect(QSize source, QSize target);

// A photo tile whose file is gone (the phone no longer has it): the blurry
// thumbnail dimmed when there is one, a muted tile otherwise, and a small
// crossed-out picture glyph in the middle.
void PaintMediaUnavailable(QPainter &p, QRect rect, const QImage &thumb, QColor fg);
// True for audio MIME types or audio file extensions (including audio sent as documents).
[[nodiscard]] bool IsAudioFile(const QString &mime, const QString &fileName);
[[nodiscard]] bool IsAudioMedia(const Bridge::Media &media);
// Infers a dummy URL with extension hint so FFmpeg/Qt Multimedia chooses the right demuxer.
[[nodiscard]] QUrl MediaHintUrl(const QString &mime, const QString &fileName = {});
// Streams a QIODevice to disk in fixed-size chunks without loading whole files in memory.
[[nodiscard]] bool CopyDeviceToFile(QIODevice &source, const QString &path);
void ReadMediaPreview(
	QObject *context,
	std::unique_ptr<QIODevice> stream,
	QSize target,
	bool contain,
	std::function<void(QImage)> done);
// A thread for media players without sound or controls. Closing one waits
// for its own threads, up to a few hundred ms. What lives there is to go
// with `finished`: the thread ends before the account closes.
[[nodiscard]] QThread *StartPlayerThread(const QString &name);
// Lets go of a video's last frame on another thread: with it the graphics
// card's decoder shuts down, which takes up to a tenth of a second.
void ReleaseVideoFrame(QVideoFrame &frame);
// First-frame thumbnail extraction for cached videos on Qt Multimedia, one
// at a time on a thread of its own.
void ReadVideoPreview(
	QObject *context,
	std::unique_ptr<QIODevice> stream,
	const QString &mime,
	QSize target,
	std::function<void(QImage)> done);

struct AudioMetadata {
	QString title;
	QString artist;
	QString album;
	QImage cover;
	[[nodiscard]] bool empty() const {
		return title.isEmpty() && artist.isEmpty() && album.isEmpty() && cover.isNull();
	}
};
// Fast header/tag parser (ID3v2, MP4 ilst, Ogg Vorbis/Opus, FLAC) on a cached audio stream.
[[nodiscard]] AudioMetadata ReadAudioMetadata(QIODevice &stream, const QString &mime);

void PaintInitialsUserpic(
	QPainter &p,
	int x,
	int y,
	int size,
	const QString &id,
	const QString &title);


// Chat list date: time today, weekday this week, date otherwise.
[[nodiscard]] QString DialogDate(int64_t ts);
// Message time "HH:mm".
[[nodiscard]] QString MessageTime(int64_t ts);
// Day separator text, e.g. "November 26" or "November 26, 2025".
[[nodiscard]] QString DayTitle(int64_t ts);
[[nodiscard]] int64_t DayKey(int64_t ts);

// Shared application footer (Main Menu & Settings).
enum class FooterLink {
	None = -1,
	Version = 0,
	Author = 1,
	GitHub = 2,
};

[[nodiscard]] QString AppReleasesUrl();
[[nodiscard]] QString AppAuthorUrl();
[[nodiscard]] QString AppRepoUrl();
[[nodiscard]] int AppFooterHeight();
[[nodiscard]] FooterLink AppFooterHitTest(const QRect &bounds, QPoint pos);
void PaintAppFooter(
	QPainter &p,
	const QRect &bounds,
	const QColor &bg,
	FooterLink hovered,
	qreal hoverProgress = 1.);
void OpenAppFooterLink(FooterLink link);

// The tallest an (empty) field may get: this many lines, none of them cut
// when a longer text is scrolled to its end.
void LimitToLines(not_null<Ui::InputField*> field, const style::InputField &st, int lines);

// A field filled with a saved text gets its size later: stays scrolled to
// the end, where the cursor is, until a key, a click or the wheel. Owned by
// the field; delete the result to stop earlier.
QObject *KeepAtEnd(not_null<Ui::InputField*> field);

// Reusable side-by-side visual selector for WhatsApp vs Telegram message layout.
class MessageLayoutCards final : public Ui::RpWidget {
public:
	MessageLayoutCards(
		QWidget *parent,
		Fn<bool()> isAllLeft,
		Fn<void(bool)> setAllLeft,
		rpl::producer<> updates);

	// The previews' height for their width.
	void setPreviewRatio(double ratio) {
		_previewRatio = ratio;
	}

protected:
	void resizeEvent(QResizeEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;

private:
	[[nodiscard]] int computeHeight(int totalW) const;
	[[nodiscard]] std::array<QRect, 2> cardRects() const;
	[[nodiscard]] int cardAt(QPoint pos) const;
	void selectCard(int index);

	Fn<bool()> _isAllLeft;
	Fn<void(bool)> _setAllLeft;
	QImage _waPreview;
	QImage _tgPreview;
	double _previewRatio = 0.62;
	int _hover = -1;
	int _pressed = -1;
};

struct GroupSenderPreviewState {
	int mode = 0;         // 0=Both, 1=NameOnly, 2=NumberOnly
	bool split = true;    // true=right-aligned, false=inline
	bool unknownRight = false;
	bool tilde = true;
	bool italic = false;
};

class GroupSenderPreview final : public Ui::RpWidget {
public:
	GroupSenderPreview(
		QWidget *parent,
		Fn<GroupSenderPreviewState()> readState,
		rpl::producer<> updates);

protected:
	void paintEvent(QPaintEvent *e) override;

private:
	Fn<GroupSenderPreviewState()> _readState;
};

} // namespace Ui::Whatagram
