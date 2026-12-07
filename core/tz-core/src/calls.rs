//! Calls: the microphone and speaker the VoIP engine talks to.
//!
//! The engine takes and gives 16 kHz mono i16 frames of 960 samples (60 ms).
//! The default devices run at their own rate and channel count, so each side
//! resamples. The realtime device callbacks only touch lock-free rings; the
//! rate conversion runs on the async runtime.
//!
//! Adapted from whatsapp-rust's `examples/voip-cli` (MIT license,
//! Copyright (c) the whatsapp-rust authors).

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};

use anyhow::{Result, anyhow};
use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use cpal::{I24, Sample, SampleFormat, U24};
use ringbuf::HeapRb;
use ringbuf::traits::{Consumer as _, Producer as _, Split as _};

const WA_RATE: u32 = 16_000;
const FRAME_SAMPLES: usize = 960;

/// Echo suppression (Settings > Speakers and Camera, on by default).
///
/// Without it, what the other person says comes out of the speakers, goes
/// back into the microphone and returns to them, and a phone next to the
/// computer brings our own voice back. While the speaker plays speech (and
/// for a short room tail after it), the microphone is turned down, unless
/// the local voice is clearly louder than an echo would be (talking over
/// each other still works). The speaker side publishes its level, the mic
/// side reads it; both are lock-free.
static ECHO_SUPPRESSION: AtomicBool = AtomicBool::new(true);
static PLAYBACK_LEVEL: AtomicU32 = AtomicU32::new(0); // f32 bits, RMS 0..1
static PLAYBACK_AT_MS: AtomicU64 = AtomicU64::new(0);

pub fn set_echo_suppression(on: bool) {
    ECHO_SUPPRESSION.store(on, Ordering::Relaxed);
}

/// The microphone and speaker chosen in Settings: WASAPI endpoint ids (the
/// same strings Qt's QAudioDevice::id() gives), empty for the default.
static CALL_DEVICES: std::sync::Mutex<(String, String)> = std::sync::Mutex::new((String::new(), String::new()));

pub fn set_call_devices(input: &str, output: &str) {
    *CALL_DEVICES.lock().unwrap() = (input.to_owned(), output.to_owned());
}

/// Which of `ids` is the chosen device; None means the system default
/// (nothing chosen, or the chosen one is unplugged).
fn chosen_index(ids: &[String], wanted: &str) -> Option<usize> {
    if wanted.is_empty() {
        return None;
    }
    ids.iter().position(|id| id == wanted)
}

fn call_device(host: &cpal::Host, input: bool) -> Option<cpal::Device> {
    let wanted = {
        let devices = CALL_DEVICES.lock().unwrap();
        if input { devices.0.clone() } else { devices.1.clone() }
    };
    if !wanted.is_empty() {
        let devices: Vec<cpal::Device> = match if input { host.input_devices() } else { host.output_devices() } {
            Ok(list) => list.collect(),
            Err(e) => {
                log::warn!("listing audio devices failed: {e}");
                Vec::new()
            }
        };
        let ids: Vec<String> =
            devices.iter().map(|d| d.id().map(|id| id.id().to_owned()).unwrap_or_default()).collect();
        if let Some(i) = chosen_index(&ids, &wanted) {
            log::info!("call {}: the device chosen in Settings", if input { "microphone" } else { "speaker" });
            return devices.into_iter().nth(i);
        }
        log::warn!("call {}: the chosen device is not available, using the default", if input { "microphone" } else { "speaker" });
    }
    if input { host.default_input_device() } else { host.default_output_device() }
}

fn now_ms() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

fn rms(frame: &[i16]) -> f32 {
    if frame.is_empty() {
        return 0.;
    }
    let sum: f64 = frame.iter().map(|s| { let v = *s as f64 / 32768.; v * v }).sum();
    (sum / frame.len() as f64).sqrt() as f32
}

/// Below this the speaker is considered silent.
const SPEECH_LEVEL: f32 = 0.006;
/// How long after the speaker stops the room still echoes.
const ECHO_TAIL_MS: u64 = 250;
/// A local voice this many times the playback level is talking, not echo.
const DOUBLE_TALK_RATIO: f32 = 2.2;
/// The microphone's gain while it only carries echo.
const SUPPRESSED_GAIN: f32 = 0.08;

