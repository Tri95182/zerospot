#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Starts the go-librespot engine (sign-in, library, search) for ZeroSpot.
# ZeroSpot runs this as its own child, as you, only while the app is open.
#   ZEROSPOT_ENGINE_STATE        login and settings (~/.local/share/zerospot/engine)
#   ZEROSPOT_ENGINE_USER_CONFIG  your own engine.yml, if it exists (~/.config/zerospot/engine.yml)
# The packaged defaults are in /etc/zerospot/engine.yml. go-librespot never
# plays sound here (Spotify Soloist does): its audio goes to /dev/null.
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

STATE_DIR="${ZEROSPOT_ENGINE_STATE:-}"
if [ -z "$STATE_DIR" ]; then
    echo "zerospot-engine: ZeroSpot starts this; ZEROSPOT_ENGINE_STATE is not set" >&2
    exit 1
fi
CONFIG_SRC=/etc/zerospot/engine.yml
if [ -n "${ZEROSPOT_ENGINE_USER_CONFIG:-}" ] && [ -f "$ZEROSPOT_ENGINE_USER_CONFIG" ]; then
    CONFIG_SRC="$ZEROSPOT_ENGINE_USER_CONFIG"
fi

ENGINE=/usr/lib/zerospot/go-librespot
[ -n "${ZEROSPOT_ENGINE_BIN:-}" ] && ENGINE="$ZEROSPOT_ENGINE_BIN"
if [ ! -x "$ENGINE" ]; then
    echo "zerospot-engine: go-librespot binary not found at $ENGINE" >&2
    exit 1
fi
if [ ! -r "$CONFIG_SRC" ]; then
    echo "zerospot-engine: can't read $CONFIG_SRC" >&2
    exit 1
fi

mkdir -p "$STATE_DIR"
umask 077
tmp="$STATE_DIR/config.yml.tmp"
# Never a sound card (Soloist plays): audio to /dev/null through the pipe
# backend, whatever the settings file says about audio.
grep -v '^[[:space:]]*\(audio_backend\|audio_device\|audio_output_pipe\|audio_buffer_time\|audio_period_count\):' \
    "$CONFIG_SRC" > "$tmp"
printf '\naudio_backend: pipe\naudio_output_pipe: /dev/null\n' >> "$tmp"
mv "$tmp" "$STATE_DIR/config.yml"

# Less memory for a little more CPU: collect garbage at 1.2x the live heap,
# aim for 32 MiB, and two Go threads running at once (fewer per-thread caches).
export GOGC=20 GOMEMLIMIT=32MiB GOMAXPROCS=2
# Soloist is the one "Cardputer Zero" in Spotify's device list
# (packaging/engine-patches/0001-hide-connect-device.patch).
export ZEROSPOT_HIDE_CONNECT_DEVICE=1
echo "zerospot-engine: $ENGINE, settings from $CONFIG_SRC"
exec "$ENGINE" --config_dir "$STATE_DIR"
