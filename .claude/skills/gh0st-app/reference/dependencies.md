# Dependencies

Stock firmware and Gh0st OS are different images. A package on one may be
missing on the other, and an update may remove a package no one asked
for. So an app declares everything it uses that it doesn't ship itself.
apt then installs it on both.

**The rule:** every package the app runs, links, imports or opens a file
from is in `Depends:`. Only Debian's Essential packages need no line.

`tools/gh0st-app-check` finds most of what an app uses and says what is
missing. Run it on the source and on the built `.deb`. On a CardputerZero,
`--device` also asks dpkg who owns each file.

## What you may assume

Debian 13 (trixie) marks these packages Essential. They are on every
Debian system and can't be removed:

`base-files`, `base-passwd`, `bash`, `bsdutils`, `coreutils`, `dash`,
`debianutils`, `diffutils`, `dpkg`, `findutils`, `grep`, `gzip`,
`hostname`, `init-system-helpers`, `libc-bin`, `ncurses-base`,
`ncurses-bin`, `perl-base`, `sed`, `sysvinit-utils`, `tar`, `util-linux`.

That gives `sh`, `bash`, the coreutils commands, `grep`, `sed`, `tar`,
`gzip`, `find` and a bare `perl`. Nothing else. Not `python3`, not a font,
not `curl`, not `ffmpeg`, not `libstdc++6`.

Libraries always get a line, `libc6` too: Debian's own packages carry one,
and the checker expects it. A static binary (Rust on musl, as the Rust
starter builds) links nothing and needs none.

## Find what you use

| What | How to find it |
|---|---|
| Libraries a binary links | `readelf -d myapp \| grep NEEDED`, or the checker |
| Python modules | Every `import` outside the standard library |
| Commands the app runs | `subprocess`, `system()`, `popen()`, the launcher script |
| Files opened by path | Fonts, sounds, soundfonts, time zones, data files |
| Services the app talks to | NetworkManager, BlueZ, PipeWire: the package that provides each |

## Find the package

- **On a device:** `dpkg -S /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf`
  or `dpkg -S libfreetype.so.6`.
- **On a PC:** search
  [packages.debian.org](https://packages.debian.org/search?searchon=contents&mode=path&suite=trixie&arch=arm64&keywords=DejaVuSans.ttf)
  by file name, suite trixie, arch arm64.
- Depend on the package that has the file, not on a large group package.
- Trixie renamed many libraries with a `t64` end: `libasound2t64`,
  `libssl3t64`, `libcurl4t64`. Use the trixie name. The old name still
  installs, because the new package provides it.
- Add a version floor only for a feature you need: `python3 (>= 3.11)`.
  Never pin an exact version with `=`.

### Raspberry Pi's repo

Some packages are only in Raspberry Pi's repo, not Debian's:
`rpicam-apps`, `python3-picamera2`, `python3-lgpio`, `python3-rpi-lgpio`,
`raspi-utils-core`. An image may not have them, or may have another
version. Prefer Debian's: `python3-gpiozero`, `python3-libgpiod`,
`python3-smbus2`, `python3-spidev`. If you must use one, install the app
on stock and on Gh0st OS before you ship.

## A Python module Debian lacks

Copy it into the app (`apps/<app>/vendor/<module>`), add that folder to
`sys.path`, and put its licence in `/usr/share/doc/<app>/`. That works
for pure-Python modules. A compiled one must be built for arm64 and
Python 3.13, or replaced. Never `pip install`, at install time or at
run time.

## Fonts and other shared files

A font, a soundfont or a data file that comes from another package is a
dependency like any library.

1. **Open it only at a path its package owns, and depend on that
   package.**
2. **Always fall back.** If the load fails, use a font built into the
   app or the toolkit. Never hand a null font on: in LVGL that halts the
   app in a loop (`lvgl-template.md`).
3. **Or ship it.** A font under the OFL may go inside the app, with its
   licence in `/usr/share/doc/<app>/`. Cut a large one down to the
   glyphs you use (`pyftsubset` from fonttools).

The font files stock apps open, and their packages:

| Path | Package |
|---|---|
| `/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc` | `fonts-noto-cjk` |
| `/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc` | `fonts-noto-cjk` |
| `/usr/share/fonts/opentype/noto/NotoSansCJK-Medium.ttc` and other weights | `fonts-noto-cjk-extra` |
| `/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf` | `fonts-dejavu-core` |
| `/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf` | `fonts-dejavu-mono` |
| `/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf` | `fonts-noto-core` |
| `/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf` | `fonts-liberation` |

`fonts-noto-cjk` takes about 90 MB of disk, `fonts-noto-cjk-extra` about
215 MB more. For a bold CJK face use Bold, not Medium: it saves the
215 MB.

An SDK app draws Latin text with the SDK's own fonts and needs no font
package. Chinese, Japanese and Korean text falls back to
`NotoSansCJK-Regular.ttc`: an SDK app that shows any adds
`fonts-noto-cjk` to `Depends:`.

Python, with Pillow:

```python
def load_font(size):
    try:
        return ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", size)
    except OSError:
        return ImageFont.load_default()
```

C, with FreeType:

```c
FT_Face face = NULL;
if (FT_New_Face(lib, "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0, &face) != 0)
    face = NULL;              /* draw with the built-in bitmap font instead */
```

Other shared files:

- Time zones: `tzdata`. Sounds in `/usr/share/sounds/alsa`: `alsa-utils`.
  A General MIDI soundfont: `fluid-soundfont-gm`.
- The Sym layer's keymap: read the path from
  `$APPLAUNCH_LINUX_KEYBOARD_MAP`. Don't depend on a file name.
- Files under `/usr/share/APPLaunch/share/` that your package doesn't ship
  belong to the stock launcher or another app. Gh0st OS replaces the
  launcher, so they may not be there. Ship your own.

## Dependencies that start a service

Some packages start a service at boot when they install: `avahi-daemon`,
`hostapd`, `dnsmasq`, `gpsd`, `mosquitto`, `openssh-server`, `samba`,
`mpd` and many more. That service then runs all day on every device with
your app, open or not. It costs memory on a 512 MB device, and battery.

- Prefer a package without a service. To connect out, use the client:
  `openssh-client`, not `openssh-server`; `mosquitto-clients` or
  `libmosquitto1`, not `mosquitto`; `smbclient`, not `samba`. Play
  sound from the app, not through `mpd`.
- Never stop, disable or mask another package's service from your
  scripts. The user may use it.
- If the service is the point of the app (a server, a hotspot), say so.
  Tick `background_service` in the Store listing and write it in the
  description.
- Recommends often install too. The same care applies.

On a device, `gh0st-app-check --device myapp.deb` lists every service
your `Depends:` would bring.
