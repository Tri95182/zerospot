#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Development tool (not part of the package): installs the latest ZeroSpot
# build on a CardputerZero and prints a health report. Run on the Cardputer,
# as the user who opens ZeroSpot:
#
#   curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash
#
# or from another computer:
#
#   ssh -t pi@<cardputer-ip> "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerospot/main/tools/install.sh | bash"
#
# Report only, without installing:  ... | bash -s -- --check
set -uo pipefail

REPO="${ZEROSPOT_REPO:-Tri95182/zerospot}"
DEB_URL="${ZEROSPOT_DEB_URL:-https://github.com/${REPO}/releases/download/latest/zerospot_arm64.deb}"
API="http://127.0.0.1:3678"
PUBKEY=/usr/share/zerospot/zerospot-release.pub # from the installed build, never the environment

section() { printf '\n===== %s =====\n' "$*"; }

if [[ "${1:-}" != "--check" ]]; then
    section "Installing ZeroSpot"
    if [[ "$(dpkg --print-architecture 2>/dev/null)" != "arm64" ]]; then
        echo "This is not an arm64 system ($(dpkg --print-architecture 2>/dev/null)); run it on the Cardputer." >&2
        exit 1
    fi
    # Each step is also written to this file and flushed to disk, so if the
    # Cardputer goes down mid-install the last line shows where.
    LOG="$HOME/zerospot-update.log"
    step() {
        printf '%s  %s\n' "$(date '+%F %T')" "$*" | tee -a "$LOG"
        printf '            free MB: %s\n' "$(free -m | awk '/^Mem:/ {print $7}')" >>"$LOG"
        sync
    }
    : >"$LOG"
    step "start"
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    echo "Downloading ${DEB_URL}"
    # --retry-all-errors: also retry a 404 while a new build is being published.
    fetch() { curl -fL --proto '=https' --tlsv1.2 --retry 5 --retry-delay 5 --retry-all-errors -o "$2" "$1"; }
    if ! fetch "$DEB_URL" "$tmp/zerospot_arm64.deb"; then
        echo "Download failed. Is the Cardputer online, and has a GitHub build finished?" >&2
        exit 1
    fi
    # Signed releases: once a ZeroSpot build with the release key is
    # installed, only packages signed with that key are installed (the
    # signature covers the package's SHA-256). The key comes from the build
    # already on this Cardputer, never from the download.
    if [[ -f "$PUBKEY" ]]; then
        verified=no
        for attempt in 1 2 3; do
            if fetch "$DEB_URL.sha256" "$tmp/zerospot_arm64.deb.sha256" &&
                fetch "$DEB_URL.sha256.sig" "$tmp/zerospot_arm64.deb.sha256.sig" &&
                openssl pkeyutl -verify -pubin -inkey "$PUBKEY" -rawin -in "$tmp/zerospot_arm64.deb.sha256" \
                    -sigfile "$tmp/zerospot_arm64.deb.sha256.sig" >/dev/null 2>&1 &&
                (cd "$tmp" && sha256sum --quiet -c zerospot_arm64.deb.sha256); then
                verified=yes
                break
            fi
            # A build being published right now can briefly have mismatched files.
            echo "Signature check failed (attempt $attempt); downloading again in 15 s" >&2
            sleep 15
            fetch "$DEB_URL" "$tmp/zerospot_arm64.deb" || true
        done
        if [[ "$verified" != yes ]]; then
            echo "REFUSED: the download isn't signed with ZeroSpot's release key ($PUBKEY)." >&2
            echo "Nothing was installed. If this keeps happening, someone may have tampered with the release." >&2
            command -v openssl >/dev/null || echo "(openssl is missing: sudo apt install openssl)" >&2
            exit 1
        fi
        echo "Signature OK (ZeroSpot release key)."
    else
        echo "Note: no release key on this Cardputer yet (first install, or a build from before signing);"
        echo "      this download is checked by HTTPS only. Later updates are checked against the key."
    fi
    chmod 644 "$tmp/zerospot_arm64.deb"
    dpkg-deb -f "$tmp/zerospot_arm64.deb" Package Version
    step "downloaded $(dpkg-deb -f "$tmp/zerospot_arm64.deb" Version)"

    # The Cardputer has ~350 MB and no swap. Soloist, the library engine and
    # the app use much of it, and an install on top of them could run it out
    # of memory and freeze the whole device. Close ZeroSpot first (it stops its
    # helpers); versions before 1.1 ran them as system services: stop those.
    step "stopping ZeroSpot to free memory"
    sudo systemctl stop zerospot-soloist-update.timer zerospot-soloist-update.service \
        zerospot-soloist-installed.path zerospot-soloist.service zerospot-queue.service \
        zerospot-setup.service zerospot-engine.service 2>/dev/null || true
    sudo pkill -TERM -x zerospot 2>/dev/null || true # the app, if left playing in the background
    # The PipeWire sound relay (runs as you): the app starts the new one.
    pkill -TERM -u "$(id -u)" -f '^/usr/lib/zerospot/zerospot-pulse-relay' 2>/dev/null || true
    sleep 2
    step "stopped"

    export DEBIAN_FRONTEND=noninteractive # nobody to answer install questions
    # An earlier install that was cut off (power, a freeze) must finish first.
    if [[ -n "$(dpkg --audit 2>/dev/null)" ]]; then
        step "finishing an interrupted install (dpkg --configure -a)"
        sudo env DEBIAN_FRONTEND=noninteractive dpkg --configure -a || true
    fi
    # dpkg alone needs far less memory than apt-get update + install (which
    # rebuild apt's package lists). apt only if a dependency is missing.
    step "installing with dpkg"
    if ! sudo env DEBIAN_FRONTEND=noninteractive dpkg -i --force-confdef --force-confold "$tmp/zerospot_arm64.deb"; then
        step "dpkg needs dependencies: apt-get update + install"
        sudo env DEBIAN_FRONTEND=noninteractive apt-get update -qq || true
        if ! sudo env DEBIAN_FRONTEND=noninteractive apt-get install -y -f \
                -o Dpkg::Options::=--force-confdef -o Dpkg::Options::=--force-confold; then
            step "apt install failed"
            echo "apt install failed (see above)." >&2
            exit 1
        fi
    fi
    step "installed"
    # A running ZeroSpot keeps the old program: close it (it stops its helpers).
    if pgrep -x zerospot >/dev/null 2>&1; then
        step "closing the running ZeroSpot (open it again from the launcher)"
        pkill -TERM -x zerospot 2>/dev/null || true
        sleep 2
    fi
    step "done"
