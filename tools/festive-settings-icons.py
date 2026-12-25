# SPDX-License-Identifier: GPL-3.0-or-later
"""Draws Whatagram's own festive icons into app/Resources/icons/seasonal/.

- settings_<section>, for the Settings column, in all five packs.
- The side menu's New Year and birthday packs (Telegram Android has none;
  tools/festive-menu-icons.py makes the other three).

White glyphs whose alpha is the mask, at 72, 48 and 24 px, with strokes near
the weight of the menu packs. Needs Pillow and resvg-py; a developer tool,
not part of the build.
"""
import argparse, io, math
from pathlib import Path

import resvg_py
from PIL import Image, ImageChops
W = 5.4
_n = [0]; _defs = []
def S(d, w=W, extra=''): return f'<path d="{d}" fill="none" stroke="#fff" stroke-width="{w}" stroke-linecap="round" stroke-linejoin="round" {extra}/>'
def F(d, w=0): return f'<path d="{d}" fill="#fff"' + (f' stroke="#fff" stroke-width="{w}" stroke-linejoin="round"' if w else '') + '/>'
def C(x, y, r): return f'<circle cx="{x}" cy="{y}" r="{r}" fill="#fff"/>'
def O(x, y, r, w=W): return f'<circle cx="{x}" cy="{y}" r="{r}" fill="none" stroke="#fff" stroke-width="{w}"/>'
def E(x, y, rx, ry): return f'<ellipse cx="{x}" cy="{y}" rx="{rx}" ry="{ry}" fill="#fff"/>'
def R(x, y, w, h, r, sw=W): return f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{r}" fill="none" stroke="#fff" stroke-width="{sw}"/>'
def T(s, x, y, k=1, a=0): return f'<g transform="translate({x} {y}) rotate({a}) scale({k})">{s}</g>'
def cut(a, hole):
    _n[0] += 1; i = f'm{_n[0]}'
    _defs.append(f'<mask id="{i}" maskUnits="userSpaceOnUse" x="-100" y="-100" width="300" height="300"><rect x="-100" y="-100" width="300" height="300" fill="#fff"/>{hole.replace("#fff", "#000")}</mask>')
    return f'<g mask="url(#{i})">{a}</g>'

# ---- motifs, centered at 0,0 with radius 1 unless said otherwise
def flake(x, y, r, w=None, branches=None):
    w = w or max(3.0, r * .27); out = ''
    for k in range(6):
        a = math.pi / 2 + k * math.pi / 3; c, s = math.cos(a), math.sin(a); e = r - w / 2
        out += S(f'M{x} {y}L{x + c * e:.2f} {y + s * e:.2f}', w)
        if branches if branches is not None else r >= 12:
            b = r * .52; q = r * .30
            for t in (-1, 1):
                aa = a + t * math.pi / 3.2
                out += S(f'M{x + c * b:.2f} {y + s * b:.2f}l{math.cos(aa) * q:.2f} {math.sin(aa) * q:.2f}', w * .85)
    return out
def heart(x, y, r): return T(F('M0 .92C-.35 .62-1 .22-1-.3C-1-.68-.74-.9-.48-.9C-.24-.9-.08-.76 0-.56C.08-.76.24-.9.48-.9C.74-.9 1-.68 1-.3C1 .22.35 .62 0 .92Z'), x, y, r)
def sparkle(x, y, r): return T(F('M0-1C.12-.3.3-.12 1 0C.3.12.12.3 0 1C-.12.3-.3.12-1 0C-.3-.12-.12-.3 0-1Z', .1), x, y, r)
def star(x, y, r):
    p = [(math.cos(-math.pi / 2 + i * math.pi / 5) * (1 if i % 2 == 0 else .5), math.sin(-math.pi / 2 + i * math.pi / 5) * (1 if i % 2 == 0 else .5)) for i in range(10)]
    return T(F('M' + 'L'.join(f'{a * .88:.3f} {b * .88:.3f}' for a, b in p) + 'Z', .22), x, y, r)
