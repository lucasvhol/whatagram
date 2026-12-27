// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/helpers.h"
#include "ui/official_avatar.h"
#include "ui/userpic_loader.h"
#include "ui/preview_decode.h"

#include "bridge/bridge.h"
#include <QtCore/QBuffer>
#include <QtGui/QPainterPath>
#include <atomic>
#include <deque>
#include <array>
#include <map>
#include <memory>
#include <set>
#include <vector>
#include <algorithm>

#include "ui/painter.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/effects/animations.h"
#include "styles/style_basic.h"
#include "styles/style_whatagram.h"
#include "styles/style_widgets.h"
#include "styles/palette.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDateTime>
#include <QtGui/QDesktopServices>
#include <QtCore/QtEndian>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QSaveFile>
#include <QtCore/QStringDecoder>
#include <QtCore/QLocale>
#include <QtCore/QIODevice>
#include <QtCore/QMimeDatabase>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QThread>
#include <QtGui/QImageReader>
#include <QtGui/QTextDocument>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QTextEdit>
#include <QtGui/QPainter>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <QtWidgets/QApplication>
#include <crl/crl_async.h>
#include <crl/crl_on_main.h>

namespace Ui::Whatagram {

QColor TextSelectionBg() {
	auto result = st::windowBgActive->c;
	result.setAlpha(115);
	return result;
}

const style::TextPalette &WithTextSelection(const style::TextPalette &base) {
	struct Entry {
		const style::TextPalette *base = nullptr;
		style::owned_color color = style::owned_color(QColor());
		style::TextPalette palette;
	};
	static auto entries = std::vector<std::unique_ptr<Entry>>();
	auto i = std::find_if(entries.begin(), entries.end(), [&](const auto &e) {
		return e->base == &base;
	});
	if (i == entries.end()) {
		entries.push_back(std::make_unique<Entry>());
		entries.back()->base = &base;
		i = entries.end() - 1;
	}
	const auto entry = i->get();
	entry->color.update(TextSelectionBg());
	entry->palette = base;
	entry->palette.selectBg = entry->color.color();
	return entry->palette;
}

QRectF CoverSourceRect(QSize source, QSize target) {
	const auto scale = std::max(target.width() / double(source.width()), target.height() / double(source.height()));
	const auto crop = QSizeF(target) / scale;
	return QRectF(QPointF((source.width() - crop.width()) / 2, (source.height() - crop.height()) / 2), crop);
}

bool IsAudioExtension(const QString &ext) {
	static const auto exts = std::array{
		u"mp3"_q, u"m4a"_q, u"m4b"_q, u"aac"_q,
		u"ogg"_q, u"oga"_q, u"opus"_q, u"wav"_q,
		u"wave"_q, u"flac"_q, u"wma"_q, u"amr"_q,
		u"3ga"_q, u"caf"_q, u"aif"_q, u"aiff"_q,
		u"weba"_q,
	};
	return std::find(exts.begin(), exts.end(), ext.toLower()) != exts.end();
}

bool IsAudioFile(const QString &mime, const QString &fileName) {
	const auto base = mime.section(u';', 0, 0).trimmed().toLower();
	if (base.startsWith(u"audio/"_q)
		|| base == u"application/ogg"_q
		|| base == u"application/x-ogg"_q) {
		return true;
	}
	const auto ext = QFileInfo(fileName).suffix().toLower();
	return !ext.isEmpty() && IsAudioExtension(ext);
}

bool IsAudioMedia(const Bridge::Media &media) {
	return (media.kind == Bridge::Kind::Voice)
		|| (media.kind == Bridge::Kind::Audio)
		|| (media.kind == Bridge::Kind::Document && IsAudioFile(media.mime, media.fileName));
}

QUrl MediaHintUrl(const QString &mime, const QString &fileName) {
	const auto base = mime.section(u';', 0, 0).trimmed().toLower();
	const auto fileExt = QFileInfo(fileName).suffix().toLower();
	auto ext = QString();
	if (base.contains(u"webm"_q)) {
		ext = u"webm"_q;
	} else if (base.contains(u"matroska"_q) || base.contains(u"mkv"_q)) {
		ext = u"mkv"_q;
	} else if (base.contains(u"msvideo"_q) || base.contains(u"avi"_q)) {
		ext = u"avi"_q;
	} else if (base.contains(u"quicktime"_q)) {
		ext = u"mov"_q;
	} else if (base.startsWith(u"video/"_q)) {
		const auto suffix = QMimeDatabase().mimeTypeForName(base).preferredSuffix();
		ext = suffix.isEmpty() ? u"mp4"_q : suffix;
	} else if (base.contains(u"opus"_q)) {
		ext = u"opus"_q;
	} else if (base.contains(u"ogg"_q)) {
		ext = (fileExt == u"opus"_q) ? u"opus"_q : u"ogg"_q;
	} else if (base.contains(u"mpeg"_q) || base.contains(u"mp3"_q)) {
		ext = u"mp3"_q;
	} else if (base.contains(u"wav"_q)) {
		ext = u"wav"_q;
	} else if (base.contains(u"flac"_q)) {
		ext = u"flac"_q;
	} else if (base.contains(u"aac"_q)) {
		ext = u"aac"_q;
	} else if (base == u"audio/mp4"_q || base == u"audio/x-m4a"_q || base == u"audio/m4a"_q) {
		ext = u"m4a"_q;
	} else if (base.startsWith(u"audio/"_q)) {
		const auto suffix = QMimeDatabase().mimeTypeForName(base).preferredSuffix();
		ext = !suffix.isEmpty() ? suffix : (!fileExt.isEmpty() ? fileExt : u"m4a"_q);
	} else if (!fileExt.isEmpty()) {
		ext = fileExt;
	} else {
		const auto suffix = QMimeDatabase().mimeTypeForName(base).preferredSuffix();
		ext = suffix.isEmpty() ? u"bin"_q : suffix;
	}
	return QUrl(u"whatagram:media."_q + ext);
}

bool CopyDeviceToFile(QIODevice &source, const QString &path) {
	if (!source.isSequential() && !source.seek(0)) {
		return false;
	}
	auto out = QSaveFile(path);
	if (!out.open(QIODevice::WriteOnly)) {
		return false;
	}
	std::array<char, 65536> buffer;
	while (true) {
		const auto read = source.read(buffer.data(), qint64(buffer.size()));
		if (read < 0 || (read > 0 && out.write(buffer.data(), read) != read)) {
			return false;
		}
		if (!read) {
			if (!out.commit()) {
				return false;
			}
			// Saved copies of received media carry the Mark of the Web.
			Bridge::MarkFromInternet(path);
			return true;
		}
	}
}

namespace {

[[nodiscard]] QImage CropCoverImage(const QImage &image, QSize target) {
	if (image.isNull() || target.isEmpty()) {
		return {};
	}
	auto cropped = QImage(target, QImage::Format_ARGB32_Premultiplied);
	cropped.fill(Qt::transparent);
	{
		auto painter = QPainter(&cropped);
		painter.setRenderHint(QPainter::SmoothPixmapTransform);
		painter.drawImage(cropped.rect(), image, CoverSourceRect(image.size(), target));
	}
	return cropped;
}

} // namespace

void PaintMediaUnavailable(QPainter &p, QRect rect, const QImage &thumb, QColor fg) {
	if (rect.isEmpty()) {
		return;
	}
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	if (!thumb.isNull()) {
		p.drawImage(rect, thumb, CoverSourceRect(thumb.size(), rect.size()));
		p.fillRect(rect, QColor(0, 0, 0, 120));
	} else {
		auto bg = fg;
		bg.setAlpha(28);
		p.fillRect(rect, bg);
	}
	// Picture frame with a mountain, crossed out.
	const auto side = std::clamp(std::min(rect.width(), rect.height()) / 3, 12, 40);
	const auto frame = QRectF(
		rect.center().x() - side / 2.,
		rect.center().y() - side * 0.4,
		side,
		side * 0.8);
	auto ink = thumb.isNull() ? fg : QColor(255, 255, 255);
	ink.setAlpha(thumb.isNull() ? 150 : 220);
	auto pen = QPen(ink, std::max(1.2, side / 16.));
	pen.setCapStyle(Qt::RoundCap);
	pen.setJoinStyle(Qt::RoundJoin);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawRoundedRect(frame, side / 10., side / 10.);
	p.drawPolyline(QPolygonF({
		QPointF(frame.left() + side * 0.12, frame.bottom() - side * 0.12),
		QPointF(frame.left() + side * 0.4, frame.top() + side * 0.38),
		QPointF(frame.left() + side * 0.6, frame.top() + side * 0.55),
		QPointF(frame.right() - side * 0.12, frame.bottom() - side * 0.12),
	}));
	p.drawLine(
		QPointF(frame.left() - side * 0.08, frame.bottom() + side * 0.08),
		QPointF(frame.right() + side * 0.08, frame.top() - side * 0.08));
	p.restore();
}

void ReadMediaPreview(
		QObject *context,
		std::unique_ptr<QIODevice> stream,
		QSize target,
		bool contain,
		std::function<void(QImage)> done) {
	if (!stream || target.isEmpty()) {
		done({});
		return;
	}
	auto guard = QPointer<QObject>(context);
	stream->moveToThread(nullptr);
	crl::async([guard, stream = std::move(stream), target, contain, done = std::move(done)] {
		// ZF7: from the stream at the drawn size; JPEGs (which failed over
		// the cache's streaming device) in memory, never for huge files.
		auto image = DecodePreviewImage(*stream, target, contain);
		if (image.isNull()) {
			qWarning() << "media preview: no image from" << stream->size() << "bytes";
		}
		if (!image.isNull()) {
			image = contain
				? image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation)
				: CropCoverImage(image, target);
		}
		crl::on_main([guard, done, image = std::move(image)]() mutable {
			if (guard) {
				done(std::move(image));
			}
		});
	});
}

