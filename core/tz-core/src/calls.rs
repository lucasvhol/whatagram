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

/// Echo and noise cancellation (Settings > Speakers and Camera, on by
/// default).
///
/// Without it, what the other person says comes out of the speakers, goes
/// back into the microphone and returns to them. WebRTC's audio processing
/// (AEC3 echo canceller, noise suppression, high-pass filter, through the
/// pure Rust port `sonora`) removes it while both sides can still talk at
/// once. The speaker callback records what it actually plays into a
/// lock-free ring; the microphone task feeds that to the canceller just
/// before each microphone chunk, so the reference follows the real playout.
static ECHO_SUPPRESSION: AtomicBool = AtomicBool::new(true);

/// The canceller works on 10 ms chunks.
const APM_CHUNK: usize = (WA_RATE / 100) as usize;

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

/// WebRTC audio processing for one call, at the engine's 16 kHz mono.
struct VoiceProcessing {
    apm: sonora::AudioProcessing,
    /// Played audio at 16 kHz, not yet given to the canceller.
    render: Vec<i16>,
    render_pos: f64,
    /// Microphone audio at 16 kHz, not yet a full 10 ms chunk.
    capture: Vec<i16>,
}

impl VoiceProcessing {
    fn new() -> Self {
        use sonora::config::{EchoCanceller, HighPassFilter, NoiseSuppression};
        let config = sonora::Config {
            high_pass_filter: Some(HighPassFilter::default()),
            echo_canceller: Some(EchoCanceller::default()),
            noise_suppression: Some(NoiseSuppression::default()),
            ..Default::default()
        };
        let stream = sonora::StreamConfig::new(WA_RATE, 1);
        Self {
            apm: sonora::AudioProcessing::builder()
                .config(config)
                .capture_config(stream)
                .render_config(stream)
                .build(),
            render: Vec::with_capacity(APM_CHUNK * 8),
            render_pos: 0.,
            capture: Vec::with_capacity(APM_CHUNK * 2),
        }
    }

    /// Played samples at `rate` (the speaker's), as the reference.
    fn push_render(&mut self, played: &[i16], rate: u32) {
        resample_into(played, rate, WA_RATE, &mut self.render_pos, &mut self.render);
        let full = self.render.len() / APM_CHUNK * APM_CHUNK;
        let mut out = [0i16; APM_CHUNK];
        for chunk in self.render[..full].as_chunks::<APM_CHUNK>().0 {
            let _ = self.apm.process_render_i16(chunk, &mut out);
        }
        self.render.drain(..full);
    }

    /// Microphone samples at 16 kHz in, cleaned samples out (whole 10 ms
    /// chunks only; the rest waits for the next call). With cancellation
    /// off the audio passes through untouched.
    fn process_capture(&mut self, mic: &[i16], out: &mut Vec<i16>) {
        self.capture.extend_from_slice(mic);
        let full = self.capture.len() / APM_CHUNK * APM_CHUNK;
        let on = ECHO_SUPPRESSION.load(Ordering::Relaxed);
        for chunk in self.capture[..full].as_chunks::<APM_CHUNK>().0 {
            if !on {
                out.extend_from_slice(chunk);
                continue;
            }
            let mut cleaned = [0i16; APM_CHUNK];
            if self.apm.process_capture_i16(chunk, &mut cleaned).is_ok() {
                out.extend_from_slice(&cleaned);
            } else {
                out.extend_from_slice(chunk);
            }
        }
        self.capture.drain(..full);
    }
}

/// Frames from the microphone, frames to the speaker.
pub type CallAudio = (async_channel::Receiver<Vec<i16>>, async_channel::Sender<Vec<i16>>);