def pumpkin(x, y, r, groove=True):
    # Wide, with three lobes: a narrow one with two reads as an apple.
    body = E(-.56, .2, .46, .6) + E(.56, .2, .46, .6) + E(0, .18, .56, .68)
    if groove: body = cut(body, S('M-.36-.22C-.5 .05-.5 .38-.36 .64', .13) + S('M.36-.22C.5 .05.5 .38.36 .64', .13))
    return T(body + S('M0-.5V-.78H.2', .26), x, y, r)
def balloon(x, y, r): return T(E(0, -.18, .78, .82) + F('M0 .55L.26 .95H-.26Z', .12), x, y, r)
def flame(x, y, r): return T(F('M.05-1C.15-.5.7-.2.7.32C.7.74.38 1 0 1C-.38 1-.7.74-.7.32C-.7 0-.42-.12-.32-.42C-.1-.3-.02-.6.05-1Z', .1), x, y, r)
def bat(x, y, r):
    h = 'M0-.2L.13-.48L.22-.2C.42-.5.75-.52 1-.36C.86-.2.8-.02.82.2C.66.06.5.1.42.28C.28.16.1.2 0 .5'
    m = 'C-.1.2-.28.16-.42.28C-.5.1-.66.06-.82.2C-.8-.02-.86-.2-1-.36C-.75-.52-.42-.5-.22-.2L-.13-.48Z'
    return T(F(h + m, .08), x, y, r)
def cupcake(x, y, k): return T(F('M-10.5-1.5C-12.5-7-7-10.5-4.2-9.4C-3-12.6 3-12.6 4.2-9.4C7-10.5 12.5-7 10.5-1.5Z', 1.6) + C(0, -14.6, 2.7) + F('M-8.6 3.2H8.6L6.4 13H-6.4Z', 2), x, y, k)
def scallop(x, y, r, depth, bumps):
    p = [(x + (r + depth * math.cos(bumps * a)) * math.cos(a), y + (r + depth * math.cos(bumps * a)) * math.sin(a)) for a in [2 * math.pi * k / 180 for k in range(180)]]
    return 'M' + 'L'.join(f'{a:.2f} {b:.2f}' for a, b in p) + 'Z'
def candle(x, y, r): return T(F('M-.24-.02H.24V.95H-.24Z', .16) + '', x, y, r) + flame(x, y - r * .62, r * .42)

# ---- the plain symbols, with a place for a motif
def bubble(inside): return S('M36 9.5C52 9.5 63 19.8 63 33.6C63 47.4 52 57.6 36 57.6C32.2 57.6 28.6 57 25.4 55.9C21.6 59.8 16 62.6 10.6 62.2C13.6 58.6 15.2 55 15 50.4C11.2 46 9 40.2 9 33.6C9 19.8 20 9.5 36 9.5Z') + inside
def ring(inside):
    out = S('M36 9A27 27 0 0 0 36 63')
    for a in (-66, -22, 22, 66):
        b, c = math.radians(a - 8), math.radians(a + 8)
        out += S(f'M{36 + 27 * math.cos(b):.2f} {36 + 27 * math.sin(b):.2f}A27 27 0 0 1 {36 + 27 * math.cos(c):.2f} {36 + 27 * math.sin(c):.2f}')
    return out + inside
def lock(inside): return R(12, 29, 48, 35, 9) + S('M23.5 29V20.5A12.5 12.5 0 0 1 48.5 20.5V29') + inside
def battery(inside): return R(7, 17, 49, 38, 9) + S('M64.5 31V41') + inside
def devices(inside): return S('M15 52V22.5A6.5 6.5 0 0 1 21.5 16H57') + S('M7 55H39') + R(47, 27, 17.5, 29, 5) + inside
def rows(bullet): return ''.join(bullet(13, y) + S(f'M29 {y}H62') for y in (16, 36, 56))
def sliders(knob):
    out = ''
    for x, y in ((46, 16), (24, 36), (46, 56)):
        out += cut(S(f'M10 {y}H62'), C(x, y, 13)) + knob(x, y)
    return out
