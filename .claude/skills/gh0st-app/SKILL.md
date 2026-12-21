---
name: gh0st-app
description: Build a new app for the M5Stack CardputerZero that runs on stock firmware and on Gh0st OS, with every dependency declared, low memory and CPU use, and services only on demand. Use for APPLaunch apps, M5 Store apps, SDK v1 apps in Python, C, C++ or Rust, .desktop files, framebuffer drawing, evdev keys, .deb packaging, fonts and dependencies, and helper services. To port an existing app use gh0st-app-port; to review one, gh0st-app-audit.
---

# Apps for the CardputerZero and Gh0st OS

Gh0st OS is a lean OS for the M5Stack CardputerZero. It keeps the stock
app contract, so a stock app runs on it. It also runs every app in a
sandbox, gives no app root, and shares one keyboard between apps. An app
that follows the rules below works on both.

The device: 320x170 RGB565 screen, a small keyboard, 4 slow cores, 512 MB
of RAM, a battery. Debian 13 (trixie), arm64, Python 3.13.

## Use this skill

Three skills work together, side by side in one `skills` folder:
`gh0st-app` (this one: build), `gh0st-app-port` (bring an existing app
into line) and `gh0st-app-audit` (review an app). `../README.md` says how
to install them. People can read on: the reference files have the
details, and `tools/gh0st-app-check` checks an app.

## Ask first

Don't guess what the user hasn't said. Before you write code, ask about
anything the request leaves open and the app depends on:

- What the app does, screen by screen, and which keys do what.
- The language: Python, C, C++ or Rust. On the SDK (the Gh0st look) or
  drawing every pixel itself.
- What it needs: network, camera, microphone, other input devices,
  hardware on I2C, SPI, GPIO or serial, a Cap module.
- Whether anything must run while the app is closed. Most apps need
  nothing; a service costs memory and battery all day.
- Text in Chinese, Japanese or Korean (that needs a font package).
- Whether the screen should stay on while the app runs (a player, a
  timer), and what the app does when it goes behind or the screen goes
  dark.
