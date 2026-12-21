---
name: gh0st-app-port
description: Port an existing M5Stack CardputerZero app so it runs on stock firmware and on Gh0st OS and follows the gh0st-app rules. Use when an app needs sudo or root, hardcodes /dev/fb0 or /dev/input/eventN, grabs the keyboard, hangs or shows boxes on Gh0st (missing fonts), changes the system from postinst, runs a root or always-on service, or comes from M5's LVGL template.
---

# Port an app to the rules

An app written for stock firmware often runs as root, picks devices by
number, loads files other packages own without saying so, and changes the
system from its install scripts. On Gh0st OS such an app fails to start
or hangs, and on any device it costs memory and battery. This is the
procedure to bring one into line.

It needs the `gh0st-app` skill beside this one: the rules are in
`../gh0st-app/SKILL.md`, the details in `../gh0st-app/reference/`, and
the checker in `../gh0st-app/tools/`. Below, `<skills>` is the folder the
skills sit in, such as `.claude/skills`; run the commands from the app's
folder. Follow the steps in order. An app
is done only when the checker shows no errors and every box in
`../gh0st-app/SKILL.md`, Before you ship, is ticked.

## 1. Find what breaks

Run the checker on the source and on the `.deb`, if there is one:

```sh
python3 <skills>/gh0st-app/tools/gh0st-app-check .
python3 <skills>/gh0st-app/tools/gh0st-app-check path/to/app_1.0_arm64.deb
```

Every error needs a fix from step 2. Read every warning and note: each
one names a file and line. The checker reads code, so it misses what is
only decided at run time. Search for these by hand too:

```sh
grep -rnE 'sudo|pkexec|doas|NOPASSWD|/root\b|setuid|geteuid' .
grep -rnE '/dev/fb[0-9]|/dev/input/event|/proc/bus/input|/proc/fb' .
grep -rnE 'EVIOCGRAB|\.grab\(\)' .
grep -rnE '/usr/share/(fonts|sounds)|\.ttf|\.ttc|\.otf' .
grep -rnE 'sleep|usleep|lv_delay_ms|timer' .
grep -nE 'systemctl|pip|wget|curl|fstab|swap|usermod|mask|/etc/' DEBIAN/*inst DEBIAN/*rm
```

A CMake app has no `DEBIAN/` folder: CPack takes its install scripts
from `CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA`, and its units from the
`install()` lines. Search those files instead.

Ask the user before you choose anything that is theirs: the package
name, the maintainer, the licence, Store text. Don't invent them. Leave
a clear `TODO` and say so in your report.

If the app is on M5's LVGL template, read
`../gh0st-app/reference/lvgl-template.md` now: it has the fixes that
template needs.

Then run the app once on the device with logs on (Gh0st OS: Settings >
Privacy > Keep logs) and read `journalctl --user -u gh0st -f`. A permission
error there names the next thing to fix.

## 2. Fix each problem