def badge(base, motif): return cut(base, C(56, 16, 18)) + motif
def keyboard(): return R(8, 14, 56, 45, 10) + ''.join(C(x, y, 3) for y in (28, 38) for x in (21, 31, 41, 51)) + S('M24 48.5H48', 4.6)
def bell(): return S('M36 12C25 12 19 20 19 30C19 40 16.5 43 12.6 47.6C10.8 49.8 12 53 15 53H57C60 53 61.2 49.8 59.4 47.6C55.5 43 53 40 53 30C53 20 47 12 36 12Z')
def clapper(): return F('M28.5 58.5H43.5C42.6 62.6 39.8 65 36 65C32.2 65 29.4 62.6 28.5 58.5Z')
def pencil(): return S('M44.6 14.6L57.4 27.4C59 29 59 31.6 57.4 33.2L30.6 60H12V41.4L38.8 14.6C40.4 13 43 13 44.6 14.6Z') + S('M35.5 20.5L51.5 36.5', 4.6)
def info(y=0): return C(36, 24.5 + y, 3.7) + S(f'M36 {35 + y}V{49 + y}')

SECTIONS = 'appearance chats writing status chat_list notifications privacy data devices battery advanced shortcuts about'.split()
def christmas():
    fl = lambda x, y: flake(x, y, 7.6, 3.2)
    bauble = lambda x, y: C(x, y + 1.2, 7.4) + S(f'M{x} {y - 6}V{y - 8}', 5)
    cane = 'M25 62V27A12.5 12.5 0 0 1 50 27V31'
    stripes = ''.join(S(a, 4.4) for a in ('M18 53L32 46', 'M18 39L32 32', 'M20 21L32 25', 'M33 10L37 22', 'M50 12L43 23'))
    hat = S('M20.5 23C22 12.5 31 6 41 7.2C49.5 8.2 54.5 13 56.8 20.5') + S('M17.5 27.5C27 23.5 39 22.6 50.5 25', 7.6) + C(58.6, 26.6, 4.8)
    return dict(
        appearance=O(36, 42, 21.5) + S('M29.5 19.5V15.5H42.5V19.5') + S('M36 15V13A4 4 0 1 1 40 9', 4.2) + S('M15.5 40L23 45.5L29.5 39.5L36 45.5L42.5 39.5L49 45.5L56.5 40', 4.6),
        chats=bubble(flake(36, 33.6, 14.5, 3.8)),
        writing=cut(S(cane, 18.4), S(cane, 8.6)) + stripes,
        status=ring(flake(36, 36, 15, 3.9)),
        chat_list=rows(fl),
        notifications=S('M36 17C26 17 20 24 20 33C20 42 17.5 44.5 13.8 48.8C12 51 13.2 54 16 54H56C58.8 54 60 51 58.2 48.8C54.5 44.5 52 42 52 33C52 24 46 17 36 17Z') + F('M29 59.5H43C42.2 63.2 39.6 65.5 36 65.5C32.4 65.5 29.8 63.2 29 59.5Z') + S('M36 14.5C31 7 22 5 20.6 9.6C19.4 14 27 16.4 36 14.5C45 16.4 52.6 14 51.4 9.6C50 5 41 7 36 14.5Z', 4.6),
        privacy=lock(flake(36, 46.5, 11, 3.4, False)),
        data=R(12, 33, 48, 31, 6) + R(8, 20.5, 56, 13, 4.5) + S('M36 21V63') + S('M36 20C33 11 24 6 20.8 10.4C18 15 25 20 36 20C47 20 54 15 51.2 10.4C48 6 39 11 36 20Z', 4.8),
        devices=devices(flake(31.5, 35.5, 10, 3.3, False)),
        battery=battery(flake(31.5, 36, 12, 3.6, False)),
        advanced=sliders(bauble),
        shortcuts=badge(keyboard(), flake(56, 16, 12.5, 4, False)),
        about=cut(O(35, 41, 22.5), F('M4 35.5C24 28.5 42 28 68 35L68 0H4Z')) + C(35, 38.5, 3.5) + S('M35 47V54.5') + hat,
    )
