//! Playing a video while it downloads.
//!
//! The download writes sealed 64 KiB chunks into `<name>.part` (see
//! `media::CacheWriter`); this reads the chunks that are there. The SDK checks
//! a file's MAC only at its end, so until then each chunk is checked against
//! the message's streaming sidecar (one short HMAC per 64 KiB of ciphertext,
//! what WhatsApp's own players use): nothing unchecked reaches a decoder. A
//! message without a sidecar isn't played early.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::path::PathBuf;

use anyhow::{Result, anyhow, bail};
use whatsapp_rust::wacore::download::{DownloadUtils, MediaType};
use whatsapp_rust::wacore::libsignal::crypto::CryptographicMac;
use whatsapp_rust::wacore::upload::MediaEncryptor;
use whatsapp_rust::waproto::whatsapp as wa;

use crate::media::{CHUNK, CacheReader, HEADER_V2, MediaCache, TAG};

const SIDECAR_MAC: usize = 10;
const BLOCK: usize = 16;

/// What checking a video piece by piece takes, from its message.
pub struct StreamKey {
    key: [u8; 32],
    sidecar: Vec<u8>,
}

impl StreamKey {
    /// From the stored protobuf.
    pub fn from_raw(raw: &[u8]) -> Option<Self> {
        use whatsapp_rust::waproto::protobuf::Message as _;
        Self::of(&wa::Message::decode_from_slice(raw).ok()?)
    }

    pub fn of(message: &wa::Message) -> Option<Self> {
        use whatsapp_rust::wacore::proto_helpers::MessageExt as _;
        if crate::privacy::phone_only(message) {
            return None;
        }
        let video = message.get_base_message().video_message.as_option()?;
        let sidecar = video.streaming_sidecar.as_ref()?.to_vec();
        let key = video.media_key.as_ref()?.as_slice().try_into().ok()?;
        (!sidecar.is_empty() && sidecar.len() % SIDECAR_MAC == 0).then_some(Self { key, sidecar })
    }
}

/// Checks chunks against the sidecar, in order: encrypting them again gives
/// back the ciphertext the sender's HMACs were taken over.
struct Checker {
    encryptor: MediaEncryptor,
    mac_key: [u8; 32],
    /// The ciphertext block before the next chunk (first: the IV).
    before: [u8; BLOCK],
    sidecar: Vec<u8>,
    checked: usize,
}

impl Checker {
    fn new(key: StreamKey) -> Result<Self> {
        let (iv, _, mac_key) =
            DownloadUtils::get_media_keys(&key.key, MediaType::Video).map_err(|e| anyhow!("media keys: {e}"))?;
        let encryptor =
            MediaEncryptor::with_key(key.key, MediaType::Video).map_err(|e| anyhow!("media keys: {e}"))?;
        Ok(Self { encryptor, mac_key, before: iv, sidecar: key.sidecar, checked: 0 })
    }

    fn check_next(&mut self, plain: &[u8]) -> Result<()> {
        debug_assert_eq!(plain.len(), CHUNK);
        let at = self.checked * SIDECAR_MAC;
        let expected = self.sidecar.get(at..at + SIDECAR_MAC).ok_or_else(|| anyhow!("the sidecar is too short"))?;
        let mut sealed = Vec::with_capacity(CHUNK);
        self.encryptor.update(plain, &mut sealed);
        let mut mac = CryptographicMac::new("HmacSha256", &self.mac_key).map_err(|e| anyhow!("mac: {e}"))?;
        mac.update(&self.before);
        mac.update(&sealed);
        let full = mac.finalize_sha256_array().map_err(|e| anyhow!("mac: {e}"))?;
        if full[..SIDECAR_MAC] != *expected {
            bail!("a downloaded piece failed its check");
        }
        self.before.copy_from_slice(&sealed[CHUNK - BLOCK..]);
        self.checked += 1;
        Ok(())
    }
}

/// Reads a file that is still being downloaded.
pub struct ArrivingReader {
    reader: CacheReader,
    checker: Checker,
    part: PathBuf,
    done: PathBuf,
    complete: bool,
}

