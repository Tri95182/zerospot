# ZeroSpot — notes for Claude Code

ZeroSpot is a native Spotify player for the M5Stack CardputerZero: a C++17/LVGL
UI (`src/view/player`, `src/spotify`). Playback goes through Spotify Soloist
(official client, WebSocket API on `127.0.0.1:9878`, `zerospot-soloist.service`,
plays via the bundled Pulse-to-ALSA shim). Sign-in, library and search come
from a bundled go-librespot (HTTP API on `127.0.0.1:3678`, `zerospot-engine.service`). Up Next
(list order, queue, shuffle, repeat) is `zerospot-queue.service` (`src/queue`, HTTP on
`127.0.0.1:3679`), which feeds Soloist one song at a time. Read `README.md` for the
architecture, controls and configuration.

## The test device

| | |
| --- | --- |
| SSH | `tea@192.168.50.34` (hostname `CardputerZeroTea`), key-based login |
| OS | Debian GNU/Linux 13 (trixie), kernel 6.18 `rpi-v8`, aarch64 |
| RAM | ~352 MB total, ~100–140 MB available: watch memory use |
| Sound | card 0 `vc4hdmi` (HDMI, not used), card 1 `ES8389Audio` (speaker / 3.5 mm jack). The launcher picks `plughw:CARD=ES8389Audio` |
| Keyboard | evdev device `tca8418c`. Arrow legends on F/Z/X/C (in text fields they type letters and Fn+Z/F/X/C are the arrows), media keys on Q/W/E/A/S/D (Fn layer), OK = Enter, DEL = Backspace, side TAB button. Key layout: README "Controls" (3–9 playback row, 0 Go to, A album, 2 playlist, P play, R safe, Del removes, H help, K setup menu) |
| Engine service | `zerospot-engine.service` (go-librespot, DynamicUser), state in `/var/lib/private/zerospot`, cache in `/var/cache/private/zerospot` |
| Soloist | `zerospot-soloist.service` (DynamicUser), binary `/opt/zerospot/soloist/soloist`, owned by the unprivileged `zerospot` system user (sysusers.d), downloaded by `zerospot-soloist-update.service` (`User=zerospot`; timer, OnFailure, or `sudo zerospot-soloist update`); `zerospot-soloist-installed.path` starts Soloist when a build lands. The DynamicUser state dir (ci46–50) wasn't executable on the device, /opt is. No service may run as root: the store rejects it, key in `/etc/zerospot/soloist.env` (root, 0600), state `/var/lib/private/zerospot-soloist` |
| Phone setup | `zerospot-setup.service` (DynamicUser, port 8088): page for the Soloist API key, opened from the Cardputer screen (20-character setup code in the QR fragment; the phone encrypts the key with it; other devices are dropped while closed). Saves to `/var/lib/private/zerospot-setup/soloist.env`, then touches `/run/zerospot-setup/soloist-restart`: `zerospot-soloist-restart.path` → `.service` (Conflicts= + OnSuccess=Soloist) has systemd restart Soloist. Sign-out: app POSTs `/local/sign-out` (loopback only) → `/run/zerospot-setup/sign-out` → `zerospot-engine-signout.service` (engine's DynamicUser, `zerospot-engine-launch --sign-out`). No sudo or password anywhere in the app (removed in ci78). R on the key page POSTs `/local/restart-soloist` |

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
3. Install on the device and get the health report:
   `ssh -o BatchMode=yes -t tea@192.168.50.34 zerospot-update`
   (`zerospot-update --check` = report only). Everything is named zerospot (renamed from zerotune; the postinst moves old state over). Before `zerospot-update` exists
   on the device, use:
   `ssh -t tea@192.168.50.34 "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash"`
4. Useful device commands (all over ssh):
   - `journalctl -u zerospot-engine -n 50 --no-pager`
   - `systemctl status zerospot-engine --no-pager`
   - `curl -s localhost:3678/status`, `curl -s localhost:3678/auth/code`
   - `sudo zerospot-soloist status`, `journalctl -u zerospot-soloist -n 50 --no-pager`
   - Soloist's own CLI: `/var/lib/private/zerospot-soloist/bin/soloist ctl status` may need its
     data dir; the health report (`zerospot-update --check`) probes the WebSocket.
   - `cat /var/lib/private/zerospot/config.yml` (needs sudo)
   - `free -m`, `aplay -l`
   - Run the UI from a shell only if the launcher is not using the screen;
     prefer asking the user what the screen shows. `PrtSc` in the app saves a
     PNG screenshot (path shown in a toast) that you can `scp` back and view.

## Status (2026-11-30)

- Verified on device: package installs, dependencies resolve, ES8389 card
  auto-detected, keyboard device found.
- Bug fixed in build ci6 (`c559206`): engine crash loop "neither
  $XDG_CONFIG_HOME nor $HOME are defined" (DynamicUser has no HOME).
- Bug fixed in build ci7 (`82f3118`): rebuilt packages kept the same version,
  so apt didn't install them; now `--reinstall` and unique CI revisions.
- go-librespot: sign-in and library work on the device, but Spotify refuses
  its audio, so playback moved to Spotify Soloist (WebSocket client in
  `src/spotify/soloist_client.*`, mocked by `tools/mock_engine.py --soloist-port`).
- NOT yet verified on device: Soloist download/start with the shim, Soloist
  linking via the phone's device picker, memory with both daemons running, engine running with the HOME fix, Spotify
  pairing, audio output, the UI on the LCD, key mapping (arrows, media keys),
  album art (JPEG decode), memory headroom.

## Rules

- Never type, print or store passwords or the Soloist API key (the user enters it on
  the phone setup page, or runs `sudo zerospot-soloist set-key` themselves).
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
  `tools/build-engine.sh`. 0002 (ZeroSpot's own autoplay, ci86-ci94) was
  removed in ci95: Spotify's own autoplay in Soloist carries on after Up
  Next's list; Up Next does repeat one there itself (Spotify ignores repeat
  in its autoplay) and never takes playback over. Go can't build
  here (no module downloads): CI compiles it.
- PipeWire images (2nd Cardputer `pi@192.168.1.24`, user pi, PipeWire 1.4
  with a speaker filter chain holding the card): the app starts
  `zerospot-pulse-relay` as the login user (127.0.0.1:4713, lets in only
  Soloist's account, forwards to the user's PipeWire socket; XDG autostart
  entry for later logins). The Soloist launcher then uses the system libpulse
  + `libzerospot-hide-key.so` instead of the shim (README "Sound with
  PipeWire"). ci88-89's drop-in opened PipeWire itself on TCP for every
  account; the app removes it.
- Security (ci90+): Soloist's service has `ProtectProc=invisible` (its
  command line holds the API key); never print process command lines in
  reports. Setup's /local routes refuse requests with an Origin header and
  peers that aren't login users (uid via /proc/net/tcp,
  `src/common/loopback_peer.h`). Releases are signed once
  `packaging/zerospot-release.pub` is committed (`tools/make-signing-key.sh`,
  secret `ZEROSPOT_SIGNING_KEY`); `zerospot-update` then refuses unsigned
  packages. Actions, LVGL and fmt are pinned by commit. No root anywhere:
  the UI-at-boot system service option was removed.
- Store contract (CardputerZero Template/AppBuilder): no systemd service may run
  as root; `tools/validate_app_builder.py --deb dist/*.deb` (also in CI) must pass.
  Bump `project(VERSION)` and `app-builder.json` `version` together.