/// The gain the next mic frame should end at.
fn echo_gain(mic: &[i16]) -> f32 {
    if !ECHO_SUPPRESSION.load(Ordering::Relaxed) {
        return 1.;
    }
    let playing = f32::from_bits(PLAYBACK_LEVEL.load(Ordering::Relaxed));
    let recent = now_ms().saturating_sub(PLAYBACK_AT_MS.load(Ordering::Relaxed)) <= ECHO_TAIL_MS;
    if !recent || playing < SPEECH_LEVEL {
        return 1.;
    }
    if rms(mic) > playing * DOUBLE_TALK_RATIO {
        1.
    } else {
        SUPPRESSED_GAIN
    }
}

/// Applies a gain ramp from `from` to `to` over the frame (no clicks).
fn apply_gain(frame: &mut [i16], from: f32, to: f32) {
    let n = frame.len().max(1) as f32;
    for (i, s) in frame.iter_mut().enumerate() {
        let g = from + (to - from) * (i as f32 / n);
        *s = (*s as f32 * g).round().clamp(i16::MIN as f32, i16::MAX as f32) as i16;
    }
}

fn publish_playback(frame: &[i16]) {
    let level = rms(frame);
    if level >= SPEECH_LEVEL {
        PLAYBACK_LEVEL.store(level.to_bits(), Ordering::Relaxed);
        PLAYBACK_AT_MS.store(now_ms(), Ordering::Relaxed);
    }
}

/// Linear resampling from `src_rate` to `dst_rate`; `pos` carries the read
/// position across blocks so their edges do not click.
fn resample_into(src: &[i16], src_rate: u32, dst_rate: u32, pos: &mut f64, out: &mut Vec<i16>) {
    if src.is_empty() {
        return;
    }
    let step = src_rate as f64 / dst_rate as f64;
    let mut p = *pos;
    while p < src.len() as f64 {
        let i = p as usize;
        let frac = p - i as f64;
        let a = src[i] as f64;
        let b = if i + 1 < src.len() { src[i + 1] as f64 } else { a };
        out.push((a + (b - a) * frac).round() as i16);
        p += step;
    }
    *pos = p - src.len() as f64;
}

fn default_config(device: &cpal::Device, input: bool) -> Result<(cpal::StreamConfig, SampleFormat)> {
    let supported = if input { device.default_input_config() } else { device.default_output_config() }
        .map_err(|e| anyhow!("default audio config: {e}"))?;
    let format = supported.sample_format();
    Ok((supported.into(), format))
}

/// The chosen (or default) microphone as 60 ms frames. Capture stops when the receiver
/// is dropped (the call ended).
pub fn spawn_mic(runtime: &tokio::runtime::Handle) -> Result<async_channel::Receiver<Vec<i16>>> {
    let host = cpal::default_host();
    let device = call_device(&host, true).ok_or_else(|| anyhow!("no microphone found"))?;
    let (config, format) = default_config(&device, true)?;
    let src_rate = config.sample_rate;
    let channels = config.channels as usize;
    log::info!("call microphone: {src_rate} Hz, {channels} ch, {format:?}");

    let (tx, rx) = async_channel::bounded::<Vec<i16>>(3);
    let ring = HeapRb::<i16>::new(src_rate as usize);
    let (prod, mut cons) = ring.split();
    let alive = Arc::new(AtomicBool::new(true));

    // Ring -> 16 kHz -> 960-sample frames.
    {
        let alive = alive.clone();
        let tx = tx.clone();
        runtime.spawn(async move {
            let mut pop_buf = vec![0i16; (src_rate as usize / 4).max(FRAME_SAMPLES)];
            let mut acc: Vec<i16> = Vec::with_capacity(FRAME_SAMPLES * 2);
            let mut pos = 0.0f64;
            let mut gain = 1.0f32;
            loop {
                if !alive.load(Ordering::Relaxed) || tx.is_closed() {
                    break;
                }
                let n = cons.pop_slice(&mut pop_buf);
                if n == 0 {
                    tokio::time::sleep(std::time::Duration::from_millis(5)).await;
                    continue;
                }
                resample_into(&pop_buf[..n], src_rate, WA_RATE, &mut pos, &mut acc);
                while acc.len() >= FRAME_SAMPLES {
                    let rest = acc.split_off(FRAME_SAMPLES);
                    let mut frame = std::mem::replace(&mut acc, rest);
                    let target = echo_gain(&frame);
                    // Down fast (echo starts at once), back up gently.
                    let next = if target < gain { target } else { (gain + 0.35).min(target) };
                    if gain < 1. || next < 1. {
                        apply_gain(&mut frame, gain, next);
                    }
                    gain = next;
                    // Loss tolerant: a full channel drops the frame.
                    let _ = tx.try_send(frame);
                }
            }
        });
    }

    // The stream is !Send: it lives on its own thread until the call drops
    // the receiver.
    std::thread::spawn(move || {
        match build_input_stream(&device, &config, format, channels, prod) {
            Ok(stream) => {
                if let Err(e) = stream.play() {
                    log::warn!("microphone start failed: {e}");
                } else {
                    while !tx.is_closed() && alive.load(Ordering::Relaxed) {
                        std::thread::park_timeout(std::time::Duration::from_millis(250));
                    }
                }
            }
            Err(e) => log::warn!("microphone open failed: {e}"),
        }
        alive.store(false, Ordering::Relaxed);
    });
    Ok(rx)
}

