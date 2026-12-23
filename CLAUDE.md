# ZeroSpot — notes for Claude Code

ZeroSpot is a native Spotify player for the M5Stack CardputerZero: a C++17/LVGL
UI (`src/view/player`, `src/spotify`). Since 1.1 (ci97+) the app starts its
helpers as its own children, as the user, only while it is open, and stops
them (and the music) when it closes (`src/app/helpers.cpp`; no systemd units,
no system accounts, nothing at boot, no root). The helpers, in `/usr/lib/zerospot`:
Spotify Soloist (official client, WebSocket on `127.0.0.1:9878`, plays through
PipeWire/PulseAudio with the system libpulse; downloaded into
`~/.local/share/zerospot/soloist` by `zerospot-soloist-fetch`), go-librespot
(sign-in, library, search; HTTP `127.0.0.1:3678`), Up Next (`zerospot-queue`,
`src/queue`, HTTP `127.0.0.1:3679`, feeds Soloist one song at a time) and the
phone setup page (`zerospot-setup`, port 8088, only while the key page is
open). It follows the Gh0st OS app rules (`.claude/skills/gh0st-app`): shell
link (`src/app/gh0st_link.*`), poll() main loop, event-mode keyboard,
`LV_OS_NONE`. Read `README.md` for the architecture, controls and configuration.

## The test device

| | |
| --- | --- |
| SSH | `tea@192.168.50.34` (hostname `CardputerZeroTea`), key-based login |
| OS | Debian GNU/Linux 13 (trixie), kernel 6.18 `rpi-v8`, aarch64 |
| RAM | ~352 MB total, ~100–140 MB available: watch memory use |
| Sound | card 0 `vc4hdmi` (HDMI, not used), card 1 `ES8389Audio` (speaker / 3.5 mm jack). The launcher picks `plughw:CARD=ES8389Audio` |
| Keyboard | evdev device `tca8418c`. Arrow legends on F/Z/X/C (in text fields they type letters and Fn+Z/F/X/C are the arrows), media keys on Q/W/E/A/S/D (Fn layer), OK = Enter, DEL = Backspace, side TAB button. Key layout: README "Controls" (3–9 playback row, 0 Go to, A album, 2 playlist, P play, R safe, Del removes, H help, K setup menu) |
| Files (per user) | `~/.local/share/zerospot` (engine login `engine/`, Soloist download `soloist/`, `soloist-data/`), `~/.config/zerospot` (`zerospot.conf`, `soloist.env` key file 0600 when no keyring), `~/.cache/zerospot` (audio cache, art, lyrics). Key in the keyring via `secret-tool` where one answers (marker `key-in-keyring`) |
| Helpers | Children of `zerospot` while it is open: `zerospot-engine-launch` (go-librespot), `zerospot-soloist-launch` (exit 10 = not downloaded, 11 = no key), `zerospot-queue`, `zerospot-setup` (key page only). Output goes to the app's stderr with a `zerospot[<name>]:` prefix (journal: `journalctl --user -u APPLaunch`) |
| Phone setup | Started for the key page, stopped after. Saves to `~/.config/zerospot/soloist.env`; the app moves it into the keyring and restarts Soloist itself. Sign-out: the app stops the engine, deletes `engine/state.json` + `credentials.json`, starts it again. `/local` routes answer only the same uid (and refuse root) |
| 1.0.x leftovers | `postinst` stops the old `zerospot-*` units, removes their links, `/var/lib/private/zerospot*`, `/opt/zerospot`, `/etc/zerospot/soloist.env` and the `zerospot` system account; the app removes the old relay autostart entry and stops a running relay |

The development PC is Windows (PowerShell). Use `ssh -o BatchMode=yes` so a
missing key fails instead of waiting for a password prompt.

## Dev loop

1. Change code. Run local checks you can (see README "Tests"; the engine
   client test needs only g++ and Python).
2. Commit and push to `main`. GitHub Actions (`.github/workflows/build.yml`)
   runs tests, builds the engine natively on an arm64 runner (Debian trixie
   container), builds the `.deb` (version `1.0.0-rev1+ci<run>`), and
   publishes it as the `latest` release. Wait for it:
   `gh run watch --exit-status` (or `gh run list -L 1`).
3. Install on the device and get the health report (a dev tool, not in the
   package since 1.1):
   `ssh -o BatchMode=yes -t tea@192.168.50.34 "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash"`
   (append `-s -- --check` for the report only). Then ask the user to open
   ZeroSpot from the launcher: nothing runs until the app is open.
