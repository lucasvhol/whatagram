//! Media: what a message carries (dimensions, duration, thumbnail, file
//! name) and the local cache of downloaded files.
//!
//! The cache is encrypted like the archive: each file is AES-256-GCM sealed
//! with a key derived from the archive key, so photos on disk are as private
//! as the messages that reference them. Files are named by the plaintext
//! hash WhatsApp puts in the message, so a forwarded photo is stored once.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::{Path, PathBuf};

use aes_gcm::aead::{Aead, KeyInit};
use aes_gcm::{Aes256Gcm, Nonce};
use anyhow::{Context, Result, anyhow, bail};
use sha2::{Digest, Sha256};
use whatsapp_rust::waproto::whatsapp as wa;
use zeroize::Zeroizing;

use crate::content::kind;
use crate::store::StoreKey;

/// Staging files older than this belong to no transfer (ZF6).
const TEMP_MAX_AGE: std::time::Duration = std::time::Duration::from_secs(3600);

/// A download's plaintext staging file or an encrypting writer's file.
fn is_temp_name(name: &str) -> bool {
    name.ends_with(".dlpart") || name.ends_with(".part")
}

/// v1: one AES-256-GCM seal of the whole file (still read).
const MAGIC: &[u8; 4] = b"TZM1";
/// v2: sealed in 64 KiB chunks, so audio and video can be read (and
/// seeked) piece by piece without decrypting the whole file:
/// magic, 8-byte random nonce prefix, plaintext length (u64 LE), then
/// chunks of up to CHUNK bytes, each sealed with nonce = prefix || index
/// (u32 BE) and the header as associated data (binding the length).
const MAGIC_V2: &[u8; 4] = b"TZM2";
const NONCE_LEN: usize = 12;
pub(crate) const HEADER_V2: usize = 4 + 8 + 8;
pub(crate) const CHUNK: usize = 64 * 1024;
pub(crate) const TAG: usize = 16;

/// Displayable facts about a message's media, read from its protobuf.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct MediaMeta {
    pub kind: i64,
    /// Cache file name (hex of the plaintext SHA-256, or of chat+id).
    pub cache_name: String,
    pub width: u32,
    pub height: u32,
    pub duration_secs: u32,
    pub size: u64,
    pub mime: String,
    pub file_name: String,
    pub gif: bool,
    /// Small embedded JPEG preview (photos, videos, documents).
    pub thumbnail: Vec<u8>,
    /// Voice notes: loudness bars (0..100, usually 64) sent with the note.
    pub waveform: Vec<u8>,
    /// Photos and videos: cache name of WhatsApp's separate, sharper
    /// thumbnail on the media server (empty when the message has none).
    pub server_thumb: String,
}

/// The downloadable part of a message, if any.
pub fn downloadable(message: &wa::Message) -> Option<&dyn whatsapp_rust::wacore::download::Downloadable> {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    if crate::privacy::phone_only(message) {
        return None;
    }
    let m = message.get_base_message();
    if let Some(x) = m.image_message.as_option() {
        return Some(x);
    }
    if let Some(x) = m.video_message.as_option().or(m.ptv_message.as_option()) {
        return Some(x);
    }
    if let Some(x) = m.audio_message.as_option() {
        return Some(x);
    }
    if let Some(x) = m.document_message.as_option() {
        return Some(x);
    }
    if let Some(x) = m.sticker_message.as_option() {
        return Some(x);
    }
    None
}

/// A media message whose file has not been uploaded yet (our own, queued).
pub fn needs_upload(message: &wa::Message) -> bool {
    downloadable(message).is_some_and(|d| d.direct_path().is_none_or(str::is_empty))
}

/// Fills the server fields of a queued media message after its upload.
pub fn apply_upload(message: &mut wa::Message, up: &whatsapp_rust::upload::UploadResponse) -> Result<()> {
    macro_rules! fill {
        ($m:expr) => {{
            let m = $m;
            m.url = Some(up.url.clone());
            m.direct_path = Some(up.direct_path.clone());
            m.media_key = Some(up.media_key.to_vec());
            m.file_enc_sha256 = Some(up.file_enc_sha256.to_vec());
            m.file_sha256 = Some(up.file_sha256.to_vec());
            m.file_length = Some(up.file_length);
            m.media_key_timestamp = Some(up.media_key_timestamp);
            return Ok(());
        }};
    }
    if let Some(m) = message.image_message.as_option_mut() {
        fill!(m);
    }
    if let Some(m) = message.video_message.as_option_mut() {
        m.streaming_sidecar = up.streaming_sidecar.clone();
        fill!(m);
    }
    if let Some(m) = message.document_message.as_option_mut() {
        fill!(m);
    }
    if let Some(m) = message.audio_message.as_option_mut() {
        m.streaming_sidecar = up.streaming_sidecar.clone();
        fill!(m);
    }
    if let Some(m) = message.sticker_message.as_option_mut() {
        fill!(m);
    }
    bail!("no media to fill")
}

/// The upload type of a queued media message.
pub fn upload_type(message: &wa::Message) -> Option<whatsapp_rust::wacore::download::MediaType> {
    use whatsapp_rust::wacore::download::MediaType;
    if message.image_message.as_option().is_some() {
        Some(MediaType::Image)
    } else if message.video_message.as_option().is_some() {
        Some(MediaType::Video)
    } else if message.document_message.as_option().is_some() {
        Some(MediaType::Document)
    } else if message.audio_message.as_option().is_some() {
        Some(MediaType::Audio)
    } else if message.sticker_message.as_option().is_some() {
        Some(MediaType::Sticker)
    } else {
        None
    }
}

/// Hex of SHA-256, the cache name of a file we send.
pub fn content_name(bytes: &[u8]) -> (Vec<u8>, String) {
    let hash = Sha256::digest(bytes).to_vec();
    let name = hex(&hash);
    (hash, name)
}