void ReleaseVideoFrame(QVideoFrame &frame) {
	if (frame.isValid()) {
		crl::async([held = std::exchange(frame, QVideoFrame())] {});
	}
}

QThread *StartPlayerThread(const QString &name) {
	const auto thread = new QThread();
	thread->setObjectName(name);
	QObject::connect(qApp, &QCoreApplication::aboutToQuit, thread, [=] {
		thread->quit();
		thread->wait();
	});
	thread->start();
	return thread;
}

namespace {

// Reads one frame of a video. The media player waits for its own threads
// when a file is closed (a few hundred ms), so this has a thread of its own
// and takes one video at a time.
class VideoFrameReader final : public QObject {
public:
	struct Job {
		std::shared_ptr<std::atomic<bool>> cancelled;
		std::unique_ptr<QIODevice> stream;
		QUrl hint;
		QSize target;
		std::function<void(QImage)> done; // called on the reader's thread
	};

	// Null once the app quits.
	[[nodiscard]] static VideoFrameReader *Instance() {
		static const auto Result = QPointer(new VideoFrameReader());
		return Result;
	}

	void add(Job &&job) {
		const auto shared = std::make_shared<Job>(std::move(job));
		QMetaObject::invokeMethod(this, [=] {
			_queue.push_back(std::move(*shared));
			startNext();
		}, Qt::QueuedConnection);
	}

private:
	struct Active {
		Job job;
		QVideoSink sink;
		QMediaPlayer player;
	};

	VideoFrameReader() {
		const auto thread = StartPlayerThread(u"video-frames"_q);
		moveToThread(thread);
		connect(thread, &QThread::finished, this, &QObject::deleteLater);
	}

	void startNext() {
		while (!_active && !_queue.empty()) {
			auto job = std::move(_queue.front());
			_queue.pop_front();
			if (job.cancelled->load()) {
				continue;
			}
			job.stream->moveToThread(QThread::currentThread());
			_active = std::make_unique<Active>();
			_active->job = std::move(job);
			const auto active = _active.get();
			active->player.setVideoSink(&active->sink);
			connect(&active->sink, &QVideoSink::videoFrameChanged, &active->player, [=](const QVideoFrame &frame) {
				if (frame.isValid()) {
					if (auto image = frame.toImage(); !image.isNull()) {
						finish(active, std::move(image));
					}
				}
			});
			connect(&active->player, &QMediaPlayer::errorOccurred, &active->player, [=] {
				finish(active, {});
			});
			QTimer::singleShot(4000, &active->player, [=] {
				finish(active, {});
			});
			active->player.setSourceDevice(active->job.stream.get(), active->job.hint);
			active->player.play();
		}
	}

	void finish(Active *active, QImage frame) {
		if (_active.get() != active || !active->job.done) {
			return;
		}
		const auto done = std::exchange(active->job.done, nullptr);
		done(frame.isNull() ? QImage() : CropCoverImage(frame, active->job.target));
		// Not from inside the player's own signal.
		QTimer::singleShot(0, this, [=] {
			if (_active.get() == active) {
				active->player.stop();
				active->player.setSourceDevice(nullptr);
				active->player.setVideoSink(nullptr);
				_active = nullptr;
				startNext();
			}
		});
	}

	std::deque<Job> _queue;
	std::unique_ptr<Active> _active;

};

} // namespace

void ReadVideoPreview(
		QObject *context,
		std::unique_ptr<QIODevice> stream,
		const QString &mime,
		QSize target,
		std::function<void(QImage)> done) {
	const auto reader = VideoFrameReader::Instance();
	if (!stream || target.isEmpty() || !reader) {
		done({});
		return;
	}
	const auto cancelled = std::make_shared<std::atomic<bool>>(false);
	QObject::connect(context, &QObject::destroyed, [=] { cancelled->store(true); });
	stream->moveToThread(nullptr);
	reader->add({
		.cancelled = cancelled,
		.stream = std::move(stream),
		.hint = MediaHintUrl(mime),
		.target = target,
		.done = [guard = QPointer<QObject>(context), done = std::move(done)](QImage frame) {
			crl::on_main([guard, done, frame = std::move(frame)]() mutable {
				if (guard) {
					done(std::move(frame));
				}
			});
		},
	});
}