4. Useful device commands (all over ssh):
   - `journalctl --user -u APPLaunch -n 80 --no-pager | grep zerospot` (app + helpers)
   - `pgrep -x zerospot`, `ps -o pid,rss,comm --ppid $(pgrep -x zerospot)`
     (names only: Soloist's command line holds the API key)
   - `curl -s localhost:3678/status`, `curl -s localhost:3678/auth/code` (app open)
   - `ls -la ~/.local/share/zerospot ~/.config/zerospot` (never print `soloist.env`)
   - `pactl info`, `free -m`
   - Run the UI from a shell only if the launcher is not using the screen;
     prefer asking the user what the screen shows. `PrtSc` in the app saves a
     PNG screenshot (path shown in a toast) that you can `scp` back and view.
   - Local end-to-end run without a device: build natively, then
     `LD_PRELOAD` a fake framebuffer/keyboard and fake helpers (see the 1.1
     work: `/tmp/e2e` pattern: `ZEROSPOT_LIBEXEC` points at a folder of
     helper programs).

## Status (2026-12-21)

- 1.1 (ci97+): rebuilt for Gh0st OS and app-owned helpers. Tested locally only
  (helper supervisor tests, setup page tests, headless UI, a native end-to-end
  run with a fake Gh0st shell: hello, pause/paused at ~0 CPU, resume redraw,
  close-hint, SIGTERM in 0.2 s with no helper left; stock: Esc held 3 s
  closes). NOT yet verified on a device: install over 1.0 (postinst cleanup),
  Soloist download as the user, playback through PipeWire on both
  Cardputers, keyring on Gh0st OS, `$LV_LINUX_FBDEV_DEVICE`/`/dev/fb_lcd` on
  stock, the Gh0st OS shell link on a real Gh0st OS.

Earlier:

- Verified on device: package installs, dependencies resolve, ES8389 card
  auto-detected, keyboard device found.
- Bug fixed in build ci6 (`c559206`): engine crash loop "neither
  $XDG_CONFIG_HOME nor $HOME are defined" (DynamicUser has no HOME).
- Bug fixed in build ci7 (`82f3118`): rebuilt packages kept the same version,
  so apt didn't install them; now `--reinstall` and unique CI revisions.
- go-librespot: sign-in and library work on the device, but Spotify refuses
  its audio, so playback moved to Spotify Soloist (WebSocket client in
  `src/spotify/soloist_client.*`, mocked by `tools/mock_engine.py --soloist-port`).
- (1.0) NOT yet verified on device: Soloist download/start with the shim, Soloist
  linking via the phone's device picker, memory with both daemons running, engine running with the HOME fix, Spotify
  pairing, audio output, the UI on the LCD, key mapping (arrows, media keys),
  album art (JPEG decode), memory headroom.

## Rules

- Never type, print or store passwords or the Soloist API key (the user enters it on
  the phone setup page).
- Never type or store passwords. The user approves the Spotify pairing
  (`/auth/code` URL / spotify.com/pair) on their phone; ask them to.
- Ask the user before changing anything on the device outside ZeroSpot
  (other packages, system config, sudoers, reboots).
- Bump nothing by hand: CI sets the package revision. Keep commits small and
  push only when local checks pass.
- go-librespot is GPL-3.0 and pinned in `tools/build-engine.sh`
  (`ENGINE_COMMIT`); if you change the pin, verify the API endpoints the
  client uses still exist (`api-spec.yml` in that repo).
- Spotify's terms: no feature that saves decrypted audio or bypasses Premium.
- Engine patches (`packaging/engine-patches/`): 0001 hides the engine from
  Connect, 0003 refuses API requests from web pages (Origin header) and
  non-loopback Host names (DNS rebinding); its Go tests run in
  `tools/build-engine.sh`. 0002 adds `GET /context/autoplay` (`recent=` played
  song URIs, `context_uri=` the list that ended): the songs that follow, from
  Spotify's autoplay or else the last song's radio, without repeats, in the
  shape of `/context/tracks`; 404 when neither has any. Up Next uses it with
  `[playback] autoplay=upnext` (`zerospot-queue --autoplay`, or `POST
  /autoplay {"mode"}` while it runs); not yet tried on a device. With
  `autoplay=spotify` (the default), or when it gives no songs, Spotify's own
  autoplay in Soloist carries on after Up Next's list; Up Next does repeat
  one there itself (Spotify ignores repeat in its autoplay) and never takes
  playback over. Go can't build
  here (no module downloads): CI compiles it.
- Gh0st OS rules (1.1+): no systemd units, timers or system accounts; no
  `systemctl` from the app; helpers only as the app's children
  (`PR_SET_PDEATHSIG`, stopped within ~1.5 s of SIGTERM); sound only through
  the PulseAudio API (never `hw:`/`plughw:`; the ALSA shim and the PipeWire
  relay were removed); screen from `$LV_LINUX_FBDEV_DEVICE` or `/dev/fb_lcd`
  (never fb0); keyboard from `$LV_LINUX_KEYBOARD_DEVICE` or its stable names,
  never grabbed; Gh0st owns held Esc, Tab, Fn+Tab, volume, mute, brightness
  and screenshot keys. Check with
  `python3 .claude/skills/gh0st-app/tools/gh0st-app-check .` (and on the .deb).
- Security: Soloist's API key never in a log, a report or a command line
  (`libzerospot-hide-key.so` blanks `/proc/<pid>/cmdline`; never print
  process command lines). Setup's /local routes refuse an Origin header and
  any uid but its own (`src/common/loopback_peer.h`) and it refuses to run
  as root. Releases are signed once `packaging/zerospot-release.pub` is
  committed (`tools/make-signing-key.sh`, secret `ZEROSPOT_SIGNING_KEY`);
  `tools/install.sh` then refuses unsigned packages. Actions, LVGL and fmt
  are pinned by commit.
- Store contract (CardputerZero Template/AppBuilder):
  `tools/validate_app_builder.py --deb dist/*.deb` (also in CI) must pass
  (its maintainer-script scan forbids `rm` of literal system paths: use a
  variable). Bump `project(VERSION)` and `app-builder.json` `version` together.