/// Points a message's media at a new server path (after the phone
/// re-uploaded it).
pub fn set_direct_path(message: &mut wa::Message, path: String) -> Result<()> {
    fn inner(current: &mut wa::Message, path: &str, depth: usize) -> bool {
        if depth > 16 {
            return false;
        }
        macro_rules! try_field {
            ($($name:ident),*) => {
                $(if let Some(m) = current.$name.as_option_mut() {
                    m.direct_path = Some(path.to_owned());
                    return true;
                })*
            };
        }
        try_field!(image_message, video_message, ptv_message, audio_message, document_message, sticker_message);
        macro_rules! try_wrap {
            ($($field:ident),*) => {
                $(if let Some(inner_msg) = current.$field.as_option_mut().and_then(|w| w.message.as_option_mut()) {
                    if inner(inner_msg, path, depth + 1) {
                        return true;
                    }
                })*
            };
        }
        try_wrap!(
            device_sent_message,
            ephemeral_message,
            view_once_message,
            view_once_message_v2,
            view_once_message_v2_extension,
            document_with_caption_message,
            group_mentioned_message,
            bot_invoke_message,
            associated_child_message,
            group_status_message,
            group_status_message_v2,
            spoiler_message,
            lottie_sticker_message,
            audio_sticker_message,
            edited_message
        );
        false
    }
    if inner(message, &path, 0) {
        Ok(())
    } else {
        bail!("no media to update")
    }
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    let mut s = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        let _ = write!(s, "{b:02x}");
    }
    s
}

fn server_thumb_name(
    path: &Option<String>,
    media_key: &Option<Vec<u8>>,
    sha256: &Option<Vec<u8>>,
    enc_sha256: &Option<Vec<u8>>,
) -> String {
    let complete = path.as_deref().is_some_and(|p| !p.is_empty())
        && media_key.as_ref().is_some_and(|k| k.len() == 32)
        && enc_sha256.as_ref().is_some_and(|h| h.len() == 32);
    match sha256 {
        Some(hash) if complete && hash.len() == 32 => hex(hash),
        _ => String::new(),
    }
}

/// How to fetch a photo's or video's server thumbnail: encrypted with the
/// message's media key like the full file, under its own path and hashes.
/// Returns the parameters and the cache name to keep it under.
pub fn thumbnail_params(message: &wa::Message) -> Option<(whatsapp_rust::download::DownloadParams, String)> {
    use whatsapp_rust::download::{DownloadParams, MediaType};
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    if crate::privacy::phone_only(message) {
        return None;
    }
    let m = message.get_base_message();
    let (path, key, sha, enc, kind) = if let Some(x) = m.image_message.as_option() {
        (&x.thumbnail_direct_path, &x.media_key, &x.thumbnail_sha256, &x.thumbnail_enc_sha256, MediaType::Image)
    } else if let Some(x) = m.video_message.as_option().or(m.ptv_message.as_option()) {
        (&x.thumbnail_direct_path, &x.media_key, &x.thumbnail_sha256, &x.thumbnail_enc_sha256, MediaType::Video)
    } else {
        return None;
    };
    let name = server_thumb_name(path, key, sha, enc);
    if name.is_empty() {
        return None;
    }
    let params = DownloadParams::encrypted(
        path.clone()?,
        key.as_deref()?,
        sha.as_deref()?,
        enc.as_deref()?,
        0, // unknown; only a buffer hint
        kind,
    ).ok()?;
    Some((params, name))
}

fn cache_name(file_sha256: Option<&[u8]>, chat: &str, id: &str) -> String {
    match file_sha256 {
        Some(hash) if !hash.is_empty() => hex(hash),
        _ => hex(&Sha256::digest(format!("{chat}\n{id}").as_bytes())),
    }
}

/// Media facts of a stored message (`raw` is its protobuf).
pub fn meta(raw: &[u8], chat: &str, id: &str) -> Option<MediaMeta> {
    use whatsapp_rust::waproto::protobuf::Message as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
    if crate::privacy::phone_only(&message) {
        return None;
    }
    meta_for_message(&message, chat, id)
}

pub(crate) fn meta_for_message(message: &wa::Message, chat: &str, id: &str) -> Option<MediaMeta> {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    let m = message.get_base_message();
    let name = |hash: &Option<Vec<u8>>| cache_name(hash.as_deref(), chat, id);
    if let Some(x) = m.image_message.as_option() {
        return Some(MediaMeta {
            kind: kind::IMAGE,
            cache_name: name(&x.file_sha256),
            width: x.width.unwrap_or(0),
            height: x.height.unwrap_or(0),
            size: x.file_length.unwrap_or(0),
            mime: x.mimetype.clone().unwrap_or_default(),
            thumbnail: x.jpeg_thumbnail.clone().unwrap_or_default(),
            server_thumb: server_thumb_name(&x.thumbnail_direct_path, &x.media_key, &x.thumbnail_sha256, &x.thumbnail_enc_sha256),
            ..Default::default()
        });
    }
    if let Some(x) = m.video_message.as_option().or(m.ptv_message.as_option()) {
        return Some(MediaMeta {
            kind: kind::VIDEO,
            cache_name: name(&x.file_sha256),
            width: x.width.unwrap_or(0),
            height: x.height.unwrap_or(0),
            duration_secs: x.seconds.unwrap_or(0),
            size: x.file_length.unwrap_or(0),
            mime: x.mimetype.clone().unwrap_or_default(),
            gif: m.video_message.as_option().is_some_and(|v| v.gif_playback.unwrap_or(false)),
            thumbnail: x.jpeg_thumbnail.clone().unwrap_or_default(),
            server_thumb: server_thumb_name(&x.thumbnail_direct_path, &x.media_key, &x.thumbnail_sha256, &x.thumbnail_enc_sha256),
            ..Default::default()
        });
    }
    if let Some(x) = m.audio_message.as_option() {
        return Some(MediaMeta {
            kind: if x.ptt.unwrap_or(false) { kind::VOICE } else { kind::AUDIO },
            cache_name: name(&x.file_sha256),
            duration_secs: x.seconds.unwrap_or(0),
            size: x.file_length.unwrap_or(0),
            mime: x.mimetype.clone().unwrap_or_default(),
            waveform: x.waveform.clone().unwrap_or_default(),
            ..Default::default()
        });
    }
    if let Some(x) = m.document_message.as_option() {
        return Some(MediaMeta {
            kind: kind::DOCUMENT,
            cache_name: name(&x.file_sha256),
            size: x.file_length.unwrap_or(0),
            mime: x.mimetype.clone().unwrap_or_default(),
            file_name: x.file_name.clone().or_else(|| x.title.clone()).unwrap_or_default(),
            thumbnail: x.jpeg_thumbnail.clone().unwrap_or_default(),
            ..Default::default()
        });
    }
    if let Some(x) = m.sticker_message.as_option() {
        return Some(MediaMeta {
            kind: kind::STICKER,
            cache_name: name(&x.file_sha256),
            width: x.width.unwrap_or(0),
            height: x.height.unwrap_or(0),
            size: x.file_length.unwrap_or(0),
            mime: x.mimetype.clone().unwrap_or_default(),
            ..Default::default()
        });
    }
    None
}

