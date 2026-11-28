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

const MAGIC: &[u8; 4] = b"TZM1";
const NONCE_LEN: usize = 12;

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
    /// Small embedded JPEG preview (photos, videos, documents).
    pub thumbnail: Vec<u8>,
    /// Voice notes: loudness bars (0..100, usually 64) sent with the note.
    pub waveform: Vec<u8>,
}

/// The downloadable part of a message, if any.
pub fn downloadable(message: &wa::Message) -> Option<&dyn whatsapp_rust::wacore::download::Downloadable> {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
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
    macro_rules! try_field {
        ($($name:ident),*) => {
            $(if let Some(m) = message.$name.as_option_mut() {
                m.direct_path = Some(path);
                return Ok(());
            })*
        };
    }
    try_field!(image_message, video_message, ptv_message, audio_message, document_message, sticker_message);
    bail!("no media to update")
}

fn hex(bytes: &[u8]) -> String {
    use std::fmt::Write;
    let mut s = String::with_capacity(bytes.len() * 2);
    for b in bytes {
        let _ = write!(s, "{b:02x}");
    }
    s
}

fn cache_name(file_sha256: Option<&[u8]>, chat: &str, id: &str) -> String {
    match file_sha256 {
        Some(hash) if !hash.is_empty() => hex(hash),
        _ => hex(&Sha256::digest(format!("{chat}\n{id}").as_bytes())),
    }
}

/// Media facts of a stored message (`raw` is its protobuf).
pub fn meta(raw: &[u8], chat: &str, id: &str) -> Option<MediaMeta> {
    use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
    use whatsapp_rust::waproto::buffa::Message as _;
    let message = wa::Message::decode_from_slice(raw).ok()?;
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
            thumbnail: x.jpeg_thumbnail.clone().unwrap_or_default(),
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

impl MediaCache {
    pub fn new(dir: PathBuf, archive_key: &StoreKey) -> Self {
        let hk = hkdf::Hkdf::<Sha256>::new(None, archive_key.bytes());
        let mut key = Zeroizing::new([0u8; 32]);
        hk.expand(b"telezap media cache v1", &mut *key).expect("32 bytes is a valid HKDF length");
        Self { dir, key }
    }

    fn path(&self, name: &str) -> Result<PathBuf> {
        if name.is_empty() || !name.bytes().all(|b| b.is_ascii_hexdigit()) {
            bail!("bad media cache name");
        }
        Ok(self.dir.join(name))
    }

    pub fn contains(&self, name: &str) -> bool {
        self.path(name).is_ok_and(|p| p.exists())
    }

    pub fn put(&self, name: &str, plaintext: &[u8]) -> Result<()> {
        let path = self.path(name)?;
        std::fs::create_dir_all(&self.dir).with_context(|| format!("create {}", self.dir.display()))?;
        let cipher = Aes256Gcm::new_from_slice(&*self.key).map_err(|_| anyhow!("media key"))?;
        let mut nonce = [0u8; NONCE_LEN];
        getrandom::fill(&mut nonce).map_err(|e| anyhow!("random nonce: {e}"))?;
        let sealed = cipher
            .encrypt(&Nonce::from(nonce), plaintext)
            .map_err(|_| anyhow!("encrypt media"))?;
        let mut out = Vec::with_capacity(MAGIC.len() + NONCE_LEN + sealed.len());
        out.extend_from_slice(MAGIC);
        out.extend_from_slice(&nonce);
        out.extend_from_slice(&sealed);
        // Write then rename: a crash never leaves a truncated file behind.
        let tmp = path.with_extension("part");
        std::fs::write(&tmp, &out).with_context(|| format!("write {}", tmp.display()))?;
        std::fs::rename(&tmp, &path)?;
        Ok(())
    }

    pub fn get(&self, name: &str) -> Result<Option<Vec<u8>>> {
        let path = self.path(name)?;
        let data = match std::fs::read(&path) {
            Ok(d) => d,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(None),
            Err(e) => return Err(e).with_context(|| format!("read {}", path.display())),
        };
        if data.len() < MAGIC.len() + NONCE_LEN || &data[..4] != MAGIC {
            bail!("not a media cache file");
        }
        let cipher = Aes256Gcm::new_from_slice(&*self.key).map_err(|_| anyhow!("media key"))?;
        let (nonce, sealed) = data[4..].split_at(NONCE_LEN);
        let plain = cipher
            .decrypt(&Nonce::try_from(nonce).map_err(|_| anyhow!("bad nonce"))?, sealed)
            .map_err(|_| anyhow!("media cache file failed authentication"))?;
        Ok(Some(plain))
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
    fn meta_reads_image_fields() {
        use whatsapp_rust::waproto::buffa::Message as _;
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
}
