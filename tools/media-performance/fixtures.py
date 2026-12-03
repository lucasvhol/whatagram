"""Generate local A/V startup fixtures and their decoded reference waveforms."""

import argparse
import math
import subprocess
import wave
from array import array
from pathlib import Path


RATE = 48000
FPS = 30
SECONDS = 8
# These distinct chirps mark the start and several later A/V sync points.
MARKERS = ((0, 2800, 3800), (0.012, 3900, 2900), (1, 2500, 3600),
           (3, 3800, 2800), (5, 3100, 4200))
LENGTH = 0.008


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def audio(root, ffmpeg):
    speech = root / 'speech.wav'
    script = (
        "$ErrorActionPreference = 'Stop'; Add-Type -AssemblyName System.Speech; "
        "$s = [System.Speech.Synthesis.SpeechSynthesizer]::new(); "
        "$s.SelectVoice('Microsoft David Desktop'); "
        "$s.SetOutputToWaveFile($args[0]); "
        "$s.Speak('Start. This is the beginning of the audio test.'); "
        "$s.Dispose()"
    )
    # Use a script file so Windows PowerShell passes the WAV path as an argument.
    ps1 = root / 'speech.ps1'
    ps1.write_text(script, encoding='ascii')
    run('powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ps1, speech)
    pcm = subprocess.check_output([
        ffmpeg, '-v', 'error', '-i', str(speech), '-ac', '1', '-ar', str(RATE),
        '-f', 's16le', '-'])
    samples = array('h')
    samples.frombytes(pcm)
    first = next(i for i, sample in enumerate(samples) if abs(sample) >= 300)
    samples = samples[first:]
    peak = max(abs(sample) for sample in samples)

    signal = [0.035 * math.cos(math.tau * 211 * i / RATE) for i in range(RATE * SECONDS)]
    for i, sample in enumerate(samples[:len(signal)]):
        signal[i] += 0.24 * sample / peak
    for time, low, high in MARKERS:
        start = round(time * RATE)
        for i in range(round(LENGTH * RATE)):
            t = i / RATE
            phase = math.tau * (low * t + (high - low) * t * t / (2 * LENGTH))
            signal[start + i] += 0.53 * math.cos(phase) * (1 - t / LENGTH) ** 0.5
    with wave.open(str(root / 'source.wav'), 'wb') as output:
        output.setparams((1, 2, RATE, 0, 'NONE', ''))
        output.writeframes(array('h', (round(value * 32767) for value in signal)).tobytes())


def video(root, ffmpeg, width, height, name, codecs):
    path = root / name
    with subprocess.Popen([
        ffmpeg, '-v', 'error', '-y', '-f', 'rawvideo', '-pix_fmt', 'rgb24',
        '-video_size', f'{width}x{height}', '-framerate', str(FPS), '-i', '-',
        '-i', str(root / 'source.wav'), *codecs, '-pix_fmt', 'yuv420p', str(path),
    ], stdin=subprocess.PIPE) as encoder:
        band = height // 12
        cell = width // 10
        for frame in range(SECONDS * FPS):
            # Cyan calibration border, then eight frame-number bits and a sync band.
            cyan = b'\x00\xff\xff' * cell
            bits = [b'\xf0\xf0\xf0' if frame & (1 << bit) else b'\x10\x10\x10'
                    for bit in range(8)]
            row = cyan + b''.join(color * cell for color in bits) + cyan
            sync = b'\xff\x20\xbc' if frame in {0, FPS, 3 * FPS, 5 * FPS} else b'\x22\x66\x28'
            encoder.stdin.write(row * band + sync * width * band
                                + b'\x61\x25\x9b' * width * (height - 2 * band))
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError(f'Encoding failed for {path}')
    run(ffmpeg, '-v', 'error', '-y', '-i', path, '-vn', '-ac', 1, '-ar', RATE,
        '-c:a', 'pcm_s16le', path.with_suffix('.reference.wav'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--ffmpeg', default='ffmpeg')
    args = parser.parse_args()
    root = args.directory.resolve()
    root.mkdir(parents=True, exist_ok=True)
    audio(root, args.ffmpeg)
    video(root, args.ffmpeg, 720, 1280, 'startup-aac.mp4',
          ['-c:v', 'libx264', '-preset', 'fast', '-c:a', 'aac', '-b:a', '192k',
           '-movflags', '+faststart'])
    video(root, args.ffmpeg, 1920, 1080, 'startup-opus.webm',
          ['-c:v', 'libvpx-vp9', '-deadline', 'realtime', '-cpu-used', '8',
           '-c:a', 'libopus', '-b:a', '128k'])


if __name__ == '__main__':
    main()