namespace {

[[nodiscard]] QString DecodeId3String(const QByteArray &raw) {
	if (raw.isEmpty()) {
		return {};
	}
	const auto enc = uint8_t(raw[0]);
	const auto payload = raw.mid(1);
	auto text = QString();
	if (enc == 0) {
		text = QString::fromLatin1(payload);
	} else if (enc == 1) {
		auto dec = QStringDecoder(QStringDecoder::Utf16);
		text = dec(payload);
	} else if (enc == 2) {
		auto dec = QStringDecoder(QStringDecoder::Utf16BE);
		text = dec(payload);
	} else if (enc == 3) {
		text = QString::fromUtf8(payload);
	} else {
		text = QString::fromUtf8(raw);
	}
	return text.remove(QChar('\0')).trimmed();
}

[[nodiscard]] QByteArray UndoUnsync(const QByteArray &in) {
	auto out = QByteArray();
	out.reserve(in.size());
	for (auto i = 0; i < in.size(); ++i) {
		out.append(in[i]);
		if (uint8_t(in[i]) == 0xFF && i + 1 < in.size() && in[i + 1] == 0x00) {
			++i;
		}
	}
	return out;
}

[[nodiscard]] int DecodeSyncSafe(const uchar *p) {
	return ((int(p[0]) & 0x7F) << 21)
		| ((int(p[1]) & 0x7F) << 14)
		| ((int(p[2]) & 0x7F) << 7)
		| (int(p[3]) & 0x7F);
}

void ParseId3v2(const QByteArray &head, QIODevice &stream, AudioMetadata &out) {
	if (head.size() < 10 || !head.startsWith("ID3")) {
		return;
	}
	const auto major = uint8_t(head[3]);
	const auto flags = uint8_t(head[5]);
	const auto tagSize = std::min(DecodeSyncSafe(reinterpret_cast<const uchar*>(head.constData() + 6)), 2 * 1024 * 1024);
	if (tagSize <= 0 || !stream.seek(10)) {
		return;
	}
	auto body = stream.read(tagSize);
	if (flags & 0x80) {
		body = UndoUnsync(body);
	}
	auto pos = 0;
	if ((flags & 0x40) && body.size() >= 4) {
		const auto ext = (major >= 4)
			? DecodeSyncSafe(reinterpret_cast<const uchar*>(body.constData()))
			: int(qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(body.constData())));
		if (ext >= 4 && ext <= body.size()) {
			pos += (major >= 4) ? ext : (4 + ext);
		}
	}
	while (pos + (major < 3 ? 6 : 10) <= body.size()) {
		if (body[pos] == 0) {
			break;
		}
		auto id = QByteArray();
		auto fsize = 0;
		auto fflags = quint16(0);
		if (major < 3) {
			id = body.mid(pos, 3);
			fsize = (int(uint8_t(body[pos + 3])) << 16)
				| (int(uint8_t(body[pos + 4])) << 8)
				| int(uint8_t(body[pos + 5]));
			pos += 6;
		} else {
			id = body.mid(pos, 4);
			const auto *sz = reinterpret_cast<const uchar*>(body.constData() + pos + 4);
			fsize = (major >= 4) ? DecodeSyncSafe(sz) : int(qFromBigEndian<quint32>(sz));
			fflags = qFromBigEndian<quint16>(reinterpret_cast<const uchar*>(body.constData() + pos + 8));
			pos += 10;
		}
		if (fsize <= 0 || pos + fsize > body.size()) {
			break;
		}
		auto payload = body.mid(pos, fsize);
		pos += fsize;
		if (major >= 4 && (fflags & 0x0002)) {
			payload = UndoUnsync(payload);
		}
		if (id == "TIT2" || id == "TT2") {
			if (out.title.isEmpty()) out.title = DecodeId3String(payload);
		} else if (id == "TPE1" || id == "TP1") {
			if (out.artist.isEmpty()) out.artist = DecodeId3String(payload);
		} else if (id == "TPE2" && out.artist.isEmpty()) {
			out.artist = DecodeId3String(payload);
		} else if (id == "TALB" || id == "TAL") {
			if (out.album.isEmpty()) out.album = DecodeId3String(payload);
		} else if ((id == "APIC" || id == "PIC") && out.cover.isNull() && payload.size() > 8) {
			const auto enc = uint8_t(payload[0]);
			auto p = 1;
			if (id == "PIC") {
				p += 3; // 3-byte format
			} else {
				const auto nul = payload.indexOf('\0', p);
				p = (nul < 0) ? payload.size() : (nul + 1);
			}
			if (p < payload.size()) {
				++p; // picture type
				if (enc == 1 || enc == 2) {
					while (p + 1 < payload.size() && (payload[p] != '\0' || payload[p + 1] != '\0')) {
						p += 2;
					}
					p += 2;
				} else {
					const auto nul = payload.indexOf('\0', p);
					p = (nul < 0) ? payload.size() : (nul + 1);
				}
				if (p < payload.size()) {
					out.cover.loadFromData(payload.mid(p));
				}
			}
		}
	}
}

void ApplyVorbisComment(const QByteArray &comment, AudioMetadata &out) {
	if (comment.size() < 8) {
		return;
	}
	const auto *d = reinterpret_cast<const uchar*>(comment.constData());
	auto pos = 0;
	const auto vendorLen = int(qFromLittleEndian<quint32>(d));
	pos += 4;
	if (vendorLen < 0 || pos + vendorLen + 4 > comment.size()) {
		return;
	}
	pos += vendorLen;
	const auto count = std::min(int(qFromLittleEndian<quint32>(d + pos)), 128);
	pos += 4;
	for (auto i = 0; i < count && pos + 4 <= comment.size(); ++i) {
		const auto len = int(qFromLittleEndian<quint32>(d + pos));
		pos += 4;
		if (len < 0 || pos + len > comment.size()) {
			break;
		}
		const auto entry = QString::fromUtf8(comment.constData() + pos, len);
		pos += len;
		const auto eq = entry.indexOf('=');
		if (eq <= 0) {
			continue;
		}
		const auto key = entry.left(eq).trimmed().toUpper();
		const auto val = entry.mid(eq + 1).trimmed();
		if (key == u"TITLE"_q && out.title.isEmpty()) {
			out.title = val;
		} else if ((key == u"ARTIST"_q || key == u"ALBUMARTIST"_q) && out.artist.isEmpty()) {
			out.artist = val;
		} else if (key == u"ALBUM"_q && out.album.isEmpty()) {
			out.album = val;
		} else if (key == u"METADATA_BLOCK_PICTURE"_q && out.cover.isNull()) {
			const auto pic = QByteArray::fromBase64(val.toLatin1());
			if (pic.size() > 32) {
				const auto *pd = reinterpret_cast<const uchar*>(pic.constData());
				auto pp = 4;
				const auto mimeLen = int(qFromBigEndian<quint32>(pd + pp));
				pp += 4 + mimeLen;
				if (pp + 4 <= pic.size()) {
					const auto descLen = int(qFromBigEndian<quint32>(pd + pp));
					pp += 4 + descLen + 16;
					if (pp + 4 <= pic.size()) {
						const auto dataLen = int(qFromBigEndian<quint32>(pd + pp));
						pp += 4;
						if (dataLen > 0 && pp + dataLen <= pic.size()) {
							out.cover.loadFromData(pic.mid(pp, dataLen));
						}
					}
				}
			}
		}
	}
}

void ParseMp4Ilst(const QByteArray &ilst, AudioMetadata &out) {
	auto pos = 0;
	while (pos + 8 <= ilst.size()) {
		const auto *d = reinterpret_cast<const uchar*>(ilst.constData() + pos);
		const auto size = int(qFromBigEndian<quint32>(d));
		if (size < 8 || pos + size > ilst.size()) {
			break;
		}
		const auto atom = ilst.mid(pos + 4, 4);
		auto inner = pos + 8;
		while (inner + 16 <= pos + size) {
			const auto *id = reinterpret_cast<const uchar*>(ilst.constData() + inner);
			const auto dsize = int(qFromBigEndian<quint32>(id));
			if (dsize < 16 || inner + dsize > pos + size) {
				break;
			}
			if (ilst.mid(inner + 4, 4) == "data") {
				const auto dtype = qFromBigEndian<quint32>(id + 8);
				const auto payload = ilst.mid(inner + 16, dsize - 16);
				if ((atom == "\xA9" "nam" || atom == "title") && dtype == 1 && out.title.isEmpty()) {
					out.title = QString::fromUtf8(payload).trimmed();
				} else if ((atom == "\xA9" "ART" || atom == "aART") && dtype == 1 && out.artist.isEmpty()) {
					out.artist = QString::fromUtf8(payload).trimmed();
				} else if (atom == "\xA9" "alb" && dtype == 1 && out.album.isEmpty()) {
					out.album = QString::fromUtf8(payload).trimmed();
				} else if (atom == "covr" && out.cover.isNull()) {
					out.cover.loadFromData(payload);
				}
			}
			inner += dsize;
		}
		pos += size;
	}
}