| You find | Why it fails or hurts | Fix |
|---|---|---|
| `sudo`, `pkexec` or `doas` in `Exec` or the code | No app gets root. `sudo` fails in the Gh0st sandbox, so the app quits at once | Run the app as the user. Move the privileged work into a helper (step 3) |
| A file in `/etc/sudoers.d`, a `NOPASSWD` line, a setuid file, a polkit rule | It gives root without a password to every program of the user, on stock too | Remove it. Move the privileged work into a helper (step 3) |
| A root service written by `postinst` into `/etc/systemd/system`, enabled at boot | It runs all day outside any sandbox, and apt never removes it | Ship the unit in the `.deb` under `/usr/lib/systemd/system`, as a dynamic user, started by its socket (`services.md`) |
| A unit shipped in the package that runs the app itself, or runs as root, with `WantedBy=multi-user.target` | The app starts at boot, as root, beside the launcher | Remove it. The launcher starts the app. A helper starts from its socket (`services.md`) |
| `postinst` makes a swap file, edits `/etc/fstab` or other files it doesn't own | It changes the whole system and fills the user's card | Remove it. Use less memory (`architecture.md`) |
| `postinst` runs `pip install`, `apt install`, `wget` or `curl` | Install fails offline, downloads unchecked code as root, can break Debian's Python | Put Debian packages in `Depends:`, or vendor the library in the app's folder |
| `postinst` masks, stops or disables another package's service | It breaks something the user installed | Remove it. Pick a free port or a different resource |
| `postinst` adds the user to groups | Every app the user runs gets those groups too | Add only a group the app needs. Never `sudo`, `adm` or `disk` |
| A font, sound or data file opened by path, its package not in `Depends:` | The file is on one image and not the other. LVGL hangs on a null font | Depend on the package that owns it and fall back when the load fails (`dependencies.md`) |
| `python3`, a library or a command used but not in `Depends:` | Only Debian's Essential packages are on every image | Add each package. The checker lists them |
| A dependency that starts a service (`avahi-daemon`, `mosquitto`, `openssh-server`) | It runs all day on every device with the app | Use the client or library package instead (`dependencies.md`) |
| Data under `/root`, `/opt`, `/var/lib` or the app's install folder | The app can't write there | `~/.local/share/<app>` for data, `~/.config/<app>` for settings, paths from `$HOME` |
| `/dev/fb0` or `/dev/fb1` | The number changes between boots and setups | `$LV_LINUX_FBDEV_DEVICE`, then `/dev/fb_lcd`. Size and stride from the driver |
| `/dev/input/eventN`, a search by device name, or `/proc/bus/input/devices` | In the Gh0st sandbox only the app's own keyboard exists, at known paths | `$LV_LINUX_KEYBOARD_DEVICE`, then `/dev/input/cardputer-zero-internal`, then `/dev/input/by-path/platform-3f804000.i2c-event` |
| `EVIOCGRAB` or `.grab()` | It takes Esc held, Tab held and Fn+Tab from the OS: the user can't leave | Never grab |
| A long Esc or Tab press does something in the app | The OS owns both | Use other keys |
| Analytics, tracking or crash reports; user data sent without saying so | It breaks the user's trust, and Gh0st OS is built for privacy | Remove it. Send only what the app's purpose needs, and say so on screen and in the listing |
| `verify=False`, `curl -k`, `CURLOPT_SSL_VERIFYPEER` 0 | Anyone on the network can read and change the traffic | Keep certificate checks on. Fix the server's certificate instead |
| A password or token in a plain file or in the code | Any program of the user can read it | The keyring (`contract.md`, D-Bus services), or a file with mode 0600 where there is no keyring |
| Sound through ALSA `hw:` or `plughw:` | It holds the card from other apps, and Gh0st can't park it on pause | The PulseAudio API (`contract.md`, Sound) |
| A log file that grows | It fills the card and keeps what the user didn't ask to keep | Log to stderr |
| SIGTERM ignored, or children left running | After 3 s the OS kills the whole group, and unsaved work is lost | Handle SIGTERM: save, stop children, exit |
| A loop that sleeps a few milliseconds, or redraws on a timer | It drains the battery and holds the SPI bus | Wait in `poll`/`select`. Redraw only on a change (`architecture.md`) |
| A timer unit or a cron job | It wakes the device all day | Do the work while the app is open, or on demand through a socket |
| Units or files installed but not removed | They stay after the app is gone | Ship every file in the `.deb`. `prerm` disables every unit it enabled |
| A file in a shared folder not named after the package (`template.png`) | Two apps own one file and apt refuses the second | Name it `<package>...`. Shared folders: `/usr/share/APPLaunch/{applications,bin,apps,share/images}`, `/usr/share/doc`, `/etc`, `/usr/bin`, and the folder you make in `/usr/share` or `/usr/lib`. M5's Store rejects the last four unless they start with the package name. An app already in the Store keeps its `.desktop` name: Gh0st's Store tells the app by it |

The `reference/` paths above are in `../gh0st-app/reference/`.

## 3. Split out the privileged part

Most ports need this step. List every action that fails without root:
raw sockets, monitor mode, iptables, a USB reset, a GPIO the user's
groups don't reach. Then pick, in this order:

1. Do it as the user after all: many devices only need the user's groups.
2. A network tool from Kali: the `nettools` permission and the SDK's
   `net_tool`, on Gh0st OS.
3. A small helper service, started by its socket, as a dynamic user with
   only the capabilities its job needs, that exits when idle. It offers a
   short, fixed list of commands and checks every argument: any app the
   user runs can reach its socket.

`../gh0st-app/reference/services.md` has the units, a helper and the
install scripts to copy.

## 4. Move to the SDK, if you can

An app that draws its own UI keeps working once steps 1 to 3 are done.
Moving it to SDK v1 gives it the Gh0st look, and the SDK takes care of
the screen, the keys, pausing and exit. A Python app keeps its logic and
replaces its drawing with `gh0st_app` pages (`../gh0st-app/starter/python`).
A C or C++ app does the same with `gh0st_app.h` or `gh0st_app.hpp`. An
app on its own engine, such as a game, stays as it is and follows the
rules by hand (`../gh0st-app/starter/plain-python`).

## 5. Test

1. The checker, on the source and the `.deb`: no errors.
2. `--sim` on a PC, for an SDK app: keys from stdin, frames as PNGs.
3. Install the `.deb` on the device and open the app from home.
4. On the device: copy `<skills>/gh0st-app/tools/gh0st-app-check` and
   the `.deb` over (`scp`), then `python3 gh0st-app-check --device
   app.deb`. It asks dpkg who owns every file the app opens, and lists
   the services your `Depends:` would bring.
5. Install the last released version, use it, then install the new one:
   settings and data must survive (`packaging.md`, Upgrades).
6. Go through `../gh0st-app/SKILL.md`, Before you ship. Every box must
   pass.
7. Remove the app with `sudo apt purge` and check nothing is left:
   `systemctl list-unit-files | grep <app>`, `ls /etc/systemd/system`.

Then tell the user what changed and why, in a short list: each problem,
its fix, and anything left for them to decide.