fn build_input_stream<P>(
    device: &cpal::Device,
    config: &cpal::StreamConfig,
    format: SampleFormat,
    channels: usize,
    mut prod: P,
) -> Result<cpal::Stream>
where
    P: ringbuf::traits::Producer<Item = i16> + Send + 'static,
{
    macro_rules! build {
        ($t:ty) => {{
            device
                .build_input_stream(
                    config.clone(),
                    move |data: &[$t], _| {
                        // Downmix to mono.
                        for frame in data.chunks(channels) {
                            let mut sum = 0i32;
                            for &s in frame {
                                sum += i16::from_sample(s) as i32;
                            }
                            let _ = prod.try_push((sum / channels as i32) as i16);
                        }
                    },
                    |e| log::warn!("microphone stream error: {e}"),
                    None,
                )
                .map_err(|e| anyhow!("open microphone: {e}"))
        }};
    }
    match format {
        SampleFormat::I8 => build!(i8),
        SampleFormat::I16 => build!(i16),
        SampleFormat::I32 => build!(i32),
        SampleFormat::U8 => build!(u8),
        SampleFormat::U16 => build!(u16),
        SampleFormat::U32 => build!(u32),
        SampleFormat::I24 => build!(I24),
        SampleFormat::U24 => build!(U24),
        SampleFormat::F32 => build!(f32),
        SampleFormat::F64 => build!(f64),
        other => Err(anyhow!("unsupported microphone format {other:?}")),
    }
}

/// The chosen (or default) speaker, fed with 60 ms frames. Playout stops when the
/// sender is dropped (the call ended).
pub fn spawn_speaker(runtime: &tokio::runtime::Handle) -> Result<async_channel::Sender<Vec<i16>>> {
    let host = cpal::default_host();
    let device = call_device(&host, false).ok_or_else(|| anyhow!("no speaker found"))?;
    let (config, format) = default_config(&device, false)?;
    let dst_rate = config.sample_rate;
    let channels = config.channels as usize;
    log::info!("call speaker: {dst_rate} Hz, {channels} ch, {format:?}");

    let ring = HeapRb::<i16>::new(dst_rate as usize);
    let (mut prod, cons) = ring.split();
    // WASAPI pulls every ~10 ms and our frames come every 60 ms: start with
    // ~100 ms of silence so the ring never runs dry.
    let _ = prod.push_slice(&vec![0i16; dst_rate as usize / 10]);

    let (tx, rx) = async_channel::bounded::<Vec<i16>>(64);
    let teardown = Arc::new(AtomicBool::new(false));
    {
        let teardown = teardown.clone();
        runtime.spawn(async move {
            let mut resampled: Vec<i16> = Vec::with_capacity(4096);
            let mut pos = 0.0f64;
            while let Ok(frame) = rx.recv().await {
                publish_playback(&frame);
                resampled.clear();
                resample_into(&frame, WA_RATE, dst_rate, &mut pos, &mut resampled);
                let _ = prod.push_slice(&resampled);
            }
            teardown.store(true, Ordering::Relaxed);
        });
    }
    std::thread::spawn(move || {
        let stream = match build_output_stream(&device, &config, format, channels, cons) {
            Ok(s) => s,
            Err(e) => {
                log::warn!("speaker open failed: {e}");
                return;
            }
        };
        if let Err(e) = stream.play() {
            log::warn!("speaker start failed: {e}");
            return;
        }
        while !teardown.load(Ordering::Relaxed) {
            std::thread::park_timeout(std::time::Duration::from_millis(250));
        }
    });
    Ok(tx)
}

