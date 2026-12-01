// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui/helpers.h"

#include "bridge/bridge.h"
#include <QtGui/QPainterPath>
#include <array>
#include <map>

#include "ui/painter.h"
#include "styles/style_basic.h"
#include "styles/palette.h"

#include <QtCore/QDateTime>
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
#include <QtGui/QImageReader>
#include <QtGui/QPainter>
#include <QtMultimedia/QMediaPlayer>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSink>
#include <crl/crl_async.h>
#include <crl/crl_on_main.h>

namespace Ui::Telezap {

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
	return QUrl(u"telezap:media."_q + ext);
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
			return out.commit();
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
		auto reader = QImageReader(stream.get());
		reader.setAutoTransform(true);
		const auto size = reader.size();
		if (size.isValid()) {
			const auto side = std::max(target.width(), target.height());
			if (size.width() > side || size.height() > side) {
				reader.setScaledSize(size.scaled(QSize(side, side), Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
			}
		}
		auto image = reader.read();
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

void ReadVideoPreview(
		QObject *context,
		std::unique_ptr<QIODevice> stream,
		const QString &mime,
		QSize target,
		std::function<void(QImage)> done) {
	if (!stream || target.isEmpty()) {
		done({});
		return;
	}
	struct State {
		std::unique_ptr<QIODevice> stream;
		QVideoSink sink;
		QMediaPlayer player;
		bool finished = false;
	};
	auto state = std::make_shared<State>();
	state->stream = std::move(stream);
	auto guard = QPointer<QObject>(context);
	const auto finish = [weak = std::weak_ptr(state), guard, target, done = std::move(done)](QImage frame) {
		const auto state = weak.lock();
		if (!state || state->finished) {
			return;
		}
		state->finished = true;
		QTimer::singleShot(0, &state->player, [state, guard, target, done, frame = std::move(frame)] {
			state->player.stop();
			state->player.setSourceDevice(nullptr);
			state->player.setVideoSink(nullptr);
			state->stream.reset();
			if (guard) {
				done(frame.isNull() ? QImage() : CropCoverImage(frame, target));
			}
		});
	};
	state->player.setVideoSink(&state->sink);
	QObject::connect(&state->sink, &QVideoSink::videoFrameChanged, &state->player, [finish](const QVideoFrame &frame) {
		if (frame.isValid()) {
			if (auto image = frame.toImage(); !image.isNull()) {
				finish(std::move(image));
			}
		}
	});
	QObject::connect(&state->player, &QMediaPlayer::errorOccurred, &state->player, [finish] {
		finish({});
	});
	QTimer::singleShot(4000, context, [state, finish] {
		finish({});
	});
	state->player.setSourceDevice(state->stream.get(), MediaHintUrl(mime));
	state->player.play();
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

} // namespace

namespace {

struct Userpic {
	QImage image; // decoded picture, empty when there is none
	bool loaded = false;
	std::map<int, QPixmap> scaled; // per device-pixel size, circle-cropped
};

UserpicSource Source;
std::map<QString, Userpic> Userpics;

const QPixmap *CircleUserpic(const QString &id, int size, qreal ratio) {
	if (!Source.bytes || id.isEmpty()) {
		return nullptr;
	}
	auto &entry = Userpics[id];
	if (!entry.loaded) {
		entry.loaded = true;
		const auto bytes = Source.bytes(id);
		if (!bytes.isEmpty()) {
			entry.image.loadFromData(bytes);
		}
		// Asks the core either way: it skips fresh pictures (checked daily).
		if (Source.request) {
			Source.request(id);
		}
	}
	if (entry.image.isNull()) {
		return nullptr;
	}
	const auto pixels = int(size * ratio);
	auto i = entry.scaled.find(pixels);
	if (i == entry.scaled.end()) {
		auto circle = QImage(pixels, pixels, QImage::Format_ARGB32_Premultiplied);
		circle.fill(Qt::transparent);
		{
			auto q = QPainter(&circle);
			q.setRenderHint(QPainter::Antialiasing);
			q.setRenderHint(QPainter::SmoothPixmapTransform);
			auto path = QPainterPath();
			path.addEllipse(QRectF(0, 0, pixels, pixels));
			q.setClipPath(path);
			q.drawImage(
				QRect(0, 0, pixels, pixels),
				entry.image.scaled(pixels, pixels, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
		}
		auto pixmap = QPixmap::fromImage(std::move(circle));
		pixmap.setDevicePixelRatio(ratio);
		i = entry.scaled.emplace(pixels, std::move(pixmap)).first;
	}
	return &i->second;
}

} // namespace

void SetUserpicSource(UserpicSource source) {
	Source = std::move(source);
	Userpics.clear();
}

void ForgetUserpic(const QString &jid) {
	const auto i = Userpics.find(jid);
	if (i != Userpics.end()) {
		// Reload the bytes, but do not ask the core again.
		auto &entry = i->second;
		entry.scaled.clear();
		entry.image = QImage();
		const auto bytes = Source.bytes ? Source.bytes(jid) : QByteArray();
		if (!bytes.isEmpty()) {
			entry.image.loadFromData(bytes);
		}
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

	auto font = st::semiboldFont->f;
	font.setPixelSize(size * 2 / 5);
	p.setFont(font);
	p.setPen(st::historyPeerUserpicFg);
	p.drawText(QRect(x, y, size, size), Qt::AlignCenter, Initials(title));
}

QString FallbackTitle(const QString &jid) {
	const auto user = jid.section('@', 0, 0);
	return (jid.endsWith(u"@s.whatsapp.net"_q) && !user.isEmpty())
		? ('+' + user)
		: user;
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
	const auto locale = QLocale::system();
	return (date.year() == QDate::currentDate().year())
		? locale.toString(date, u"MMMM d"_q)
		: locale.toString(date, u"MMMM d, yyyy"_q);
}

int64_t DayKey(int64_t ts) {
	return QDateTime::fromSecsSinceEpoch(ts).toLocalTime().date().toJulianDay();
}

} // namespace Ui::Telezap
