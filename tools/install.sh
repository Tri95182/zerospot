#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
#
# Installs the latest ZeroTune build on a CardputerZero and prints a health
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
    section "Installing ZeroTune"
    if [[ "$(dpkg --print-architecture 2>/dev/null)" != "arm64" ]]; then
        echo "This is not an arm64 system ($(dpkg --print-architecture 2>/dev/null)); run it on the Cardputer." >&2
        exit 1
    fi
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    echo "Downloading ${DEB_URL}"
    if ! curl -fL --retry 3 -o "$tmp/zerotune_arm64.deb" "$DEB_URL"; then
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

section "Sound cards"
cat /proc/asound/cards 2>/dev/null || echo "no /proc/asound/cards"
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
echo "Open ZeroTune from the launcher. Paste this whole report to Claude if something looks wrong."
