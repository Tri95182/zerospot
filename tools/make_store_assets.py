#!/usr/bin/env python3
"""Make the App Builder store assets.

- assets/images/zerospot_256.png: the launcher icon redrawn at 256x256
  (the store wants a square icon of 128-512 px; the launcher keeps 100x100).
- screenshot/*.png: 320x170 store screenshots, downscaled from the headless
  harness frames (rendered at 2x, 640x340).

Usage:
  python3 tools/make_store_assets.py <frames-dir>
      frames from `zerospot_headless --scenario store --out DIR`
      (tools/make_store_screens.sh runs the whole thing)
  python3 tools/make_store_assets.py --covers <art-cache-dir>
      writes made-up album covers for the mock's cover URLs
      (ZEROSPOT_MOCK_COVERS=1) into a ZeroSpot art cache folder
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


# Store order: the first one is the store's main picture (max 6).
SHOTS = {
    "now_playing": "*_store_now_playing.png",
    "up_next": "*_store_up_next.png",
    "library": "*_store_library.png",
    "search": "*_store_search.png",
    "lyrics": "*_store_lyrics.png",
    "pairing": "*_store_pairing.png",
}

# Two colors per made-up cover (abstract shapes: no real artwork).
PALETTES = [((230, 70, 90), (40, 20, 70)), ((30, 215, 96), (10, 40, 60)), ((250, 180, 60), (120, 30, 60)),
            ((80, 160, 250), (20, 20, 50)), ((240, 120, 200), (50, 30, 90)), ((120, 230, 220), (30, 60, 90)),
            ((250, 110, 50), (40, 40, 40)), ((170, 140, 255), (25, 25, 60))]


def fnv1a(text):
    h = 1469598103934665603
    for c in text.encode():
        h ^= c
        h = (h * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def make_cover(n, size=300):
    """A bold abstract cover: dark gradient, a big disc, a ring and a band."""
    a, b = PALETTES[n % len(PALETTES)]
    c = PALETTES[(n + 3) % len(PALETTES)][0]
    im = Image.new("RGB", (size, size))
    px = im.load()
    for y in range(size):
        for x in range(size):
            t = (x * 0.4 + y) / (1.4 * size)
            px[x, y] = tuple(int(b[i] * (1.0 - 0.5 * t) + 8) for i in range(3))
    d = ImageDraw.Draw(im, "RGBA")
    cx = int(size * (0.35 + 0.3 * ((n * 37) % 10) / 10))
    cy = int(size * (0.35 + 0.25 * ((n * 53) % 10) / 10))
    r = int(size * 0.32)
    d.ellipse([cx - r, cy - r, cx + r, cy + r], fill=a + (255,))
    r2 = int(size * 0.18)
    ox, oy = size - cx, size - cy
    d.ellipse([ox - r2, oy - r2, ox + r2, oy + r2], outline=c + (255,), width=int(size * 0.035))
    band = int(size * (0.72 + 0.04 * (n % 3)))
    d.rectangle([0, band, size, band + int(size * 0.05)], fill=(245, 245, 245, 210))
    return im


def write_covers(art_dir):
    # 88 px: the Now Playing thumbnail's size, because the headless build's
    # JPEG decoder (TJPGD) can't scale pictures (the device's libjpeg-turbo can).
    os.makedirs(art_dir, mode=0o700, exist_ok=True)
    os.chmod(art_dir, 0o700)  # ZeroSpot only uses a private art cache
    for n in range(8):
        url = "https://i.scdn.co/image/zsmock%d" % n
        make_cover(n).resize((88, 88), Image.LANCZOS).save(
            os.path.join(art_dir, "%016x.jpg" % fnv1a(url)), quality=95)


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--covers":
        write_covers(sys.argv[2])
        return
    make_icon().save(os.path.join(ROOT, "assets/images/zerospot_256.png"))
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