def new_year():
    burst = ''.join(S(f'M{36 + math.cos(a) * r0:.2f} {36 + math.sin(a) * r0:.2f}L{36 + math.cos(a) * r1:.2f} {36 + math.sin(a) * r1:.2f}') for a, r0, r1 in [(k * math.pi / 4, 12, 26 if k % 2 == 0 else 20) for k in range(8)])
    dots = ''.join(C(36 + math.cos(a) * 28.5, 36 + math.sin(a) * 28.5, 3) for a in [math.pi / 4 + k * math.pi / 2 for k in range(4)])
    two = lambda x, y, r: sparkle(x - r * .25, y + r * .15, r) + sparkle(x + r * .72, y - r * .72, r * .42)
    return dict(
        appearance=burst + dots + C(36, 36, 4),
        chats=bubble(two(35, 34.5, 14)),
        writing=cut(pencil(), C(15, 18, 1)) + sparkle(18, 20, 11) + sparkle(56, 54, 9),
        status=ring(sparkle(36, 36, 16)),
        chat_list=rows(lambda x, y: sparkle(x, y, 9)),
        notifications=badge(bell() + clapper(), sparkle(56, 16, 14)),
        privacy=lock(sparkle(36, 46.5, 12.5)),
        data=R(10, 14, 52, 49, 9) + S('M23 8V18') + S('M49 8V18') + S('M12 28H60', 4.6) + S('M30.5 41L37.5 36.5V54'),
        devices=devices(sparkle(31.5, 35.5, 11.5)),
        battery=battery(sparkle(31.5, 36, 14)),
        advanced=sliders(lambda x, y: sparkle(x, y, 11.5)),
        shortcuts=badge(keyboard(), sparkle(56, 16, 14)),
        about=O(36, 36, 27) + S('M36 36V19.5') + S('M36 36L29 24.5') + ''.join(C(36 + 18.6 * math.cos(a), 36 + 18.6 * math.sin(a), 2.5) for a in (0, math.pi / 2, math.pi)),
    )
def valentine():
    big = 'M36 62C24 52.5 8.5 42.5 8.5 27C8.5 17 15.5 10.5 23.5 10.5C29.5 10.5 34 14 36 19C38 14 42.5 10.5 48.5 10.5C56.5 10.5 63.5 17 63.5 27C63.5 42.5 48 52.5 36 62Z'
    return dict(
        appearance=S(big) + C(21.5, 27, 4) + C(35.8, 31, 4) + C(50.5, 27, 4) + O(36, 46, 3.6, 4),
        chats=bubble(heart(36, 34.5, 13)),
        writing=R(8, 16, 56, 42, 8) + S('M10.5 21L26 34') + S('M61.5 21L46 34') + heart(36, 37, 11.5),
        status=ring(heart(36, 37, 13.5)),
        chat_list=rows(lambda x, y: heart(x, y + .4, 7.8)),
        notifications=bell() + heart(36, 61.5, 6.6) + heart(36, 35, 9.5),
        privacy=S('M36 65C26.5 57.5 13 50 13 38.5C13 31.5 18 27.5 23.5 27.5C29 27.5 34 30.5 36 34.5C38 30.5 43 27.5 48.5 27.5C54 27.5 59 31.5 59 38.5C59 50 45.5 57.5 36 65Z') + S('M23.5 27V20A12.5 12.5 0 0 1 48.5 20V27') + C(36, 45, 3.8) + S('M36 45V51', 4),
        data=R(20, 8.5, 32, 10.5, 4) + S('M23 19.5C15 23 12.5 28 12.5 35V54C12.5 60 16 63.5 22 63.5H50C56 63.5 59.5 60 59.5 54V35C59.5 28 57 23 49 19.5') + heart(36, 43.5, 12.5),
        devices=devices(heart(31.5, 36, 9.5)),
        battery=battery(heart(31.5, 37, 11.5)),
        advanced=sliders(lambda x, y: heart(x, y + .5, 9)),
        shortcuts=badge(keyboard(), heart(56, 16.5, 12.5)),
        about=S(big) + T(info(), 3.6, 1.2, .9),
    )