impl ArrivingReader {
    /// The download of `name`, if one is writing now.
    pub fn open(cache: &MediaCache, name: &str, key: StreamKey) -> Result<Option<Self>> {
        let Some((reader, part, done)) = cache.open_part(name)? else { return Ok(None) };
        Ok(Some(Self { reader, checker: Checker::new(key)?, part, done, complete: false }))
    }

    /// Plaintext length of the whole file.
    pub fn len(&self) -> u64 {
        self.reader.len()
    }

    pub fn is_empty(&self) -> bool {
        self.reader.is_empty()
    }

    /// Whether the byte at `offset` can be read. An error: it never will
    /// (the download stopped or began again, or a piece failed its check).
    pub fn ready(&mut self, offset: u64) -> Result<bool> {
        self.chunk_ready((offset / CHUNK as u64) as usize)
    }

    fn chunk_ready(&mut self, index: usize) -> Result<bool> {
        if self.complete || index < self.checker.checked {
            return Ok(true);
        }
        // In this order: the part file becomes the finished one.
        let stopped = !self.part.exists();
        if self.done.exists() {
            // Finished: the whole file passed its MAC.
            self.complete = true;
            return Ok(true);
        } else if stopped {
            bail!("the download stopped");
        }
        let end = |index: usize| (index as u64 + 1) * CHUNK as u64;
        if end(index) > self.reader.len() {
            return Ok(false); // the last, short one: only once complete
        }
        while self.checker.checked <= index {
            let next = self.checker.checked;
            let written = HEADER_V2 as u64 + (next as u64 + 1) * (CHUNK + TAG) as u64;
            if self.reader.file_len()? < written {
                return Ok(false);
            }
            self.checker.check_next(self.reader.load_chunk(next)?)?;
        }
        Ok(true)
    }

