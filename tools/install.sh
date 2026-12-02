#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Installs the latest ZeroSpot build on a CardputerZero and prints a health
# report (engine service, sound card, Spotify pairing). Run on the Cardputer:
#
#   curl -fsSL https://raw.githubusercontent.com/Tri95182/zerotune/main/tools/install.sh | bash
#
# or from another computer:
#
#   ssh -t pi@<cardputer-ip> "curl -fsSL https://raw.githubusercontent.com/Tri95182/zerotune/main/tools/install.sh | bash"
#
# Report only, without installing:  ... | bash -s -- --check
# Once installed, the same script is available as `zerotune-update`.
set -uo pipefail

REPO="${ZEROTUNE_REPO:-Tri95182/zerotune}"
DEB_URL="${ZEROTUNE_DEB_URL:-https://github.com/${REPO}/releases/download/latest/zerotune_arm64.deb}"
API="http://127.0.0.1:3678"

section() { printf '\n===== %s =====\n' "$*"; }

if [[ "${1:-}" != "--check" ]]; then
    section "Installing ZeroSpot"
    if [[ "$(dpkg --print-architecture 2>/dev/null)" != "arm64" ]]; then
        echo "This is not an arm64 system ($(dpkg --print-architecture 2>/dev/null)); run it on the Cardputer." >&2
        exit 1
    fi
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    echo "Downloading ${DEB_URL}"
    # --retry-all-errors: also retry a 404 while a new build is being published.
    if ! curl -fL --retry 5 --retry-delay 5 --retry-all-errors -o "$tmp/zerotune_arm64.deb" "$DEB_URL"; then
        echo "Download failed. Is the Cardputer online, and has a GitHub build finished?" >&2
        exit 1
    fi
    chmod 644 "$tmp/zerotune_arm64.deb"
    dpkg-deb -f "$tmp/zerotune_arm64.deb" Package Version
    sudo apt-get update -qq || true
    # --reinstall: a rebuilt package must replace the installed one even if
    # apt thinks it is the same version.
    if ! sudo apt-get install -y --reinstall --allow-downgrades "$tmp/zerotune_arm64.deb"; then
        echo "apt install failed (see above)." >&2
        exit 1
    fi
    sudo systemctl reset-failed zerotune-engine.service 2>/dev/null || true
    sudo systemctl restart zerotune-engine.service || true
    # Give the engine a moment to start and ask Spotify for a pairing code.
    sleep 8
fi

section "System"
uname -srm
. /etc/os-release 2>/dev/null && echo "$PRETTY_NAME"
free -m | sed -n '1,2p'
dpkg-query -W -f='${Package} ${Version}\n' zerotune curl fonts-noto-cjk 2>/dev/null

section "Engine service"
cat /usr/share/doc/zerotune/go-librespot-VERSION 2>/dev/null
if grep -q XDG_CONFIG_HOME /usr/lib/zerotune/zerotune-engine-launch 2>/dev/null; then
    echo "launcher: HOME fix present"
else
    echo "launcher: OLD (HOME fix missing)"
fi
systemctl is-active zerotune-engine.service
systemctl is-enabled zerotune-engine.service
journalctl -u zerotune-engine.service -n 25 --no-pager --since "-2min" 2>/dev/null ||
    sudo journalctl -u zerotune-engine.service -n 25 --no-pager --since "-2min"

section "Memory (MB)"
free -m | sed -n '1,2p'
for unit in zerotune-engine zerotune-soloist zerotune-setup; do
    cur=$(systemctl show -p MemoryCurrent --value "$unit.service" 2>/dev/null)
    peak=$(systemctl show -p MemoryPeak --value "$unit.service" 2>/dev/null)
    mb() { case "$1" in ''|*[!0-9]*) echo "-";; *) echo $(( $1 / 1048576 ));; esac; }
    printf '%-18s now %4s  peak %4s\n' "$unit" "$(mb "$cur")" "$(mb "$peak")"
done
echo "processes (resident MB):"
ps -eo rss=,comm= | awk '$2 ~ /zerotune|librespot|soloist/ {printf "  %-18s %5.1f\n", $2, $1/1024}'

section "Phone setup page (API key)"
systemctl is-active zerotune-setup.service zerotune-soloist-key.path 2>/dev/null || true
sudo journalctl -u zerotune-setup.service -u zerotune-soloist-key.service -n 15 --no-pager --since "-30min" 2>/dev/null ||
    journalctl -u zerotune-setup.service -n 15 --no-pager --since "-30min"

section "Spotify Soloist (playback)"
if command -v zerotune-soloist >/dev/null 2>&1; then
    sudo zerotune-soloist status 2>/dev/null || zerotune-soloist status
fi
sudo journalctl -u zerotune-soloist.service -n 80 --no-pager --since "-15min" 2>/dev/null ||
    journalctl -u zerotune-soloist.service -n 80 --no-pager --since "-15min"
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
    print("Soloist playback: %s, volume %s, track %r" % (st.get("status"), st.get("volume"), item))
else:
    print(">>> Link it: open Spotify on your phone (same Wi-Fi), tap the devices icon, pick %r." % auth.get("device_name"))
PY

section "Sound cards"
cat /proc/asound/cards 2>/dev/null || echo "no /proc/asound/cards"
echo "-- processes with the sound card open:"
sudo sh -c 'for p in /proc/[0-9]*; do
    if ls -l "$p/fd" 2>/dev/null | grep -q /dev/snd/pcm; then
        echo "  pid ${p#/proc/} $(tr "\0" " " < "$p/cmdline" | cut -c1-80)"
    fi
done' 2>/dev/null
for f in /proc/asound/card*/pcm*p/sub0/status; do
    [ -r "$f" ] && echo "-- $f: $(head -n 1 "$f")"
done
ls /etc/asound.conf 2>/dev/null && echo "(system ALSA config present)"

section "Input devices"
grep -E '^N: Name=' /proc/bus/input/devices 2>/dev/null

section "Engine API"
root="$(curl -s -m 5 "$API/" || true)"
echo "GET /        -> ${root:-no answer}"
code="$(curl -s -m 5 -o /tmp/zerotune-status.json -w '%{http_code}' "$API/status" || true)"
echo "GET /status  -> HTTP ${code:-none}"
if [[ "$code" == "200" ]]; then
    python3 - <<'PY' 2>/dev/null || head -c 600 /tmp/zerotune-status.json
import json
s = json.load(open('/tmp/zerotune-status.json'))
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

section "Done"
echo "Open ZeroSpot from the launcher. Paste this whole report to Claude if something looks wrong."