def halloween():
    pk = 'M29 19.5C21 15.5 8 21 8 40C8 55 16.5 64 25.5 64C29 64 32 62.8 36 62.8C40 62.8 43 64 46.5 64C55.5 64 64 55 64 40C64 21 51 15.5 43 19.5C38.5 21.6 33.5 21.6 29 19.5Z'
    face = F('M26 33L31.5 41H20.5Z', 1.6) + F('M46 33L51.5 41H40.5Z', 1.6)
    grin = F('M22 48.5C30 52.5 42 52.5 50 48.5C48 55 43 58.5 36 58.5C29 58.5 24 55 22 48.5Z', 1)
    return dict(
        appearance=S('M12 60V34C12 19 22.5 8.5 36 8.5C49.5 8.5 60 19 60 34V60L52 53.5L44 61.5L36 53.5L28 61.5L20 53.5Z') + E(28, 31, 3.9, 5) + E(44, 31, 3.9, 5) + E(36, 43, 3.6, 3.6),
        chats=bubble(F('M27.5 22L33 30.5H22Z', 1.6) + F('M44.5 22L50 30.5H39Z', 1.6) + F('M22.5 37.5L29 40L32.5 37.8L36 40.6L39.5 37.8L43 40L49.5 37.5C47.6 45 42.6 48.6 36 48.6C29.4 48.6 24.4 45 22.5 37.5Z', 1)),
        writing=S('M60 9L35 36') + S('M27.5 30.5C24.5 40 17 45 9 46C12 55 20 62 29 63C32 56 36 49 43 45.5C41 38 35 32 27.5 30.5Z') + S('M20.5 54.5L28 44.5', 4.2) + S('M31 40.5L24.5 33.5', 1),
        status=ring(pumpkin(36, 36.5, 15.5)),
        chat_list=rows(lambda x, y: pumpkin(x, y, 8.4, False)),
        notifications=S('M36 10C25 10 19 18.5 19 29C19 39.5 16.5 42.5 12.6 47.6C10.8 49.8 12 53 15 53H57C60 53 61.2 49.8 59.4 47.6C55.5 42.5 53 39.5 53 29C53 18.5 47 10 36 10Z') + clapper() + F('M29.8 25L34 31.5H25.6Z', 1.2) + F('M42.2 25L46.4 31.5H38Z', 1.2) + S('M27 39.5C31 43.8 41 43.8 45 39.5', 4.4),
        privacy=lock(F('M27.5 38.5L32 45H23Z', 1.4) + F('M44.5 38.5L49 45H40Z', 1.4) + S('M26 52C30.5 56.2 41.5 56.2 46 52', 4.2)),
        data=S('M11 27H61') + S('M17 27C10.5 36 9 45 14 52C18.5 58.5 26 61.5 36 61.5C46 61.5 53.5 58.5 58 52C63 45 61.5 36 55 27') + S('M21 60L18 65') + S('M51 60L54 65') + O(28, 14, 4.4, 4.2) + C(43, 17.5, 3.4) + C(40, 7.5, 2.8),
        devices=devices(bat(31.5, 35, 13.5)),
        battery=battery(bat(31.5, 35.5, 17)),
        advanced=sliders(lambda x, y: pumpkin(x, y, 10.2)),
        shortcuts=badge(keyboard(), pumpkin(56, 17, 13.5)),
        about=S(pk) + S('M36 18.5C36 12.5 38.5 9 43.5 7') + S('M22.5 25.5C18 34 18 48 22.5 57', 4) + S('M49.5 25.5C54 34 54 48 49.5 57', 4) + C(36, 31, 3.6) + S('M36 40.5V51.5'),
    )
