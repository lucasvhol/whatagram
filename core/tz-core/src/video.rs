// SPDX-License-Identifier: GPL-3.0-or-later
//
// Video calls: our camera, encoded to H.264 (OpenH264, constrained
// baseline as WhatsApp's clients send), and the peer's video decoded for
// the UI.
//
// The UI pushes camera frames (RGBA, already scaled down) whenever it has
// them; an encoder thread takes the newest one at a steady 15 fps, which is
// the cadence the engine stamps our access units with. The peer's units are
// decoded on a thread of their own and the newest picture waits for the UI,
// which is told with one event per picture it has not taken yet.

use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use openh264::OpenH264API;
use openh264::decoder::Decoder;
use openh264::encoder::{
    BitRate, Encoder, EncoderConfig, FrameRate, IntraFramePeriod, Level, Profile, RateControlMode,
    UsageType,
};
use openh264::formats::{RgbaSliceU8, YUVBuffer, YUVSource};
use whatsapp_rust::voip::{CallHandle, KeyframeUrgency, VideoFrame};

/// The engine's fixed cadence for sources without capture timestamps.
const FPS: u32 = 15;
const BITRATE_BPS: u32 = 600_000;
/// A keyframe every 3 s, as WhatsApp's clients do.
const KEYFRAME_EVERY: u32 = 3 * FPS;
/// Keep the queues short: in a call a stale picture is worse than none.
const SOURCE_QUEUE: usize = 4;
const SINK_QUEUE: usize = 4;
/// Without a new camera picture for this long, stop sending.
const CAMERA_STALE: Duration = Duration::from_secs(2);

/// Group video calls: pictures decoded at once (WhatsApp shows a grid).
pub const MAX_REMOTE_VIDEOS: usize = 8;

/// A picture: tightly packed RGBA.
#[derive(Clone)]
pub struct Frame {
    pub width: u32,
    pub height: u32,
    /// Quarter turns clockwise to show it upright (peer pictures only).
    pub orientation: u8,
    pub rgba: Vec<u8>,
}

/// Shared between the call, the codec threads and the UI.
#[derive(Default)]
pub struct VideoShared {
    /// The newest camera picture and when it came.
    camera: Mutex<Option<(Arc<Frame>, Instant)>>,
    /// The newest picture of each sender ("" on a 1:1 call), until the UI
    /// takes them.
    remote: Mutex<std::collections::BTreeMap<String, Frame>>,
    /// An event announced `remote` and the UI has not taken it yet.
    remote_announced: AtomicBool,
    /// The next encoded picture is a keyframe.
    keyframe: AtomicBool,
    /// Bumped when the encoders and decoders of a call must stop.
    generation: AtomicU64,
    handle: Mutex<Option<Arc<CallHandle>>>,
}

impl VideoShared {
    /// A camera picture from the UI (ignored while no call sends video).
    pub fn push_camera(&self, frame: Frame) {
        if frame.width < 16 || frame.height < 16 || frame.rgba.len() < (frame.width * frame.height * 4) as usize {
            return;
        }
        *self.camera.lock().unwrap() = Some((Arc::new(frame), Instant::now()));
    }

    /// The newest picture of each sender since the last call, once
    /// (sender "" on a 1:1 call).
    pub fn take_remotes(&self) -> Vec<(String, Frame)> {
        let frames = std::mem::take(&mut *self.remote.lock().unwrap());
        self.remote_announced.store(false, Ordering::Release);
        frames.into_iter().collect()
    }

    /// The engine asked for a keyframe (a new receiver, or loss).
    pub fn request_keyframe(&self) {
        self.keyframe.store(true, Ordering::Release);
    }

    pub fn set_handle(&self, handle: Option<Arc<CallHandle>>) {
        *self.handle.lock().unwrap() = handle;
    }

    /// Our camera went off: what we last sent is forgotten.
    pub fn camera_off(&self) {
        *self.camera.lock().unwrap() = None;
    }

