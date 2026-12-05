#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts Spotify Soloist for ZeroSpot (zerospot-soloist.service), playing
# through the bundled Pulse-to-ALSA shim straight into the sound card.
#   --check     exit 0 if Soloist can start (binary + API key), else explain.
#   --sign-out  (zerospot-soloist-signout.service, Soloist stopped) forget
#               the Spotify session Soloist saved when you picked the
#               Cardputer on your phone. The API key stays.
set -eu

STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerospot-soloist}"

if [ "${1:-}" = "--sign-out" ]; then
    # Soloist keeps its session in its data directory and has no sign-out
    # command (Spotify: re-pairing is the only other way to clear it).
    rm -rf "$STATE_DIR/data"
    echo "zerospot-soloist: signed out; pick the Cardputer in Spotify to link it again"
    exit 0
fi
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
[ "$device" = "auto" ] && device=$(detect_device)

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
exec env LD_PRELOAD="$SHIM" APULSE_PLAYBACK_DEVICE="$device" \
    "$BIN" \
    --device-name "${DEVICE_NAME:-Cardputer Zero}" \
    --api-key "$key" \
    --data-dir "$STATE_DIR/data" \
    --cache-dir "$CACHE_DIR" \
    --ws "127.0.0.1:$WS_PORT" \
    --initial-volume "${INITIAL_VOLUME:-60}" \
    --cache-size "${CACHE_SIZE:-512}"
