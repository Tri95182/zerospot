#!/usr/bin/env python3
"""Make the App Builder store assets.

- assets/images/zerotune_256.png: the launcher icon redrawn at 256x256
  (the store wants a square icon of 128-512 px; the launcher keeps 100x100).
- screenshot/*.png: 320x170 store screenshots, downscaled from the headless
  harness frames (rendered at 2x, 640x340).

Usage: python3 tools/make_store_assets.py <tour-frames-dir>
  (frames from `zerotune_headless --out DIR`, the default tour scenario)
"""
import glob
import os
import sys

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BG = (24, 24, 24, 255)
GREEN = (30, 215, 96, 255)
WHITE = (240, 240, 240, 255)


def make_icon(size=256, ss=4):
    """Draw the icon on a 100-unit grid, supersampled, then downscale."""
    n = size * ss
    k = n / 100.0
    im = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    s = lambda v: round(v * k)
    d.rounded_rectangle([0, 0, n - 1, n - 1], radius=s(22), fill=BG)
    # Three level bars, rounded ends.
    for x0, y0 in ((16, 53), (29, 35), (42, 61)):
        d.rounded_rectangle([s(x0), s(y0), s(x0 + 9), s(77)], radius=s(4.5), fill=GREEN)
    # Eighth note: head, stem and flag.
    d.ellipse([s(57.5), s(37.5), s(73), s(51)], fill=WHITE)
    d.rectangle([s(69), s(14), s(73), s(45)], fill=WHITE)
    d.polygon([(s(69), s(13)), (s(91), s(19)), (s(91), s(28)), (s(73), s(22))], fill=WHITE)
    return im.resize((size, size), Image.LANCZOS)


SHOTS = {
    "now_playing": "*_now_playing.png",
    "library": "*_library_selection.png",
    "search": "*_search_results.png",
    "pairing": "*_pairing.png",
}


def main():
    make_icon().save(os.path.join(ROOT, "assets/images/zerotune_256.png"))
    if len(sys.argv) < 2:
        print("icon written; pass a tour frames dir to make screenshots")
        return
    out_dir = os.path.join(ROOT, "screenshot")
    os.makedirs(out_dir, exist_ok=True)
    for name, pattern in SHOTS.items():
        found = sorted(glob.glob(os.path.join(sys.argv[1], pattern)))
        if not found:
            sys.exit(f"no frame matching {pattern}")
        Image.open(found[0]).convert("RGB").resize((320, 170), Image.LANCZOS).save(
            os.path.join(out_dir, name + ".png"))
        print(name, "<-", os.path.basename(found[0]))


if __name__ == "__main__":
    main()