    /// The call ended: stop every codec thread and drop the pictures.
    pub fn reset(&self) {
        self.generation.fetch_add(1, Ordering::AcqRel);
        self.set_handle(None);
        self.camera_off();
        self.remote.lock().unwrap().clear();
        self.remote_announced.store(false, Ordering::Release);
    }

    fn ask_peer_keyframe(&self) {
        if let Some(handle) = self.handle.lock().unwrap().as_ref() {
            handle.request_peer_keyframe(KeyframeUrgency::Coalesced);
        }
    }
}

/// Our outgoing video: H.264 access units, one per item.
pub fn source(shared: &Arc<VideoShared>) -> async_channel::Receiver<Vec<u8>> {
    let (tx, rx) = async_channel::bounded::<Vec<u8>>(SOURCE_QUEUE);
    let shared = shared.clone();
    let generation = shared.generation.load(Ordering::Acquire);
    // A keyframe first: whoever receives starts from it.
    shared.request_keyframe();
    let spawned = std::thread::Builder::new().name("tz-video-enc".into()).spawn(move || {
        let tick = Duration::from_secs_f64(1.0 / FPS as f64);
        let mut next = Instant::now();
        let mut encoder: Option<(Encoder, u32, u32)> = None;
        let mut sent = 0u64;
        loop {
            next += tick;
            let now = Instant::now();
            if next > now {
                std::thread::sleep(next - now);
            } else {
                // Fell behind (a slow encode): don't burst to catch up.
                next = now;
            }
            if tx.is_closed() || shared.generation.load(Ordering::Acquire) != generation {
                break;
            }
            let frame = match shared.camera.lock().unwrap().as_ref() {
                Some((frame, at)) if at.elapsed() < CAMERA_STALE => frame.clone(),
                _ => continue,
            };
            // Even sizes only (4:2:0 halves them).
            let (w, h) = (frame.width & !1, frame.height & !1);
            if encoder.as_ref().is_none_or(|(_, ew, eh)| (*ew, *eh) != (w, h)) {
                match new_encoder() {
                    Ok(e) => encoder = Some((e, w, h)),
                    Err(e) => {
                        log::warn!("video encoder: {e}");
                        break;
                    }
                }
                shared.request_keyframe();
            }
            let Some((enc, _, _)) = encoder.as_mut() else { break };
            let rgba = if (w, h) == (frame.width, frame.height) {
                std::borrow::Cow::Borrowed(&frame.rgba[..])
            } else {
                std::borrow::Cow::Owned(crop_rgba(&frame, w, h))
            };
            let yuv = YUVBuffer::from_rgba8_source(RgbaSliceU8::new(&rgba, (w as usize, h as usize)));
            if shared.keyframe.swap(false, Ordering::AcqRel) {
                enc.force_intra_frame();
            }
            let unit = match enc.encode(&yuv) {
                Ok(bits) => bits.to_vec(),
                Err(e) => {
                    log::warn!("video encode failed: {e}");
                    continue;
                }
            };
            if unit.is_empty() {
                continue; // the rate control skipped it
            }
            match tx.try_send(unit) {
                Ok(()) => sent += 1,
                // Dropped: what follows would not decode without it.
                Err(async_channel::TrySendError::Full(_)) => shared.request_keyframe(),
                Err(async_channel::TrySendError::Closed(_)) => break,
            }
        }
        log::info!("video source ended after {sent} frames");
    });
    if let Err(e) = spawned {
        log::warn!("video encoder thread: {e}");
    }
    rx
}

fn new_encoder() -> Result<Encoder, openh264::Error> {
    let config = EncoderConfig::new()
        .usage_type(UsageType::CameraVideoRealTime)
        .profile(Profile::Baseline)
        .level(Level::Level_3_1)
        .bitrate(BitRate::from_bps(BITRATE_BPS))
        .rate_control_mode(RateControlMode::Bitrate)
        .max_frame_rate(FrameRate::from_hz(FPS as f32))
        .intra_frame_period(IntraFramePeriod::from_num_frames(KEYFRAME_EVERY))
        .skip_frames(true)
        .num_threads(1);
    Encoder::with_api_config(OpenH264API::from_source(), config)
}