fi

section "System"
uname -srm
. /etc/os-release 2>/dev/null && echo "$PRETTY_NAME"
free -m | sed -n '1,2p'
dpkg-query -W -f='${Package} ${Version}\n' zerospot curl fonts-noto-cjk 2>/dev/null

section "Old system services (should be none)"
systemctl list-units --all --no-legend 'zerospot*' 2>/dev/null | sed 's/^/  /'
ls -d /opt/zerospot /var/lib/private/zerospot* /etc/systemd/system/*.wants/zerospot* 2>/dev/null | sed 's/^/  left over: /'

section "ZeroSpot's files (~/.local/share, ~/.config, ~/.cache)"
data="${XDG_DATA_HOME:-$HOME/.local/share}/zerospot"
conf="${XDG_CONFIG_HOME:-$HOME/.config}/zerospot"
cache="${XDG_CACHE_HOME:-$HOME/.cache}/zerospot"
echo "  Soloist download: $(cat "$data/soloist/VERSION" 2>/dev/null || echo 'not yet (ZeroSpot downloads it when opened)')"
[ -f "$data/soloist/checked" ] && echo "  last update check: $(date -r "$data/soloist/checked" '+%Y-%m-%d %H:%M')"
[ -f "$data/engine/state.json" ] || [ -f "$data/engine/credentials.json" ] &&
    echo "  Spotify sign-in: saved" || echo "  Spotify sign-in: not yet"
# Never the key itself: only where it is.
if grep -q '^API_KEY=.' "$conf/soloist.env" 2>/dev/null; then
    echo "  Soloist API key: in $conf/soloist.env (mode $(stat -c %a "$conf/soloist.env"))"
elif [ -f "$data/key-in-keyring" ]; then
    echo "  Soloist API key: in the keyring"
else
    echo "  Soloist API key: not yet (ZeroSpot shows a QR code for your phone)"
fi
du -sh "$data" "$cache" 2>/dev/null | sed 's/^/  /'

section "Sound server"
if [ -S "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/pulse/native" ]; then
    echo "  PulseAudio socket: yes (PipeWire or PulseAudio)"
    command -v pactl >/dev/null && pactl info 2>/dev/null | grep -E 'Server Name|Default Sink' | sed 's/^/  /'
else
    echo "  PulseAudio socket: NO: Soloist has nothing to play through"
fi

section "Screen and keyboard"
ls -l /dev/fb_lcd /dev/input/cardputer-zero-internal /dev/input/by-path/platform-3f804000.i2c-event 2>&1 | sed 's/^/  /'
grep -E '^N: Name=' /proc/bus/input/devices 2>/dev/null | sed 's/^/  /'

section "ZeroSpot running?"
app_pid=$(pgrep -x zerospot | head -n 1)
if [ -z "$app_pid" ]; then
    echo "  not running (open it from the launcher; its helpers run only while it is open)"
else
    echo "  zerospot pid $app_pid"
    # Names only: Soloist's command line holds the API key.
    ps -o pid=,rss=,comm= --ppid "$app_pid" 2>/dev/null | awk '{printf "  helper %-7s %-18s %5.1f MB\n", $1, $3, $2/1024}'
    ps -o rss= -p "$app_pid" | awk '{printf "  app memory %.1f MB\n", $1/1024}'
fi
free -m | sed -n '1,2p'

section "ZeroSpot's log (last 10 minutes)"
{ journalctl --user -u APPLaunch --since "-10min" --no-pager 2>/dev/null; journalctl --user -u gh0st --since "-10min" --no-pager 2>/dev/null; } |
    grep -i 'zerospot' | tail -n 60

if [ -n "$app_pid" ]; then
section "Spotify Soloist (playback)"
python3 - <<'PY' 2>/dev/null || echo "Soloist API: not reachable"
import base64, json, os, socket
s = socket.create_connection(("127.0.0.1", 9878), timeout=3)
key = base64.b64encode(os.urandom(16))
s.sendall(b"GET / HTTP/1.1\r\nHost: 127.0.0.1:9878\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
          b"Sec-WebSocket-Key: " + key + b"\r\nSec-WebSocket-Version: 13\r\n\r\n")
buf = b""
while b"\r\n\r\n" not in buf:
    buf += s.recv(1)
def frame():
    h = s.recv(2)
    n = h[1] & 0x7F
    if n == 126:
        n = int.from_bytes(s.recv(2), "big")
    elif n == 127:
        n = int.from_bytes(s.recv(8), "big")
    data = b""
    while len(data) < n:
        data += s.recv(n - len(data))
    return json.loads(data)
auth = frame()
print("Soloist API: logged_in=%s active=%s device=%r" % (auth.get("logged_in"), auth.get("is_active"), auth.get("device_name")))
if auth.get("logged_in"):
    st = frame()
    item = (st.get("item") or {}).get("decorations", {}).get("identity", {}).get("name")
    print("Soloist playback: %s, volume %s, track %r (%s), context %r" % (st.get("status"), st.get("volume"), item,
          (st.get("item") or {}).get("uri"), (st.get("context") or {}).get("uri")))
else:
    print(">>> Link it: open Spotify on your phone (same Wi-Fi), tap the devices icon, pick %r." % auth.get("device_name"))
PY

section "Up Next"
python3 - <<'PY' 2>/dev/null || echo "Up Next API: not reachable"
import json, urllib.request
st = json.load(urllib.request.urlopen("http://127.0.0.1:3679/state", timeout=3))
cur = (st.get("current") or {}).get("item", {}).get("title")
print("Up Next API: mode=%s list=%r current=%r up next=%s shuffle=%s repeat=%s" % (
    st.get("mode"), st.get("context_name"), cur, st.get("upcoming_total"), st.get("shuffle"), st.get("repeat")))
PY

section "Engine API"
root="$(curl -s -m 5 "$API/" || true)"
echo "GET /        -> ${root:-no answer}"
code="$(curl -s -m 5 -o /tmp/zerospot-status.json -w '%{http_code}' "$API/status" || true)"
echo "GET /status  -> HTTP ${code:-none}"
if [[ "$code" == "200" ]]; then
    python3 - <<'PY' 2>/dev/null || head -c 600 /tmp/zerospot-status.json
import json
s = json.load(open('/tmp/zerospot-status.json'))
t = s.get('track') or {}
print('signed in as:', s.get('username'), '| device:', s.get('device_name'))
print('volume:', s.get('volume'), '/', s.get('volume_steps'), '| paused:', s.get('paused'))
print('track:', t.get('name'), '-', ', '.join(t.get('artist_names') or []))
PY
elif [[ "$code" == "204" ]]; then
    auth="$(curl -s -m 5 "$API/auth/code" || true)"
    if [[ -n "$auth" ]]; then
        echo "Waiting for Spotify pairing: $auth"
        echo ">>> Open the url above (or spotify.com/pair and enter the code) to link your account."
    else
        echo "No session yet and no pairing code (still connecting?)."
    fi
fi
for path in "/library/playlists?limit=1" "/search/tracks?q=test&limit=1"; do
    echo "GET ${path%%\?*} -> HTTP $(curl -s -m 15 -o /dev/null -w '%{http_code}' "$API$path")"
done
fi

section "Done"
echo "Open ZeroSpot from the launcher. Paste this whole report to Claude if something looks wrong."
