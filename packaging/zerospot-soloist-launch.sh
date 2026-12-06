#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts Spotify Soloist for ZeroSpot (zerospot-soloist.service), playing
# through the bundled Pulse-to-ALSA shim straight into the sound card, or,
# where the system runs PipeWire (which keeps the speaker open), through
# PipeWire's PulseAudio server on 127.0.0.1:4713 (see below).
#   --check   exit 0 if Soloist can start (binary + API key), else explain.
set -eu
# Never take PATH from the environment files (see zerospot-soloist.service).
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerospot-soloist}"
BIN="${ZEROSPOT_SOLOIST_BIN:-/opt/zerospot/soloist/soloist}"
SHIM="${ZEROSPOT_SOLOIST_SHIM:-/usr/lib/zerospot/soloist-shim/libpulse.so.0}"
CACHE_DIR="${CACHE_DIRECTORY:-/var/cache/zerospot-soloist}"
CARDS="${ZEROSPOT_ASOUND_CARDS:-/proc/asound/cards}"
PIPEWIRE_PULSE="${ZEROSPOT_PIPEWIRE_PULSE:-/usr/bin/pipewire-pulse}"
PULSE_PORT="${ZEROSPOT_PULSE_PORT:-4713}"
NET_TCP="${ZEROSPOT_NET_TCP:-/proc/net/tcp}"
HIDE_KEY="${ZEROSPOT_HIDE_KEY:-/usr/lib/zerospot/libzerospot-hide-key.so}"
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

# Soloist restores the saved Spotify login once, right at startup. At boot the
# Wi-Fi (and the clock, which has no battery) can lag behind this service; a
# restore that runs then fails and Soloist drops the saved login, so you'd
# have to pick the Cardputer in Spotify again after every power-on. Wait (up
# to NETWORK_WAIT seconds) until Spotify's servers resolve and, where
# systemd-timesyncd runs, the clock is synced.
wait_s="${NETWORK_WAIT:-120}"
waited=0
net_ready() {
    getent hosts apresolve.spotify.com >/dev/null 2>&1 || return 1
    if [ -d /run/systemd/timesync ] && [ "$waited" -lt 60 ]; then
        [ -e /run/systemd/timesync/synchronized ] || return 1
    fi
    return 0
}
while ! net_ready; do
    [ "$waited" = 0 ] && echo "zerospot-soloist: waiting for the network (and clock) before restoring the Spotify login" >&2
    if [ "$waited" -ge "$wait_s" ]; then
        echo "zerospot-soloist: no network after ${wait_s}s; starting anyway" >&2
        waited=-1
        break
    fi
    sleep 2
    waited=$((waited + 2))
done
[ "$waited" -gt 0 ] && echo "zerospot-soloist: network ready after ${waited}s" >&2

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
auto_device=0
[ "$device" = "auto" ] && auto_device=1 && device=$(detect_device)

# PipeWire: its sound server (running as the logged-in user) keeps the
# speaker open, so the shim couldn't play. ZeroSpot's app then runs
# zerospot-pulse-relay as that user: it listens on 127.0.0.1:$PULSE_PORT,
# lets only this service's account in, and forwards to the user's PipeWire
# socket. Soloist plays into it with the system libpulse, next to the other
# apps. Trusted only when a login user (uid 1000-59999) owns the port, so
# another service's account can't pose as the sound server. In
# /proc/net/tcp: local 0100007F:<port hex>, state 0A (LISTEN), uid field 8.
pulse_listening() {
    awk -v want="0100007F:$(printf '%04X' "$PULSE_PORT")" \
        'toupper($2) == want && $4 == "0A" && $8 >= 1000 && $8 < 60000 { found = 1 } END { exit !found }' \
        "$NET_TCP" 2>/dev/null
}
audio=alsa
if [ "$auto_device" = 1 ] && [ -x "$PIPEWIRE_PULSE" ]; then
    # At boot the user's PipeWire starts after this service: wait a little.
    pw_wait="${PULSE_WAIT:-45}"
    pw_waited=0
    while ! pulse_listening && [ "$pw_waited" -lt "$pw_wait" ]; do
        [ "$pw_waited" = 0 ] && echo "zerospot-soloist: PipeWire is installed; waiting for its sound link on 127.0.0.1:$PULSE_PORT" >&2
        sleep 2
        pw_waited=$((pw_waited + 2))
    done
    if pulse_listening; then
        audio=pipewire
        device="pipewire (PulseAudio on 127.0.0.1:$PULSE_PORT)"
    else
        echo "zerospot-soloist: PipeWire's sound relay isn't running yet (open ZeroSpot to start it); trying the sound card directly" >&2
    fi
