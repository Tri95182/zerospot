# What the launcher gives your app

This is the stock APPLaunch contract as Gh0st OS keeps it, plus what Gh0st
adds. The full text is in the Gh0st OS repo:
[docs/apps.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/apps.md)
and
[docs/isolation.md](https://github.com/therezor/CardPuterZeroOS/blob/main/docs/isolation.md).

## The `.desktop` file

Put it in `/usr/share/APPLaunch/applications/<name>.desktop`. Only the
`[Desktop Entry]` group counts. `true`, `True` and `1` mean true.

| Key | What it does |
|---|---|
| `Type` | Must be `Application` |
| `Name` | Shown on the home screen. Required, at most 128 bytes |
| `Exec` | The command. Required, at most 512 bytes. See below |
| `Icon` | A PNG path, absolute or relative to `/usr/share/APPLaunch`. Stock hides an app without one. 100x100 to 256x256 works |
| `Comment` | One line about the app |
| `TryExec` | A program that must exist, or the entry is hidden |
| `Terminal` | `true` runs `Exec` inside the terminal |
| `Sysplause` | With `Terminal=true`: wait for a key after the command ends. On by default; `false` closes at once |
| `MimeType` | File types the app opens, `;` between them. `Exec` then takes `%f`, `%F`, `%u` or `%U` |
| `NoDisplay` | `true` keeps it off the home screen; it can still open files |
| `Hidden` | `true` drops the entry |
| `X-Gh0st-Permissions` | What the app needs: `network`, `camera`, `mic`, `keyboard`, `nettools`, `;` between them. A request, not a grant |
| `X-Gh0st-Background` | `true`: may keep running behind other apps by default. Only for an app on the shell link (`link.md`) |
| `X-Gh0st-Screen` | `any`: the app lays out on any screen size. On a TV it then gets a screen the size of its window |
| `X-Gh0st-SDK` | The SDK major the app is built on, digits only: `1` for SDK v1. A Gh0st OS that knows the key but not that major says it needs a newer one and doesn't open the app; one from before the key ignores it. Leave it out for an app on this contract alone |

`X-Gh0st-Sandbox` works only for the OS's own apps.

**`Exec` rules.** It must not contain `| & ; < > $ \`, a backtick or a line
break. Its first word is an absolute path to an executable file, or one of
`bash python3 vim vi nano sh`. If the rule fails, the app never shows.
Gh0st runs it as `/bin/sh -c "<Exec>"`, like stock. Two entries with the
same `Exec` show once.

A good pattern is a small launcher script:

```ini
Exec=/usr/share/APPLaunch/bin/myapp
```

```sh
#!/bin/sh
exec python3 /usr/share/APPLaunch/apps/myapp/main.py "$@"
```

## The environment

| Variable | Value |
|---|---|
| `LV_LINUX_FBDEV_DEVICE`, `APPLAUNCH_LINUX_FBDEV_DEVICE` | The screen, usually `/dev/fb_lcd` |
| `LV_LINUX_KEYBOARD_DEVICE`, `APPLAUNCH_LINUX_KEYBOARD_DEVICE` | The keyboard's evdev node |
| `APPLAUNCH_LINUX_KEYBOARD_MAP` | The Sym layer's keymap file |
| `GH0ST_SHELL_FD` | Gh0st only: your end of the shell link (`link.md`) |
| `PULSE_PROP` | Gh0st only: names your sound streams |

The working directory is `/usr/share/APPLaunch`. Stdin is `/dev/null`.
Stdout and stderr go to the journal. On Gh0st OS the journal keeps
nothing until you turn on Settings > Privacy > Keep logs; then read it with
`journalctl --user -u gh0st -f`. On stock use
`journalctl --user -u APPLaunch -f`.

No variable gives the screen size. Ask the driver.

## The screen

- 320x170 pixels, RGB565 little-endian, 16 bits per pixel.
- Open the path in `$LV_LINUX_FBDEV_DEVICE`. If it is unset, try
  `/dev/fb_lcd`. Don't assume `fb0` or `fb1`: the number changes, and on a
  TV a virtual screen stands in.
- Read `xres`, `yres` and `bits_per_pixel` with `FBIOGET_VSCREENINFO`, and
  `line_length` (the row stride) with `FBIOGET_FSCREENINFO`. Write rows at
  the stride.
- `mmap` the device and write into it. The driver sends what changed to the
  panel about 4 ms later on Gh0st OS, 50 ms later on stock. No `fsync` needed.
- You draw all 170 rows. Gh0st may lay a strip over your top 18 rows (Esc
  or Tab held, low battery) and toasts above the bottom bar. Draw as if
  they weren't there: the OS puts your pixels back when they go.
- Under the screen sit keys 4 to 8. If you show labels for them, centre
  them at x = 49, 105, 161, 217 and 273.

## Keys

- Read `struct input_event` from the keyboard node: 24 bytes on arm64,
  `llHHi` in Python's `struct`. Type 1 is a key. Value 1 is down, 0 up,
  2 a repeat. Ignore other types, `EV_MSC` included.
- Other keys send the standard Linux codes (`linux/input-event-codes.h`):
  Space is 57, A is 30, Enter 28, Esc 1.
- Fn and Sym are applied by the driver. Fn+F, Fn+X, Fn+Z and Fn+C arrive as
  Up, Down, Left and Right. Fn+K arrives as Home (102). Fn itself is 389
  (`KEY_DVD`), Sym is 383 (`KEY_CD`). Sym keys send codes listed in
  `$APPLAUNCH_LINUX_KEYBOARD_MAP`.
- Under Gh0st, in the sandbox, `/dev/input` holds one device: a keyboard
  made for your app, named "gh0st app keyboard". Its paths are
  `/dev/input/cardputer-zero-internal` and
  `/dev/input/by-path/platform-3f804000.i2c-event`, plus one `eventN` with a
  number you can't predict. The OS types into it only while your app is in
  front.
- Reading `/sys/class/input` or `/proc/bus/input/devices` shows the real
  devices, but their nodes are not in your `/dev`. Don't pick by name.
- You may read `SYN_DROPPED` after a pause. Drop what you were reading and
  go on.
- A mouse, touchscreen or gamepad needs `X-Gh0st-Permissions=keyboard`.
  Gh0st asks the user before the first open. With it the app sees the real
  `/dev/input` and the real keyboard. It still must not grab it.
- Keys the OS keeps: Esc held 3 s (close), Tab held alone 3 s (lock),
  Fn+Tab (switch apps) and the key that wakes a dark screen. It also acts
  on the volume, mute, brightness and screenshot keys. In the sandbox your
  keyboard gets the Fn of Fn+Tab but never the Tab. With the real keyboard
  you see both, then the app is paused.

## Showing the keys

An SDK app gets the bars and key chips from the SDK. An app that draws
itself shows its keys the same way, so it feels like the rest:

- Keys 4 to 8 sit under the screen. Label the ones that do something on
  this page along the bottom, centred over the key (x above). Leave a
  key blank when it does nothing here.
- A short Esc goes back a page, and quits on the first page.
- One key, or Fn+H, opens a help page that lists every key and what it
  does.

## Sound

- Play through the sound server: the PulseAudio API (`libpulse0`;
  `paplay` from `pulseaudio-utils`; SDL, GStreamer or FFmpeg with pulse
  output). Gh0st OS runs PipeWire, which speaks it. Depend on the client
  package, never on a server.
- Never open ALSA's `hw:` or `plughw:` device. It holds the sound card
  from every other app, and Gh0st can't park a paused app that holds it.
- If no sound server answers, carry on without sound and say so.
- Stop and close your streams when you go behind (`pause` on the link)
  and when you exit.

## Pausing

- Fn+Tab, a dark screen or the lock pauses the app in front. Gh0st sends
  SIGSTOP to your process group and freezes its cgroup. Before SIGCONT it
  puts your last frame back on the screen.
- While you are stopped, sound you were playing is moved to a silent sink.
- An app on the shell link gets `pause` first and can stop cleanly
  (`link.md`). Apps that may run behind other apps are not stopped.
- The screen goes dark after the user's timeout with no key pressed. A
  player or a clock keeps it on with `awake 1` on the link, or with
  `org.freedesktop.ScreenSaver.Inhibit` on the session bus.

## Closing

- Esc held 3 s, or Close in the switcher: SIGTERM to your process group,
  then SIGKILL 3 s later.
- Your app counts as closed only when every process in the group is gone.
- Exit on your own when the user picks Quit. The OS shows home again.
- A sandboxed app that exits with an error within 5 s of opening gets a
  notice pointing the user at Settings > Apps.

## The sandbox

Every app runs in a bubblewrap sandbox of its own.

| | In the sandbox |
|---|---|
| User | UID 1000 with its groups (`video`, `audio`, `gpio`, `i2c`, `spi`, `dialout` and more) |
| Root | None. `sudo`, `pkexec` and `doas` fail |
| Files | The whole filesystem as the system has it, with normal permissions. Home is writable |
| Home, locked | Shell start files, `~/bin`, `~/.local/bin`, user units and other apps' `gh0st-*` folders are read-only. `~/.ssh` and `~/.gnupg` look empty |
| Other processes | Only your own |
| Input | One keyboard of your own (see Keys) |
| Hardware | I2C, SPI, GPIO, serial and USB as the user's groups allow |
| Session bus | Yes. systemd is refused: no `systemctl --user` |
| Network | On, unless the user turns it off. Then only loopback, and no system bus |
| Camera, mic | On, unless the user turns them off |

The user can take an app out of the sandbox in Settings > Apps, with their
password. That gives the whole home and every input device. It still
gives no root.

## Files the OS shares

- `~/.config/cardputerzero/config.json` holds settings stock apps share,
  such as `brightness`, `volume` and `dark_time`. Read it if you need them.
  If you write it, keep every key you don't know.
- Keep your own data in `~/.local/share/<app>` and settings in
  `~/.config/<app>`.

## Notifications

Any app can post a notice that waits even after it exits. Write a file to
`~/.local/state/gh0st/notify/<app>.<tag>`: write a file whose name starts
with `.`, then rename it. `app` and `tag` use lowercase letters, digits,
`-` and `_`. The body is `key=value` lines:

```
title=Scan finished
body=42 networks found
tone=ok
```

`title` is required (60 characters). `body` is up to 120. `tone` is
`info`, `ok`, `warning` or `critical`. Posting the same name again replaces
the notice. `notify-send` and libnotify work too.

## D-Bus services on Gh0st

On the session bus: `org.freedesktop.Notifications`,
`org.freedesktop.secrets` (the keyring: use libsecret or Python
`keyring` for passwords), `org.freedesktop.ScreenSaver`,
`org.freedesktop.portal.Desktop` (file chooser, open a URL) and
`org.gh0st.Clipboard`.
