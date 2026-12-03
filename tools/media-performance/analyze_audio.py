"""Align WASAPI loopback packets to the fixture's reference decode at 1x."""

import argparse
import csv
import json
import wave
from pathlib import Path

import numpy as np

from fixtures import LENGTH, MARKERS, RATE


def read_capture(directory):
    rate, channels, bits, tag = map(int, (directory / 'endpoint.txt').read_text().split(','))
    sample_type = {(32, 3): '<f4', (16, 1): '<i2', (32, 1): '<i4'}.get((bits, tag))
    if rate != RATE or sample_type is None:
        raise ValueError('Use a 48 kHz endpoint with float32, PCM16 or PCM32 mix format')
    pcm = np.fromfile(directory / 'endpoint.pcm', dtype=sample_type).reshape(-1, channels)
    with (directory / 'packets.csv').open(newline='') as handle:
        packets = list(csv.DictReader(handle))
    sizes = np.array([int(packet['frames']) for packet in packets])
    ends = sizes.cumsum()
    if len(ends) == 0 or ends[-1] != len(pcm):
        raise ValueError('WASAPI packet metadata and captured PCM disagree')
    mono = pcm.mean(axis=1, dtype=np.float64)
    if tag == 1:
        mono /= 2 ** (bits - 1)
    return mono, packets, ends


def coefficients(signal, template):
    power = np.r_[0., np.cumsum(signal ** 2)]
    energy = power[len(template):] - power[:-len(template)]
    denom = np.linalg.norm(template) * np.sqrt(np.maximum(energy, 0.))
    dots = np.correlate(signal, template, 'valid')
    return np.divide(dots, denom, out=np.zeros_like(dots), where=denom > 0)


def find_marker(capture, reference, sample, start, stop):
    template = reference[sample:sample + round(LENGTH * RATE)]
    region = capture[start:stop]
    scores = coefficients(region, template)
    # Ignore near-silent correlates. Reference and endpoint gain can differ.
    amplitude = np.max(np.abs(region))
    energies = np.convolve(region ** 2, np.ones(len(template)) / len(template), 'valid')
    scores[energies < (amplitude * 0.015) ** 2] = 0
    best = int(np.argmax(scores))
    return start + best, float(scores[best])


def qpc_at(packets, ends, sample):
    index = int(np.searchsorted(ends, sample, side='right'))
    packet = packets[index]
    if int(packet['flags']) & 4:
        return None
    first = ends[index - 1] if index else 0
    return round(int(packet['qpc_100ns']) + (sample - first) * 1e7 / RATE)


def analyze(directory, reference_path):
    capture, packets, ends = read_capture(directory)
    with wave.open(str(reference_path), 'rb') as handle:
        if (handle.getframerate(), handle.getsampwidth(), handle.getnchannels()) != (RATE, 2, 1):
            raise ValueError('Expected 48 kHz mono PCM16 reference decode')
        reference = np.frombuffer(handle.readframes(handle.getnframes()), dtype='<i2').astype(float) / 32768

    anchor = round(MARKERS[2][0] * RATE)
    location, confidence = find_marker(capture, reference, anchor, 0, len(capture))
    if confidence < 0.65:
        raise ValueError(f'Cannot identify the one-second marker (correlation {confidence:.3f})')
    expected_start = location - anchor
    markers = []
    for time, _, _ in MARKERS:
        sample = round(time * RATE)
        expected = expected_start + sample
        start = max(0, expected - RATE // 25)
        stop = min(len(capture), expected + RATE // 25)
        if stop - start < LENGTH * RATE:
            raise ValueError('Capture ends before the expected marker')
        actual, score = find_marker(capture, reference, sample, start, stop)
        markers.append({'source_ms': time * 1000, 'reference_sample': sample,
                        'capture_sample': actual, 'qpc_100ns': qpc_at(packets, ends, actual),
                        'shift_from_one_second_ms': (actual - expected) * 1000 / RATE,
                        'correlation': score})

    # A high score on an 8 ms chirp can survive clipped samples. Examine its
    # individual 1 ms blocks at the alignment of the complete chirp as well.
    first = markers[0]['capture_sample']
    count = RATE // 1000
    prefix = []
    for offset in range(0, round(LENGTH * RATE), count):
        source = reference[offset:offset + count]
        output = capture[first + offset:first + offset + count]
        source_power = np.linalg.norm(source)
        output_power = np.linalg.norm(output)
        prefix.append({'source_ms': offset * 1000 / RATE,
                       'gain': float(np.dot(output, source) / source_power ** 2),
                       'correlation': float(np.dot(output, source) / (source_power * output_power))
                       if output_power else None})
    # Capture discontinuities and silent flags are evidence about WASAPI and
    # must be interpreted together with the waveform and the invocation window.
    return {'markers': markers, 'opening_chirp_1ms_blocks': prefix,
            'maximum_absolute_output': float(np.max(np.abs(capture))),
            'packet_flags': {str(bit): sum(bool(int(p['flags']) & bit) for p in packets)
                             for bit in (1, 2, 4)}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('reference', type=Path)
    args = parser.parse_args()
    print(json.dumps(analyze(args.directory, args.reference), indent=2))


if __name__ == '__main__':
    main()