void ParseMp4Boxes(QIODevice &stream, qint64 end, int depth, AudioMetadata &out) {
	if (depth > 5) {
		return;
	}
	for (auto steps = 0; steps < 64 && stream.pos() + 8 <= end; ++steps) {
		const auto start = stream.pos();
		const auto hdr = stream.read(8);
		if (hdr.size() < 8) {
			break;
		}
		const auto *d = reinterpret_cast<const uchar*>(hdr.constData());
		qint64 size = qFromBigEndian<quint32>(d);
		const auto type = hdr.mid(4, 4);
		qint64 headerLen = 8;
		if (size == 1) {
			const auto ext = stream.read(8);
			if (ext.size() < 8) {
				break;
			}
			size = qint64(qFromBigEndian<quint64>(reinterpret_cast<const uchar*>(ext.constData())));
			headerLen = 16;
		} else if (size == 0) {
			size = end - start;
		}
		if (size < headerLen || start + size > end) {
			break;
		}
		if (type == "moov" || type == "udta") {
			ParseMp4Boxes(stream, start + size, depth + 1, out);
		} else if (type == "meta") {
			stream.seek(start + headerLen + 4); // skip FullBox version+flags
			ParseMp4Boxes(stream, start + size, depth + 1, out);
		} else if (type == "ilst") {
			const auto bytes = stream.read(std::min<qint64>(size - headerLen, 2 * 1024 * 1024));
			ParseMp4Ilst(bytes, out);
			return;
		}
		if (!out.empty() && !out.cover.isNull()) {
			return;
		}
		if (!stream.seek(start + size)) {
			break;
		}
	}
}

} // namespace

AudioMetadata ReadAudioMetadata(QIODevice &stream, const QString &mime) {
	auto out = AudioMetadata();
	if (!stream.seek(0)) {
		return out;
	}
	const auto head = stream.read(64);
	if (head.startsWith("ID3")) {
		ParseId3v2(head, stream, out);
	} else if (head.size() >= 12 && head.mid(4, 4) == "ftyp") {
		stream.seek(0);
		ParseMp4Boxes(stream, stream.size(), 0, out);
	} else if (head.startsWith("OggS")) {
		stream.seek(0);
		const auto chunk = stream.read(256 * 1024);
		if (const auto op = chunk.indexOf("OpusTags"); op >= 0 && op + 8 < chunk.size()) {
			ApplyVorbisComment(chunk.mid(op + 8), out);
		} else if (const auto vb = chunk.indexOf("\x03vorbis"); vb >= 0 && vb + 7 < chunk.size()) {
			ApplyVorbisComment(chunk.mid(vb + 7), out);
		}
	} else if (head.startsWith("fLaC")) {
		stream.seek(4);
		for (auto i = 0; i < 16; ++i) {
			const auto hdr = stream.read(4);
			if (hdr.size() < 4) {
				break;
			}
			const auto last = (uint8_t(hdr[0]) & 0x80) != 0;
			const auto type = uint8_t(hdr[0]) & 0x7F;
			const auto len = (int(uint8_t(hdr[1])) << 16)
				| (int(uint8_t(hdr[2])) << 8)
				| int(uint8_t(hdr[3]));
			if (type == 4 && len > 0 && len < 512 * 1024) {
				ApplyVorbisComment(stream.read(len), out);
			} else if (type == 6 && len > 32 && len < 2 * 1024 * 1024 && out.cover.isNull()) {
				const auto pic = stream.read(len);
				if (pic.size() > 32) {
					const auto *pd = reinterpret_cast<const uchar*>(pic.constData());
					auto pp = 4;
					const auto mimeLen = int(qFromBigEndian<quint32>(pd + pp));
					pp += 4 + mimeLen;
					if (pp + 4 <= pic.size()) {
						const auto descLen = int(qFromBigEndian<quint32>(pd + pp));
						pp += 4 + descLen + 16;
						if (pp + 4 <= pic.size()) {
							const auto dataLen = int(qFromBigEndian<quint32>(pd + pp));
							pp += 4;
							if (dataLen > 0 && pp + dataLen <= pic.size()) {
								out.cover.loadFromData(pic.mid(pp, dataLen));
							}
						}
					}
				}
			} else if (!stream.seek(stream.pos() + len)) {
				break;
			}
			if (last) {
				break;
			}
		}
	}
	Q_UNUSED(mime);
	return out;
}

int ColorIndex(const QString &id) {
	auto h = uint32_t(2166136261u);
	for (const auto ch : id) {
		h ^= ch.unicode();
		h *= 16777619u;
	}
	return int(h % 8);
}

QColor UserpicBg(int index) {
	const style::color *colors[] = {
		&st::historyPeer1UserpicBg, &st::historyPeer2UserpicBg,
		&st::historyPeer3UserpicBg, &st::historyPeer4UserpicBg,
		&st::historyPeer5UserpicBg, &st::historyPeer6UserpicBg,
		&st::historyPeer7UserpicBg, &st::historyPeer8UserpicBg,
	};
	return (*colors[index & 7])->c;
}

QColor NameFg(int index) {
	const style::color *colors[] = {
		&st::historyPeer1NameFg, &st::historyPeer2NameFg,
		&st::historyPeer3NameFg, &st::historyPeer4NameFg,
		&st::historyPeer5NameFg, &st::historyPeer6NameFg,
		&st::historyPeer7NameFg, &st::historyPeer8NameFg,
	};
	return (*colors[index & 7])->c;
}

namespace {

bool HasAlphabeticInitial(const QString &title) {
	for (const auto ch : title) {
		if (ch.isLetter()) {
			return true;
		}
	}
	return false;
}

QString Initials(const QString &title) {
	auto result = QString();
	const auto words = title.split(QChar(' '), Qt::SkipEmptyParts);
	for (const auto &word : words) {
		for (const auto ch : word) {
			if (ch.isLetterOrNumber()) {
				result += ch.toUpper();
				break;
			}
		}
		if (result.size() == 2) {
			break;
		}
	}
	return result;
}

void PaintUnknownSilhouette(QPainter &p, int x, int y, int size) {
	QPainterPath clip;
	clip.addEllipse(QRectF(x, y, size, size));
	p.save();
	p.setClipPath(clip);
	p.setPen(Qt::NoPen);
	p.setBrush(st::historyPeerUserpicFg);

	const auto s = qreal(size);
	const auto cx = x + s * 0.5;
	// Head circle.
	const auto headR = s * 0.175;
	const auto headCy = y + s * 0.37;
	p.drawEllipse(QPointF(cx, headCy), headR, headR);

	// Rounded shoulders clipped by the avatar circle.
	const auto bodyW = s * 0.62;
	const auto bodyH = s * 0.44;
	const auto bodyX = cx - bodyW * 0.5;
	const auto bodyY = y + s * 0.62;
	p.drawEllipse(QRectF(bodyX, bodyY, bodyW, bodyH));
	p.restore();
}

} // namespace

