#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
#
# Starts the go-librespot engine for ZeroTune (run by zerotune-engine.service).
# Copies /etc/zerotune/engine.yml into the private state directory as
# config.yml, resolving `audio_device: auto` to the Cardputer's sound card.
set -eu

STATE_DIR="${STATE_DIRECTORY:-/var/lib/zerotune}"
# go-librespot resolves the user config/cache dirs at startup and exits if
# neither HOME nor XDG_CONFIG_HOME is set, which is the case for a systemd
# DynamicUser service. Point them at the private state directory.
export HOME="${HOME:-$STATE_DIR}"
export XDG_CONFIG_HOME="${XDG_CONFIG_HOME:-$STATE_DIR}"
CONFIG_SRC="${ZEROTUNE_ENGINE_CONFIG:-/etc/zerotune/engine.yml}"
CARDS="${ZEROTUNE_ASOUND_CARDS:-/proc/asound/cards}"

ENGINE="${ZEROTUNE_ENGINE_BIN:-}"
if [ -z "$ENGINE" ]; then
    for candidate in /usr/lib/zerotune/go-librespot /usr/local/bin/go-librespot /usr/bin/go-librespot; do
        if [ -x "$candidate" ]; then
            ENGINE="$candidate"
            break
        fi
    done
fi
if [ -z "$ENGINE" ] || [ ! -x "$ENGINE" ]; then
    echo "zerotune-engine: go-librespot binary not found." >&2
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

mkdir -p "$STATE_DIR"
umask 077
tmp="$STATE_DIR/config.yml.tmp"
if grep -q '^[[:space:]]*audio_device:' "$CONFIG_SRC"; then
    sed "s|^\([[:space:]]*audio_device:\).*|\1 \"$audio_device\"|" "$CONFIG_SRC" > "$tmp"
else
    cat "$CONFIG_SRC" > "$tmp"
    printf '\naudio_device: "%s"\n' "$audio_device" >> "$tmp"
fi
mv "$tmp" "$STATE_DIR/config.yml"

echo "zerotune-engine: $ENGINE, audio device $audio_device"
exec "$ENGINE" --config_dir "$STATE_DIR"