    /// Up to `max` bytes from `offset`, which must be `ready`: as many as
    /// can be read without waiting.
    pub fn read_at(&mut self, offset: u64, max: usize) -> Result<Vec<u8>> {
        if offset >= self.len() || max == 0 {
            return Ok(Vec::new());
        }
        let first = (offset / CHUNK as u64) as usize;
        if !self.chunk_ready(first)? {
            bail!("not downloaded yet");
        }
        let last = ((offset + max as u64 - 1).min(self.len() - 1) / CHUNK as u64) as usize;
        let mut end = first;
        while end < last && self.chunk_ready(end + 1)? {
            end += 1;
        }
        let until = (end as u64 + 1) * CHUNK as u64;
        self.reader.read_at(offset, max.min((until - offset) as usize))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::store::StoreKey;
    use std::io::Write as _;

    const KEY: [u8; 32] = [7; 32];

    fn data(len: usize) -> Vec<u8> {
        (0..len).map(|i| (i * 31 % 253) as u8).collect()
    }

    /// The sidecar the SDK makes for an upload of `data`.
    fn sidecar(data: &[u8]) -> Vec<u8> {
        let mut encryptor = MediaEncryptor::with_key_and_sidecar(KEY, MediaType::Video, true).unwrap();
        let mut out = Vec::new();
        encryptor.update(data, &mut out);
        encryptor.finalize(&mut out).unwrap().streaming_sidecar.unwrap()
    }

    fn cache(dir: &std::path::Path) -> MediaCache {
        MediaCache::new(dir.to_owned(), &StoreKey::from_bytes([5; 32]))
    }

    #[test]
    fn pieces_can_be_read_as_they_arrive() {
        let dir = tempfile::tempdir().unwrap();
        let cache = cache(dir.path());
        let data = data(CHUNK * 3 + 77);
        let key = || StreamKey { key: KEY, sidecar: sidecar(&data) };
        assert!(ArrivingReader::open(&cache, "ab", key()).unwrap().is_none(), "nothing downloads");

        let mut writer = cache.writer("ab", data.len() as u64).unwrap();
        writer.write_all(&data[..CHUNK + 100]).unwrap();
        let mut reader = ArrivingReader::open(&cache, "ab", key()).unwrap().unwrap();
        assert_eq!(reader.len(), data.len() as u64);
        assert!(reader.ready(0).unwrap());
        assert!(!reader.ready(CHUNK as u64).unwrap(), "a piece counts once it is whole");
        assert_eq!(reader.read_at(10, CHUNK * 2).unwrap(), data[10..CHUNK], "only what is there");
        assert!(reader.read_at(CHUNK as u64, 1).is_err());

        writer.write_all(&data[CHUNK + 100..]).unwrap();
        assert!(reader.ready(CHUNK as u64 * 2 + 5).unwrap());
        assert_eq!(reader.read_at(100, CHUNK * 2).unwrap(), data[100..CHUNK * 2 + 100]);
        let tail = CHUNK as u64 * 3;
        assert!(!reader.ready(tail).unwrap(), "the end waits for the whole file's check");
        writer.commit().unwrap();
        assert!(reader.ready(tail).unwrap());
        assert_eq!(reader.read_at(tail - 5, 1000).unwrap(), data[CHUNK * 3 - 5..]);
        assert_eq!(reader.read_at(data.len() as u64, 10).unwrap(), Vec::<u8>::new());
    }

    #[test]
    fn a_changed_piece_is_refused() {
        let dir = tempfile::tempdir().unwrap();
        let cache = cache(dir.path());
        let good = data(CHUNK * 3);
        let mut bad = good.clone();
        bad[CHUNK + 9] ^= 1;
        let mut writer = cache.writer("ab", bad.len() as u64).unwrap();
        writer.write_all(&bad).unwrap();
        let key = StreamKey { key: KEY, sidecar: sidecar(&good) };
        let mut reader = ArrivingReader::open(&cache, "ab", key).unwrap().unwrap();
        assert_eq!(reader.read_at(0, 50).unwrap(), good[..50]);
        assert!(reader.ready(CHUNK as u64).is_err());
        assert!(reader.ready(CHUNK as u64 * 2).is_err(), "nor anything after it");
    }

    #[test]
    fn a_stopped_or_restarted_download_ends_the_reading() {
        use whatsapp_rust::download::DownloadWriter as _;
        let dir = tempfile::tempdir().unwrap();
        let cache = cache(dir.path());
        let data = data(CHUNK * 3);
        let key = || StreamKey { key: KEY, sidecar: sidecar(&data) };
        let mut writer = cache.writer("ab", data.len() as u64).unwrap();
        writer.write_all(&data[..CHUNK]).unwrap();
        let mut reader = ArrivingReader::open(&cache, "ab", key()).unwrap().unwrap();
        assert!(reader.ready(0).unwrap());
        writer.truncate(0).unwrap(); // another host: a new nonce prefix
        writer.write_all(&data[..CHUNK * 2]).unwrap();
        assert!(reader.ready(CHUNK as u64).is_err());
        let mut reader = ArrivingReader::open(&cache, "ab", key()).unwrap().unwrap();
        assert!(!reader.ready(CHUNK as u64 * 2).unwrap());
        drop(writer);
        assert!(reader.ready(CHUNK as u64 * 2).is_err(), "the download failed");
    }

    #[test]
    fn only_videos_with_a_sidecar_play_early() {
        let video = |sidecar: Option<Vec<u8>>| {
            let mut video = wa::message::VideoMessage::default();
            video.media_key = Some(KEY.to_vec());
            video.streaming_sidecar = sidecar;
            let mut message = wa::Message::default();
            message.video_message = whatsapp_rust::waproto::protobuf::MessageField::some(video);
            message
        };
        assert!(StreamKey::of(&video(Some(vec![1; 20]))).is_some());
        assert!(StreamKey::of(&video(Some(vec![1; 15]))).is_none());
        assert!(StreamKey::of(&video(None)).is_none());
        assert!(StreamKey::of(&wa::Message::default()).is_none());
    }
}