namespace {

UserpicSource Source;
std::unique_ptr<UserpicLoader> Loader;
std::set<QString> Requested; // asked the core once per session
bool RepaintQueued = false;

void QueueRepaint() {
	if (RepaintQueued || !Source.repaint) {
		return;
	}
	RepaintQueued = true;
	// One repaint for a burst of arrivals.
	QTimer::singleShot(16, qApp, [] {
		RepaintQueued = false;
		if (Source.repaint) {
			Source.repaint();
		}
	});
}

const QPixmap *GlyphPixmap(std::map<int, QPixmap> &cache, QImage (*make)(int), int pixels, qreal ratio) {
	auto i = cache.find(pixels);
	if (i == cache.end()) {
		auto pixmap = QPixmap::fromImage(make(pixels));
		pixmap.setDevicePixelRatio(ratio);
		i = cache.emplace(pixels, std::move(pixmap)).first;
	}
	return &i->second;
}

// ZF7: never reads or decodes during paint. A miss draws the initials (or
// a glyph) and schedules a load; the circle comes from the cache next time.
const QPixmap *CircleUserpic(const QString &id, int size, qreal ratio) {
	if (!Source.bytes || !Loader || id.isEmpty()) {
		return nullptr;
	}
	const auto pixels = std::max(int(size * ratio), 1);
	if (IsOfficialAccount(id)) {
		// Never fetched (SY S6): the in-house glyph at every size and ratio.
		static auto glyphs = std::map<int, QPixmap>();
		return GlyphPixmap(glyphs, &OfficialAvatarImage, pixels, ratio);
	}
	if (Requested.insert(id).second && Source.request) {
		// Asks the core once: it skips fresh pictures (checked daily).
		Source.request(id);
	}
	if (const auto cached = Loader->find(id, pixels)) {
		return cached;
	}
	if (!Loader->missing(id)) {
		Loader->request(id, pixels, ratio, Source.memory ? Source.memory(id) : QByteArray());
	}
	if (IsAnnouncementGroup(id)) {
		// No photo (yet): the megaphone (ZF11), shared by size.
		static auto glyphs = std::map<int, QPixmap>();
		return GlyphPixmap(glyphs, &AnnouncementsAvatarImage, pixels, ratio);
	}
	return nullptr;
}

} // namespace

void SetUserpicSource(UserpicSource source) {
	// The old loader waits for its tasks: they may call the old source.
	Loader.reset();
	Requested.clear();
	Source = std::move(source);
	if (Source.bytes) {
		Loader = std::make_unique<UserpicLoader>(
			Source.bytes,
			[](const QString &) { QueueRepaint(); });
	}
}

void ForgetUserpic(const QString &jid) {
	// Every size goes; the next paint loads it again (without asking the
	// core again).
	if (Loader) {
		Loader->forget(jid);
	}
}

void PrewarmUserpic(const QString &jid, int size, qreal ratio) {
	if (!jid.isEmpty() && size > 0) {
		(void)CircleUserpic(jid, size, ratio > 0. ? ratio : 1.);
	}
}

QString TtlText(int64_t secs) {
	if (secs <= 0) {
		return u"Off"_q;
	} else if (secs % 86400 == 0) {
		const auto days = secs / 86400;
		return (days == 1) ? u"24 hours"_q : u"%1 days"_q.arg(days);
	} else if (secs % 3600 == 0) {
		return u"%1 hours"_q.arg(secs / 3600);
	}
	return u"%1 minutes"_q.arg(std::max<int64_t>(secs / 60, 1));
}

void PaintTtlBadge(QPainter &p, QRect photo, int64_t secs) {
	if (secs <= 0) {
		return;
	}
	const auto text = (secs % 86400 == 0 && secs >= 2 * 86400)
		? u"%1d"_q.arg(secs / 86400)
		: (secs % 3600 == 0)
		? u"%1h"_q.arg(secs / 3600)
		: u"%1m"_q.arg(std::max<int64_t>(secs / 60, 1));
	auto font = st::semiboldFont->f;
	font.setPixelSize(std::max(photo.width() / 5, 8));
	const auto metrics = QFontMetrics(font);
	const auto size = std::max(photo.width() * 2 / 5, metrics.horizontalAdvance(text) + 6);
	const auto badge = QRect(photo.right() + 2 - size, photo.bottom() + 2 - size, size, size);
	PainterHighQualityEnabler hq(p);
	p.setPen(QPen(st::windowBg, 2));
	p.setBrush(st::windowActiveTextFg);
	p.drawEllipse(badge);
	p.setFont(font);
	p.setPen(st::windowFgActive);
	p.drawText(badge, Qt::AlignCenter, text);
}

void PaintSendFailed(QPainter &p, int x, int y, int size) {
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(st::attentionButtonFg);
	p.drawEllipse(x, y, size, size);
	auto font = st::semiboldFont->f;
	font.setPixelSize(std::max(size - 4, 6));
	font.setBold(true);
	p.setFont(font);
	p.setPen(st::windowFgActive);
	p.drawText(QRect(x, y, size, size), Qt::AlignCenter, u"!"_q);
}

void PaintInitialsUserpic(
		QPainter &p,
		int x,
		int y,
		int size,
		const QString &id,
		const QString &title) {
	const auto ratio = p.device() ? p.device()->devicePixelRatioF() : 1.;
	if (const auto pixmap = CircleUserpic(id, size, ratio)) {
		p.drawPixmap(x, y, *pixmap);
		return;
	}
	PainterHighQualityEnabler hq(p);
	p.setPen(Qt::NoPen);
	p.setBrush(UserpicBg(ColorIndex(id)));
	p.drawEllipse(x, y, size, size);

	const auto letters = HasAlphabeticInitial(title) ? Initials(title) : QString();
	if (letters.isEmpty()) {
		PaintUnknownSilhouette(p, x, y, size);
		return;
	}
	auto font = st::semiboldFont->f;
	font.setPixelSize(std::max(1, size * 2 / 5));
	font.setStyleStrategy(QFont::PreferAntialias);
	font.setHintingPreference(QFont::PreferNoHinting);
	p.setFont(font);
	p.setPen(st::historyPeerUserpicFg);
	p.drawText(QRect(x, y, size, size), Qt::AlignCenter, letters);
}

QString DialogDate(int64_t ts) {
	if (ts <= 0) {
		return QString();
	}
	const auto when = QDateTime::fromSecsSinceEpoch(ts).toLocalTime();
	const auto now = QDateTime::currentDateTime();
	const auto days = when.date().daysTo(now.date());
	const auto locale = QLocale::system();
	if (days == 0) {
		return locale.toString(when.time(), QLocale::ShortFormat);
	} else if (days > 0 && days < 7) {
		return locale.dayName(when.date().dayOfWeek(), QLocale::ShortFormat);
	}
	return locale.toString(when.date(), QLocale::ShortFormat);
}

QString MessageTime(int64_t ts) {
	return QLocale::system().toString(
		QDateTime::fromSecsSinceEpoch(ts).toLocalTime().time(),
		QLocale::ShortFormat);
}

QString DayTitle(int64_t ts) {
	const auto date = QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date();
	const auto today = QDate::currentDate();
	if (date == today) {
		return u"Today"_q;
	} else if (date == today.addDays(-1)) {
		return u"Yesterday"_q;
	}
	// The day and the month in the order of the PC's own dates.
	const auto locale = QLocale::system();
	const auto order = locale.dateFormat(QLocale::ShortFormat);
	const auto dayFirst = order.indexOf(u'd') < order.indexOf(u'M');
	return (date.year() == today.year())
		? locale.toString(date, dayFirst ? u"d MMMM"_q : u"MMMM d"_q)
		: locale.toString(date, dayFirst ? u"d MMMM yyyy"_q : u"MMMM d, yyyy"_q);
}

int64_t DayKey(int64_t ts) {
	return QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date().toJulianDay();
}

QString AppReleasesUrl() {
	return u"https://github.com/lucasvhol/whatagram/releases"_q;
}

QString AppAuthorUrl() {
	return u"https://github.com/lucasvhol"_q;
}

QString AppRepoUrl() {
	return u"https://github.com/lucasvhol/whatagram"_q;
}

int AppFooterHeight() {
	const auto rowH = st::normalFont->height + 4;
	return 3 * rowH + 4;
}

namespace {

QRect FooterRowRect(const QRect &bounds, int index) {
	const auto rowH = st::normalFont->height + 4;
	const auto y = bounds.y() + index * (rowH + 2);
	return QRect(bounds.x(), y, bounds.width(), rowH);
}

} // namespace

FooterLink AppFooterHitTest(const QRect &bounds, QPoint pos) {
	for (int i = 0; i < 3; ++i) {
		if (FooterRowRect(bounds, i).contains(pos)) {
			return FooterLink(i);
		}
	}
	return FooterLink::None;
}