def birthday():
    return dict(
        appearance=(S('M27 47C17 47 9.5 37 9.5 26.5C9.5 16 17 9 27 9C37 9 44.5 16 44.5 26.5C44.5 37 37 47 27 47Z')) + F('M27 46L31 52.5H23Z', 2) + S('M27 53C27 58 23.5 59 24 65', 4) + S('M50.5 20.5C58 21 63.5 27.5 63.5 36C63.5 45 57.5 53 49.5 53C46 53 43 51.6 40.5 49.4') + F('M49.5 52L53 58H46Z', 2) + S('M49.5 58.5C49.5 62 47.5 62.5 47.5 66', 4) + S('M19 25C19 21 21.5 18.4 25 18', 4),
        chats=bubble(cupcake(36, 34, 1)),
        writing=R(8, 14, 56, 46, 8) + S('M20 48H34', 4.6) + S('M20 38.5H30', 4.6) + S('M20 29H34', 4.6) + balloon(49, 34, 10.5) + S('M49 44C49 47 47.5 48 48 51', 3.4),
        status=ring(balloon(36, 36, 15) + S('M36 49V51', 3)),
        chat_list=rows(lambda x, y: star(x, y, 9)),
        notifications=S('M24.5 27.5L11 61L44.5 47.5C45 41 41 35 37 31.5C33.4 28.4 29 26.6 24.5 27.5Z') + S('M20 38.5C22.5 45.5 27 50 33.5 52', 4.4) + S('M41 26C45.5 22 45.5 16.5 42.5 10.5', 4.6) + S('M46.5 32C51 28 56.5 27.5 62.5 30.5', 4.6) + C(55, 15.5, 3.5) + C(30.5, 14, 3.2) + C(57.5, 43.5, 3.2),
        privacy=lock(star(36, 47, 12)),
        data=S('M11 63V46C11 42 13.6 39.5 17.5 39.5H54.5C58.4 39.5 61 42 61 46V63') + S('M7.5 63.5H64.5') + S('M11.5 50.5C16 55.5 20.5 55.5 24 51C28 55.5 32.5 55.5 36 51C40 55.5 44.5 55.5 48 51C52 55.5 56 55.5 60.5 50.5', 4.6) + S('M36 38V27') + flame(36, 14, 8.2),
        devices=devices(star(31.5, 36, 11)),
        battery=battery(cut(flame(31.5, 35.5, 13.5), T(F('M0-.7C.5-.2.8.1.8.5C.8.85.45 1 0 1C-.45 1-.8.85-.8.5C-.8.1-.4-.2 0-.7Z'), 31.7, 42.2, 5.4))),
        advanced=sliders(lambda x, y: balloon(x, y, 10.4)),
        shortcuts=badge(keyboard(), balloon(56, 17, 14)),
        about=S(scallop(36, 28.5, 20.5, 2.2, 8)) + C(36, 20, 3.4) + S('M36 28.5V37') + S('M23.5 49.5L19.5 64.5L29.5 60.5') + S('M48.5 49.5L52.5 64.5L42.5 60.5') + S('M29.5 60.5L36 55L42.5 60.5'),
    )
def flute(x, y, a): return T(S('M-7.5-24L-6.4-8C-6-1.5-3 1.5 0 1.5C3 1.5 6-1.5 6.4-8L7.5-24Z') + S('M0 1.5V17') + S('M-7 18H7') + S('M-6.6-13H6.6', 4), x, y, 1, a)
def menu_new_year():
    return dict(
        contacts=S('M20 62C20 52.5 27 47 36 47C45 47 52 52.5 52 62') + S('M25.5 27.5V31.5A10.5 10.5 0 0 0 46.5 31.5V27.5') + S('M17 24.5H55') + S('M25 24V9.5H47V24') + S('M26 17.5H46', 4),
        groups=flute(22, 44, 14) + flute(50, 44, -14) + sparkle(36, 9.5, 8.5),
        saved=S('M43 11L47.8 21.6L59.4 22.9L50.8 30.8L53.1 42.2L43 36.4L32.9 42.2L35.2 30.8L26.6 22.9L38.2 21.6Z') + S('M25 38L11 52') + S('M34 49L22 61') + S('M18 28L12 34'),
        settings=new_year()['appearance'],
    )