/// Encrypted on-disk store of downloaded media for one account.
pub struct MediaCache {
    dir: PathBuf,
    key: Zeroizing<[u8; 32]>,
}

/// Category for cached media accounting and selective cleanup.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
#[repr(i32)]
pub enum StorageCategory {
    Photos = 0,
    Videos = 1,
    Voice = 2,
    Audio = 3,
    Documents = 4,
    Stickers = 5,
    Other = 6,
}

impl StorageCategory {
    pub const ALL: [Self; 7] = [
        Self::Photos,
        Self::Videos,
        Self::Voice,
        Self::Audio,
        Self::Documents,
        Self::Stickers,
        Self::Other,
    ];

    pub fn from_content_kind(k: i64) -> Option<Self> {
        match k {
            kind::IMAGE => Some(Self::Photos),
            kind::VIDEO => Some(Self::Videos),
            kind::VOICE => Some(Self::Voice),
            kind::AUDIO => Some(Self::Audio),
            kind::DOCUMENT => Some(Self::Documents),
            kind::STICKER => Some(Self::Stickers),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct StorageCategoryStats {
    pub category: StorageCategory,
    pub files: u64,
    pub bytes: u64,
    pub clearable_files: u64,
    pub clearable_bytes: u64,
}

impl MediaCache {
    pub fn new(dir: PathBuf, archive_key: &StoreKey) -> Self {
        let hk = hkdf::Hkdf::<Sha256>::new(None, archive_key.bytes());
        let mut key = Zeroizing::new([0u8; 32]);
        // The cache's key derivation label (from the Telezap days): changing
        // it would invalidate every cached file.
        hk.expand(b"telezap media cache v1", &mut *key).expect("32 bytes is a valid HKDF length");
        let cache = Self { dir, key };
        // ZF6: a crash mid-download leaves a staging file behind, which may
        // be plaintext. Anything older than an hour belongs to no transfer.
        let (files, _) = cache.sweep_stale_temps(TEMP_MAX_AGE, std::time::SystemTime::now());
        if files > 0 {
            log::info!("media cache: removed {files} stale temp files");
        }
        cache
    }

    /// Removes `.dlpart`/`.part` temp files last written before `now - max_age`.
    pub fn sweep_stale_temps(&self, max_age: std::time::Duration, now: std::time::SystemTime) -> (u64, u64) {
        let Ok(entries) = std::fs::read_dir(&self.dir) else { return (0, 0) };
        let cutoff = now.checked_sub(max_age).unwrap_or(std::time::UNIX_EPOCH);
        let mut removed = (0, 0);
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            if !is_temp_name(&name) {
                continue;
            }
            let Ok(meta) = entry.metadata() else { continue };
            let stale = meta.modified().is_ok_and(|m| m < cutoff);
            if meta.is_file() && stale && std::fs::remove_file(entry.path()).is_ok() {
                removed.0 += 1;
                removed.1 += meta.len();
            }
        }
        removed
    }

    fn path(&self, name: &str) -> Result<PathBuf> {
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_hexdigit()) {
            bail!("bad media cache name");
        }
        Ok(self.dir.join(name))
    }

    pub(crate) fn discard(&self, name: &str) -> Result<()> {
        match std::fs::remove_file(self.path(name)?) {
            Ok(()) => Ok(()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(e.into()),
        }
    }

    /// Files and bytes in the cache.
    pub fn usage(&self) -> (u64, u64) {
        let Ok(entries) = std::fs::read_dir(&self.dir) else { return (0, 0) };
        entries
            .flatten()
            .filter_map(|e| e.metadata().ok().filter(|m| m.is_file()))
            .fold((0, 0), |(files, bytes), m| (files + 1, bytes + m.len()))
    }

    /// Files and bytes in the cache, broken down by category without double counting.
    pub fn breakdown(
        &self,
        categories: &std::collections::HashMap<String, StorageCategory>,
        keep: &std::collections::HashSet<String>,
    ) -> Vec<StorageCategoryStats> {
        let mut stats: Vec<StorageCategoryStats> = StorageCategory::ALL
            .iter()
            .map(|&category| StorageCategoryStats {
                category,
                files: 0,
                bytes: 0,
                clearable_files: 0,
                clearable_bytes: 0,
            })
            .collect();
        let Ok(entries) = std::fs::read_dir(&self.dir) else {
            return stats;
        };
        for entry in entries.flatten() {
            let Ok(meta) = entry.metadata() else { continue };
            if !meta.is_file() {
                continue;
            }
            let name = entry.file_name().to_string_lossy().into_owned();
            // In-flight or stale transfers are not stored media (ZF6).
            if is_temp_name(&name) {
                continue;
            }
            let stem = name.split('.').next().unwrap_or("");
            let cat = if stem.bytes().all(|b| b.is_ascii_hexdigit()) {
                categories.get(stem).copied().unwrap_or(StorageCategory::Other)
            } else {
                StorageCategory::Other
            };
            let idx = cat as usize;
            let len = meta.len();
            stats[idx].files += 1;
            stats[idx].bytes += len;
            let protected = !stem.bytes().all(|b| b.is_ascii_hexdigit())
                || keep.contains(&name)
                || keep.contains(stem);
            if !protected {
                stats[idx].clearable_files += 1;
                stats[idx].clearable_bytes += len;
            }
        }
        stats
    }

    /// Removes files in the selected `category_mask` (bit `(cat as u32)`),
    /// older than `before` (all with `None`), except `keep`.
    pub fn sweep_categories(
        &self,
        before: Option<std::time::SystemTime>,
        keep: &std::collections::HashSet<String>,
        categories: &std::collections::HashMap<String, StorageCategory>,
        category_mask: u32,
    ) -> (u64, u64) {
        let Ok(entries) = std::fs::read_dir(&self.dir) else { return (0, 0) };
        let mut removed = (0, 0);
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            let stem = name.split('.').next().unwrap_or("");
            if keep.contains(&name) || keep.contains(stem) || !stem.bytes().all(|b| b.is_ascii_hexdigit()) {
                continue;
            }
            let cat = categories.get(stem).copied().unwrap_or(StorageCategory::Other);
            if (category_mask & (1u32 << (cat as u32))) == 0 {
                continue;
            }
            let Ok(meta) = entry.metadata() else { continue };
            let old = match before {
                None => true,
                Some(before) => meta.modified().is_ok_and(|m| m < before),
            };
            if meta.is_file() && old && std::fs::remove_file(entry.path()).is_ok() {
                removed.0 += 1;
                removed.1 += meta.len();
            }
        }
        removed
    }

    /// Removes files last written before `before` (all with `None`),
    /// except the names in `keep` (and their active `.part`/`.dlpart` temp files). Returns (files, bytes) removed.
    pub fn sweep(&self, before: Option<std::time::SystemTime>, keep: &std::collections::HashSet<String>) -> (u64, u64) {
        let Ok(entries) = std::fs::read_dir(&self.dir) else { return (0, 0) };
        let mut removed = (0, 0);
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            let stem = name.split('.').next().unwrap_or("");
            if keep.contains(&name) || keep.contains(stem) || !stem.bytes().all(|b| b.is_ascii_hexdigit()) {
                continue;
            }
            let Ok(meta) = entry.metadata() else { continue };
            let old = match before {
                None => true,
                Some(before) => meta.modified().is_ok_and(|m| m < before),
            };
            if meta.is_file() && old && std::fs::remove_file(entry.path()).is_ok() {
                removed.0 += 1;
                removed.1 += meta.len();
            }
        }
        removed
    }