void PaintAppFooter(
		QPainter &p,
		const QRect &bounds,
		const QColor &bg,
		FooterLink hovered,
		qreal hoverProgress) {
	const auto versionText = u"Whatagram Desktop \u00B7 v"_q + QCoreApplication::applicationVersion();
	const auto authorText = u"Developed by @lucasvhol"_q;
	const auto githubText = u"GitHub"_q;

	const auto versionRect = FooterRowRect(bounds, 0);
	const auto authorRect = FooterRowRect(bounds, 1);
	const auto githubRect = FooterRowRect(bounds, 2);

	const auto drawLink = [&](const QRect &rect, const QString &text, bool semibold, FooterLink id) {
		const auto over = (hovered == id) ? hoverProgress : 0.;
		auto font = semibold ? st::semiboldFont->f : st::normalFont->f;
		font.setUnderline(over > 0.2);
		p.setFont(font);
		p.setPen(anim::color(st::windowSubTextFg, st::windowActiveTextFg, (id == FooterLink::Version) ? over : std::max(0.4, over)));
		if (id == FooterLink::Version) {
			const auto iconSize = style::ConvertScale(16);
			const auto gap = style::ConvertScale(6);
			const auto textWidth = QFontMetrics(font).horizontalAdvance(text);
			const auto left = rect.x() + (rect.width() - iconSize - gap - textWidth) / 2;
			const auto top = rect.y() + (rect.height() - iconSize) / 2;
			QApplication::windowIcon().paint(&p, QRect(left, top, iconSize, iconSize));
			p.drawText(rect.adjusted(iconSize + gap, 0, 0, 0), Qt::AlignCenter, text);
		} else {
			p.drawText(rect, Qt::AlignCenter, text);
		}
	};

	drawLink(versionRect, versionText, false, FooterLink::Version);
	drawLink(authorRect, authorText, false, FooterLink::Author);

	const auto githubOver = (hovered == FooterLink::GitHub) ? hoverProgress : 0.;
	auto githubFont = st::semiboldFont->f;
	githubFont.setUnderline(githubOver > 0.2);
	p.setFont(githubFont);
	const auto githubColor = anim::color(st::windowSubTextFg, st::windowActiveTextFg, std::max(0.5, githubOver));
	p.setPen(githubColor);
	const auto iconSize = style::ConvertScale(14);
	const auto textW = QFontMetrics(githubFont).horizontalAdvance(githubText);
	const auto totalW = iconSize + 6 + textW;
	const auto startX = githubRect.x() + (githubRect.width() - totalW) / 2;
	const auto iconY = githubRect.y() + (githubRect.height() - iconSize) / 2;
	{
		auto hq = PainterHighQualityEnabler(p);
		auto path = QPainterPath();
		const auto sx = iconSize / 16.0;
		const auto sy = iconSize / 16.0;
		path.addEllipse(QRectF(startX + 1 * sx, iconY + 1 * sy, 14 * sx, 14 * sy));
		p.setPen(Qt::NoPen);
		p.setBrush(githubColor);
		p.drawPath(path);
		p.setBrush(bg);
		auto inner = QPainterPath();
		inner.moveTo(startX + 6.2 * sx, iconY + 13.8 * sy);
		inner.lineTo(startX + 6.2 * sx, iconY + 11.7 * sy);
		inner.cubicTo(startX + 4.3 * sx, iconY + 12.1 * sy, startX + 3.9 * sx, iconY + 10.8 * sy, startX + 3.9 * sx, iconY + 10.8 * sy);
		inner.cubicTo(startX + 3.6 * sx, iconY + 10.0 * sy, startX + 3.1 * sx, iconY + 9.8 * sy, startX + 3.1 * sx, iconY + 9.8 * sy);
		inner.cubicTo(startX + 2.5 * sx, iconY + 9.4 * sy, startX + 3.2 * sx, iconY + 9.4 * sy, startX + 3.2 * sx, iconY + 9.4 * sy);
		inner.cubicTo(startX + 3.9 * sx, iconY + 9.5 * sy, startX + 4.3 * sx, iconY + 10.1 * sy, startX + 4.3 * sx, iconY + 10.1 * sy);
		inner.cubicTo(startX + 4.9 * sx, iconY + 11.2 * sy, startX + 5.9 * sx, iconY + 10.9 * sy, startX + 6.3 * sx, iconY + 10.7 * sy);
		inner.cubicTo(startX + 6.4 * sx, iconY + 10.2 * sy, startX + 6.6 * sx, iconY + 9.9 * sy, startX + 6.8 * sx, iconY + 9.7 * sy);
		inner.cubicTo(startX + 5.2 * sx, iconY + 9.5 * sy, startX + 3.5 * sx, iconY + 8.9 * sy, startX + 3.5 * sx, iconY + 6.2 * sy);
		inner.cubicTo(startX + 3.5 * sx, iconY + 5.4 * sy, startX + 3.8 * sx, iconY + 4.8 * sy, startX + 4.3 * sx, iconY + 4.3 * sy);
		inner.cubicTo(startX + 4.2 * sx, iconY + 4.1 * sy, startX + 4.0 * sx, iconY + 3.3 * sy, startX + 4.4 * sx, iconY + 2.3 * sy);
		inner.cubicTo(startX + 4.4 * sx, iconY + 2.3 * sy, startX + 5.0 * sx, iconY + 2.1 * sy, startX + 6.4 * sx, iconY + 3.0 * sy);
		inner.cubicTo(startX + 7.0 * sx, iconY + 2.8 * sy, startX + 7.6 * sx, iconY + 2.7 * sy, startX + 8.2 * sx, iconY + 2.7 * sy);
		inner.cubicTo(startX + 8.8 * sx, iconY + 2.7 * sy, startX + 9.4 * sx, iconY + 2.8 * sy, startX + 10.0 * sx, iconY + 3.0 * sy);
		inner.cubicTo(startX + 11.4 * sx, iconY + 2.1 * sy, startX + 12.0 * sx, iconY + 2.3 * sy, startX + 12.0 * sx, iconY + 2.3 * sy);
		inner.cubicTo(startX + 12.4 * sx, iconY + 3.3 * sy, startX + 12.2 * sx, iconY + 4.1 * sy, startX + 12.1 * sx, iconY + 4.3 * sy);
		inner.cubicTo(startX + 12.6 * sx, iconY + 4.8 * sy, startX + 12.9 * sx, iconY + 5.4 * sy, startX + 12.9 * sx, iconY + 6.2 * sy);
		inner.cubicTo(startX + 12.9 * sx, iconY + 8.9 * sy, startX + 11.2 * sx, iconY + 9.5 * sy, startX + 9.6 * sx, iconY + 9.7 * sy);
		inner.cubicTo(startX + 9.9 * sx, iconY + 10.0 * sy, startX + 10.1 * sx, iconY + 10.5 * sy, startX + 10.1 * sx, iconY + 11.3 * sy);
		inner.lineTo(startX + 10.1 * sx, iconY + 13.8 * sy);
		inner.closeSubpath();
		p.drawPath(inner);
	}
	p.setPen(githubColor);
	p.drawText(
		QRect(startX + iconSize + 6, githubRect.y(), textW + 2, githubRect.height()),
		Qt::AlignVCenter | Qt::AlignLeft,
		githubText);
}

void OpenAppFooterLink(FooterLink link) {
	switch (link) {
	case FooterLink::Version:
		QDesktopServices::openUrl(QUrl(AppReleasesUrl()));
		break;
	case FooterLink::Author:
		QDesktopServices::openUrl(QUrl(AppAuthorUrl()));
		break;
	case FooterLink::GitHub:
		QDesktopServices::openUrl(QUrl(AppRepoUrl()));
		break;
	case FooterLink::None:
		break;
	}
}

