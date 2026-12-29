"""Build the app's standard icon: the smiling paper plane.

Outputs, in app/Resources/:
  whatagram.svg            the full-size artwork (generated, for reference)
  whatagram.png            256 px, shown in the README
  whatagram.ico            16 to 256 px: exe, installer, window, taskbar
  tray/whatagram_tray.ico  the same frames, for the tray

Small frames are redrawn instead of scaled down: up to 48 px the face is a
little bolder, and up to 24 px the smile goes and the eyes sit on whole
pixels. The face is white and a thin white outline surrounds the plane, so the
icon stays visible on any background, blue included. The kawaii icon (kawaii/) is original artwork, not built here.

Needs Pillow and resvg-py; a developer tool, not part of the build.
"""

import io
from pathlib import Path

import resvg_py
from PIL import Image

RESOURCES = Path(__file__).resolve().parents[1] / "app" / "Resources"
SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
CANVAS = 256

GRADIENT = (("0", "#1FDC8C"), (".5", "#12AEDD"), ("1", "#1273F5"))
PLANE = "M30 92L222 34L166 206Z"
FOLD = "M48.6 150.7L99.2 193.1L30 188.5Z"
FOLD_SMALL = "M43.9 153.2L97.5 198.1L25.9 190.2Z"

# The face's frame: its center, and the unit vectors along the line of the
# eyes and down from it (the plane's tilt, 17 degrees).
CENTER = (140, 111)
ALONG = (0.957, -0.29)
DOWN = (0.29, 0.957)
TILT = -17

# Eyes on whole pixels, per frame size: left and right corner, then size.
PIXEL_EYES = {
    16: ((6, 6), (10, 5), (2, 3), 0),
    20: ((8, 8), (12, 7), (2, 3), 0),
    24: ((9, 9), (14, 8), (3, 4), 9),  # the last one: corner radius
}


def face(along, down):
    return tuple(
        round(c + a * along + d * down, 1)
        for c, a, d in zip(CENTER, ALONG, DOWN)
    )


def pixel_eyes(size):
    left, right, (width, height), radius = PIXEL_EYES[size]
    unit = CANVAS / size
    return "".join(
        f'<rect x="{x * unit:.3f}" y="{y * unit:.3f}" width="{width * unit:.3f}"'
        f' height="{height * unit:.3f}" rx="{radius}"/>'
        for x, y in (left, right)
    )


def smiling_face(size):
    bolder = 1 if size <= 48 else 0
    eyes = ""
    for side in (-28, 28):
        x, y = face(side, -9)
        eyes += (
            f'<ellipse cx="{x}" cy="{y}" rx="{14 + bolder}" ry="19"'
            f' transform="rotate({TILT} {x} {y})"/>'
        )
    half = 21 + bolder
    (x1, y1), (x2, y2), (x3, y3) = face(-half, 26), face(0, 48), face(half, 26)
    return eyes + (
        f'<path d="M{x1} {y1}Q{x2} {y2} {x3} {y3}" fill="none" stroke="#fff"'
        f' stroke-width="{10 + bolder}" stroke-linecap="round"/>'
    )


def outline_width(size):
    """How much wider than the plane its outline is drawn (both sides).

    About one pixel a side on small frames, 7 units a side on large ones;
    a little less where the plane isn't shrunk, to keep clear of the tray's
    unread dot (seasonal_tests checks that gap).
    """
    if size in PIXEL_EYES:
        return 1.4 * CANVAS / size
    return 1.8 * CANVAS / size if size <= 48 else 14


def plane(size, paint, extra=0.0):
    fold, fold_width = (FOLD_SMALL, 14) if size in PIXEL_EYES else (FOLD, 16)
    return (
        f'<g fill="{paint}" stroke="{paint}" stroke-linejoin="round">'
        f'<path d="{PLANE}" stroke-width="{28 + extra:.1f}"/>'
        f'<path d="{fold}" stroke-width="{fold_width + extra:.1f}"/></g>'
    )


def svg(size):
    small = size in PIXEL_EYES
    stops = "".join(f'<stop offset="{o}" stop-color="{c}"/>' for o, c in GRADIENT)
    extra = outline_width(size)
    # Shrunk to make room for the outline; not the smallest frames, whose
    # eyes would leave the pixel grid (their outline fits as it is).
    scale = 1 if small else CANVAS / (CANVAS + extra)
    shift = CANVAS / 2 * (1 - scale)
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{size}" height="{size}"'
        f' viewBox="0 0 {CANVAS} {CANVAS}"><defs>'
        '<linearGradient id="g" gradientUnits="userSpaceOnUse"'
        f' x1="40" y1="30" x2="216" y2="230">{stops}</linearGradient></defs>'
        f'<g transform="translate({shift:.2f} {shift:.2f}) scale({scale:.4f})">'
        f'{plane(size, "#fff", extra)}{plane(size, "url(#g)")}'
        f'<g fill="#fff">{pixel_eyes(size) if small else smiling_face(size)}</g>'
        '</g></svg>\n'
    )


def render(size):
    data = bytes(resvg_py.svg_to_bytes(svg_string=svg(size)))
    image = Image.open(io.BytesIO(data)).convert("RGBA")
    assert image.size == (size, size)
    return image


def main():
    frames = [render(size) for size in SIZES]
    largest = frames[-1]
    (RESOURCES / "whatagram.svg").write_text(svg(CANVAS), encoding="utf-8", newline="\n")
    largest.save(RESOURCES / "whatagram.png", optimize=True)
    for name in ("whatagram.ico", "tray/whatagram_tray.ico"):
        largest.save(
            RESOURCES / name,
            sizes=[(size, size) for size in SIZES],
            append_images=frames[:-1],
        )


if __name__ == "__main__":
    main()
