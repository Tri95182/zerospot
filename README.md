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
> Spotify. Playback uses [go-librespot](https://github.com/devgianlu/go-librespot),
> an open-source Spotify Connect client. Spotify does not officially support
> third-party playback clients; use it with your own account, for personal use.

## How it works

```text
 ┌──────────────────────── CardputerZero (Raspberry Pi CM0) ────────────────────────┐
 │                                                                                   │
 │  zerospot (this app, C++/LVGL)          zerospot-engine.service (go-librespot)    │
 │  ┌──────────────────────────┐   HTTP    ┌──────────────────────────────────────┐  │
 │  │ Pairing / Now Playing /  │ ───────▶  │ Spotify session, decoding (Vorbis),  │  │
 │  │ Library / Search / Queue │ 127.0.0.1 │ ALSA output ─▶ ES8389 ─▶ speaker/jack│  │
 │  │ keyboard + 320x170 LCD   │   :3678   │ library, search, queue, Connect      │  │
 │  └──────────────────────────┘           └──────────────────────────────────────┘  │
 └───────────────────────────────────────────────────────────────────────────────────┘
```

* **Playback** is [Spotify Soloist](https://developer.spotify.com/documentation/soloist),
  Spotify's official Linux client (`zerospot-soloist.service`). It plays through
  the MIT-licensed Pulse-to-ALSA shim from
  [alsa_soloist_connect](https://github.com/foonerd/alsa_soloist_connect)
  straight into the ES8389 codec, so no PulseAudio/PipeWire is needed. Music
  keeps playing when you close the UI, and "Cardputer Zero" is a Spotify
  Connect speaker in your other Spotify apps. Soloist may not be redistributed,
  so the device downloads it from Spotify and a timer keeps it current
  (builds expire after 90 days).
* **Up Next** is ZeroSpot's own (`zerospot-queue.service`, `127.0.0.1:3679`).
  It takes the playlist, album or Liked Songs from go-librespot in its real
  order, keeps the songs you queue in front of it, does shuffle and repeat,
  and tells Soloist one song at a time (the next one waits in Soloist's queue,
  so there's no gap). So a list plays to its end from any song you pick, and
  songs can be removed from Up Next. It runs on its own: **Esc twice** closes
  the screen and the music and Up Next go on; **hold Esc** pauses the music
  and closes (Up Next is kept; in Up Next, **Del** then holding **Del** for 10 seconds clears it). Skips
  on your phone are followed; if the phone starts something else, ZeroSpot
  shows that instead.
* **Sign-in, library and search** come from go-librespot (`zerospot-engine.service`),
  which shows up in Spotify as "Cardputer Zero (library)". Set
  `playback=librespot` in `zerospot.conf` to let go-librespot play as well.
* The **UI** talks to the engine's local HTTP API (`127.0.0.1:3678`) from two
  background threads, so the screen never blocks on the network.
* Library, search and track lists come from go-librespot's internal-API
  endpoints, so **no Spotify developer app / client ID is needed** (the Web API's
  2026 Development Mode limits don't apply).

## Install

Quickest: on the Cardputer (or over SSH, e.g. `ssh -t pi@<cardputer-ip> "…"`), run

```shell
curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash
```

It installs the latest build from this repository's "latest" release and
prints a health report (engine, sound card, pairing). Add `-s -- --check`
after `bash` to print only the report. Once installed, `zerospot-update`
does the same (`zerospot-update --check` for the report only).

**Signed updates.** Releases are signed (Ed25519) once the maintainer has run
`tools/make-signing-key.sh` (it stores the private key as the GitHub secret
`ZEROSPOT_SIGNING_KEY` and writes `packaging/zerospot-release.pub`). Every
build after that installs the public key as
`/usr/share/zerospot/zerospot-release.pub`, and `zerospot-update` then
installs only packages whose `.sha256` file is signed with it, so a
tampered release asset can't run code as root on the Cardputer. The very
first install (the `curl … | bash` line above) is checked by HTTPS only.

Or manually:

1. Get a `ZeroSpot_<version>_rev1_arm64.deb`:
   * from the **GitHub Actions** artifacts of this repository (the workflow in
     `.github/workflows/build.yml` builds the engine and the package), or
   * build it yourself (see [Building](#building)).
2. Copy it to the Cardputer and install:

   ```shell
   REMOTE_USER=pi REMOTE_HOST=<cardputer-ip> ./deploy.sh   # builds + copies
   # on the Cardputer:
   sudo apt install --no-install-recommends ./ZeroSpot_1.0.0_rev1_arm64.deb
   sudo apt install curl fonts-noto-cjk   # optional: album art, CJK titles
   ```

   Installing enables and starts `zerospot-engine.service`.
3. Open **ZeroSpot** from the launcher and follow the screen (next section).
   Installing also downloads Spotify Soloist from Spotify in the background.

## First run: set up with your phone

Everything is done from a phone; no command line. Three one-time steps, each
shown on the Cardputer screen:

1. **Sign in:** ZeroSpot shows a QR code and a short code. Scan it with your
   phone (or open **spotify.com/pair**), sign in and approve.
2. **Soloist API key:** ZeroSpot shows a second QR code and a setup code.
   Scan it with a phone **on the same Wi-Fi**. The page that opens links to
   Spotify for Developers Soloist (developer.spotify.com/dashboard/soloist), where you generate your Spotify Soloist API key
   (Premium account), then you paste the key and tap **Save to Cardputer**.
   Soloist restarts with it on its own.
3. **Playback:** open Spotify on the phone, tap the devices icon and pick
   **"Cardputer Zero"**. That links Soloist to your account.

All three are remembered; after that the Cardputer needs no other device.
Spotify lists the Cardputer once, as "Cardputer Zero" (Soloist). The library
helper (go-librespot) signs in too but stays hidden from the device list,
via a small ZeroSpot patch in `packaging/engine-patches/` (a second one adds
the autoplay request, see Autoplay).
To change the API key later, press **K** (Settings) in ZeroSpot and pick
**Soloist API key**.

The setup page (`zerospot-setup.service`, port 8088) is locked down:

- **Closed unless you open it on the Cardputer.** While closed, other devices
  on the network get no answer at all (the connection is dropped unread). It
  closes after 10 minutes, after a save, or after 5 wrong codes.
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
- The key is stored on the device only (0600, readable by root) and is never
  logged. `sudo zerospot-soloist set-key` still works for typing it in over SSH.

What it can't stop: someone who can change traffic between your phone and the
Cardputer (not just watch it) could swap the page itself before it runs, as
with any plain-HTTP page. Do setup on a Wi-Fi you trust.

### Privileges

No ZeroSpot service runs as root (the CardputerZero store rejects packages
whose systemd services do). The engine, Soloist and the phone setup page run
as throwaway system users (systemd `DynamicUser`), and so does the Up Next
service. Soloist itself is
downloaded into `/opt/zerospot/soloist` by the unprivileged `zerospot`
system user (`zerospot-soloist-update.service`: a timer, or
`sudo zerospot-soloist update`); `zerospot-soloist-installed.path` starts
Soloist when a new build lands.

ZeroSpot never asks for your Linux password and never uses `sudo`. The two
things that used to need root are now done by systemd itself:

- **Restarting Soloist** with a key you just saved from the phone (or with
  **R** on the API key page): the setup service touches
  `/run/zerospot-setup/soloist-restart`; `zerospot-soloist-restart.path`
  sees it and starts `zerospot-soloist-restart.service`, which conflicts with
  Soloist (systemd stops it normally) and, once done, has systemd start
  Soloist again (`OnSuccess=`) with the new key.
- **Signing out** (Settings › Spotify account, Enter twice): the setup service
  touches `/run/zerospot-setup/sign-out`; `zerospot-engine-signout.service`
  stops the engine the same way, deletes only its saved login as the engine's
  own user, and systemd starts it again (the sign-in QR code shows).

Both requests are accepted only from the Cardputer itself (loopback), never
from the network, never from a web page (requests carrying an `Origin`
header are refused), and only from a login user's program (uid 1000-59999
or root, checked through `/proc/net/tcp`): other services' accounts can't
use them. They carry no data. Another program of your own user could still
sign ZeroSpot out or restart Soloist; it can't read the key or your login.

## Sound with PipeWire

Some CardputerZero system images run PipeWire (with a speaker equalizer) as
the logged-in user. It keeps the speaker open, so Soloist can't play
straight into the sound card (it would show 0:00 forever). There:

- The ZeroSpot app starts `zerospot-pulse-relay` as your user. It listens on
  `127.0.0.1:4713`, lets in **only Soloist's account** (the kernel tells it
  who owns each connection, via `/proc/net/tcp`; Soloist's launcher writes
  its account number to `/run/zerospot-soloist/uid`, a folder only that
  account can write, because many images can't look systemd's on-the-fly
  accounts up by name), and forwards to your own PipeWire socket. PipeWire itself never listens on the network or for other
  accounts. `~/.config/autostart/zerospot-pulse-relay.desktop` starts it
  again at the next login (skipped once ZeroSpot is uninstalled; delete the
  file to undo).
- `zerospot-soloist-launch` sees that port (it waits up to 45 s at boot),
  trusts it only when a login user owns it, and runs Soloist with the
  system libpulse (`PULSE_SERVER=tcp:127.0.0.1:4713`) instead of the ALSA
  shim, so it plays into PipeWire next to other apps.
- If Soloist started on the sound card before the relay ran, the app has
  it restart (`/run/zerospot-soloist/audio` says `alsa` or `pipewire`).
- Builds ci88-ci89 had PipeWire itself listen on `127.0.0.1:4713` for every
  account (`~/.config/pipewire/pipewire-pulse.conf.d/90-zerospot.conf`). The
  app removes that file and restarts `pipewire-pulse` once.

Without PipeWire nothing changes. `zerospot-update --check` shows which way
Soloist plays.

## Autoplay (test)

When a playlist, album or single song is about to run out (repeat off), Up
Next asks the library engine for Spotify's autoplay station, seeded with the
list and the songs just played, and adds its songs after the list, marked
**Autoplay**. They stay Up Next's own songs: Enter, Space, P and Del work on
them, the first one is fed to Soloist before the list ends, and more are
fetched when they run out. Repeat (list or song) never uses autoplay.
While autoplay plays, **4** shuffles the autoplay songs (the finished list
stays out of Up Next) and **8** goes off -> repeat one -> off.

**Spotify's own autoplay** (music started on the phone, or after Up Next
handed over) doesn't allow shuffle or repeat. When Spotify ignores **4** or
**8**, Up Next takes the playing song over (`POST /adopt`): it plays it again
as a song of its own, seeks back to where it was, and applies the setting
(repeat all becomes repeat one); ZeroSpot's autoplay follows it. Enter on one
of Spotify's autoplay songs in Up Next does the same. When Spotify accepts
the setting (a playlist from the phone), nothing is taken over.

The library engine can't ask Spotify for a station out of the box: ZeroSpot's
patch `packaging/engine-patches/0002-context-autoplay.patch` adds
`GET /context/autoplay?context_uri=…&recent=<track URIs>`, which returns
`{"uri": "spotify:station:…"}`; its songs come from `/context/tracks`. If the
engine gives no station, the end of the list goes on into Soloist's own
autoplay as before. To turn ZeroSpot's autoplay off:
`sudo systemctl edit zerospot-queue` and add `Environment=ZEROSPOT_AUTOPLAY=0`
under `[Service]`. The queue service logs `autoplay: …` lines
(`journalctl -u zerospot-queue`).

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
again closes it. **K** opens Settings from anywhere.

**The playback row.** On Now Playing the controls sit right above the keys
that press them, each with its digit: **3** Add To (Liked Songs or a playlist),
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
| `K` | **Settings**: Soloist API key (phone page; **Enter** makes a new code, **R** restarts Soloist), Spotify account (sign out / switch), key bar. **Esc** goes back to the menu, **K** closes |
| `H` | Help: this screen's keys, then everything else |
| `R` | Refresh / retry. Never deletes anything |
| `Esc` | Back. On Now Playing: **Esc twice** closes ZeroSpot and the music keeps playing; **hold Esc** pauses the music and closes. Up Next is always kept |
| `U` / `I` | Screen brightness down / up; the lowest step turns the screen off (`I` turns it on again) |
| `Ctrl` + `H` | Hide / show the key bar (remembered) |
| `PrtSc` (Fn+J) | Screenshot |
| Media keys (Fn+Q W E, Fn+A S D) | Play/pause, previous, next, mute, volume; also while typing |

| Screen | Its own keys |
| --- | --- |
| Now Playing | `▲` `▼` volume, `◀` `▶` seek 5 s (hold either to keep going), `Enter` / `6` play / pause, `L` lyrics, `O` full-screen cover, `Q` the playlist you're playing from |
| Your Library | `◀` `▶` shelf (Playlists, Albums, Artists), `N` new playlist |
| Up Next | Scroll up for songs already played; `P` moves a song to the end of your queued songs; **`Del`, then hold `Del` for 10 seconds, clears Up Next** (the song playing finishes) |
| Lyrics | `▲` `▼` scroll, `◀` `▶` seek 5 s, `P` follow the song again, `Enter` play / pause |
| Add To (`3`) | `Enter` adds the song to Liked Songs, a new playlist or one of yours; `Del` `Del` takes it out |

**Search.** Type your query (every letter types, **z f x c** too) and press
**Enter**: the results get the focus. While typing, **Fn + Z / C** (◀ ▶) switch
between Songs, Albums, Artists and Playlists and **Fn + X** (▼) goes to the
results; there, the plain arrows work again and **Esc** goes back to typing.

## Configuration

| File | Purpose |
| --- | --- |
| `/etc/zerospot/engine.yml` | Engine: device name, audio device, bitrate, search, data-saver cache. Restart with `sudo systemctl restart zerospot-engine`. |
| `/etc/zerospot/zerospot.conf` | UI: engine address and port, album art. Per-user overrides: `~/.config/zerospot/zerospot.conf`. |

Audio output defaults to `audio_device: auto`. On start, the engine
launcher picks the CardputerZero's ES8389 codec (built-in speaker, or the
3.5 mm jack when headphones are plugged in). If `/etc/asound.conf` exists, it
uses the ALSA `default` device instead. Set any ALSA PCM there to override,
e.g. `plughw:CARD=ES8389` or `bluealsa` for Bluetooth headphones.

### Data saver (audio cache)

Songs you play are cached on the SD card, so replaying them does not download
them again. The cache is limited to 2 GB (about 25 hours at 160 kbps); the
least recently played songs are dropped first. Album covers are cached in
`~/.cache/zerospot/art`. Change the limit with `cache.size_limit` in
`engine.yml`, or turn the cache off with `cache.enabled: false`.

This is **not offline mode**: cached songs stay encrypted, and Spotify must
approve every play, so ZeroSpot still needs Wi-Fi or Ethernet. Spotify allows
true offline downloads only in its official apps.

To free the space:

```shell
sudo systemctl stop zerospot-engine
sudo rm -rf /var/cache/private/zerospot/*
sudo systemctl start zerospot-engine
```

### Memory

The Cardputer has about 350 MB of RAM, much of it used by the system. What
ZeroSpot does to stay small:

- **Up Next polling:** the app asks the Up Next service `GET /state?if=<fingerprint>`
  about once a second; while nothing changed the answer is an empty 304
  instead of the whole list (about 34 KB of JSON for 84 songs), so the app
  doesn't download and parse it again.
- **The app** uses the C library's allocator for LVGL (freed memory, such as
  a decoded cover, goes back to the system), a 1 MB decoded-image cache (one
  cover shows at a time) and two malloc arenas for its seven threads.
- **The engine** (go-librespot) runs with `GOGC=50 GOMEMLIMIT=64MiB`: Go collects
  garbage at 1.5x the live heap instead of 2x and returns memory sooner. It
  keeps details of up to about 1,000 songs in memory, so playlists of up to
  800 songs list in full.
- The services have limits: Soloist `MemoryHigh=200M`, engine `MemoryHigh=192M`,
  Up Next `MemoryMax=24M`, phone setup `MemoryMax=16M`.
- `zerospot-update --check` lists each process's resident memory.

## Troubleshooting

* **"Starting Spotify Soloist…" stays on screen:** after a few seconds the
  API key screen appears; enter the key from your phone. If it keeps coming
  back, the key is wrong or expired: generate a new one and press **K**.
  ZeroSpot says so on screen ("Spotify rejected the API key") when Soloist
  logs `login failed: make sure the API key is valid`.
  Details: `sudo zerospot-soloist status`, `journalctl -u zerospot-soloist -e`.
* **The phone can't open the setup page:** the phone must be on the same
  Wi-Fi as the Cardputer (not mobile data or a guest network). Check
  `systemctl status zerospot-setup`.

* **"Starting the Spotify engine…" stays on screen:**
  `systemctl status zerospot-engine` and `journalctl -u zerospot-engine -e`.
  "go-librespot binary not found" means the package was built without the
  engine (see [Building the engine](#building-the-engine)).
* **No sound:** check the launcher's log line `audio device …` in the journal,
  `aplay -l` for the card name, and set `audio_device` in `engine.yml`.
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
cmake --workflow --preset cp0-cross-package   # -> dist/ZeroSpot_1.0.0_rev1_arm64.deb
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
# Phone setup service (API key page)
g++ -std=c++17 -Isrc/spotify src/setup/setup_server.cpp src/spotify/json.cpp -o /tmp/zerospot-setup
python3 tests/setup_server_test.py /tmp/zerospot-setup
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
   preflight (a `.desktop` file, no systemd service running as root, arm64,
   maintainer set). Run it locally the same way.
2. Download the `.deb` from the `latest` release and give it a versioned
   name such as `ZeroSpot_1.0.0_rev1+ciNN_arm64.deb` (our validator wants the
   version in the name; `czdev publish` uploads it as
   `zerospot_<Debian version>_arm64.deb`, the name the store expects).
3. From this directory, with AppBuilder checked out next to it:

   ```bash
   ../AppBuilder/czdev login                     # once (GitHub device flow)
   ../AppBuilder/czdev publish --deb ZeroSpot_1.0.0_rev1+ciNN_arm64.deb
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
src/setup/              zerospot-setup: phone page for the Soloist API key
src/queue/              zerospot-queue: Up Next service (list order, queue, shuffle, repeat -> Soloist)
src/view/player/        UI: shell (title/hint bars, tabs, key routing), screens, virtual list
packaging/              engine.yml, engine launcher (audio card detection)
cmake/templates/        systemd units, Debian maintainer scripts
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
and is subject to Spotify's terms. The Soloist Pulse-to-ALSA shim is MIT
(`/usr/share/doc/zerospot/soloist-shim-LICENSE`).
Icon font: Phosphor (MIT), see `assets/fonts/LICENSE.txt`.