    /// A writer that encrypts a download of `declared` plaintext bytes
    /// straight into `name` (ZF6).
    pub fn writer(&self, name: &str, declared: u64) -> Result<CacheWriter> {
        let path = self.path(name)?;
        std::fs::create_dir_all(&self.dir).with_context(|| format!("create {}", self.dir.display()))?;
        let mut writer = CacheWriter {
            cipher: self.cipher()?,
            header: [0u8; HEADER_V2],
            prefix: [0u8; 8],
            declared,
            tmp: path.with_extension("part"),
            path,
            out: None,
            pending: Zeroizing::new(Vec::with_capacity(CHUNK)),
            index: 0,
            written: 0,
            rewound: false,
        };
        writer.start()?;
        Ok(writer)
    }

    /// Path for a temporary plaintext download file before encryption.
    pub fn download_temp_path(&self, name: &str) -> Result<PathBuf> {
        let path = self.path(name)?;
        std::fs::create_dir_all(&self.dir).with_context(|| format!("create {}", self.dir.display()))?;
        Ok(path.with_extension("dlpart"))
    }

    pub fn contains(&self, name: &str) -> bool {
        self.path(name).is_ok_and(|p| p.exists())
    }

    fn cipher(&self) -> Result<Aes256Gcm> {
        Aes256Gcm::new_from_slice(&*self.key).map_err(|_| anyhow!("media key"))
    }

    /// Stores `plaintext` (chunked format, v2).
    pub fn put(&self, name: &str, plaintext: &[u8]) -> Result<()> {
        let mut cursor = std::io::Cursor::new(plaintext);
        self.put_from_reader(name, &mut cursor, plaintext.len() as u64)
    }

    /// Encrypts a downloaded plaintext temp file into `MediaCache` without buffering the whole file in RAM.
    pub fn put_from_file(&self, name: &str, src_path: &std::path::Path) -> Result<()> {
        let mut file = std::fs::File::open(src_path).with_context(|| format!("open {}", src_path.display()))?;
        let len = file.metadata()?.len();
        self.put_from_reader(name, &mut file, len)
    }

