#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts Spotify Soloist (Spotify's official player) for ZeroSpot. ZeroSpot
# runs this as its own child, as you, only while the app is open. Soloist
# plays through your sound server (PipeWire or PulseAudio) like any app.
# Set by ZeroSpot:
#   ZEROSPOT_SOLOIST_BIN    the downloaded Soloist (~/.local/share/zerospot/soloist/soloist)
#   ZEROSPOT_SOLOIST_DATA   its sign-in data;  ZEROSPOT_SOLOIST_CACHE  its cache
#   API_KEY                 your Soloist API key (never printed)
# Exit 20: Soloist isn't downloaded. Exit 21: no API key. (Soloist itself
# exits with 10 when its build has expired; ZeroSpot then downloads the new one.)
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

BIN="${ZEROSPOT_SOLOIST_BIN:-}"
DATA_DIR="${ZEROSPOT_SOLOIST_DATA:-}"
CACHE_DIR="${ZEROSPOT_SOLOIST_CACHE:-}"
HIDE_KEY="${ZEROSPOT_HIDE_KEY:-/usr/lib/zerospot/libzerospot-hide-key.so}"
WS_PORT="${SOLOIST_WS_PORT:-9878}"

if [ -z "$BIN" ] || [ -z "$DATA_DIR" ] || [ -z "$CACHE_DIR" ]; then
    echo "zerospot-soloist: ZeroSpot starts this; its folders are not set" >&2
    exit 1
fi
if [ ! -x "$BIN" ]; then
    echo "zerospot-soloist: Soloist is not downloaded yet" >&2
    exit 20
fi
if [ -z "${API_KEY:-}" ]; then
    echo "zerospot-soloist: no API key yet; add it from a phone (ZeroSpot shows a QR code)" >&2
    exit 21
fi

# Soloist restores the saved Spotify login once, right at startup; a restore
# that runs before Wi-Fi (and the clock) is up fails and drops the login.
# Wait up to 60 s for Spotify's servers to resolve.
waited=0
while ! getent hosts apresolve.spotify.com >/dev/null 2>&1; do
    [ "$waited" = 0 ] && echo "zerospot-soloist: waiting for the network before restoring the Spotify login" >&2
    if [ "$waited" -ge 60 ]; then
        echo "zerospot-soloist: no network after 60 s; starting anyway" >&2
        break
    fi
    sleep 2
    waited=$((waited + 2))
done

# The sound server: $PULSE_SERVER, or the socket in $XDG_RUNTIME_DIR
# (PipeWire's pipewire-pulse or PulseAudio). ZeroSpot shows a note when
# there is none; Soloist still starts (sign-in and the library work).
if [ -n "${PULSE_SERVER:-}" ]; then
    echo "zerospot-soloist: sound server: $PULSE_SERVER"
elif [ -n "${XDG_RUNTIME_DIR:-}" ] && [ -S "$XDG_RUNTIME_DIR/pulse/native" ]; then
    echo "zerospot-soloist: sound server: $XDG_RUNTIME_DIR/pulse/native"
else
    echo "zerospot-soloist: no sound server (PipeWire or PulseAudio) is running; no sound" >&2
fi

mkdir -p "$DATA_DIR" "$CACHE_DIR"
# Stale crash-reporter locks from an unclean exit block the next start.
rm -f "$DATA_DIR"/crashpad/pending/*.lock 2>/dev/null || true

echo "zerospot-soloist: $("$BIN" --version 2>/dev/null | head -n 1), device ${DEVICE_NAME:-Cardputer Zero}"

# Soloist takes the key only as an argument: drop it from the environment
# and let libzerospot-hide-key overwrite it in /proc/PID/cmdline.
key="$API_KEY"
unset API_KEY
preload=""
[ -f "$HIDE_KEY" ] && preload="$HIDE_KEY"
# Names Soloist's sound stream (Gh0st OS sets PULSE_PROP itself).
: "${PULSE_PROP:=application.name='Spotify (ZeroSpot)'}"
exec env LD_PRELOAD="$preload" PULSE_PROP="$PULSE_PROP" \
    "$BIN" \
    --device-name "${DEVICE_NAME:-Cardputer Zero}" \
    --api-key "$key" \
    --data-dir "$DATA_DIR" \
    --cache-dir "$CACHE_DIR" \
    --ws "127.0.0.1:$WS_PORT" \
    --initial-volume "${INITIAL_VOLUME:-60}" \
    --cache-size "${CACHE_SIZE:-512}" \
    ${VOLUME_NORMALIZATION:+--volume-normalization "$VOLUME_NORMALIZATION"}
