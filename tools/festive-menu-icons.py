"""Build the festive main-menu icon packs in app/Resources/icons/seasonal/.

Inputs:
  --upstream DIR  Telegram Android's drawable-xxhdpi PNGs at the pinned
                  revision (see docs/THIRD_PARTY.md), e.g. msg_groups_ny.png.
  --icons DIR     Whatagram's standard menu icons (third_party/Resources/icons/menu).

Outputs, per pack (christmas, valentine, halloween), white glyphs whose alpha
is the mask (as Telegram Android ships them, tinted there with SRC_IN):
  <name>@3x.png   72 px: the upstream file copied byte for byte, or an
                  adapted Whatagram variant drawn at 4x and box-filtered.
  <name>@2x.png   48 px, <name>.png 24 px: box-filtered from the 72 px mask.

Adapted variants keep Whatagram's own action symbol and add the pack's
motif (a snowflake, a heart, a pumpkin) as a corner badge with a cut-out
gap, at the upstream stroke weight (2 dp = 6 px at 72 px).

Needs Pillow; a developer tool, not part of the build.
"""

import argparse
import math
import shutil
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw

SIZE = 72  # 24 dp at xxhdpi, as Whatagram's @3x
SS = 4  # supersampling for drawn shapes
STROKE = 6  # upstream stroke weight at 72 px

# Telegram Android files imported unchanged: Whatagram name -> upstream base.
UPSTREAM = {
    "christmas": {
        "groups": "msg_groups_ny", "contacts": "msg_contacts_ny",
        "calls": "msg_calls_ny", "saved": "msg_saved_ny",
        "settings": "msg_settings_ny", "invite": "msg_invite_ny",
        "help": "msg_help_ny", "secret": "msg_secret_ny",
    },
    "valentine": {
        "groups": "msg_groups_14", "contacts": "msg_contacts_14",
        "calls": "msg_calls_14", "saved": "msg_saved_14",
        "settings": "msg_settings_14",
    },
    "halloween": {
        "groups": "msg_groups_hw", "contacts": "msg_contacts_hw",
        "calls": "msg_calls_hw", "saved": "msg_saved_hw",
        "settings": "msg_settings_hw", "invite": "msg_invite_hw",
        "help": "msg_help_hw",
    },
}

# Whatagram variants: output name -> standard icon (menu/<file>@3x.png).
ADAPTED = {
    "new_chat": "add",
    "new_channel": "channel",
    "join": "links_profile",
    "status": "stories_posted",
    "shortcuts": "shortcut",
    "night": "night_mode",
    "archive": "archive",
}

MOTIF = {"christmas": "snowflake", "valentine": "heart", "halloween": "pumpkin"}

# Badge: centered at the top right, a gap of one stroke around it.
BADGE_CENTER = (56, 16)
BADGE_RADIUS = 13
BADGE_GAP = 5


def standard_mask(path):
    # tdesktop masks: white glyph on black, no alpha.
    return Image.open(path).convert("L")


def big_canvas():
    return Image.new("L", (SIZE * SS, SIZE * SS), 0)


def s(v):
    return v * SS


def draw_snowflake(d, cx, cy, r):
    # Six round-capped arms, msg_settings_ny's shape reduced to what stays
    # legible at 24 px (its side branches merge below 9 px).
    w = round(s(STROKE * 0.7))
    for k in range(3):
        a = math.pi / 2 + k * math.pi / 3
        dx, dy = math.cos(a) * (r - 1.5), math.sin(a) * (r - 1.5)
        d.line([s(cx - dx), s(cy - dy), s(cx + dx), s(cy + dy)], fill=255, width=w)
        for px, py in ((cx - dx, cy - dy), (cx + dx, cy + dy)):
            d.ellipse([s(px) - w / 2, s(py) - w / 2, s(px) + w / 2, s(py) + w / 2], fill=255)


def draw_heart(d, cx, cy, r):
    # Filled, like the hearts in the Valentine pack at badge size.
    pts = []
    for i in range(200):
        t = 2 * math.pi * i / 200
        x = 16 * math.sin(t) ** 3
        y = -(13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t))
        pts.append((s(cx + x * r / 17), s(cy + y * r / 17 + r * 0.1)))
    d.polygon(pts, fill=255)


def draw_pumpkin(d, cx, cy, r):
    # Two lobes, a groove between them and a stem (msg_contacts_hw's pumpkin).
    top, bottom = cy - r * 0.5, cy + r * 0.95
    for lobe in (-1, 1):
        d.ellipse([s(cx + lobe * r * 0.35 - r * 0.68), s(top), s(cx + lobe * r * 0.35 + r * 0.68), s(bottom)], fill=255)
    d.line([s(cx), s(top + 2), s(cx), s(bottom - 2.5)], fill=0, width=round(s(2.2)))
    d.line([s(cx), s(top + 1), s(cx + r * 0.3), s(cy - r * 1.05)], fill=255, width=round(s(STROKE * 0.7)))


DRAW = {"snowflake": draw_snowflake, "heart": draw_heart, "pumpkin": draw_pumpkin}


def adapted(base_path, motif):
    base = standard_mask(base_path).resize((SIZE * SS, SIZE * SS), Image.LANCZOS)
    cx, cy = BADGE_CENTER
    gap = big_canvas()
    ImageDraw.Draw(gap).ellipse(
        [s(cx - BADGE_RADIUS - BADGE_GAP), s(cy - BADGE_RADIUS - BADGE_GAP),
         s(cx + BADGE_RADIUS + BADGE_GAP), s(cy + BADGE_RADIUS + BADGE_GAP)], fill=255)
    glyph = big_canvas()
    DRAW[motif](ImageDraw.Draw(glyph), cx, cy, BADGE_RADIUS)
    mask = ImageChops.lighter(ImageChops.subtract(base, gap), glyph)
    return mask.resize((SIZE, SIZE), Image.BOX)


def white(mask):
    result = Image.new("RGBA", mask.size, (255, 255, 255, 0))
    result.putalpha(mask)
    return result


def write_scales(mask72, folder, name, copy_from=None):
    if copy_from:
        shutil.copyfile(copy_from, folder / f"{name}@3x.png")  # unchanged
    else:
        white(mask72).save(folder / f"{name}@3x.png", optimize=True)
    white(mask72.resize((48, 48), Image.BOX)).save(folder / f"{name}@2x.png", optimize=True)
    white(mask72.resize((24, 24), Image.BOX)).save(folder / f"{name}.png", optimize=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--upstream", required=True, type=Path)
    parser.add_argument("--icons", required=True, type=Path)
    parser.add_argument("--out", type=Path, default=Path(__file__).resolve().parents[1] / "app/Resources/icons/seasonal")
    args = parser.parse_args()
    for pack, files in UPSTREAM.items():
        folder = args.out / pack
        folder.mkdir(parents=True, exist_ok=True)
        for name, upstream in files.items():
            source = args.upstream / f"{upstream}.png"
            mask = Image.open(source).convert("RGBA").getchannel("A")
            assert mask.size == (SIZE, SIZE), source
            write_scales(mask, folder, name, copy_from=source)
        for name, base in ADAPTED.items():
            write_scales(adapted(args.icons / f"{base}@3x.png", MOTIF[pack]), folder, name)


if __name__ == "__main__":
    main()
