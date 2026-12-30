#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Icons of NX2Phone (256x256 baseline JPEG), built like those of the other NX2 programs.
Project maintainer: EreCore (Dean Schroeder)

Tile, glass edge, shadow and lettering come unchanged from the template of NX2Music
(only read), just as for NX2Linux and NX2PC. Only the sign is new: a console whose
glass screen shows the head of the Android robot. Green is the release version,
orange the Dev version, blue are the test programs.

The Android robot is a work of Google and is used here in a modified form,
under the terms of the Creative Commons 3.0 Attribution License.

Without arguments all icons are made, with file names only those.
"""
import importlib.util
import sys
from pathlib import Path

from PIL import ImageChops, ImageFilter

ROOT = Path(__file__).resolve().parents[2]
TEMPLATE = Path(__file__).resolve().parents[2] / "external/icon-template/make-icon-variants.py"
spec = importlib.util.spec_from_file_location("nx2icons", TEMPLATE)
if spec is None or spec.loader is None:
    raise SystemExit(f"the template is missing: {TEMPLATE}")
t = importlib.util.module_from_spec(spec)
spec.loader.exec_module(t)   # only definitions

# Measures of the sign in the 256 points of the tile, the middle is the same as for NX2Linux (128, 102)
LEFT, TOP, WIDTH, HEIGHT = 62, 66, 132, 72   # the whole console
GRIP, GAP, ROUND = 22, 4, 20                 # grip, gap to the screen, outer corner

# glass top/middle/bottom, edge top/middle/bottom, glow on the tile
GREEN = (((96, 236, 150), (38, 196, 104), (14, 128, 66)), ((240, 255, 246), (134, 246, 178), (28, 150, 82)), (38, 196, 104))
AMBER = (((255, 206, 112), (240, 150, 34), (168, 88, 8)), ((255, 248, 232), (255, 206, 120), (196, 112, 20)), (240, 150, 34))
BLUE = (((140, 206, 255), (40, 128, 226), (14, 66, 140)), ((240, 249, 255), (140, 200, 250), (28, 96, 176)), (40, 128, 226))


def android_head(cx, base, width):
    """Half an ellipse, two antennas, two eyes left out."""
    r, h, lip = width / 2, width * 0.455, width * 0.028
    top = base - h
    solid = t.render_svg_alpha(
        f'<path d="M{cx - r} {base - lip} C{cx - r + width * 0.03} {base - h * 0.60} {cx - r * 0.52} {top} {cx} {top} '
        f'C{cx + r * 0.52} {top} {cx + r - width * 0.03} {base - h * 0.60} {cx + r} {base - lip} '
        f'Q{cx + r} {base} {cx + r - lip} {base} L{cx - r + lip} {base} Q{cx - r} {base} {cx - r} {base - lip} Z" fill="#fff"/>'
        f'<path d="M{cx - width * 0.255} {top + h * 0.20} L{cx - width * 0.375} {top - width * 0.165} '
        f'M{cx + width * 0.255} {top + h * 0.20} L{cx + width * 0.375} {top - width * 0.165}" '
        f'stroke="#fff" stroke-width="{width * 0.082}" stroke-linecap="round" fill="none"/>')
    eyes = t.render_svg_alpha(''.join(
        f'<circle cx="{cx + s * width * 0.232}" cy="{base - h * 0.40}" r="{width * 0.0585}" fill="#fff"/>' for s in (-1, 1)))
    return ImageChops.subtract(solid, eyes)


def grips():
    """The two grips, each with a stick left out."""
    bottom, right = TOP + HEIGHT, LEFT + WIDTH
    solid = t.render_svg_alpha(
        f'<path d="M{LEFT + GRIP} {TOP} H{LEFT + ROUND} A{ROUND} {ROUND} 0 0 0 {LEFT} {TOP + ROUND} V{bottom - ROUND} '
        f'A{ROUND} {ROUND} 0 0 0 {LEFT + ROUND} {bottom} H{LEFT + GRIP} Z" fill="#fff"/>'
        f'<path d="M{right - GRIP} {TOP} H{right - ROUND} A{ROUND} {ROUND} 0 0 1 {right} {TOP + ROUND} V{bottom - ROUND} '
        f'A{ROUND} {ROUND} 0 0 1 {right - ROUND} {bottom} H{right - GRIP} Z" fill="#fff"/>')
    sticks = t.render_svg_alpha(
        f'<circle cx="{LEFT + 12}" cy="{TOP + 22}" r="5.6" fill="#fff"/><circle cx="{right - 12}" cy="{bottom - 22}" r="5.6" fill="#fff"/>')
    return ImageChops.subtract(solid, sticks)


def glass(img, x, y, w, h, rx, body, edge):
    """Capsule of glass with shadow, shine and edge, as for NX2Linux."""
    cap = t.render_svg_alpha(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="#fff"/>')
    shadow = t.displaced(cap, 0, 4.0).filter(ImageFilter.GaussianBlur(5.5 * t.SCALE))
    img.paste(0, mask=shadow.point(lambda v: int(v * 0.48)))
    img.paste(t.fill_gradient([(0.16, body[0]), (0.50, body[1]), (0.85, body[2])]), mask=cap)
    sheen = t.render_svg_alpha(f'<ellipse cx="{x + w / 2}" cy="{y + 2}" rx="{w * 0.475}" ry="15" fill="#fff"/>')
    sheen = ImageChops.multiply(sheen.filter(ImageFilter.GaussianBlur(6 * t.SCALE)), cap)
    img.paste((244, 255, 248), mask=sheen.point(lambda v: int(v * 0.40)))
    rim = t.render_svg_alpha(f'<rect x="{x + 0.8}" y="{y + 0.8}" width="{w - 1.6}" height="{h - 1.6}" rx="{rx - 0.8}" '
                             'fill="none" stroke="#fff" stroke-width="2.0"/>')
    img.paste(t.fill_gradient([(0.18, edge[0]), (0.52, edge[1]), (0.86, edge[2])]), mask=rim.point(lambda v: int(v * 0.90)))


def icon(word, colours):
    body, edge, glow = colours
    img = t.base_tile(accent_glow=(glow, 46))
    glass(img, LEFT + GRIP + GAP, TOP, WIDTH - 2 * (GRIP + GAP), HEIGHT, 9, body, edge)
    t.apply_layers(img, [(grips(), [(0.24, (255, 255, 255)), (0.58, (208, 212, 218))]),
                         (android_head(LEFT + WIDTH / 2, TOP + HEIGHT * 0.715, 54), [(0.24, (255, 255, 255)), (0.78, (236, 246, 240))])])
    t.wordmark(img, word)
    return img


ICONS = {
    "icon.jpg": ("NX2PHONE", GREEN),
    "icon-dev.jpg": ("NX2PHONE DEV", AMBER),
    "icon-s0.jpg": ("NX2PHONE S0", BLUE),
    "icon-s0x.jpg": ("NX2PHONE S0X", BLUE),
    "icon-s1.jpg": ("NX2PHONE S1", BLUE),
    "icon-s3.jpg": ("NX2PHONE S3", BLUE),
    "icon-s4.jpg": ("NX2PHONE S4", BLUE),
}


def main():
    for name, args in ICONS.items():
        if len(sys.argv) > 1 and name not in sys.argv[1:]:
            continue
        t.save_baseline_jpeg(icon(*args).convert("RGB"), ROOT / "assets" / name)
        print("written:", ROOT / "assets" / name)


if __name__ == "__main__":
    sys.exit(main())
