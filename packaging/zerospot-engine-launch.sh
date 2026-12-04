#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts the go-librespot engine for ZeroSpot (run by zerospot-engine.service).
# Copies /etc/zerospot/engine.yml into the private state directory as
# config.yml, resolving `audio_device: auto` to the Cardputer's sound card.
set -eu

STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerospot}"

# zerospot-engine-signout.service (engine stopped): forget the saved login
# only; settings and cache stay.
if [ "${1:-}" = "--sign-out" ]; then
    rm -f "$STATE_DIR/state.json" "$STATE_DIR/credentials.json"
    echo "zerospot-engine: signed out; the sign-in QR code shows next"
    exit 0
fi
# go-librespot resolves the user config/cache dirs at startup and exits if
# neither HOME nor XDG_CONFIG_HOME is set, which is the case for a systemd
# DynamicUser service. Point them at the private state directory.
export HOME="${HOME:-$STATE_DIR}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$STATE_DIR}"
CONFIG_SRC="${ZEROSPOT_ENGINE_CONFIG:-/etc/zerospot/engine.yml}"
CARDS="${ZEROSPOT_ASOUND_CARDS:-/proc/asound/cards}"

ENGINE="${ZEROSPOT_ENGINE_BIN:-}"
if [ -z "$ENGINE" ]; then
    for candidate in /usr/lib/zerospot/go-librespot /usr/local/bin/go-librespot /usr/bin/go-librespot; do
        if [ -x "$candidate" ]; then
            ENGINE="$candidate"
            break
        fi
    done
fi
if [ -z "$ENGINE" ] || [ ! -x "$ENGINE" ]; then
    echo "zerospot-engine: go-librespot binary not found." >&2
    echo "Build it with tools/build-engine.sh and rebuild the package, or install" >&2
    echo "go-librespot to /usr/local/bin/go-librespot." >&2
    exit 1
fi

# Prints "id name" for each ALSA card, e.g. "ES8389 simple-card - ES8389".
list_cards() {
    [ -r "$CARDS" ] || return 0
    sed -n 's/^ *[0-9][0-9]* \[\([^] ]*\) *\]: *\(.*\)$/\1 \2/p' "$CARDS"
}

detect_audio_device() {
    # A system-wide ALSA setup (e.g. from the Cardputer OS image) wins.
    if [ -f /etc/asound.conf ]; then
        echo default
        return
    fi
    id=$(list_cards | grep -i 'es83\|cardputer' | head -n 1 | cut -d ' ' -f 1)
    if [ -z "$id" ]; then
        # Otherwise the first card that is not HDMI or the Pi's PWM output.
        id=$(list_cards | grep -vi 'hdmi\|vc4\|headphones\|bcm2835' | head -n 1 | cut -d ' ' -f 1)
    fi
    if [ -n "$id" ]; then
        echo "plughw:CARD=$id"
    else
        echo default
    fi
}

configured=$(sed -n 's/^[[:space:]]*audio_device:[[:space:]]*//p' "$CONFIG_SRC" | head -n 1 |
    sed 's/[[:space:]]*#.*$//; s/^["'\'']//; s/["'\'']$//')
if [ -z "$configured" ] || [ "$configured" = "auto" ]; then
    audio_device=$(detect_audio_device)
else
    audio_device="$configured"
fi

# With playback through Spotify Soloist (the default), go-librespot must never
# open the sound card: an ALSA hw device can only be open once, and Soloist
# would fail to play (skipping track after track). Send its audio to /dev/null.
UI_CONFIG="${ZEROSPOT_UI_CONFIG:-/etc/zerospot/zerospot.conf}"
playback=$(sed -n 's/^[[:space:]]*playback[[:space:]]*=[[:space:]]*//p' "$UI_CONFIG" 2>/dev/null | tail -n 1 | tr -d '[:space:]')
[ -n "$playback" ] || playback=soloist

mkdir -p "$STATE_DIR"
umask 077
tmp="$STATE_DIR/config.yml.tmp"
if grep -q '^[[:space:]]*audio_device:' "$CONFIG_SRC"; then
    sed "s|^\([[:space:]]*audio_device:\).*|\1 \"$audio_device\"|" "$CONFIG_SRC" > "$tmp"
else
    cat "$CONFIG_SRC" > "$tmp"
    printf '\naudio_device: "%s"\n' "$audio_device" >> "$tmp"
fi
if [ "$playback" = "soloist" ]; then
    sed -i 's|^\([[:space:]]*audio_backend:\).*|\1 pipe|' "$tmp"
    grep -q '^[[:space:]]*audio_backend:' "$tmp" || printf 'audio_backend: pipe\n' >> "$tmp"
    printf 'audio_output_pipe: /dev/null\n' >> "$tmp"
    audio_device="none (Soloist plays; go-librespot -> /dev/null)"
    # Don't list go-librespot as a Spotify Connect device: Soloist is the
    # one "Cardputer Zero" (packaging/engine-patches/0001-hide-connect-device.patch).
    export ZEROSPOT_HIDE_CONNECT_DEVICE=1
fi
mv "$tmp" "$STATE_DIR/config.yml"

echo "zerospot-engine: $ENGINE, audio device $audio_device"
exec "$ENGINE" --config_dir "$STATE_DIR"
