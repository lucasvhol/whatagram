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
use std::sync::atomic::{AtomicBool, Ordering};

use anyhow::{Result, anyhow};
use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use cpal::{I24, Sample, SampleFormat, U24};
use ringbuf::HeapRb;
use ringbuf::traits::{Consumer as _, Producer as _, Split as _};

const WA_RATE: u32 = 16_000;
const FRAME_SAMPLES: usize = 960;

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

/// The default microphone as 60 ms frames. Capture stops when the receiver
/// is dropped (the call ended).
pub fn spawn_mic(runtime: &tokio::runtime::Handle) -> Result<async_channel::Receiver<Vec<i16>>> {
    let host = cpal::default_host();
    let device = host.default_input_device().ok_or_else(|| anyhow!("no microphone found"))?;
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
                    let frame = std::mem::replace(&mut acc, rest);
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

/// The default speaker, fed with 60 ms frames. Playout stops when the
/// sender is dropped (the call ended).
pub fn spawn_speaker(runtime: &tokio::runtime::Handle) -> Result<async_channel::Sender<Vec<i16>>> {
    let host = cpal::default_host();
    let device = host.default_output_device().ok_or_else(|| anyhow!("no speaker found"))?;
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