fn crop_rgba(frame: &Frame, w: u32, h: u32) -> Vec<u8> {
    let src_stride = frame.width as usize * 4;
    let row = w as usize * 4;
    let mut out = Vec::with_capacity(row * h as usize);
    for y in 0..h as usize {
        out.extend_from_slice(&frame.rgba[y * src_stride..y * src_stride + row]);
    }
    out
}

/// The peers' video (one decoder per sender in a group call): decoded, the
/// newest picture of each kept for the UI;
/// `announce` is called when a picture waits and the UI was not told yet.
pub fn sink(
    shared: &Arc<VideoShared>,
    // LID user -> phone number: senders named as the roster names them.
    lids: std::collections::HashMap<String, String>,
    announce: impl Fn() + Send + 'static,
) -> async_channel::Sender<VideoFrame> {
    let (tx, rx) = async_channel::bounded::<VideoFrame>(SINK_QUEUE);
    let shared = shared.clone();
    let generation = shared.generation.load(Ordering::Acquire);
    let spawned = std::thread::Builder::new().name("tz-video-dec".into()).spawn(move || {
        let mut decoders: std::collections::HashMap<String, Option<Decoder>> = Default::default();
        let mut shown = 0u64;
        while let Ok(unit) = rx.recv_blocking() {
            if shared.generation.load(Ordering::Acquire) != generation {
                break;
            }
            let sender = unit.sender.as_ref().map(|j| {
                j.is_lid().then(|| lids.get(j.user_base())).flatten()
                    .map(|pn| format!("{pn}@s.whatsapp.net"))
                    .unwrap_or_else(|| j.to_non_ad_string())
            }).unwrap_or_default();
            // A group call: at most this many pictures decoded at once.
            if !decoders.contains_key(&sender) && decoders.len() >= MAX_REMOTE_VIDEOS {
                continue;
            }
            let decoder = decoders.entry(sender.clone()).or_default();
            if decoder.is_none() {
                if !unit.keyframe {
                    // Nothing decodes before a keyframe.
                    shared.ask_peer_keyframe();
                    continue;
                }
                match Decoder::new() {
                    Ok(d) => *decoder = Some(d),
                    Err(e) => {
                        log::warn!("video decoder: {e}");
                        break;
                    }
                }
            }
            let Some(dec) = decoder.as_mut() else { break };
            match dec.decode(&unit.data) {
                Ok(Some(yuv)) => {
                    let (w, h) = yuv.dimensions();
                    let mut rgba = vec![0u8; w * h * 4];
                    yuv.write_rgba8(&mut rgba);
                    shared.remote.lock().unwrap().insert(sender, Frame {
                        width: w as u32,
                        height: h as u32,
                        orientation: unit.orientation & 3,
                        rgba,
                    });
                    shown += 1;
                    if !shared.remote_announced.swap(true, Ordering::AcqRel) {
                        announce();
                    }
                }
                Ok(None) => {}
                Err(_) => {
                    // Start again from the next keyframe.
                    *decoder = None;
                    shared.ask_peer_keyframe();
                }
            }
        }
        log::info!("video sink ended after {shown} pictures");
    });
    if let Err(e) = spawned {
        log::warn!("video decoder thread: {e}");
    }
    tx
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn encodes_and_decodes_a_picture() {
        let (w, h) = (64usize, 48usize);
        let mut rgba = vec![0u8; w * h * 4];
        for (i, px) in rgba.chunks_mut(4).enumerate() {
            px.copy_from_slice(&[(i % 255) as u8, 80, 160, 255]);
        }
        let mut enc = new_encoder().unwrap();
        let yuv = YUVBuffer::from_rgba8_source(RgbaSliceU8::new(&rgba, (w, h)));
        enc.force_intra_frame();
        let unit = enc.encode(&yuv).unwrap().to_vec();
        assert!(unit.starts_with(&[0, 0, 0, 1]));
        let mut dec = Decoder::new().unwrap();
        let picture = dec.decode(&unit).unwrap().expect("a picture");
        assert_eq!(picture.dimensions(), (w, h));
    }
}
