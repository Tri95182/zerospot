#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts Spotify Soloist for ZeroSpot (zerospot-soloist.service), playing
# through the bundled Pulse-to-ALSA shim straight into the sound card.
#   --check   exit 0 if Soloist can start (binary + API key), else explain.
set -eu

STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerospot-soloist}"
BIN="${ZEROSPOT_SOLOIST_BIN:-/opt/zerospot/soloist/soloist}"
SHIM="${ZEROSPOT_SOLOIST_SHIM:-/usr/lib/zerospot/soloist-shim/libpulse.so.0}"
CACHE_DIR="${CACHE_DIRECTORY:-/var/cache/zerospot-soloist}"
CARDS="${ZEROSPOT_ASOUND_CARDS:-/proc/asound/cards}"
WS_PORT="${SOLOIST_WS_PORT:-9878}"

if [ ! -f "$BIN" ]; then
    echo "zerospot-soloist: Soloist is not downloaded yet; run: sudo zerospot-soloist update" >&2
    exit 1
fi
if [ -z "${API_KEY:-}" ]; then
    echo "zerospot-soloist: no API key yet; add it from a phone (scan the QR code on the Cardputer)" >&2
    exit 1
fi
if [ ! -f "$SHIM" ]; then
    echo "zerospot-soloist: ALSA shim missing at $SHIM (broken package?)" >&2
    exit 1
fi
[ "${1:-}" = "--check" ] && exit 0

# Run Soloist in place if this folder allows running programs. Some images
# mount the services' state folders no-exec; then run a copy from the
# service's private /var/tmp (disk, removed when the service stops).
if [ ! -x "$BIN" ]; then
    echo "zerospot-soloist: can't run $BIN in place (uid $(id -u); $(stat -c 'owner uid %u, mode %a' "$BIN" 2>/dev/null); mount: $(findmnt -no OPTIONS -T "$BIN" 2>/dev/null || echo unknown)); running a copy from /var/tmp" >&2
    run_dir=$(mktemp -d /var/tmp/soloist.XXXXXX)
    cp "$BIN" "$run_dir/soloist"
    chmod 700 "$run_dir/soloist"
    BIN="$run_dir/soloist"
    if [ ! -x "$BIN" ]; then
        echo "zerospot-soloist: the copy can't run either (mount: $(findmnt -no OPTIONS -T "$BIN" 2>/dev/null || echo unknown))" >&2
        exit 1
    fi
fi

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

echo "zerospot-soloist: $("$BIN" --version 2>/dev/null | head -n 1), device ${DEVICE_NAME:-Cardputer Zero}, audio $device"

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
