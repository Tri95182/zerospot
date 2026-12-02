# ZeroSpot — notes for Claude Code

ZeroSpot is a native Spotify player for the M5Stack CardputerZero: a C++17/LVGL
UI (`src/view/player`, `src/spotify`). Playback goes through Spotify Soloist
(official client, WebSocket API on `127.0.0.1:9878`, `zerotune-soloist.service`,
plays via the bundled Pulse-to-ALSA shim). Sign-in, library and search come
from a bundled go-librespot (HTTP API on `127.0.0.1:3678`, `zerotune-engine.service`). Read `README.md` for the
architecture, controls and configuration.

## The test device

| | |
| --- | --- |
| SSH | `tea@192.168.50.34` (hostname `CardputerZeroTea`), key-based login |
| OS | Debian GNU/Linux 13 (trixie), kernel 6.18 `rpi-v8`, aarch64 |
| RAM | ~352 MB total, ~100–140 MB available: watch memory use |
| Sound | card 0 `vc4hdmi` (HDMI, not used), card 1 `ES8389Audio` (speaker / 3.5 mm jack). The launcher picks `plughw:CARD=ES8389Audio` |
| Keyboard | evdev device `tca8418c`. Arrow legends on F/Z/X/C, media keys on Q/W/E/A/S/D (Fn layer), OK = Enter, DEL = Backspace, side TAB button |
| Engine service | `zerotune-engine.service` (go-librespot, DynamicUser), state in `/var/lib/private/zerotune`, cache in `/var/cache/private/zerotune` |
| Soloist | `zerotune-soloist.service` (DynamicUser), binary `/var/lib/private/zerotune-soloist/bin/soloist` (downloaded by `zerotune-soloist-update.service` as Soloist's own unprivileged user — `sudo zerotune-soloist update` starts it; timer `zerotune-soloist-update.timer`; `zerotune-soloist-installed.path` starts Soloist when a build lands), key in `/etc/zerotune/soloist.env` (root, 0600), state `/var/lib/private/zerotune-soloist` |
| Phone setup | `zerotune-setup.service` (DynamicUser, port 8088): page for the Soloist API key, opened from the Cardputer screen (PIN in the QR). Saves to `/var/lib/private/zerotune-setup/soloist.env`; `zerotune-soloist-key.path` restarts Soloist (via a non-root unit that Conflicts= with Soloist and starts it again with OnSuccess=). `POST /local/relogin` (loopback) writes `relogin.request`; `zerotune-engine-relogin.path` stops the engine, deletes its `state.json`/`credentials.json` as the engine's own dynamic user, and starts it again (sign-in QR again). No ZeroSpot service runs as root |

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
   `ssh -o BatchMode=yes -t tea@192.168.50.34 zerotune-update`
   (`zerotune-update --check` = report only). The app's name is ZeroSpot; package, services and paths keep the `zerotune` id. Before `zerotune-update` exists
   on the device, use:
   `ssh -t tea@192.168.50.34 "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerotune/main/tools/install.sh | bash"`
4. Useful device commands (all over ssh):
   - `journalctl -u zerotune-engine -n 50 --no-pager`
   - `systemctl status zerotune-engine --no-pager`
   - `curl -s localhost:3678/status`, `curl -s localhost:3678/auth/code`
   - `sudo zerotune-soloist status`, `journalctl -u zerotune-soloist -n 50 --no-pager`
   - Soloist's own CLI: `/var/lib/private/zerotune-soloist/bin/soloist ctl status` may need its
     data dir; the health report (`zerotune-update --check`) probes the WebSocket.
   - `cat /var/lib/private/zerotune/config.yml` (needs sudo)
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
  the phone setup page, or runs `sudo zerotune-soloist set-key` themselves).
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