fn build_output_stream<C>(
    device: &cpal::Device,
    config: &cpal::StreamConfig,
    format: SampleFormat,
    channels: usize,
    mut cons: C,
) -> Result<cpal::Stream>
where
    C: ringbuf::traits::Consumer<Item = i16> + Send + 'static,
{
    macro_rules! build {
        ($t:ty) => {{
            device
                .build_output_stream(
                    config.clone(),
                    move |data: &mut [$t], _| {
                        for frame in data.chunks_mut(channels) {
                            // Silence when the ring runs dry.
                            let s = cons.try_pop().unwrap_or(0);
                            let v = <$t>::from_sample(s);
                            for out in frame.iter_mut() {
                                *out = v;
                            }
                        }
                    },
                    |e| log::warn!("speaker stream error: {e}"),
                    None,
                )
                .map_err(|e| anyhow!("open speaker: {e}"))
        }};
    }
    match format {
        SampleFormat::I8 => build!(i8),
        SampleFormat::I16 => build!(i16),
        SampleFormat::I32 => build!(i32),
        SampleFormat::U8 => build!(u8),
        SampleFormat::U16 => build!(u16),
        SampleFormat::U32 => build!(u32),
        SampleFormat::I24 => build!(I24),
        SampleFormat::U24 => build!(U24),
        SampleFormat::F32 => build!(f32),
        SampleFormat::F64 => build!(f64),
        other => Err(anyhow!("unsupported speaker format {other:?}")),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_device_chosen_in_settings_is_used_when_present() {
        // Qt's QAudioDevice::id() and cpal's WASAPI id are the same string.
        let ids = vec![
            "{0.0.1.00000000}.{00000000-0000-4000-8000-000000000001}".to_owned(),
            "{0.0.1.00000000}.{00000000-0000-4000-8000-000000000002}".to_owned(),
        ];
        assert_eq!(chosen_index(&ids, &ids[1]), Some(1));
        assert_eq!(chosen_index(&ids, ""), None, "nothing chosen: the default");
        assert_eq!(chosen_index(&ids, "{0.0.1.00000000}.{unplugged}"), None, "unplugged: the default");
    }

    #[test]
    fn echo_is_suppressed_but_talking_over_it_is_not() {
        set_echo_suppression(true);
        let loud = vec![6000i16; FRAME_SAMPLES];
        publish_playback(&loud);
        // The same speech coming back quieter through the mic: suppressed.
        assert_eq!(echo_gain(&vec![2000i16; FRAME_SAMPLES]), SUPPRESSED_GAIN);
        // A local voice well above the playback: passes.
        assert_eq!(echo_gain(&vec![20000i16; FRAME_SAMPLES]), 1.);
        // Off: always passes.
        set_echo_suppression(false);
        assert_eq!(echo_gain(&vec![2000i16; FRAME_SAMPLES]), 1.);
        set_echo_suppression(true);
        // Silence from the speaker: nothing to suppress.
        PLAYBACK_AT_MS.store(0, Ordering::Relaxed);
        assert_eq!(echo_gain(&vec![2000i16; FRAME_SAMPLES]), 1.);
        let mut ramp = vec![1000i16; 10];
        apply_gain(&mut ramp, 1., 0.);
        assert!(ramp[0] == 1000 && ramp[9] < 200);
    }

    #[test]
    fn resampling_keeps_the_rate_across_blocks() {
        let mut pos = 0.0;
        let mut out = Vec::new();
        for _ in 0..10 {
            resample_into(&[100i16; 480], 48_000, 16_000, &mut pos, &mut out);
        }
        // 4800 samples at 48 kHz are 1600 at 16 kHz.
        assert_eq!(out.len(), 1600);
        assert!(out.iter().all(|s| *s == 100));
    }
}