def menu_birthday():
    gift = R(12, 33, 48, 31, 6) + R(8, 20.5, 56, 13, 4.5) + S('M36 21V63') + S('M36 20C33 11 24 6 20.8 10.4C18 15 25 20 36 20C47 20 54 15 51.2 10.4C48 6 39 11 36 20Z', 4.8)
    return dict(
        contacts=cut(O(35, 44, 20), F('M27 32L48 38L60 4L30 2Z', 6)) + S('M29.5 24.5L46 10.5L48.8 31C42 31.4 34.5 29 29.5 24.5Z') + C(47.6, 7.4, 4) + C(28, 42.5, 3.2) + C(41.5, 42.5, 3.2) + S('M27 51C31 55.4 39 55.4 43 51', 4.6),
        groups=S('M36 9C44 9 50 15.4 50 23.6C50 32 44 40 36 40C28 40 22 32 22 23.6C22 15.4 28 9 36 9Z') + S('M17.5 21.5C11.5 22.5 7.5 27.4 7.5 33.4C7.5 40.4 12.5 47 19 47C21.8 47 24.4 45.8 26.4 43.8') + S('M54.5 21.5C60.5 22.5 64.5 27.4 64.5 33.4C64.5 40.4 59.5 47 53 47C50.2 47 47.6 45.8 45.6 43.8') + S('M36 41V64') + S('M20.5 48.5L34 63.5', 4.4) + S('M51.5 48.5L38 63.5', 4.4),
        saved=S('M36 7.5L43.2 20.9L58.2 23.6L47.6 34.5L49.7 49.6L36 43L22.3 49.6L24.4 34.5L13.8 23.6L28.8 20.9Z') + S('M36 44.5C36 51 40.5 52.5 38.5 57.5C37.4 60.4 35 61 35 65', 4.4),
        settings=gift,
    )
# The rest of the side menu: Whatagram's own symbol with a badge, as in the
# packs that tools/festive-menu-icons.py makes.
BADGED = dict(new_chat='add', new_channel='channel', join='links_profile', status='stories_posted',
    shortcuts='shortcut', night='night_mode', archive='archive')
MENU = dict(new_year=(menu_new_year, sparkle(56, 16, 15)), birthday=(menu_birthday, balloon(56, 16.5, 14.5)))
PACKS = dict(christmas=christmas, new_year=new_year, valentine=valentine, halloween=halloween, birthday=birthday)
def render(svg, size):
    x = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 72 72" width="{size}" height="{size}"><defs>{"".join(_defs)}</defs>{svg}</svg>'
    return Image.open(io.BytesIO(bytes(resvg_py.svg_to_bytes(svg_string=x)))).convert('RGBA').getchannel('A')
def masks(icons_dir):
    """(pack, name) -> 72 px mask; the Settings ones are named settings_*."""
    out = {}
    def add(pack, name, svg): out[pack, name] = render(svg, 288).resize((72, 72), Image.BOX)
    for pack, make in PACKS.items():
        _defs.clear(); icons = make()
        for name in SECTIONS: add(pack, 'settings_' + name, icons[name])
    for pack, (make, motif) in MENU.items():
        _defs.clear()
        for name, svg in make().items(): add(pack, name, svg)
        gap = render(C(56, 16, 18), 288); top = render(motif, 288)
        for name, base in BADGED.items():
            mask = Image.open(Path(icons_dir) / f'{base}@3x.png').convert('L').resize((288, 288), Image.LANCZOS)
            out[pack, name] = ImageChops.lighter(ImageChops.subtract(mask, gap), top).resize((72, 72), Image.BOX)
    return out

def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--icons', type=Path, default=root / 'third_party/Resources/icons/menu')
    parser.add_argument('--out', type=Path, default=root / 'app/Resources/icons/seasonal')
    args = parser.parse_args()
    for (pack, name), mask in masks(args.icons).items():
        folder = args.out / pack; folder.mkdir(parents=True, exist_ok=True)
        for size, suffix in ((72, '@3x'), (48, '@2x'), (24, '')):
            image = Image.new('RGBA', (size, size), (255, 255, 255, 0))
            image.putalpha(mask.resize((size, size), Image.BOX) if size != 72 else mask)
            image.save(folder / f'{name}{suffix}.png', optimize=True)

if __name__ == '__main__':
    main()
