#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
#
# Starts Spotify Soloist for ZeroTune (zerotune-soloist.service), playing
# through the bundled Pulse-to-ALSA shim straight into the sound card.
#   --check   exit 0 if Soloist can start (binary + API key), else explain.
set -eu

BIN="${ZEROTUNE_SOLOIST_BIN:-/opt/zerotune/soloist/soloist}"
SHIM="${ZEROTUNE_SOLOIST_SHIM:-/usr/lib/zerotune/soloist-shim/libpulse.so.0}"
STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerotune-soloist}"
CACHE_DIR="${CACHE_DIRECTORY:-/var/cache/zerotune-soloist}"
CARDS="${ZEROTUNE_ASOUND_CARDS:-/proc/asound/cards}"
WS_PORT="${SOLOIST_WS_PORT:-9878}"

if [ ! -x "$BIN" ]; then
    echo "zerotune-soloist: Soloist is not downloaded yet; run: sudo zerotune-soloist update" >&2
    exit 1
fi
if [ -z "${API_KEY:-}" ]; then
    echo "zerotune-soloist: no API key yet; add it from a phone (scan the QR code on the Cardputer)" >&2
    exit 1
fi
if [ ! -f "$SHIM" ]; then
    echo "zerotune-soloist: ALSA shim missing at $SHIM (broken package?)" >&2
    exit 1
fi
[ "${1:-}" = "--check" ] && exit 0

list_cards() {
    [ -r "$CARDS" ] || return 0
    sed -n 's/^ *[0-9][0-9]* \[\([^] ]*\) *\]: *\(.*\)$/\1 \2/p' "$CARDS"
}
detect_device() {
    id=$(list_cards | grep -i 'es83\|cardputer' | head -n 1 | cut -d ' ' -f 1)
    [ -n "$id" ] || id=$(list_cards | grep -vi 'hdmi\|vc4\|headphones\|bcm2835' | head -n 1 | cut -d ' ' -f 1)
    if [ -n "$id" ]; then echo "plughw:CARD=$id"; else echo default; fi
}

device="${PLAYBACK_DEVICE:-auto}"
[ "$device" = "auto" ] && device=$(detect_device)

# Soloist (and its crash reporter) expect a home directory.
export HOME="$STATE_DIR"
mkdir -p "$STATE_DIR/data" "$CACHE_DIR"
# Stale crash-reporter locks from an unclean exit block the next start.
rm -f "$STATE_DIR"/data/crashpad/pending/*.lock 2>/dev/null || true

echo "zerotune-soloist: $("$BIN" --version 2>/dev/null | head -n 1), device ${DEVICE_NAME:-Cardputer Zero}, audio $device"

# The key must be passed as an argument; drop it from the environment. The
# shim (preloaded) overwrites it in /proc/PID/cmdline after two seconds.
key="$API_KEY"
unset API_KEY
exec env LD_PRELOAD="$SHIM" APULSE_PLAYBACK_DEVICE="$device" \
    "$BIN" \
    --device-name "${DEVICE_NAME:-Cardputer Zero}" \
    --api-key "$key" \
    --data-dir "$STATE_DIR/data" \
    --cache-dir "$CACHE_DIR" \
    --ws "127.0.0.1:$WS_PORT" \
    --initial-volume "${INITIAL_VOLUME:-60}" \
    --cache-size "${CACHE_SIZE:-512}"