- The package name (not a Debian package's: check
  [packages.debian.org](https://packages.debian.org)), the maintainer's
  name and email, and the licence.
- Where its data comes from, what it keeps on the device, and what it
  sends off the device and to whom.
- Whether it plays or records sound.

Ask in one short list. Then build what the answers say. If a rule below
makes something the user asked for impossible (root, a service at boot),
say so and offer the way the rules allow.

## The rules

Each rule says why. Break one and the app fails on Gh0st, or hurts the
device.

1. **Put the `.desktop` file in `/usr/share/APPLaunch/applications`.**
   That is where the launcher looks for apps. `/usr/share/gh0st/` is the
   OS's own: never install there.
2. **`Exec` starts with an absolute path, or with `python3`, `sh` or
   `bash`.** None of `| & ; < > $ \` or backticks. The launcher hides an
   entry that breaks this, so a bare `sudo` hides it too. Any `sudo` fails
   in the sandbox. Give it an `Icon=` too: stock hides an entry without
   one.
3. **Find the screen from the environment.** Open `$LV_LINUX_FBDEV_DEVICE`,
   or `/dev/fb_lcd` if it is unset. Ask the driver for the size and the row
   stride (`FBIOGET_VSCREENINFO`, `FBIOGET_FSCREENINFO`). The fb number
   changes between boots and setups, and a TV gives other sizes.
4. **Find the keyboard from the environment.** Open
   `$LV_LINUX_KEYBOARD_DEVICE`, or `/dev/input/cardputer-zero-internal`
   and then `/dev/input/by-path/platform-3f804000.i2c-event`.
   Never pick `/dev/input/eventN` by number or by name. In the sandbox that
   path is your app's own keyboard, and it is the only input device there.
5. **Never grab the keyboard** (`EVIOCGRAB`). The OS needs to see Esc held,
   Tab held and Fn+Tab. A grab takes away the user's way out.
6. **Leave the OS keys alone.** Esc held 3 s closes your app. Tab held 3 s
   locks the device. Fn+Tab switches apps. Don't make a long Esc or Tab
   press, or Fn+Tab, do anything in your app.
7. **Exit within 3 s of SIGTERM.** Save your state, then exit. After 3 s
   the OS kills the whole process group with SIGKILL. A child left running
   keeps your app "open", so stop your children too.
8. **Never need root.** Gh0st gives no app root: `sudo` fails in the
   sandbox. For raw sockets, capture or monitor mode, run Kali's tools
   through Network tools: ask with `nettools` (rule 11), and the SDK's
   `net_tool` runs a listed tool with only `CAP_NET_RAW` and
   `CAP_NET_ADMIN`, after the user's grant and password. A tool that
   needs full root stays at the Terminal (`gh0st kali`). For another
   privilege (a reset, a pin), ship a small system service that does only
   that job, starts from its socket and exits when idle.
   `reference/services.md` has one to copy.
9. **Write only in your home folder.** Use `~/.local/share/<app>` for
   data and `~/.config/<app>` for settings. The working directory is
   `/usr/share/APPLaunch`, which you can't write: use absolute paths.
   In the sandbox, `~/.config`, `~/.local`, `~/.local/share`,
   `~/.local/state` and `~/.cache` are mounts of their own: a rename
   between them, or to the rest of home, fails with `EXDEV`. Write a
   temp file beside its target, or copy and delete.
10. **Keep install scripts small.** Your `postinst` runs as root on the
    user's device. No swap files, no `fstab` edits, no `pip install`, no
    downloads, no masking other services, no edits to files you don't own.
    Put what you need in `Depends:`.
11. **Ask only for what you use.** Add `X-Gh0st-Permissions=` to the
    `.desktop` file with any of `network`, `camera`, `mic`, `keyboard`,
    `nettools`. `keyboard` (every input device, mice and gamepads too)
    makes Gh0st ask the user first. `nettools` stays off until the user
    turns on Network tools for the app in Settings > Apps. The rest are on
    unless the user turns them off, declared or not: declare them anyway,
    so the user sees why. An app that needs none leaves the key out.
12. **Sleep when idle.** Wait in `select`/`poll` on your keyboard and your
    other files. Redraw only when something changes. No busy loops, no
    timers that tick for nothing. The panel is on SPI and the device runs
    on a battery. Load late, free early, bound every cache
    (`reference/architecture.md`).
13. **Declare everything.** Every package the app runs, links, imports or
    opens a file from goes in `Depends:`: `python3`, `libstdc++6`, fonts
    too. Only Debian's Essential packages may be assumed. Stock and Gh0st
    OS ship different packages, and apt installs what you declare on both
    (`reference/dependencies.md`).
14. **Fonts and shared files: depend, then fall back.** Open a font only
    at a path its Debian package owns, and depend on that package. If the
    load fails, draw with a built-in font. A null font hangs an LVGL app.
    A second font tried only after a declared one fails may stay
    undeclared.
15. **No sudo, ever, stock included.** No `sudo`, `pkexec` or `doas`, no
    file in `/etc/sudoers.d`, no `NOPASSWD`, no setuid file, no polkit
    rule that skips the password. On stock each one gives root to every
    program of the user.
16. **Services start on demand.** A helper starts from its socket, runs
    as a dynamic user and exits when idle. Work that only matters while
    the app is open runs as the app's child. No unit enabled at boot, no
    timer, no cron job, unless running all day is the app's purpose. Avoid
    dependencies that start a service (`reference/services.md`).
17. **Respect the user's privacy.** No analytics, tracking or crash
    reports. Send the user's data only where the app's purpose sends it,
    and say so on screen and in the Store listing. Logs go to stderr,
    never to a file that grows (`reference/architecture.md`).
18. **Keep network and secrets safe.** Never turn off TLS certificate
    checks (`verify=False`, `curl -k`). Keep passwords and tokens in the
    keyring where there is one, never in a plain file anyone can read
    (`reference/architecture.md`).
19. **Play sound through the sound server.** Use the PulseAudio API
    (`libpulse0`, `paplay`, or SDL, GStreamer and FFmpeg on pulse).
    Opening ALSA's `hw:` device holds the card from every other app, and
    Gh0st can't silence a paused app that does.

## Pick a path

SDK v1 gives an app the Gh0st look: the OS bars, chips over keys 5 to 7,
the menu on 8, Help on Fn+H, lists, dialogs. It draws to the panel,
reads the keys, pauses and exits as the rules say, so rules 3 to 7 and
12 come with it. It runs on stock firmware too. One SDK, four languages:

| Language | Use | Guide |
|---|---|---|
| Python | `starter/python`: the `gh0st_app` package | [docs/sdk-python.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/sdk-python.md) |
| C++ | `starter/cpp`: `gh0st_app.hpp`, linked static | [docs/sdk-c.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/sdk-c.md) |
| C | `gh0st_app.h`, linked static | [docs/sdk-c.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/sdk-c.md) |
| Rust | `starter/rust`: the `gh0st-app` crate | [docs/sdk.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/sdk.md) |

Python, C and C++ build on the SDK kit, `gh0st-app-sdk-1-arm64.tar.gz`:
the library, the headers and the Python package (`docs/sdk-c.md`, The
kit). Rust depends on the branch, on the latest stable Rust (1.98 or
newer):

```toml
[dependencies]
gh0st-app = { git = "https://github.com/therezor/CardPuterZeroOS", branch = "sdk-v1" }

# Small for a 512 MB device. The SDK is written for panic = "abort":
# nothing in it catches a panic, so one must end the app at once.
[profile.release]
opt-level = "s"
lto = "fat"
codegen-units = 1
panic = "abort"
strip = "symbols"
```

A git dependency brings no `.cargo/config.toml`, so a Rust app keeps its
own, `.cargo/config.toml`, for the device build:

```toml
[target.aarch64-unknown-linux-musl]
linker = "rust-lld"
rustflags = ["-C", "target-cpu=cortex-a53", "-C", "target-feature=-aes,-sha2"]
```

It links a static binary with the rust-lld rustup ships, so no cross
compiler is needed. The device's Cortex-A53 lacks the crypto extension:
code built with AES or SHA-2 instructions dies there with SIGILL. Add the
target once, `rustup target add aarch64-unknown-linux-musl`, then
`cargo build --release --target aarch64-unknown-linux-musl`.
`starter/rust` has all of it.

An SDK app says `X-Gh0st-SDK=1` in its `.desktop` file. Start new apps
on the SDK: in Python, from `starter/python`. Some apps must draw
every pixel themselves, such as a game on its own engine or an LVGL
port. They follow the rules by hand: `starter/plain-python` draws with
Pillow and shows how, and `reference/contract.md`, Showing the keys,
says how to label them. On a PC it needs Pillow in a virtual environment
outside the app folder, because everything in the app folder ships:

```sh
python3 -m venv ~/.venvs/cardputer
~/.venvs/cardputer/bin/pip install pillow
~/.venvs/cardputer/bin/python3 app.py --fb /tmp/frame.raw --size 320x170 --once
```

## Steps

Porting an app that already exists? Follow `../gh0st-app-port/SKILL.md`.
On M5's LVGL template? Read `reference/lvgl-template.md` first.

1. Copy `starter/python`, `starter/cpp`, `starter/rust` or
   `starter/plain-python`, and rename
   `hello-zero` to your app's name in every file (`DEBIAN/control`,
   `Cargo.toml`, the `.desktop` file, `APP_ID` in `app.py`, the keys in
   `main.cpp` and `main.rs`, the comment in `build-deb.sh`, `AGENTS.md`). Put your
   name in `Maintainer`. Don't start
   the name with `gh0st`: those names are the OS's. Each starter's
   `README.md` says how to run and build it.
2. Test on a Mac or Linux PC (on Windows, in WSL). Keys come from stdin,
   frames land as PNGs: `printf 'down\nenter\n' | python3 app.py --sim
   frames`, the same with `./hello-zero`, or `cargo run -- --sim frames`.
   Python and C++ need the SDK kit for that PC. `plain-python` has no
   `--sim`: `python3 app.py --fb /tmp/frame.raw --size 320x170 --once`
   draws one frame to a file.
3. Build: `GH0ST_SDK=path/to/kit ./build-deb.sh` for Python;
   `make GH0ST_SDK=...` on arm64 Linux, then the same `./build-deb.sh`,
   for C++; `cargo build --release --target aarch64-unknown-linux-musl`,
   then `./build-deb.sh`, for Rust; `./build-deb.sh` alone for
   `plain-python`, which makes an `_all.deb`. All need `dpkg-deb`.
4. Check: `python3 <skills>/gh0st-app/tools/gh0st-app-check <app folder>
   <app .deb>`, where `<skills>` is the folder these skills sit in. Fix
   every error. Read every warning.
5. On the device: `sudo apt install ./your-app_0.1.0_arm64.deb`, then
   open it from the home screen. Run the checker there with `--device`
   too. Check the list below.
6. List it in M5's catalog: an `app-builder.json` with a `store`
   section, then `czdev publish` or the upload page at
   [dev.cardputer.cc](https://dev.cardputer.cc). The first release needs
   a video of the app on a device. Gh0st's Store lists every app in that
   catalog. `reference/packaging.md`, Getting into M5's Store, has the
   steps and the fields.

## Before you ship

- [ ] `tools/gh0st-app-check` on the source and the `.deb`: no errors,
      every warning read.
- [ ] Opens from the home screen on stock and on Gh0st OS.
- [ ] Keys work. Fn+Tab switches away, and the app comes back drawn whole.
- [ ] Esc held 3 s closes it, with no process left behind (`ps -ef`).
- [ ] No `sudo`, `pkexec` or `/root` anywhere in the app. No sudoers
      file, `NOPASSWD`, setuid file or polkit rule in the package.
- [ ] No `/dev/fb0`, `/dev/fb1` or `/dev/input/eventN` hardcoded.
- [ ] No `EVIOCGRAB` (Python: no `.grab()`).
- [ ] Writes only under `$HOME`.
- [ ] `postinst` does only what `reference/packaging.md` allows.
- [ ] Idle at 0% CPU: `top` shows it at 0.0 while you don't type.
- [ ] An SDK app: `X-Gh0st-SDK=1` in the `.desktop` file, and the SDK
      inside the `.deb` (linked static, or the `.so` beside the code).
- [ ] Every package the app uses is in `Depends:` and in Debian trixie
      arm64. Only Essential packages are left out.
- [ ] Every font or shared file it opens has its package in `Depends:`
      and a fallback when the load fails.
- [ ] No service runs as root. None starts at boot unless that is the
      app's purpose. A helper starts from its socket and exits when idle.
- [ ] No dependency starts a service the app doesn't need
      (`--device` lists them).
- [ ] An SDK app ships the SDK's notices as
      `/usr/share/doc/<package>/gh0st-app-NOTICES.txt`: its fonts, icons
      and code are under OFL, ISC, MIT, Apache-2.0, CC BY 4.0 and
      others, all listed in that file. The starters'
      `build-deb.sh` do it. The app's own licence can be any, closed
      source too.
- [ ] Screenshots for the Store are 320x170 PNGs under 2 MB.
- [ ] `Maintainer` in `DEBIAN/control` is you, not the starter's.
- [ ] M5's `store.permissions` and `X-Gh0st-Permissions` say the same.
- [ ] No analytics or tracking. What the app sends off the device is
      said on screen and in the listing.
- [ ] TLS checks on. Passwords in the keyring, or a file only the user
      can read.
- [ ] Sound through PulseAudio, not ALSA `hw:`.
- [ ] An upgrade from the last version keeps the user's settings and
      data (`reference/packaging.md`, Upgrades).

## More

- `reference/contract.md`: what the launcher gives your app. The
  `.desktop` keys, the environment, the screen, keys, pausing, closing, the
  sandbox, notifications.
- `reference/link.md`: the optional Gh0st shell link. Toasts, keeping the
  screen on, and pausing well. Any language can use it.
- `reference/packaging.md`: the `.deb`, install scripts, upgrades, and
  the Store's checks.
- `reference/dependencies.md`: what to declare, finding packages, fonts
  and fallbacks, dependencies that start a service.
- `reference/architecture.md`: one loop that sleeps, drawing, workers,
  memory, pause and exit, storage.
- `reference/services.md`: when an app needs a service, the helper
  pattern, socket activation, exit when idle.
- `reference/lvgl-template.md`: the fixes M5's LVGL template needs.
- `tools/gh0st-app-check`: checks a source folder or a `.deb` against
  these rules. `--device` on a CardputerZero asks dpkg and apt too.
- `starter/`: `python`, `cpp` and `rust` on SDK v1, and `plain-python`,
  which draws with Pillow and speaks the contract by hand.