MessageLayoutCards::MessageLayoutCards(
	QWidget *parent,
	Fn<bool()> isAllLeft,
	Fn<void(bool)> setAllLeft,
	rpl::producer<> updates)
: RpWidget(parent)
, _isAllLeft(std::move(isAllLeft))
, _setAllLeft(std::move(setAllLeft))
, _waPreview(u":/images/message-layout-whatsapp.png"_q)
, _tgPreview(u":/images/message-layout-telegram.png"_q) {
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	resize(style::ConvertScale(360), computeHeight(style::ConvertScale(360)));
	std::move(updates) | rpl::on_next([=] { update(); }, lifetime());
}

void MessageLayoutCards::resizeEvent(QResizeEvent *e) {
	RpWidget::resizeEvent(e);
	const auto h = computeHeight(width());
	if (height() != h) {
		resize(width(), h);
	}
}

void MessageLayoutCards::paintEvent(QPaintEvent *) {
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	const auto allLeft = _isAllLeft ? _isAllLeft() : false;
	const auto rects = cardRects();
	const struct CardInfo {
		const QImage &img;
		const QString title;
		const QString desc;
		bool selected;
	} cards[2] = {
		{ _waPreview, u"WhatsApp"_q, u"Sent messages on the right, received messages on the left."_q, !allLeft },
		{ _tgPreview, u"Telegram"_q, u"All messages aligned left, with sender avatars."_q, allLeft },
	};
	for (int i = 0; i < 2; ++i) {
		const auto &card = cards[i];
		const auto r = rects[i];
		const auto hovered = (_hover == i);
		const auto pressed = (_pressed == i);
		const auto bg = pressed
			? st::windowBgRipple->c
			: hovered
			? st::windowBgOver->c
			: st::boxBg->c;
		const auto border = card.selected
			? st::windowActiveTextFg->c
			: (hasFocus() && hovered)
			? st::windowActiveTextFg->c
			: st::shadowFg->c;
		const auto penW = card.selected ? 2. : 1.;

		p.setPen(QPen(border, penW));
		p.setBrush(bg);
		const auto radius = double(st::layoutCardRadius);
		p.drawRoundedRect(QRectF(r).adjusted(1., 1., -1., -1.), radius, radius);

		const auto pad = st::layoutCardPadding;
		const auto imgW = r.width() - 2 * pad;
		const auto imgH = int(std::round(imgW * _previewRatio));
		const auto imgRect = QRect(r.x() + pad, r.y() + pad, imgW, imgH);
		{
			const auto imageRadius = double(st::layoutCardImageRadius);
			auto clip = QPainterPath();
			clip.addRoundedRect(QRectF(imgRect), imageRadius, imageRadius);
			p.save();
			p.setClipPath(clip);
			p.fillRect(imgRect, st::windowBgOver);
			p.setPen(Qt::NoPen);

			const auto px = imgRect.x();
			const auto py = imgRect.y();
			const auto pw = imgRect.width();
			const auto ph = imgRect.height();
			auto lineMuted = st::windowSubTextFg->c;
			lineMuted.setAlphaF(0.45);
			auto lineAccent = st::windowActiveTextFg->c;
			lineAccent.setAlphaF(0.75);

			if (i == 0) {
				// WhatsApp: incoming left, outgoing right, incoming left.
				const auto bw = pw * 0.58;
				const auto bh = ph * 0.22;
				p.setBrush(st::msgInBg);
				p.drawRoundedRect(QRectF(px + pw * 0.07, py + ph * 0.12, bw, bh), 6, 6);
				p.setBrush(lineMuted);
				p.drawRoundedRect(QRectF(px + pw * 0.12, py + ph * 0.19, bw * 0.65, ph * 0.055), 2, 2);

				p.setBrush(st::msgOutBg);
				p.drawRoundedRect(QRectF(px + pw * 0.35, py + ph * 0.40, bw, bh), 6, 6);
				p.setBrush(lineAccent);
				p.drawRoundedRect(QRectF(px + pw * 0.40, py + ph * 0.47, bw * 0.58, ph * 0.055), 2, 2);

				p.setBrush(st::msgInBg);
				p.drawRoundedRect(QRectF(px + pw * 0.07, py + ph * 0.68, bw * 0.85, bh), 6, 6);
				p.setBrush(lineMuted);
				p.drawRoundedRect(QRectF(px + pw * 0.12, py + ph * 0.75, bw * 0.48, ph * 0.055), 2, 2);
			} else {
				// Telegram: all messages left-aligned with sender avatars,
				// the group centred in the preview like WhatsApp's.
				const auto av = ph * 0.19;
				const auto bw = pw * 0.58;
				const auto bh = ph * 0.22;
				const auto groupW = av + pw * 0.05 + bw * 0.96;
				const auto ax = px + (pw - groupW) / 2.;
				const auto bx = ax + av + pw * 0.05;
				const auto paintRow = [&](double yFrac, const QColor &avColor, const QColor &bubColor, const QColor &txtColor, double wScale) {
					const auto ry = py + ph * yFrac;
					p.setBrush(avColor);
					p.drawEllipse(QRectF(ax, ry + (bh - av) * 0.5, av, av));
					p.setBrush(bubColor);
					p.drawRoundedRect(QRectF(bx, ry, bw * wScale, bh), 6, 6);
					p.setBrush(txtColor);
					p.drawRoundedRect(QRectF(bx + pw * 0.05, ry + ph * 0.07, bw * wScale * 0.62, ph * 0.055), 2, 2);
				};
				paintRow(0.12, lineMuted, st::msgInBg->c, lineMuted, 0.96);
				paintRow(0.40, st::windowActiveTextFg->c, st::msgOutBg->c, lineAccent, 0.90);
				paintRow(0.68, lineMuted, st::msgInBg->c, lineMuted, 0.80);
			}
			p.restore();
		}

		auto y = imgRect.y() + imgRect.height() + pad;
		p.setFont(st::semiboldFont);
		p.setPen(card.selected ? st::windowActiveTextFg : st::windowBoldFg);
		p.drawText(QRect(r.x() + pad, y, imgW, st::semiboldFont->height), Qt::AlignLeft | Qt::AlignVCenter, card.title);
		y += st::semiboldFont->height + st::layoutCardTitleSkip;

		p.setFont(st::normalFont);
		p.setPen(st::windowSubTextFg);
		p.drawText(
			QRect(r.x() + pad, y, imgW, r.bottom() - pad - y),
			Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
			card.desc);
	}
}

void MessageLayoutCards::mouseMoveEvent(QMouseEvent *e) {
	const auto over = cardAt(e->pos());
	if (_hover != over) {
		_hover = over;
		setCursor(over >= 0 ? style::cur_pointer : style::cur_default);
		update();
	}
}

void MessageLayoutCards::leaveEventHook(QEvent *) {
	if (_hover != -1) {
		_hover = -1;
		update();
	}
}

void MessageLayoutCards::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_pressed = cardAt(e->pos());
		update();
	}
}

void MessageLayoutCards::mouseReleaseEvent(QMouseEvent *e) {
	const auto pressed = std::exchange(_pressed, -1);
	if (e->button() == Qt::LeftButton && pressed >= 0 && pressed == cardAt(e->pos())) {
		selectCard(pressed);
	} else {
		update();
	}
}

void MessageLayoutCards::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Left) {
		selectCard(0);
	} else if (e->key() == Qt::Key_Right) {
		selectCard(1);
	} else if (e->key() == Qt::Key_Space || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
		selectCard((_isAllLeft && _isAllLeft()) ? 0 : 1);
	} else {
		RpWidget::keyPressEvent(e);
	}
}