    /// Streams `plaintext_len` bytes from `reader` into the chunked v2 cache format using a fixed 64 KiB buffer.
    pub fn put_from_reader(&self, name: &str, reader: &mut impl std::io::Read, plaintext_len: u64) -> Result<()> {
        use std::io::Write as _;
        let path = self.path(name)?;
        std::fs::create_dir_all(&self.dir).with_context(|| format!("create {}", self.dir.display()))?;
        let cipher = self.cipher()?;
        let mut prefix = [0u8; 8];
        getrandom::fill(&mut prefix).map_err(|e| anyhow!("random nonce: {e}"))?;
        let mut header = [0u8; HEADER_V2];
        header[..4].copy_from_slice(MAGIC_V2);
        header[4..12].copy_from_slice(&prefix);
        header[12..].copy_from_slice(&plaintext_len.to_le_bytes());
        // Write then rename: a crash never leaves a truncated file behind.
        let tmp = path.with_extension("part");
        let mut out = std::io::BufWriter::new(
            std::fs::File::create(&tmp).with_context(|| format!("write {}", tmp.display()))?,
        );
        out.write_all(&header)?;
        let mut buf = vec![0u8; CHUNK];
        let mut index = 0usize;
        let mut total_read = 0u64;
        loop {
            let mut filled = 0;
            while filled < CHUNK {
                let n = reader.read(&mut buf[filled..])?;
                if n == 0 {
                    break;
                }
                filled += n;
            }
            if filled == 0 {
                break;
            }
            total_read += filled as u64;
            let sealed = cipher
                .encrypt(&chunk_nonce(&prefix, index), aes_gcm::aead::Payload { msg: &buf[..filled], aad: &header })
                .map_err(|_| anyhow!("encrypt media"))?;
            out.write_all(&sealed)?;
            index += 1;
        }
        if total_read != plaintext_len {
            let _ = std::fs::remove_file(&tmp);
            bail!("short read while encrypting media ({total_read} != {plaintext_len})");
        }
        out.into_inner().map_err(|e| anyhow!("write media: {e}"))?.sync_all().ok();
        std::fs::rename(&tmp, &path)?;
        Ok(())
    }

    /// The whole file, decrypted.
    pub fn get(&self, name: &str) -> Result<Option<Vec<u8>>> {
        let Some(mut reader) = self.open(name)? else { return Ok(None) };
        let len = reader.len();
        reader.read_at(0, len as usize).map(Some)
    }

    /// A reader for random access (playback and seeking). A v1 file is
    /// rewritten in the chunked format the first time it is opened.
    pub fn open(&self, name: &str) -> Result<Option<CacheReader>> {
        self.open_file(name, self.path(name)?)
    }

    /// The file a download of `name` is writing into (see `arriving`), with
    /// its path now and once it is finished.
    pub(crate) fn open_part(&self, name: &str) -> Result<Option<(CacheReader, PathBuf, PathBuf)>> {
        let done = self.path(name)?;
        let part = done.with_extension("part");
        if std::fs::metadata(&part).map_or(true, |m| m.len() < HEADER_V2 as u64) {
            return Ok(None); // none, or not a byte of it yet
        }
        Ok(self.open_file(name, part.clone())?.map(|reader| (reader, part, done)))
    }

    fn open_file(&self, name: &str, path: PathBuf) -> Result<Option<CacheReader>> {
        use std::io::Read as _;
        let mut file = match std::fs::File::open(&path) {
            Ok(f) => f,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e).with_context(|| format!("read {}", path.display())),
        };
        let mut magic = [0u8; 4];
        file.read_exact(&mut magic).map_err(|_| anyhow!("not a media cache file"))?;
        if &magic == MAGIC {
            let mut data = Vec::new();
            file.read_to_end(&mut data)?;
            drop(file);
            if data.len() < NONCE_LEN {
                bail!("not a media cache file");
            }
            let (nonce, sealed) = data.split_at(NONCE_LEN);
            let plain = self
                .cipher()?
                .decrypt(&Nonce::try_from(nonce).map_err(|_| anyhow!("bad nonce"))?, sealed)
                .map_err(|_| anyhow!("media cache file failed authentication"))?;
            self.put(name, &plain)?;
            return self.open(name);
        }
        if &magic != MAGIC_V2 {
            bail!("not a media cache file");
        }
        let mut header = [0u8; HEADER_V2];
        header[..4].copy_from_slice(&magic);
        file.read_exact(&mut header[4..]).map_err(|_| anyhow!("truncated media cache file"))?;
        let mut prefix = [0u8; 8];
        prefix.copy_from_slice(&header[4..12]);
        let len = u64::from_le_bytes(header[12..].try_into().expect("8 bytes"));
        Ok(Some(CacheReader { file, cipher: self.cipher()?, header, prefix, len, chunk: None }))
    }
}

fn chunk_nonce(prefix: &[u8; 8], index: usize) -> Nonce<aes_gcm::aead::consts::U12> {
    let mut nonce = [0u8; NONCE_LEN];
    nonce[..8].copy_from_slice(prefix);
    nonce[8..].copy_from_slice(&(index as u32).to_be_bytes());
    Nonce::from(nonce)
}

/// ZF6: writes a download straight into the v2 format, so no plaintext
/// touches the disk. The header (part of every chunk's AAD) carries the
/// plaintext length, so it is declared up front; a download that turns out
/// longer or shorter fails at `commit` (`SizeMismatch`) and the caller
/// stages instead.
///
/// Implements what the SDK's `DownloadWriter` needs: sequential writes,
/// `truncate(0)` + rewind before each attempt, and a rewind after success.
pub struct CacheWriter {
    cipher: Aes256Gcm,
    header: [u8; HEADER_V2],
    prefix: [u8; 8],
    declared: u64,
    tmp: PathBuf,
    path: PathBuf,
    out: Option<std::io::BufWriter<std::fs::File>>,
    pending: Zeroizing<Vec<u8>>,
    index: usize,
    written: u64,
    rewound: bool,
}

/// The download was not the size its message declared.
#[derive(Debug)]
pub struct SizeMismatch;

impl std::fmt::Display for SizeMismatch {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("download size differs from the declared size")
    }
}

impl std::error::Error for SizeMismatch {}

impl CacheWriter {
    fn start(&mut self) -> std::io::Result<()> {
        use std::io::Write as _;
        getrandom::fill(&mut self.prefix).map_err(|e| std::io::Error::other(format!("random nonce: {e}")))?;
        self.header[..4].copy_from_slice(MAGIC_V2);
        self.header[4..12].copy_from_slice(&self.prefix);
        self.header[12..].copy_from_slice(&self.declared.to_le_bytes());
        let mut out = std::io::BufWriter::new(std::fs::File::create(&self.tmp)?);
        out.write_all(&self.header)?;
        self.out = Some(out);
        self.pending.clear();
        self.index = 0;
        self.written = 0;
        self.rewound = false;
        Ok(())
    }

