"""Build the app's standard icon: the smiling paper plane.

Outputs, in app/Resources/:
  whatagram.svg            the full-size artwork (generated, for reference)
  whatagram.png            256 px, shown in the README
  whatagram.ico            16 to 256 px: exe, installer, window, taskbar
  tray/whatagram_tray.ico  the same, a little higher, for the tray and its dot

The plane fills the whole width of every frame, so the icon is as large as the
taskbar and the tray allow. Small frames are redrawn instead of scaled down:
up to 48 px the face is bolder, and up to 20 px the smile goes and the eyes sit
on whole pixels. The face is white and a thin white outline (one pixel on
small frames) surrounds the plane, so the icon stays visible on any
background, blue included. The kawaii icon (kawaii/) is original artwork, not
built here.

Needs Pillow and resvg-py; a developer tool, not part of the build.
"""

import io
from pathlib import Path

import resvg_py
from PIL import Image

RESOURCES = Path(__file__).resolve().parents[1] / "app" / "Resources"
# What Windows asks for from 100% to 300%: 16 px and up in the tray, 24 px and
# up in the taskbar. An exact frame is shown as it is; others get blurred.
SIZES = (16, 20, 24, 28, 30, 32, 36, 40, 42, 48, 60, 64, 72, 96, 128, 256)
CANVAS = 256

GRADIENT = (("0", "#1FDC8C"), (".5", "#12AEDD"), ("1", "#1273F5"))
PLANE = "M30 92L222 34L166 206Z"
# Its bounds with the 28 units wide stroke that rounds it.
LEFT, TOP, WIDTH, HEIGHT = 16, 20, 220, 200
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
    16: ((6, 6), (10, 5), (2, 3)),
    20: ((7, 7), (12, 6), (3, 4)),
}


def face(along, down):
    return tuple(
        round(c + a * along + d * down, 1)
        for c, a, d in zip(CENTER, ALONG, DOWN)
    )


def pixel_eyes(size, tray):
    left, right, (width, height) = PIXEL_EYES[size]
    up = 1 if tray else 0
    return "".join(
        f'<rect x="{x}" y="{y - up}" width="{width}" height="{height}"/>'
        for x, y in (left, right)
    )


def smiling_face(size):
    bold = size <= 48
    eye, half, smile = ((17, 22), 24, 15) if bold else ((14, 19), 21, 10)
    rise, corner, depth = (-11, 27, 52) if bold else (-9, 26, 48)
    side = 30 if bold else 28
    eyes = ""
    for along in (-side, side):
        x, y = face(along, rise)
        eyes += (
            f'<ellipse cx="{x}" cy="{y}" rx="{eye[0]}" ry="{eye[1]}"'
            f' transform="rotate({TILT} {x} {y})"/>'
        )
    (x1, y1), (x2, y2), (x3, y3) = face(-half, corner), face(0, depth), face(half, corner)
    return eyes + (
        f'<path d="M{x1} {y1}Q{x2} {y2} {x3} {y3}" fill="none" stroke="#fff"'
        f' stroke-width="{smile}" stroke-linecap="round"/>'
    )


def outline_width(size):
    """The outline's width in pixels, on each side of the plane."""
    return max(1, size / 32)


def plane(size, paint, extra=0.0):
    fold, fold_width = (FOLD_SMALL, 14) if size <= 24 else (FOLD, 16)
    return (
        f'<g fill="{paint}" stroke="{paint}" stroke-linejoin="round">'
        f'<path d="{PLANE}" stroke-width="{28 + extra:.1f}"/>'
        f'<path d="{fold}" stroke-width="{fold_width + extra:.1f}"/></g>'
    )


def svg(size, tray=False):
    stops = "".join(f'<stop offset="{o}" stop-color="{c}"/>' for o, c in GRADIENT)
    outline = outline_width(size)
    # The outline reaches both sides of the frame. Top to bottom the plane is
    # centered, but in the tray it sits at the top: more room for its dot.
    scale = (size - 2 * outline) / WIDTH
    x = outline - LEFT * scale
    y = (outline if tray else (size - HEIGHT * scale) / 2) - TOP * scale
    extra = 2 * outline / scale
    pixels = size in PIXEL_EYES
    eyes = f'<g fill="#fff">{pixel_eyes(size, tray)}</g>' if pixels else ""
    smile = "" if pixels else f'<g fill="#fff">{smiling_face(size)}</g>'
    return (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{size}" height="{size}"'
        f' viewBox="0 0 {size} {size}"><defs>'
        '<linearGradient id="g" gradientUnits="userSpaceOnUse"'
        f' x1="40" y1="30" x2="216" y2="230">{stops}</linearGradient></defs>'
        f'<g transform="translate({x:.3f} {y:.3f}) scale({scale:.5f})">'
        f'{plane(size, "#fff", extra)}{plane(size, "url(#g)")}{smile}</g>'
        f'{eyes}</svg>\n'
    )


def render(size, tray=False):
    data = bytes(resvg_py.svg_to_bytes(svg_string=svg(size, tray)))
    image = Image.open(io.BytesIO(data)).convert("RGBA")
    assert image.size == (size, size)
    return image


def main():
    frames = [render(size) for size in SIZES]
    largest = frames[-1]
    (RESOURCES / "whatagram.svg").write_text(svg(CANVAS), encoding="utf-8", newline="\n")
    largest.save(RESOURCES / "whatagram.png", optimize=True)
    tray = [render(size, tray=True) for size in SIZES]
    for name, images in (("whatagram.ico", frames), ("tray/whatagram_tray.ico", tray)):
        images[-1].save(
            RESOURCES / name,
            sizes=[(size, size) for size in SIZES],
            append_images=images[:-1],
        )


if __name__ == "__main__":
    main()
