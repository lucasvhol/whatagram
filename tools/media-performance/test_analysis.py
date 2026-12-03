"""Check that analysis distinguishes an intact onset from clipped endpoint samples."""

import math
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
import wave

import numpy as np

from analyze_audio import analyze
from fixtures import LENGTH, MARKERS, RATE


class OpeningAudioTest(unittest.TestCase):
    def test_preserved_and_clipped_opening(self):
        frames = RATE * 6
        t = np.arange(frames) / RATE
        reference = 0.035 * np.cos(math.tau * 211 * t)
        chirp_t = np.arange(round(LENGTH * RATE)) / RATE
        for at, low, high in MARKERS:
            offset = round(at * RATE)
            phase = math.tau * (low * chirp_t + (high - low) * chirp_t ** 2 / (2 * LENGTH))
            reference[offset:offset + len(chirp_t)] += 0.5 * np.cos(phase)

        with TemporaryDirectory() as directory:
            root = Path(directory)
            wav = root / 'reference.wav'
            with wave.open(str(wav), 'wb') as output:
                output.setparams((1, 2, RATE, 0, 'NONE', ''))
                output.writeframes(np.rint(reference * 32767).astype('<i2').tobytes())
            (root / 'endpoint.txt').write_text('48000,2,32,3')
            prefix = RATE // 2
            size = prefix + frames
            packet_frames = RATE // 100
            start_qpc = 100_000_000
            (root / 'packets.csv').write_text('device_frame,qpc_100ns,frames,flags\n' + ''.join(
                f'{at},{start_qpc + at * 10_000_000 // RATE},{packet_frames},0\n'
                for at in range(0, size, packet_frames)))

            for clipped in (False, True):
                with self.subTest(clipped=clipped):
                    audio = np.r_[np.zeros(prefix), reference / 2]
                    if clipped:
                        audio[prefix:prefix + 2 * RATE // 1000] = 0
                    np.repeat(audio.astype('<f4'), 2).tofile(root / 'endpoint.pcm')
                    result = analyze(root, wav)
                    first = result['markers'][0]
                    self.assertEqual(first['capture_sample'], prefix)
                    self.assertEqual(first['qpc_100ns'], start_qpc + 5_000_000)
                    block = result['opening_chirp_1ms_blocks'][0]
                    if clipped:
                        self.assertEqual(block['gain'], 0.)
                        self.assertIsNone(block['correlation'])
                    else:
                        self.assertAlmostEqual(block['gain'], 0.5, places=3)
                        self.assertGreater(block['correlation'], 0.99)


if __name__ == '__main__':
    unittest.main()