    fn seal(&mut self, len: usize) -> std::io::Result<()> {
        use std::io::Write as _;
        let sealed = self
            .cipher
            .encrypt(
                &chunk_nonce(&self.prefix, self.index),
                aes_gcm::aead::Payload { msg: &self.pending[..len], aad: &self.header },
            )
            .map_err(|_| std::io::Error::other("encrypt media"))?;
        self.out.as_mut().ok_or_else(|| std::io::Error::other("writer closed"))?.write_all(&sealed)?;
        self.pending.drain(..len);
        self.index += 1;
        Ok(())
    }

    /// Plaintext bytes written so far.
    pub fn written(&self) -> u64 {
        self.written
    }

    /// Seals the last chunk and moves the file into place.
    pub fn commit(mut self) -> Result<()> {
        if self.written != self.declared {
            let _ = std::fs::remove_file(&self.tmp);
            return Err(SizeMismatch.into());
        }
        if !self.pending.is_empty() {
            let len = self.pending.len();
            self.seal(len)?;
        }
        let out = self.out.take().ok_or_else(|| anyhow!("writer closed"))?;
        out.into_inner().map_err(|e| anyhow!("write media: {e}"))?.sync_all().ok();
        std::fs::rename(&self.tmp, &self.path)?;
        Ok(())
    }
}

impl Drop for CacheWriter {
    fn drop(&mut self) {
        // Not committed: nothing half-written stays behind.
        if self.out.take().is_some() {
            let _ = std::fs::remove_file(&self.tmp);
        }
    }
}

impl std::io::Write for CacheWriter {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        if self.rewound {
            // Rewinding an empty writer (the SDK's truncate + rewind) is fine;
            // rewriting written chunks is not supported.
            if self.written > 0 {
                return Err(std::io::Error::other("write after rewind without truncate"));
            }
            self.rewound = false;
        }
        self.pending.extend_from_slice(buf);
        self.written += buf.len() as u64;
        while self.pending.len() >= CHUNK {
            self.seal(CHUNK)?;
        }
        Ok(buf.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.out.as_mut().map_or(Ok(()), |out| out.flush())
    }
}

impl std::io::Seek for CacheWriter {
    fn seek(&mut self, pos: std::io::SeekFrom) -> std::io::Result<u64> {
        match pos {
            std::io::SeekFrom::Start(0) => {
                self.rewound = true;
                Ok(0)
            }
            std::io::SeekFrom::Current(0) | std::io::SeekFrom::End(0) => Ok(self.written),
            _ => Err(std::io::Error::other("the encrypting cache writer only rewinds")),
        }
    }
}

impl whatsapp_rust::download::DownloadWriter for CacheWriter {
    fn truncate(&mut self, len: u64) -> std::io::Result<()> {
        if len == 0 {
            // A new attempt: a fresh nonce prefix and an empty file.
            self.start()
        } else if len == self.written {
            Ok(())
        } else {
            Err(std::io::Error::other("the encrypting cache writer only empties"))
        }
    }
}

/// Random-access reads from a chunked cache file; keeps the last chunk
/// decrypted (players read sequentially in small pieces).
pub struct CacheReader {
    file: std::fs::File,
    cipher: Aes256Gcm,
    header: [u8; HEADER_V2],
    prefix: [u8; 8],
    len: u64,
    chunk: Option<(usize, Zeroizing<Vec<u8>>)>,
}

impl CacheReader {
    /// Plaintext length.
    pub fn len(&self) -> u64 {
        self.len
    }

    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// Bytes on disk now (a file still being written grows).
    pub(crate) fn file_len(&self) -> Result<u64> {
        Ok(self.file.metadata()?.len())
    }

    pub(crate) fn load_chunk(&mut self, index: usize) -> Result<&[u8]> {
        use std::io::{Read as _, Seek as _, SeekFrom};
        if self.chunk.as_ref().is_none_or(|(i, _)| *i != index) {
            let start = index as u64 * CHUNK as u64;
            let plain_len = (self.len - start).min(CHUNK as u64) as usize;
            let offset = HEADER_V2 as u64 + index as u64 * (CHUNK + TAG) as u64;
            let mut sealed = vec![0u8; plain_len + TAG];
            self.file.seek(SeekFrom::Start(offset))?;
            self.file.read_exact(&mut sealed).map_err(|_| anyhow!("truncated media cache file"))?;
            let plain = self
                .cipher
                .decrypt(
                    &chunk_nonce(&self.prefix, index),
                    aes_gcm::aead::Payload { msg: &sealed, aad: &self.header },
                )
                .map_err(|_| anyhow!("media cache file failed authentication"))?;
            self.chunk = Some((index, Zeroizing::new(plain)));
        }
        Ok(&self.chunk.as_ref().expect("just loaded").1)
    }

    /// Up to `max` bytes from `offset` (fewer only at the end).
    pub fn read_at(&mut self, offset: u64, max: usize) -> Result<Vec<u8>> {
        let end = (offset.saturating_add(max as u64)).min(self.len);
        let mut out = Vec::with_capacity(end.saturating_sub(offset) as usize);
        let mut pos = offset;
        while pos < end {
            let index = (pos / CHUNK as u64) as usize;
            let within = (pos % CHUNK as u64) as usize;
            let chunk = self.load_chunk(index)?;
            let take = (chunk.len() - within).min((end - pos) as usize);
            out.extend_from_slice(&chunk[within..within + take]);
            pos += take as u64;
        }
        Ok(out)
    }
}

