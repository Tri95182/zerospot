<p align="center">
  <img src="./screenshot/now_playing.png" alt="ZeroSpot now playing screen" width="480" />
</p>

<div align="center">
  <h1>ZeroSpot</h1>
  <p>A native, standalone Spotify player for the M5Stack CardputerZero.<br/>
  No phone, no computer: it streams and plays on the Cardputer itself.</p>
</div>

ZeroSpot is an LVGL app built on the CardputerZero application template. It pairs
with your Spotify account once, then lets you browse your library, search the
catalog, manage the queue and control playback from the Cardputer's keyboard,
through the built-in speaker or the 3.5 mm jack.

| Pairing | Library | Search | Now playing |
| --- | --- | --- | --- |
| ![](screenshot/pairing.png) | ![](screenshot/library.png) | ![](screenshot/search.png) | ![](screenshot/now_playing.png) |

**Requirements:** Spotify **Premium** (free accounts cannot stream through
Spotify Connect clients) and Wi-Fi or Ethernet.

> ZeroSpot is an independent project and is not affiliated with or endorsed by
> Spotify. Playback uses Spotify Soloist, Spotify's own client; the library
> and search use [go-librespot](https://github.com/devgianlu/go-librespot),
> an open-source Spotify Connect client. Spotify does not officially support
> third-party playback clients; use it with your own account, for personal use.

## How it works

```text
 ┌──────────────── CardputerZero, while ZeroSpot is open (all as you) ────────────────┐
 │                                                                                     │
 │  zerospot (this app, C++/LVGL) ── starts and stops ──┐                              │
 │  ┌──────────────────────────┐                         ├─ go-librespot  :3678 sign-in, library, search
 │  │ Now Playing / Library /  │ ── HTTP, WebSocket ───▶ ├─ Spotify Soloist :9878 ──▶ PipeWire ──▶ speaker/jack
 │  │ Search / Up Next / ...   │     (127.0.0.1)         ├─ Up Next     :3679 list order, queue, shuffle, repeat
 │  │ keyboard + 320x170 LCD   │                         └─ phone setup :8088 only while its screen is open
 │  └──────────────────────────┘                                                       │
 └─────────────────────────────────────────────────────────────────────────────────────┘
```

* **Everything runs only while ZeroSpot is open.** The app starts its helper
  programs as its own children, as you: no system services, nothing at boot,
  no timers, nothing as root. Closing ZeroSpot (hold **Esc**) stops them all,
  and the music with them. Switching to another app keeps the music playing.
* **Playback** is [Spotify Soloist](https://developer.spotify.com/documentation/soloist),
  Spotify's official Linux client. It plays through your sound server
  (PipeWire or PulseAudio) like any other app, and is "Cardputer Zero" in
  Spotify's device list while ZeroSpot is open. Soloist may not be
  redistributed, so ZeroSpot downloads it from Spotify into your home folder
  the first time, and looks for a newer build once a day when it opens
  (builds expire after 90 days).
* **Up Next** is ZeroSpot's own (`zerospot-queue`, `127.0.0.1:3679`). It takes
  the playlist, album or Liked Songs from go-librespot in its real order,
  keeps the songs you queue in front of it, does shuffle and repeat, and tells
  Soloist one song at a time (the next one waits in Soloist's queue, so
  there's no gap). So a list plays to its end from any song you pick, and
  songs can be removed from Up Next. Up Next lives as long as ZeroSpot is
  open. Skips on your phone are followed; if the phone starts something
  else, ZeroSpot shows that instead.
* **Sign-in, library and search** come from go-librespot, hidden from
  Spotify's device list by a small patch in `packaging/engine-patches/`.
* The **UI** talks to the helpers over loopback from background threads, so
  the screen never blocks on the network. It sleeps in `poll()` until a key,
  a timer or the system needs it.
* Library, search and track lists come from go-librespot's internal-API
  endpoints, so **no Spotify developer app / client ID is needed** (the Web API's
  2026 Development Mode limits don't apply).

### Where your files are

| | |
| --- | --- |
| `~/.local/share/zerospot/` | Spotify sign-in (`engine/`), the Soloist download (`soloist/`) and its sign-in (`soloist-data/`) |
| `~/.config/zerospot/` | Settings (`zerospot.conf`, optional `engine.yml`); the Soloist API key file `soloist.env` (mode 0600) where no keyring runs |
| `~/.cache/zerospot/` | Audio cache (`go-librespot/`, at most 2 GB), Soloist's cache, album art, lyrics |
| keyring | The Soloist API key, where a keyring answers (Gh0st OS has one), through `secret-tool` |

Uninstalling leaves these; delete the three folders to remove everything.

## Install

From the CardputerZero app store, or on the Cardputer (or over SSH, e.g.
`ssh -t pi@<cardputer-ip> "…"`):

```shell
curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash
```

That development script installs the latest build from this repository's
"latest" release and prints a health report. Add `-s -- --check` after
`bash` for the report only. It isn't part of the package.

**Signed updates.** Releases are signed (Ed25519) once the maintainer has run
`tools/make-signing-key.sh` (it stores the private key as the GitHub secret
`ZEROSPOT_SIGNING_KEY` and writes `packaging/zerospot-release.pub`). Every
build after that installs the public key as
`/usr/share/zerospot/zerospot-release.pub`, and `tools/install.sh` then
installs only packages whose `.sha256` file is signed with it. The very first
install is checked by HTTPS only.

Or manually: get a `ZeroSpot_<version>_rev1_arm64.deb` (GitHub Actions
artifacts, or [Building](#building)), copy it to the Cardputer and run
`sudo apt install ./ZeroSpot_<version>_rev1_arm64.deb`. Then open
**ZeroSpot** from the launcher and follow the screen.

**Upgrading from 1.0.x:** 1.0 ran its helpers as system services. Installing
1.1 stops and removes them, their system account and their folders. Your
Spotify sign-in and Soloist API key were kept there, where the app can't read
them as you, so ZeroSpot asks for both once more.

## First run: set up with your phone

Everything is done from a phone; no command line. Three one-time steps, each
shown on the Cardputer screen:

1. **Sign in:** ZeroSpot shows a QR code and a short code. Scan it with your
   phone (or open **spotify.com/pair**), sign in and approve.
2. **Soloist API key:** ZeroSpot downloads Spotify Soloist (about 50 MB, once),
   then shows a second QR code and a setup code. Scan it with a phone **on the
   same Wi-Fi**. The page that opens links to Spotify for Developers Soloist
   (developer.spotify.com/dashboard/soloist), where you generate your Soloist
   API key (Premium account); paste it and tap **Save to Cardputer**. Soloist
   starts with it on its own.
3. **Playback:** open Spotify on the phone, tap the devices icon and pick
   **"Cardputer Zero"**. That links Soloist to your account.

All three are remembered; after that the Cardputer needs no other device.
To change the API key later, press **K** (Settings) and pick **Soloist API key**.

The setup page (`zerospot-setup`, port 8088) is locked down:

- **It only runs while its screen is open on the Cardputer.** ZeroSpot starts
  it for that screen and stops it when you leave. It closes the window after
  10 minutes, after a save, or after 5 wrong codes.
- **A 20-character setup code** (100 random bits) is shown on the Cardputer
  and carried in the QR code's `#` fragment, which browsers never send over
  the network. If you type the address instead, type the code too.
- **The key is encrypted on the phone** with that code before it is sent
  (HMAC-SHA256 stream + HMAC tag; WebCrypto needs HTTPS, which a Cardputer on
  a home network can't offer). Someone listening on the Wi-Fi sees neither
  the key nor the code, and a changed or replayed request is refused.
- Only the page's own script may run (Content-Security-Policy with its
  SHA-256), other web pages can't post to it (JSON only), and requests must
  use an IP address, not a host name (blocks DNS rebinding).
- Its `/local` routes (open a window, read the code) answer only programs of
  your own user on the Cardputer: not the network, not web pages (`Origin`
  header), not other accounts, root included.
- The key goes into your keyring where one runs (`secret-tool`; Gh0st OS has
  one); otherwise it stays in `~/.config/zerospot/soloist.env`, readable only
  by you. It is never logged. Soloist only takes it as an argument, so
  `libzerospot-hide-key.so` blanks it out of `/proc/<pid>/cmdline`.

What it can't stop: someone who can change traffic between your phone and the
Cardputer (not just watch it) could swap the page itself before it runs, as
with any plain-HTTP page. Do setup on a Wi-Fi you trust.

### Privileges

None. ZeroSpot and its helpers run as you, only while the app is open. The
package installs no systemd units, no system accounts, no setuid files and
nothing in your home folder; `postinst` only cleans up after 1.0.x. ZeroSpot
never asks for your password and never runs `sudo`.

### Gh0st OS

ZeroSpot follows the Gh0st OS app rules (`.claude/skills/gh0st-app`):

- It speaks the shell link (`GH0ST_SHELL_FD`): on `pause` (another app in
  front, or the screen goes dark) it stops drawing and lets go of the
  keyboard; the music keeps playing (`X-Gh0st-Background=true`). On `resume`
  it redraws the whole screen. A short **Esc** on Now Playing shows Gh0st's
  "Hold Esc to close".
- The OS keeps its keys: Esc held 3 s closes ZeroSpot, Fn+Tab switches apps,
  and the volume, mute, brightness and screenshot keys are the system's.
- It asks for the network (`X-Gh0st-Permissions=network`), plays through
  PipeWire only, opens the screen and keyboard the launcher names
  (`$LV_LINUX_FBDEV_DEVICE`, `$LV_LINUX_KEYBOARD_DEVICE`, then `/dev/fb_lcd` and
  the keyboard's stable names) and never grabs the keyboard.
- SIGTERM closes it within about 0.2 s, its helpers first.

## Sound

Soloist plays through the sound server, PipeWire or PulseAudio, with the
system `libpulse` (`PULSE_SERVER`, or the socket in `$XDG_RUNTIME_DIR`). It
never opens the sound card itself, so other apps can play too. If no sound
server runs, ZeroSpot still starts (sign-in, library and search work) and the
log says `no sound server`.

## Autoplay

When a playlist, album or song you started on the Cardputer ends (or you
press Next on its last song), Up Next steps aside and **Spotify's own
autoplay** carries on in Soloist, if Autoplay is on in your Spotify account.
Up Next then shows Spotify's list: Enter skips ahead to a song in it, P /
Space put a song into Spotify's queue (it plays next), and Del can't remove
songs from it (Spotify allows no app to). P / Space on a whole playlist,
album or artist play it **after the current song**: its first song waits in
Spotify's queue, and once it starts Up Next takes over with the rest. The
same holds for music started on the phone.

**Up Next's own autoplay** (`autoplay=upnext` under `[playback]` in
`zerospot.conf`; `spotify` is the default): near the end of a list, or on a
single song, Up Next asks go-librespot which songs follow and lists them as
"Autoplay" after your own. Enter, P, Space and Del work on them like on any
other song, and repeat one is the usual one; they aren't shuffled. More come
when they run out, going on from the last one. go-librespot asks Spotify for
its autoplay of the list, picked from the songs played last, or else for the
last song's radio, and leaves out repeats. If neither has any songs,
Spotify's own autoplay goes on as above.

Spotify allows neither shuffle nor repeat in its autoplay. **4** says
"Shuffle isn't available during autoplay". **8** goes off -> repeat one ->
off: Up Next does repeat one itself, jumping back to the start of the song
just before it ends (`repeat one: back to the start of …` in ZeroSpot's
log), without taking playback over.

## Lyrics

Press **L** on Now Playing. Timed lyrics follow the song, with the line being
sung in green; **↑**/**↓** scroll (the page follows the song again after a
few seconds, or press **P**), **←**/**→** seek 5 s (hold to keep going) and **Enter** plays / pauses. Lyrics come from [LRCLIB](https://lrclib.net),
a free, open lyrics database, so newer or rare songs may have none. Lyrics you
have viewed are kept in `~/.cache/zerospot/lyrics` and work offline. Needs
`curl`; set `lyrics=no` under `[ui]` in `zerospot.conf` to turn it off.

**Privacy:** only when you open the lyrics page, the song's title, artist and
album are sent to lrclib.net (a third party, not Spotify) over HTTPS. Nothing
else is sent, and nothing is sent while the page is closed or with
`lyrics=no`.

## Controls

Every screen shows its keys in the bar at the bottom, in the same order:
**Enter** first, then the other keys for the selected item, then the arrows,
then other screens, and **Esc** last. **H** opens the help with the keys of
the screen you're on first. **Z F X C are the arrow keys** (◀ ▲ ▼ ▶, as
printed on them); **; . , /** also work as up, down, left, right.

**Screens.** **Tab** Search · **1** Up Next · **2** Your Library. The same key
again closes it (Tab also while typing); from a screen opened inside it (an album
from Up Next), the key shows the section first. On Gh0st OS a quick Tab press is
ZeroSpot's; holding Tab is the system's. **K** opens Settings from anywhere.

**The playback row.** On Now Playing the controls sit right above the keys
that press them (4 to 8 at the positions Gh0st OS uses), each with its
digit: **3** Add To (Liked Songs or a playlist),
**4** shuffle, **5** previous, **6** play/pause, **7** next, **8** repeat,
**9** like. They work on every screen except while typing in Search.

**The same keys in every list** (playlists, albums, Liked Songs, artists,
search results, Up Next):

| Key | Does |
| --- | --- |
| `Enter` | Play the song now: in a list the rest of the list follows; in Search it plays on its own (then autoplay); in Up Next, Up Next goes on after it. On the song playing: **from the start**. On an album / playlist / artist: open it |
| `Space` | **Play next**: the song, or a whole album, playlist or artist (on the Play / Shuffle play rows: the whole list). In Up Next it moves the song |
| `P` | **Add to the end** of Up Next: the song, or a whole album, playlist or artist (if nothing is playing, it plays). In Up Next it moves the song |
| `Del` `Del` | Remove: from your playlist, Liked Songs, Up Next or (on Add To) that playlist. The first press asks |

| Anywhere (not while typing) | |
| --- | --- |
| `Space` | Play / pause, where nothing playable is selected (Now Playing, menus). On a song or list: play it next |
| `-` / `=` `+` | Volume down / up |
| `0` | **Go to** menu for the selected song (or the one playing): its album, **each of its artists**, and the playlist you're playing it from, if any. Nothing starts playing |
| `A` | Go to the album (shortcut) |
| `M` | **More**: what you can do with the selected song, album or playlist (or the song playing): like, Add To, play next, add to queue, go to, lyrics, playing from, and the **sleep timer** (off, end of this song, 15, 30 or 60 min; Up Next pauses the music). Each row shows the key that does it directly |
| `K` | **Settings** (see below). `▲` `▼` pick, `◀` `▶` change a value (saved at once), **Enter** opens a row's page, **K** or **Esc** closes |
| `H` | Help: this screen's keys, then everything else |
| `R` | Refresh / retry. Never deletes anything |
| `Esc` | Back. On Now Playing it says to hold Esc. **Hold Esc 3 s** closes ZeroSpot: the music stops and Up Next is cleared |
| `Ctrl` + `H` | Hide / show the key bar (remembered) |
| `PrtSc` (Fn+J) | Screenshot (on Gh0st OS the system takes it) |
| Media keys (Fn+Q W E, Fn+A S D) | Play/pause, previous, next, mute, volume; also while typing. On Gh0st OS mute and volume are the system's |

| Screen | Its own keys |
| --- | --- |
| Now Playing | `▲` `▼` volume, `◀` `▶` seek 5 s (hold either to keep going), `Enter` / `6` play / pause, `L` lyrics, `O` full-screen cover, `Q` the playlist, album or artist you're playing from (the key bar lists `M` for these). The top bar shows the stream's quality from Spotify, e.g. **Lossless · 24-bit** or **High** |
| Your Library | `◀` `▶` shelf (Playlists, Albums, Artists), `N` new playlist |
| Up Next | Scroll up for songs already played; a song you queue plays once (its later turn in the list is skipped, and playing it from a list drops the queued copy); `P` moves a song to the end of your queued songs; **`Del`, then hold `Del` for 10 seconds, clears Up Next** (the song playing finishes) |
| Lyrics | `▲` `▼` scroll, `◀` `▶` seek 5 s, `P` follow the song again, `Enter` play / pause |
| Add To (`3`) | `Enter` adds the song to Liked Songs, a new playlist or one of yours; `Del` `Del` takes it out |

**Search.** Type your query (every letter types, **z f x c** too) and press
**Enter**: the results get the focus. While typing, **Fn + Z / C** (◀ ▶) switch
between Songs, Albums, Artists and Playlists and **Fn + X** (▼) goes to the
results; there, the plain arrows work again and **Esc** goes back to typing.

### Settings (K)

| Setting | Values | Notes |
| --- | --- | --- |
| Volume levelling | Off / Quiet / Normal / Loud / Auto | Soloist's `--volume-normalization`. Soloist restarts to apply it (the music stops for a moment); Soloist also remembers it |
| Autoplay | Spotify / Up Next | Who goes on when Up Next's list ends. **Spotify** (default): Spotify's own autoplay in Soloist. **Up Next**: similar songs from the library engine, listed as "Autoplay" in Up Next, where you can see, play or remove them (not shuffled). Applies at once; if Spotify's autoplay is already playing, from the next list. Saved as `[playback]` `autoplay` |
| Output | Auto / USB-C / Speaker / 3.5 mm / HDMI | Moves only ZeroSpot's sound (Soloist's stream) with `pactl`; outputs that aren't connected are skipped. **Auto** follows the system (Gh0st OS switches when you plug something in). A picked output is kept while playing |
| USB bit depth | Auto / 16-bit / 24-bit | Writes `~/.config/wireplumber/wireplumber.conf.d/zerospot-usb-format.conf` (`audio.format` for every USB output, so it is for every app), after a confirm. **It takes effect after you restart the Cardputer**: WirePlumber reads it when it starts, and an app on Gh0st OS can't restart the sound system (no `systemctl`). **Auto** removes the file |
| Album art / Lyrics | On / Off | Saved as `ui.album_art` / `ui.lyrics`; apply at once |
| Key bar | Shown / Hidden | Same as Ctrl + H |
| Spotify account | | Enter: sign out or switch. Warns when Soloist plays for another account than the library |
| Soloist API key | | Enter: add or change it from your phone |
| Storage | | Cache size. Enter clears album art and lyrics after a confirm; the audio caches (capped) stay |
| Versions | | ZeroSpot, Soloist |

Settings are saved to `~/.config/zerospot/zerospot.conf` (`[audio]`
`volume_normalization`, `output`; `[ui]` `album_art`, `lyrics`).

Spotify picks the stream quality from your account; Soloist can't choose it,
so ZeroSpot only shows it (Now Playing's top bar).

## Configuration

| File | Purpose |
| --- | --- |
| `~/.config/zerospot/zerospot.conf` | Your settings (album art, lyrics, volume levelling, output, ports; K saves them here). Defaults: `/etc/zerospot/zerospot.conf` |
| `~/.config/zerospot/engine.yml` | Your engine settings (bitrate, search, data-saver cache), used instead of `/etc/zerospot/engine.yml`. Copy that file there to change it |

Changes made in the file apply the next time ZeroSpot opens. The engine's audio settings are
ignored: Soloist plays.

### Data saver (audio cache)

Songs you play are cached on the SD card, so replaying them does not download
them again. The cache is limited to 2 GB (about 25 hours at 160 kbps); the
least recently played songs are dropped first. Album covers are cached in
`~/.cache/zerospot/art`. Change the limit with `cache.size_limit` in
`engine.yml`, or turn the cache off with `cache.enabled: false`.

This is **not offline mode**: cached songs stay encrypted, and Spotify must
approve every play, so ZeroSpot still needs Wi-Fi or Ethernet. Spotify allows
true offline downloads only in its official apps.

To free the space, close ZeroSpot and delete `~/.cache/zerospot/go-librespot`.

### Memory

The Cardputer has about 350 MB of RAM, much of it used by the system. What
ZeroSpot does to stay small:

- **No polling once signed in:** Spotify Soloist and Up Next push their changes
  (Soloist over its WebSocket; Up Next answers `GET /state?wait=<fingerprint>`
  the moment it differs, or with an empty 304 after 25 s). go-librespot is
  asked again only after a sign-out or a failed library request. Up Next is
  saved to `~/.cache/zerospot/up-next.json` when ZeroSpot closes and comes
  back paused, at the same place, when it opens.
ZeroSpot trades a little CPU for memory wherever it can:

- **The app** uses the C library's allocator for LVGL (freed memory, such as
  a decoded cover, goes back to the system), a 1 MB decoded-image cache (one
  cover shows at a time), one malloc arena for all its threads, its own pages
  for blocks of 64 KB and more, `malloc_trim` once a minute and when it goes
  behind, and no LVGL drawing thread (`LV_OS_NONE`).
- **The engine** (go-librespot) runs with `GOGC=20 GOMEMLIMIT=32MiB GOMAXPROCS=2`:
  Go collects garbage at 1.2x the live heap instead of 2x, returns memory
  sooner and keeps fewer per-thread caches. It keeps details of up to about
  1,000 songs in memory, so playlists of up to 800 songs list in full.
- **Soloist, Up Next and the setup page** get glibc malloc settings through
  `GLIBC_TUNABLES` (one or two arenas, freed memory returned sooner).
- Nothing runs while ZeroSpot is closed. `tools/install.sh --check` lists
  the app's and each helper's resident memory.

## Troubleshooting

ZeroSpot and its helpers log to the launcher's journal:
`journalctl --user -u APPLaunch -f` on M5's system; on Gh0st OS turn on
Settings > Privacy > Keep logs, then `journalctl --user -u gh0st -f`. Each
helper's lines start with `zerospot[engine]`, `zerospot[soloist]`,
`zerospot[up-next]` or `zerospot[setup]`. `tools/install.sh --check` prints
a health report.

* **"Downloading Spotify Soloist…"** needs Wi-Fi and about 50 MB, once. If it
  fails, the screen says why; press **K**, then **R** to retry.
* **"Starting Spotify Soloist…" stays on screen:** the API key screen appears
  when no key is stored. If Spotify refuses the key, ZeroSpot says so
  ("Spotify rejected the API key"): generate a new one and press **K**.
* **The phone can't open the setup page:** the phone must be on the same
  Wi-Fi as the Cardputer (not mobile data or a guest network), and the key
  screen must be open on the Cardputer.
* **"Starting the Spotify engine…" stays on screen:** close ZeroSpot (hold
  Esc) and open it again; the log shows why the engine stopped.
  "go-librespot binary not found" means the package was built without the
  engine (see [Building the engine](#building-the-engine)).
* **No sound:** the log says `no sound server` when neither PipeWire nor
  PulseAudio runs for your user (`pactl info`).
* **"ZeroSpot is already running"** in the log: only one ZeroSpot at a time
  (its helpers use fixed local ports).
* **Search says it is turned off / fails:** search is experimental in
  go-librespot. It depends on an internal Spotify query that Spotify changes
  from time to time. Updating the engine (`ENGINE_COMMIT=` in
  `tools/build-engine.sh`) usually fixes it. The Library keeps working
  meanwhile.
* **Library "not available in this engine build":** the engine is older than
  the pinned commit (for example the v0.9.1 release). Rebuild it with
  `tools/build-engine.sh`.

## Building

### Building the engine

ZeroSpot needs go-librespot's library/search/track-list API, which is newer than
its last release (v0.9.1), so `tools/build-engine.sh` builds a pinned commit:

```shell
tools/build-engine.sh            # Docker, Debian trixie arm64 container (on x86_64 enable arm64 emulation first, see the script)
tools/build-engine.sh --native   # or directly on the Cardputer (slow, needs swap)
```

It writes `third_party/go-librespot/go-librespot`. CMake bundles it into the
package as `/usr/lib/zerospot/go-librespot`. Configure with
`-DZEROSPOT_REQUIRE_ENGINE=ON` to make packaging fail if it is missing.

### Building the package

Same toolchain as the template (Debian/Ubuntu host, CMake ≥ 3.31,
`crossbuild-essential-arm64`):

```shell
cmake --workflow --preset cp0-cross-package   # -> dist/ZeroSpot_1.1.0_rev1_arm64.deb
```

Set `APP_MAINTAINER` in `cmake/cm0-package.cmake` (and the `TODO` fields in
`app-builder.json`) before publishing to the app store.

### Desktop simulator

The template's SDL simulator works as before
(`cmake --preset linux-x86-64 && cmake --build --preset linux-x86-64-dbg`).
Run a mock engine next to it so you need neither a Cardputer nor a Spotify
account:

```shell
python3 tools/mock_engine.py --port 3678 &         # starts in the pairing state
curl -X POST localhost:3678/mock/approve           # "approve" the pairing
./build/linux-x86-64/Debug/zerospot
```

### Tests

```shell
# Engine client against the mock engine
python3 tools/mock_engine.py --port 3999 &
g++ -std=c++17 -Isrc/spotify tests/engine_client_test.cpp src/spotify/*.cpp -lpthread -o /tmp/t && /tmp/t

# Headless UI tour: real UI code + device LVGL config, scripted keys, PNG frames
cmake -S tests/headless -B build/headless -G Ninja && cmake --build build/headless
./build/headless/zerospot_headless --port 3999 --out build/frames
```

```shell
# Lyrics: LRC parser + LRCLIB client against the mock (made-up lyrics)
python3 tools/mock_engine.py --port 3999 &
g++ -std=c++17 -Isrc/spotify tests/lyrics_test.cpp src/spotify/*.cpp -lpthread -o /tmp/lt && /tmp/lt 3999
```

```shell
# Phone setup page (API key); as a normal user, not root
g++ -std=c++17 -Isrc/spotify -Isrc/common src/setup/setup_server.cpp src/spotify/json.cpp -o /tmp/zerospot-setup
python3 tests/setup_server_test.py /tmp/zerospot-setup

# Helper supervisor: start, restart, Soloist download, key file and keyring,
# setup page on demand, sign-out, stop, and helpers dying with the app
g++ -std=c++17 -Isrc/app -Isrc/view/player tests/helpers_test.cpp src/app/helpers.cpp -lpthread -o /tmp/ht && /tmp/ht

# Gh0st OS rules
python3 .claude/skills/gh0st-app/tools/gh0st-app-check .
```

(The headless harness expects LVGL v9.5.0 and fmt 10.1.1 checked out under
`.cache/lvgl` and `.cache/fmt`.)

## Publishing to the CardputerZero store

ZeroSpot follows the [CardputerZero Template](https://github.com/CardputerZero/Template)
layout and its release contract, and is published with the `czdev` CLI from
[CardputerZero/AppBuilder](https://github.com/CardputerZero/AppBuilder):

1. CI builds `dist/ZeroSpot_<version>_<revision>_arm64.deb` (preset
   `cp0-cross` + `cp0-cross-deb`) and runs
   `tools/validate_app_builder.py --deb` on it: the template's manifest checks
   (package name and version match `project()`, 320x170 screenshots, square
   128-512 px icon, 1-2 store categories, all 7 permissions, 4-character share
   code, summary of 80 characters or less, no placeholders) plus the store's
   preflight (a `.desktop` file, no systemd services, arm64,
   maintainer set). Run it locally the same way.
2. Download the `.deb` from the `latest` release and give it a versioned
   name such as `ZeroSpot_1.1.0_rev1+ciNN_arm64.deb` (our validator wants the
   version in the name; `czdev publish` uploads it as
   `zerospot_<Debian version>_arm64.deb`, the name the store expects).
3. From this directory, with AppBuilder checked out next to it:

   ```bash
   ../AppBuilder/czdev login                     # once (GitHub device flow)
   ../AppBuilder/czdev publish --deb ZeroSpot_1.1.0_rev1+ciNN_arm64.deb
   ../AppBuilder/czdev publish --meta-only       # store text / screenshots only
   ```

   The first release is not merged automatically: post a short video of
   ZeroSpot running on a real Cardputer in the publish pull request's
   comments. Later versions merge once validation passes. Bump
   `project(... VERSION ...)` and `version` in `app-builder.json` together for
   every store update.

Store listing: `app-builder.json` (`store` section; share code `ZSPO`), six
320x170 screenshots in `screenshot/` (Now Playing, Up Next, Your Library,
Search, Lyrics, first-run pairing) and the 256 px icon
`assets/images/zerospot_256.png`. `tools/make_store_screens.sh` renders the
screenshots from the headless harness (`--scenario store`, with made-up album
covers and lyrics) and redraws the icon.

**Before publishing, check:**

- [ ] `tools/validate_app_builder.py --deb ZeroSpot_<version>_..._arm64.deb` passes
      (it mirrors the store's checks: no root services, no setuid files,
      install paths named after the package, maintainer-script scan)
- [ ] the store title "ZeroSpot" and share code `ZSPO` aren't taken (names are first come, first served)
- [ ] a video of ZeroSpot on a Cardputer: first-run setup, playing a playlist, Up Next
- [ ] the bundled go-librespot is GPL-3.0: its licence ships in
      `/usr/share/doc/zerospot/`, and its source is the pinned commit in
      `tools/build-engine.sh` plus `packaging/engine-patches/` in this repo

## Project layout (additions to the template)

```text
src/spotify/            engine client: HTTP over POSIX sockets, JSON, models, album-art cache
src/app/helpers.*       starts and stops the helper programs (children of the app)
src/app/gh0st_link.*    the Gh0st OS shell link
src/setup/              zerospot-setup: phone page for the Soloist API key
src/queue/              zerospot-queue: Up Next (list order, queue, shuffle, repeat -> Soloist)
src/view/player/        UI: shell (title/hint bars, tabs, key routing), screens, virtual list
packaging/              engine.yml, helper launchers, the Soloist download script
cmake/templates/        .desktop entry, Debian maintainer scripts
tools/build-engine.sh   pinned go-librespot cross build
tools/mock_engine.py    fake go-librespot API for development and tests
tests/                  engine client test, headless UI harness
```

## License

ZeroSpot: MIT (see `LICENSE`). Based on the CardputerZero application template
by M5Stack (MIT). The bundled go-librespot engine is a separate program under
its own license (GPL-3.0), shipped as `/usr/share/doc/zerospot/go-librespot-LICENSE`;
its corresponding source is the commit recorded in `go-librespot-VERSION`
(pinned in `tools/build-engine.sh`) at https://github.com/devgianlu/go-librespot.
Spotify Soloist is not included: it is downloaded from Spotify on the device
and is subject to Spotify's terms.
Icon font: Phosphor (MIT), see `assets/fonts/LICENSE.txt`.