/// The microphone and speaker for one call: frames from the mic, frames to
/// the speaker. Both stop when the call drops its ends.
pub fn spawn_audio(
    runtime: &tokio::runtime::Handle,
) -> Result<CallAudio> {
    let host = cpal::default_host();
    let speaker = call_device(&host, false).ok_or_else(|| anyhow!("no speaker found"))?;
    let (speaker_config, _) = default_config(&speaker, false)?;
    let played_rate = speaker_config.sample_rate;
    // What the speaker played, for the canceller (1 s of slack).
    let (played_prod, played_cons) = HeapRb::<i16>::new(played_rate as usize).split();
    let mic = spawn_mic(runtime, played_cons, played_rate)?;
    let speaker = spawn_speaker(runtime, speaker, played_prod)?;
    Ok((mic, speaker))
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
fn spawn_mic<C>(
    runtime: &tokio::runtime::Handle,
    mut played: C,
    played_rate: u32,
) -> Result<async_channel::Receiver<Vec<i16>>>
where
    C: ringbuf::traits::Consumer<Item = i16> + Send + 'static,
{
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
            let mut played_buf = vec![0i16; played_rate as usize / 4];
            let mut resampled: Vec<i16> = Vec::with_capacity(FRAME_SAMPLES * 2);
            let mut acc: Vec<i16> = Vec::with_capacity(FRAME_SAMPLES * 2);
            let mut pos = 0.0f64;
            let mut voice = VoiceProcessing::new();
            loop {
                if !alive.load(Ordering::Relaxed) || tx.is_closed() {
                    break;
                }
                // The canceller sees what was played before the microphone
                // audio that may carry it.
                loop {
                    let n = played.pop_slice(&mut played_buf);
                    if n == 0 {
                        break;
                    }
                    voice.push_render(&played_buf[..n], played_rate);
                }
                let n = cons.pop_slice(&mut pop_buf);
                if n == 0 {
                    tokio::time::sleep(std::time::Duration::from_millis(5)).await;
                    continue;
                }
                resampled.clear();
                resample_into(&pop_buf[..n], src_rate, WA_RATE, &mut pos, &mut resampled);
                voice.process_capture(&resampled, &mut acc);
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

/// The chosen (or default) speaker, fed with 60 ms frames. Playout stops when the
/// sender is dropped (the call ended).
fn spawn_speaker<P>(
    runtime: &tokio::runtime::Handle,
    device: cpal::Device,
    played: P,
) -> Result<async_channel::Sender<Vec<i16>>>
where
    P: ringbuf::traits::Producer<Item = i16> + Send + 'static,
{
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
        let stream = match build_output_stream(&device, &config, format, channels, cons, played) {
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

fn build_output_stream<C, P>(
    device: &cpal::Device,
    config: &cpal::StreamConfig,
    format: SampleFormat,
    channels: usize,
    mut cons: C,
    mut played: P,
) -> Result<cpal::Stream>
where
    C: ringbuf::traits::Consumer<Item = i16> + Send + 'static,
    P: ringbuf::traits::Producer<Item = i16> + Send + 'static,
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
                            // The echo reference (dropped if the mic task
                            // is not draining it).
                            let _ = played.try_push(s);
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

    /// A speech-like far-end signal: noise shaped by a slow syllable envelope.
    fn far_end(n: usize, seed: &mut u32) -> Vec<i16> {
        (0..n)
            .map(|i| {
                *seed = seed.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                let noise = ((*seed >> 16) as i32 - 32768) as f32 / 32768.;
                let t = i as f32 / WA_RATE as f32;
                let envelope = 0.5 + 0.5 * (t * 2. * std::f32::consts::PI * 3.).sin();
                (noise * envelope * 8000.) as i16
            })
            .collect()
    }

    fn energy(s: &[i16]) -> f64 {
        s.iter().map(|&v| (v as f64) * (v as f64)).sum::<f64>() / s.len().max(1) as f64
    }

    /// Runs `seconds` of the far end through a simulated room (echo = the
    /// played audio 40 ms later at 40 %) plus `near`, returns the input and
    /// output of the last second.
    fn run_room(seconds: usize, near: impl Fn(usize) -> i16) -> (Vec<i16>, Vec<i16>) {
        let mut voice = VoiceProcessing::new();
        let mut seed = 7;
        let total = WA_RATE as usize * seconds;
        let played = far_end(total, &mut seed);
        let delay = WA_RATE as usize * 40 / 1000;
        let mic: Vec<i16> = (0..total)
            .map(|i| {
                let echo = if i >= delay { played[i - delay] as i32 * 2 / 5 } else { 0 };
                (echo + near(i) as i32).clamp(i16::MIN as i32, i16::MAX as i32) as i16
            })
            .collect();
        let mut out = Vec::new();
        for (p, m) in played.chunks(APM_CHUNK).zip(mic.chunks(APM_CHUNK)) {
            voice.push_render(p, WA_RATE);
            voice.process_capture(m, &mut out);
        }
        let last = WA_RATE as usize;
        (mic[total - last..].to_vec(), out[out.len() - last..].to_vec())
    }

    #[test]
    fn echo_is_cancelled_but_the_local_voice_passes() {
        set_echo_suppression(true);
        // Echo only: at least 20 dB quieter once the canceller converged.
        let (input, output) = run_room(6, |_| 0);
        let reduction_db = 10. * (energy(&input) / energy(&output).max(1.)).log10();
        assert!(reduction_db > 20., "echo reduced by only {reduction_db:.1} dB");

        // Talking over the far end (after convergence): the local voice
        // keeps most of its level (within 3 dB).
        let voice = |i: usize| {
            let t = i as f32 / WA_RATE as f32;
            let pi2 = 2. * std::f32::consts::PI;
            ((t * pi2 * 220.).sin() * 3000. + (t * pi2 * 440.).sin() * 2000.) as i16
        };
        let start = WA_RATE as usize * 5;
        let (_, output) = run_room(6, |i| if i >= start { voice(i) } else { 0 });
        let near: Vec<i16> = (start..start + WA_RATE as usize).map(voice).collect();
        let kept_db = 10. * (energy(&output) / energy(&near)).log10();
        assert!(kept_db > -3., "local voice lost {kept_db:.1} dB while the far end talked");

        // Off: the microphone passes untouched.
        set_echo_suppression(false);
        let (input, output) = run_room(1, |_| 0);
        set_echo_suppression(true);
        assert_eq!(input, output);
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