fi
if [ -n "${RUNTIME_DIRECTORY:-}" ] && [ -d "$RUNTIME_DIRECTORY" ]; then
    # Which way Soloist plays, for ZeroSpot (restarts Soloist once the
    # PipeWire link is on).
    printf '%s\n' "$audio" > "$RUNTIME_DIRECTORY/audio.tmp" && chmod 644 "$RUNTIME_DIRECTORY/audio.tmp" &&
        mv -f "$RUNTIME_DIRECTORY/audio.tmp" "$RUNTIME_DIRECTORY/audio"
    # This service's account number, for zerospot-pulse-relay: it lets only
    # this account into PipeWire. systemd picks the number (DynamicUser) and
    # many images can't look it up by name (no nss-systemd). Only this
    # account can write in this folder, so the relay can trust the file.
    id -u > "$RUNTIME_DIRECTORY/uid.tmp" && chmod 644 "$RUNTIME_DIRECTORY/uid.tmp" &&
        mv -f "$RUNTIME_DIRECTORY/uid.tmp" "$RUNTIME_DIRECTORY/uid"
fi

# Soloist (and its crash reporter) expect a home directory.
export HOME="$STATE_DIR"
mkdir -p "$STATE_DIR/data" "$CACHE_DIR"
# Stale crash-reporter locks from an unclean exit block the next start.
rm -f "$STATE_DIR"/data/crashpad/pending/*.lock 2>/dev/null || true

echo "zerospot-soloist: $("$BIN" --version 2>/dev/null | head -n 1), device ${DEVICE_NAME:-Cardputer Zero}, audio $device"

# The key must be passed as an argument; drop it from the environment. The
# shim (preloaded) overwrites it in /proc/PID/cmdline after two seconds.
# Soloist reports a failed sign-in (e.g. Spotify refusing the API key) only
# in its log. Pass its output on to the journal and write the last failure
# to /run/zerospot-soloist/login-error (world-readable, gone when the
# service stops) so ZeroSpot can show it on screen.
if [ -n "${RUNTIME_DIRECTORY:-}" ] && [ -d "$RUNTIME_DIRECTORY" ] && command -v mkfifo >/dev/null 2>&1; then
    status="$RUNTIME_DIRECTORY/login-error"
    fifo="$RUNTIME_DIRECTORY/output"
    rm -f "$fifo" "$status"
    if mkfifo -m 600 "$fifo"; then
        (
            while IFS= read -r line; do
                printf '%s\n' "$line"
                case "$line" in
                    *"login failed"*)
                        printf '%s\n' "${line#*login failed: }" > "$status.tmp" &&
                            chmod 644 "$status.tmp" && mv -f "$status.tmp" "$status"
                        ;;
                    *"logged in"*|*"session restored"*|*"login succeeded"*)
                        rm -f "$status"
                        ;;
                esac
            done < "$fifo"
        ) &
        exec > "$fifo" 2>&1
    fi
fi

key="$API_KEY"
unset API_KEY
if [ "$audio" = pipewire ]; then
    # The system libpulse instead of the shim; libzerospot-hide-key hides
    # the key from /proc/PID/cmdline as the shim does.
    preload=""
    [ -f "$HIDE_KEY" ] && preload="$HIDE_KEY"
    set -- env LD_PRELOAD="$preload" PULSE_SERVER="tcp:127.0.0.1:$PULSE_PORT" \
        PULSE_PROP="application.name='Spotify (ZeroSpot)'"
else
    set -- env LD_PRELOAD="$SHIM" APULSE_PLAYBACK_DEVICE="$device"
fi
exec "$@" \
    "$BIN" \
    --device-name "${DEVICE_NAME:-Cardputer Zero}" \
    --api-key "$key" \
    --data-dir "$STATE_DIR/data" \
    --cache-dir "$CACHE_DIR" \
    --ws "127.0.0.1:$WS_PORT" \
    --initial-volume "${INITIAL_VOLUME:-60}" \
    --cache-size "${CACHE_SIZE:-512}"