int MessageLayoutCards::computeHeight(int totalW) const {
	// The same padding all around: above the preview, between it and
	// the title, and below the longer description as it wraps.
	const auto pad = st::layoutCardPadding;
	const auto cardW = std::max((totalW - st::layoutCardGap) / 2, st::layoutCardMinWidth);
	const auto textW = std::max(cardW - 2 * pad, 1);
	const auto imgH = int(std::round(textW * _previewRatio));
	auto descH = 0;
	for (const auto &text : {
			u"Sent messages on the right, received messages on the left."_q,
			u"All messages aligned left, with sender avatars."_q }) {
		descH = std::max(
			descH,
			QFontMetrics(st::normalFont->f).boundingRect(
				QRect(0, 0, textW, 100000),
				Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap,
				text).height());
	}
	return pad
		+ imgH
		+ pad
		+ st::semiboldFont->height
		+ st::layoutCardTitleSkip
		+ descH
		+ pad;
}

std::array<QRect, 2> MessageLayoutCards::cardRects() const {
	// Two equal cards on the widget's edges.
	const auto gap = st::layoutCardGap;
	const auto cardW = std::max((width() - gap) / 2, st::layoutCardMinWidth);
	return {
		QRect(0, 0, cardW, height()),
		QRect(width() - cardW, 0, cardW, height()),
	};
}

int MessageLayoutCards::cardAt(QPoint pos) const {
	const auto rects = cardRects();
	for (int i = 0; i < 2; ++i) {
		if (rects[i].contains(pos)) {
			return i;
		}
	}
	return -1;
}

void MessageLayoutCards::selectCard(int index) {
	if (_setAllLeft) {
		_setAllLeft(index == 1);
	}
	update();
}

GroupSenderPreview::GroupSenderPreview(
		QWidget *parent,
		Fn<GroupSenderPreviewState()> readState,
		rpl::producer<> updates)
: Ui::RpWidget(parent)
, _readState(std::move(readState)) {
	resize(396, 134);
	setMinimumHeight(134);
	std::move(updates) | rpl::on_next([=] { update(); }, lifetime());
}

void GroupSenderPreview::paintEvent(QPaintEvent *) {
	QPainter p(this);
	PainterHighQualityEnabler hq(p);

	const auto r = rect().adjusted(0, 2, 0, -2);
	p.setPen(QPen(st::shadowFg, 1));
	p.setBrush(st::windowBgOver);
	p.drawRoundedRect(r, 10, 10);

	const auto st = _readState ? _readState() : GroupSenderPreviewState{};
	const auto drawBubble = [&](int top, const QString &avatarId, const QString &avatarTitle,
			const QString &primary, const QString &secondary, bool isUnsaved, const QString &body, int colorIdx) {
		const auto avSize = 30;
		const auto avX = r.x() + 14;
		const auto avY = top + 16;
		PaintInitialsUserpic(p, avX, avY, avSize, avatarId, avatarTitle);

		const auto bx = avX + avSize + 10;
		const auto bw = std::min(r.width() - (bx - r.x()) - 14, 340);
		const auto bh = 48;
		const auto bubble = QRect(bx, top, bw, bh);
		p.setPen(Qt::NoPen);
		p.setBrush(st::msgInBg);
		p.drawRoundedRect(bubble, 10, 10);

		const auto padX = 10;
		const auto padY = 6;
		const auto contentW = std::max(1, bw - padX * 2);
		const auto &nameFont = (isUnsaved && st.italic) ? st::msgNameFont->italic() : st::msgNameFont;
		p.setFont(nameFont);
		p.setPen(NameFg(colorIdx));
		if (secondary.isEmpty()) {
			p.drawText(bx + padX, top + padY + nameFont->ascent, nameFont->elided(primary, contentW));
		} else if (st.split) {
			const auto secW = st::msgDateFont->width(secondary);
			const auto gap = nameFont->spacew * 2;
			p.drawText(bx + padX, top + padY + nameFont->ascent, nameFont->elided(primary, std::max(0, contentW - secW - gap)));
			p.setFont(st::msgDateFont);
			p.setPen(st::msgInDateFg);
			p.drawText(bx + padX + contentW - secW, top + padY + nameFont->ascent, secondary);
		} else {
			const auto secText = u" \u00B7 "_q + secondary;
			const auto secW = st::msgDateFont->width(secText);
			const auto shown = nameFont->elided(primary, std::max(0, contentW - secW));
			const auto nameW = nameFont->width(shown);
			p.drawText(bx + padX, top + padY + nameFont->ascent, shown);
			p.setFont(st::msgDateFont);
			p.setPen(st::msgInDateFg);
			p.drawText(bx + padX + nameW, top + padY + nameFont->ascent, secText);
		}

		p.setFont(st::normalFont);
		p.setPen(st::windowFg);
		p.drawText(bx + padX, top + padY + nameFont->height + 2 + st::normalFont->ascent, body);

		p.setFont(st::msgDateFont);
		p.setPen(st::msgInDateFg);
		const auto time = u"2:30 PM"_q;
		p.drawText(bx + bw - padX - st::msgDateFont->width(time), top + bh - 6, time);
	};

	// 1. Named non-contact ("Example").
	const auto exPhone = u"+55 41 9999-0000"_q;
	QString exPrimary;
	QString exSecondary;
	auto exUnsaved = false;
	if (st.mode == 2) {
		exPrimary = exPhone;
	} else if (st.mode == 1) {
		exPrimary = st.tilde ? u"~ Example"_q : u"Example"_q;
		exUnsaved = true;
	} else {
		exPrimary = st.tilde ? u"~ Example"_q : u"Example"_q;
		exSecondary = exPhone;
		exUnsaved = true;
	}
	drawBubble(r.y() + 12, u"example1@s.whatsapp.net"_q, u"Example"_q,
		exPrimary, exSecondary, exUnsaved, u"Hey, here is an example message!"_q, 2);

	// 2. Unnamed non-contact (phone number only).
	const auto unPhone = u"+55 41 9888-7766"_q;
	QString unPrimary = unPhone;
	QString unSecondary;
	auto unUnsaved = false;
	if (st.mode == 0 && st.unknownRight) {
		unPrimary = u"Unknown"_q;
		unSecondary = unPhone;
		unUnsaved = true;
	}
	drawBubble(r.y() + 70, u"example2@s.whatsapp.net"_q, u"+554198887766"_q,
		unPrimary, unSecondary, unUnsaved, u"And this is an unnamed contact."_q, 5);
}

namespace {

class EndKeeper final : public QObject {
public:
	explicit EndKeeper(not_null<QTextEdit*> edit)
	: QObject(edit.get())
	, _bar(edit->verticalScrollBar()) {
		edit->installEventFilter(this);
		edit->viewport()->installEventFilter(this);
		connect(_bar, &QScrollBar::rangeChanged, this, [=](int, int maximum) {
			_bar->setValue(maximum);
		});
		_bar->setValue(_bar->maximum());
	}

protected:
	bool eventFilter(QObject *watched, QEvent *e) override {
		switch (e->type()) {
		case QEvent::KeyPress:
		case QEvent::InputMethod:
		case QEvent::MouseButtonPress:
		case QEvent::Wheel:
			disconnect(_bar, nullptr, this, nullptr);
			deleteLater();
			break;
		default: break;
		}
		return false;
	}

private:
	QScrollBar *_bar = nullptr;
};

} // namespace

void LimitToLines(not_null<Ui::InputField*> field, const style::InputField &st, int lines) {
	const auto document = field->document();
	const auto margin = int(std::ceil(document->documentMargin()));
	const auto line = int(std::ceil(document->size().height())) - 2 * margin;
	field->setMaxHeight(st.textMargins.top() + st.textMargins.bottom() + margin + lines * line);
}

QObject *KeepAtEnd(not_null<Ui::InputField*> field) {
	return new EndKeeper(field->rawTextEdit().get());
}

} // namespace Ui::Whatagram
