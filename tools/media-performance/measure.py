"""Sample native viewer presentation and WASAPI output on the same QPC clock."""

import argparse
import json
from pathlib import Path
import subprocess
import time

import numpy as np
import psutil

from analyze_audio import analyze
from desktop import (USER, ScreenRegion, bounds, bring_forward, click,
                     ensure_foreground, grab, keys, qpc_100ns, windows)


def relative(box, position):
    return tuple(value + box[index % 2] for index, value in enumerate(position))


def frame_number(line):
    points = line[0, (np.arange(10) * 2 + 1) * line.shape[1] // 20, :3]
    edges = points[[0, 9]]
    if not np.all((edges[:, 0] > 142) & (edges[:, 1] > 142) & (edges[:, 2] < 78)):
        return None
    colors = points[1:9].mean(axis=1)
    if np.any((colors > 70) & (colors < 144)):
        return None
    return int(np.dot(colors > 144, 2 ** np.arange(8)))


def measure(args, trial):
    path = args.directory / f'{trial:02}'
    path.mkdir()
    process = psutil.Process(args.pid)
    hwnd = windows(args.pid)[0]
    bring_forward(hwnd)
    box = bounds(hwnd)
    origin = tuple(args.screen_origin) if args.screen_origin else box[:2]
    print(f'{trial} window {box}, desktop origin {origin}', flush=True)
    source_x, source_y = relative(box, args.click)
    video_x, video_y, video_width = args.video
    video = relative(origin, (video_x, video_y, video_x + video_width, video_y + 1))
    xx, yy = args.indicator
    indicator = relative(origin, (xx, yy, xx + 12, yy + 12))
    audio = subprocess.Popen([str(args.loopback), str(path), '7'],
                             creationflags=subprocess.CREATE_NO_WINDOW)
    try:
        deadline = time.monotonic() + 2
        while not (path / 'ready').exists():
            if audio.poll() is not None or time.monotonic() > deadline:
                raise RuntimeError('Loopback capture did not become ready')
            time.sleep(0.01)
        with ScreenRegion(video) as visual, ScreenRegion(indicator) as background:
            initial = background.sample()[:, :, :3].astype(float).copy()
            old_cpu = process.cpu_times()
            old_tick = qpc_100ns()
            ensure_foreground(args.pid)
            clicked = click(source_x, source_y)
            last = None
            frames = []
            loop = []
            popup = None
            changed = None
            popup_started = None
            popup_samples = []
            popup_area = None
            before = set(windows(args.pid, (70, 40)))
            try:
                while (qpc_100ns() - clicked) / 1e7 < 5.7:
                    if changed is None:
                        delta = np.abs(initial - background.sample()[:, :, :3]).mean()
                        if delta > 9:
                            changed = qpc_100ns()
                    frame = frame_number(visual.sample())
                    now = qpc_100ns()
                    loop.append(now)
                    if frame is not None and frame != last:
                        frames.append((frame, now))
                        last = frame
                    if args.popup and not popup and now - clicked > 15_000_000:
                        ensure_foreground(args.pid)
                        px, py = relative(origin, args.popup)
                        popup = click(px, py, args.context_menu)
                    if popup and (now - popup) < 5_000_000:
                        if popup_area is None:
                            candidates = [w for w in windows(args.pid, (70, 40))
                                          if w not in before and w != USER.GetForegroundWindow()]
                            # Qt popups may be foreground. Accept the new small window in that case.
                            if not candidates:
                                candidates = [w for w in windows(args.pid, (70, 40))
                                              if w not in before and bounds(w)[2] - bounds(w)[0] < 500]
                            if candidates:
                                x, y, right, bottom = bounds(candidates[0])
                                if right - x < 500 and bottom - y < 650:
                                    popup_area = ScreenRegion((x + 16, y + 16, right - 16, bottom - 16))
                                    popup_started = qpc_100ns()
                        if popup_area is not None:
                            pixels = popup_area.sample()[::2, ::2, :3]
                            signature = hash(pixels.tobytes())
                            if not popup_samples or signature != popup_samples[-1][1]:
                                popup_samples.append((qpc_100ns(), signature))
                    time.sleep(0.003)
                if args.screenshot:
                    grab(bounds(USER.GetForegroundWindow())).save(path / 'visible.png')
            finally:
                if popup_area is not None:
                    popup_area.close()
            end_cpu = process.cpu_times()
            duration = (qpc_100ns() - old_tick) / 1e7
            memory = process.memory_info()
        code = audio.wait(timeout=4)
        if code:
            raise RuntimeError(f'WASAPI capture exited {code}')
    finally:
        if audio.poll() is None:
            audio.terminate()
            audio.wait(timeout=4)

    raw = {'click_qpc_100ns': clicked, 'viewer_qpc_100ns': changed, 'frames': frames,
           'sample_qpc_100ns': loop, 'popup_click_qpc_100ns': popup,
           'popup_window_qpc_100ns': popup_started,
           'popup_changes_qpc_100ns': [timestamp for timestamp, _ in popup_samples],
           'process_cpu_ms': 1000 * (end_cpu.user + end_cpu.system - old_cpu.user - old_cpu.system),
           'sample_duration_s': duration, 'private_bytes': getattr(memory, 'private', None),
           'working_set_bytes': memory.rss, 'handles': process.num_handles()}
    try:
        raw['audio'] = analyze(path, args.reference)
    except ValueError as error:
        raw['audio_error'] = str(error)
    (path / 'result.json').write_text(json.dumps(raw, indent=2), encoding='utf-8')
    first_audio = raw.get('audio', {}).get('markers', [{}])[0].get('qpc_100ns')
    print({'viewer_ms': (changed - clicked) / 1e4 if changed else None,
           'frame_ms': (frames[0][1] - clicked) / 1e4 if frames else None,
           'frame': frames[0][0] if frames else None,
           'audio_ms': (first_audio - clicked) / 1e4 if first_audio else None,
           'audio_error': raw.get('audio_error'),
           'popup_window_ms': (popup_started - popup) / 1e4 if popup_started else None}, flush=True)
    ensure_foreground(args.pid)
    if args.popup:
        keys(0x1B)
        time.sleep(0.3)
    keys(0x1B)
    time.sleep(0.5)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pid', type=int)
    parser.add_argument('directory', type=Path)
    parser.add_argument('reference', type=Path)
    parser.add_argument('--loopback', type=Path, required=True)
    parser.add_argument('--click', type=int, nargs=2, required=True, help='Window-relative video click')
    parser.add_argument('--screen-origin', type=int, nargs=2, help='Override the viewer coordinate origin')
    parser.add_argument('--video', type=int, nargs=3, required=True, help='Video marker x, y, width')
    parser.add_argument('--indicator', type=int, nargs=2, required=True, help='Viewer background sample x, y')
    parser.add_argument('--popup', type=int, nargs=2, help='Playback-speed button or context click x, y')
    parser.add_argument('--context-menu', action='store_true')
    parser.add_argument('--screenshot', action='store_true')
    parser.add_argument('--repeats', type=int, default=3)
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)
    for trial in range(args.repeats):
        measure(args, trial + 1)


if __name__ == '__main__':
    main()