/// A file opened with the system's default app needs a plaintext copy.
/// They live in one folder that is emptied on every start.
pub fn open_dir(data_dir: &Path) -> PathBuf {
    data_dir.join("cache").join("open")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cache_round_trip_is_encrypted_and_authenticated() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([9; 32]));
        let name = "ab12";
        assert!(!cache.contains(name));
        cache.put(name, b"secret photo bytes").unwrap();
        assert!(cache.contains(name));
        let on_disk = std::fs::read(dir.path().join(name)).unwrap();
        assert!(!on_disk.windows(6).any(|w| w == b"secret"), "plaintext on disk");
        assert_eq!(cache.get(name).unwrap().as_deref(), Some(&b"secret photo bytes"[..]));
        // Another account's key cannot read it.
        let other = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([8; 32]));
        assert!(other.get(name).is_err());
        // Names cannot escape the folder.
        assert!(cache.put("../x", b"").is_err());
        assert_eq!(cache.get("cd34").unwrap(), None);
    }

    #[test]
    fn chunked_cache_reads_any_range_and_upgrades_v1() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([3; 32]));
        // Three chunks and a bit, with recognisable bytes.
        let data: Vec<u8> = (0..(CHUNK * 3 + 1000)).map(|i| (i % 251) as u8).collect();
        cache.put("aa", &data).unwrap();
        let mut reader = cache.open("aa").unwrap().unwrap();
        assert_eq!(reader.len(), data.len() as u64);
        // Across a chunk boundary, at the end, and past the end.
        let from = CHUNK as u64 - 10;
        assert_eq!(reader.read_at(from, 30).unwrap(), &data[from as usize..from as usize + 30]);
        assert_eq!(reader.read_at(data.len() as u64 - 5, 100).unwrap(), &data[data.len() - 5..]);
        assert!(reader.read_at(data.len() as u64 + 1, 10).unwrap().is_empty());
        assert_eq!(cache.get("aa").unwrap().unwrap(), data);
        // A flipped bit is caught.
        let path = dir.path().join("aa");
        let mut raw = std::fs::read(&path).unwrap();
        raw[HEADER_V2 + CHUNK + TAG + 5] ^= 1;
        std::fs::write(&path, &raw).unwrap();
        assert!(cache.open("aa").unwrap().unwrap().read_at(CHUNK as u64, 10).is_err());

        // A v1 file still reads, and is rewritten as v2.
        let cipher = cache.cipher().unwrap();
        let nonce = [7u8; NONCE_LEN];
        let sealed = cipher.encrypt(&Nonce::from(nonce), &b"old format"[..]).unwrap();
        let mut v1 = MAGIC.to_vec();
        v1.extend_from_slice(&nonce);
        v1.extend_from_slice(&sealed);
        std::fs::write(dir.path().join("bb"), &v1).unwrap();
        assert_eq!(cache.get("bb").unwrap().as_deref(), Some(&b"old format"[..]));
        assert_eq!(&std::fs::read(dir.path().join("bb")).unwrap()[..4], MAGIC_V2);
    }

    #[test]
    fn meta_reads_image_fields() {
        use whatsapp_rust::waproto::protobuf::Message as _;
        let mut image = wa::message::ImageMessage::default();
        image.width = Some(800);
        image.height = Some(600);
        image.file_sha256 = Some(vec![0xab, 0xcd]);
        image.jpeg_thumbnail = Some(vec![1, 2, 3]);
        let mut m = wa::Message::default();
        m.image_message = image.into();
        let meta = meta(&m.encode_to_vec(), "c", "1").unwrap();
        assert_eq!((meta.kind, meta.width, meta.height), (kind::IMAGE, 800, 600));
        assert_eq!((meta.cache_name.as_str(), meta.thumbnail.len()), ("abcd", 3));
        // No hash: named by chat and id, still hex.
        let mut doc = wa::Message::default();
        let mut d = wa::message::DocumentMessage::default();
        d.file_name = Some("report.pdf".into());
        doc.document_message = d.into();
        let meta = super::meta(&doc.encode_to_vec(), "c", "1").unwrap();
        assert_eq!(meta.file_name, "report.pdf");
        assert!(meta.cache_name.bytes().all(|b| b.is_ascii_hexdigit()));
    }

    #[test]
    fn streaming_put_from_file_and_sweep_protects_active() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([9; 32]));
        let data: Vec<u8> = (0..(CHUNK * 2 + 513)).map(|i| (i % 239) as u8).collect();
        let dlpart = cache.download_temp_path("ab12").unwrap();
        std::fs::write(&dlpart, &data).unwrap();
        // Active download name in keep must protect .dlpart during sweep.
        let keep = std::collections::HashSet::from(["ab12".to_owned()]);
        let (removed, _) = cache.sweep(None, &keep);
        assert_eq!(removed, 0);
        assert!(dlpart.exists());
        cache.put_from_file("ab12", &dlpart).unwrap();
        std::fs::remove_file(&dlpart).unwrap();
        assert_eq!(cache.get("ab12").unwrap().unwrap(), data);
    }

    #[test]
    fn cache_writer_encrypts_straight_into_the_v2_format() {
        use std::io::{Seek as _, Write as _};
        use whatsapp_rust::download::DownloadWriter as _;
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([5; 32]));
        let data: Vec<u8> = (0..(CHUNK * 3 + 77)).map(|i| (i % 251) as u8).collect();
        let mut writer = cache.writer("cafe", data.len() as u64).unwrap();
        // A first attempt that fails half way, then the SDK's reset.
        writer.write_all(&data[..CHUNK + 10]).unwrap();
        writer.truncate(0).unwrap();
        writer.rewind().unwrap();
        for piece in data.chunks(10_000) {
            writer.write_all(piece).unwrap();
        }
        writer.flush().unwrap();
        writer.rewind().unwrap(); // the SDK's rewind after success
        assert!(!dir.path().join("cafe").exists(), "visible only after commit");
        writer.commit().unwrap();
        assert_eq!(cache.get("cafe").unwrap().unwrap(), data);
        assert!(!dir.path().join("cafe.part").exists());
        // The same bytes through put() read back the same.
        cache.put("beef", &data).unwrap();
        assert_eq!(cache.get("beef").unwrap().unwrap(), data);
        // An empty file.
        cache.writer("dd", 0).unwrap().commit().unwrap();
        assert_eq!(cache.get("dd").unwrap().unwrap(), Vec::<u8>::new());
    }

    #[test]
    fn cache_writer_size_mismatch_leaves_nothing() {
        use std::io::Write as _;
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([5; 32]));
        // Shorter than declared: commit refuses.
        let mut writer = cache.writer("aa", 100).unwrap();
        writer.write_all(&[1; 60]).unwrap();
        let error = writer.commit().unwrap_err();
        assert!(error.downcast_ref::<SizeMismatch>().is_some());
        // Longer than declared: commit refuses too.
        let mut writer = cache.writer("bb", 10).unwrap();
        writer.write_all(&[1; CHUNK + 11]).unwrap();
        assert!(writer.commit().unwrap_err().downcast_ref::<SizeMismatch>().is_some());
        // Dropped without commit: removed too.
        let mut writer = cache.writer("cc", 10).unwrap();
        writer.write_all(&[1; 10]).unwrap();
        drop(writer);
        assert!(!cache.contains("aa") && !cache.contains("bb") && !cache.contains("cc"));
        let left: Vec<_> = std::fs::read_dir(dir.path()).unwrap().flatten().collect();
        assert!(left.is_empty(), "no temp files left");
    }

    #[test]
    fn stale_temps_are_swept_and_not_counted() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([4; 32]));
        cache.put("aa11", b"stored").unwrap();
        std::fs::write(dir.path().join("bb22.dlpart"), b"plaintext").unwrap();
        std::fs::write(dir.path().join("cc33.part"), b"sealed").unwrap();
        std::fs::write(dir.path().join("dd44.txt"), b"other").unwrap();
        // Not yet an hour old: kept.
        let now = std::time::SystemTime::now();
        assert_eq!(cache.sweep_stale_temps(TEMP_MAX_AGE, now).0, 0);
        // Temp files count for no category and are not "clearable" either.
        let stats = cache.breakdown(&Default::default(), &Default::default());
        assert_eq!(stats.iter().map(|s| s.files).sum::<u64>(), 2, "aa11 and dd44.txt");
        // Two hours later: both temps go, nothing else.
        let later = now + std::time::Duration::from_secs(7200);
        assert_eq!(cache.sweep_stale_temps(TEMP_MAX_AGE, later).0, 2);
        assert!(cache.contains("aa11"));
        assert!(dir.path().join("dd44.txt").exists());
        assert!(!dir.path().join("bb22.dlpart").exists());
        assert!(!dir.path().join("cc33.part").exists());
        // Opening the cache sweeps by itself (here: nothing is old).
        std::fs::write(dir.path().join("ee55.dlpart"), b"fresh").unwrap();
        let _ = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([4; 32]));
        assert!(dir.path().join("ee55.dlpart").exists());
    }

    #[test]
    fn breakdown_counts_each_file_once_and_marks_protected() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([3; 32]));
        cache.put("aa11", b"photo-bytes").unwrap();
        cache.put("bb22", b"video-bytes-longer").unwrap();
        cache.put("cc33", b"kept-sticker").unwrap();
        cache.put("dd44", b"other-orphan").unwrap();

        let categories = std::collections::HashMap::from([
            ("aa11".to_owned(), StorageCategory::Photos),
            ("bb22".to_owned(), StorageCategory::Videos),
            ("cc33".to_owned(), StorageCategory::Stickers),
        ]);
        let keep = std::collections::HashSet::from(["cc33".to_owned()]);
        let stats = cache.breakdown(&categories, &keep);

        let photos = stats.iter().find(|s| s.category == StorageCategory::Photos).unwrap();
        let stickers = stats.iter().find(|s| s.category == StorageCategory::Stickers).unwrap();
        let other = stats.iter().find(|s| s.category == StorageCategory::Other).unwrap();
        assert_eq!((photos.files, photos.clearable_files), (1, 1));
        assert_eq!((stickers.files, stickers.clearable_files), (1, 0));
        assert_eq!((other.files, other.clearable_files), (1, 1));
        let total_files: u64 = stats.iter().map(|s| s.files).sum();
        assert_eq!(total_files, 4);
    }

    #[test]
    fn sweep_categories_respects_mask_and_keep() {
        let dir = tempfile::tempdir().unwrap();
        let cache = MediaCache::new(dir.path().to_owned(), &StoreKey::from_bytes([4; 32]));
        cache.put("aa11", b"photo").unwrap();
        cache.put("bb22", b"video").unwrap();
        cache.put("cc33", b"kept-photo").unwrap();

        let categories = std::collections::HashMap::from([
            ("aa11".to_owned(), StorageCategory::Photos),
            ("bb22".to_owned(), StorageCategory::Videos),
            ("cc33".to_owned(), StorageCategory::Photos),
        ]);
        let keep = std::collections::HashSet::from(["cc33".to_owned()]);
        let mask = 1u32 << (StorageCategory::Photos as u32);
        let (removed, _) = cache.sweep_categories(None, &keep, &categories, mask);
        assert_eq!(removed, 1);
        assert!(!cache.contains("aa11"));
        assert!(cache.contains("bb22"));
        assert!(cache.contains("cc33"));
    }

    #[test]
    fn set_direct_path_updates_wrapped_media() {
        let mut inner = wa::Message::default();
        inner.document_message = wa::message::DocumentMessage::default().into();
        let mut doc_caption = wa::message::FutureProofMessage::default();
        doc_caption.message = inner.into();
        let mut mid = wa::Message::default();
        mid.document_with_caption_message = doc_caption.into();
        let mut ephemeral = wa::message::FutureProofMessage::default();
        ephemeral.message = mid.into();
        let mut outer = wa::Message::default();
        outer.ephemeral_message = ephemeral.into();

        super::set_direct_path(&mut outer, "/v/t62.7118-24/new_path".into()).unwrap();
        let base = super::downloadable(&outer).unwrap();
        assert_eq!(base.direct_path(), Some("/v/t62.7118-24/new_path"));
    }
}
