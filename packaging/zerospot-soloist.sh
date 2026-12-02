#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# zerospot-soloist: manage Spotify Soloist for ZeroSpot.
#   sudo zerospot-soloist set-key   store your Soloist API key (asked for, not echoed)
#   sudo zerospot-soloist update    download the newest Soloist build from Spotify
#   sudo zerospot-soloist status    show what is installed and running
#
# Soloist is downloaded from Spotify on this device (its license does not
# allow redistributing it). Builds expire after 90 days; a timer updates it.
# The download runs as Soloist's own unprivileged user (zerospot-soloist-
# update.service runs `zerospot-soloist fetch`), never as root.
set -eu

ENV_FILE="${ZEROSPOT_SOLOIST_ENV:-/etc/zerospot/soloist.env}"
# Key saved from the phone setup page (zerospot-setup.service); it wins over ENV_FILE.
PHONE_KEY="${ZEROSPOT_PHONE_KEY:-/var/lib/private/zerospot-setup/soloist.env}"
# Soloist's state folder as root sees it (/var/lib/private/...), or as the
# service sees it ($STATE_DIRECTORY, inside the update unit).
if [ -n "${STATE_DIRECTORY:-}" ]; then
    DIR="${ZEROSPOT_SOLOIST_DIR:-$STATE_DIRECTORY/bin}"
else
    DIR="${ZEROSPOT_SOLOIST_DIR:-/var/lib/private/zerospot-soloist/bin}"
fi
BIN="$DIR/soloist"
CDN="${SOLOIST_CDN:-https://soloist-builds.spotifycdn.com}"

need_root() {
    if [ "$(id -u)" != 0 ]; then
        echo "Run with sudo: sudo zerospot-soloist $1" >&2
        exit 1
    fi
}

set_env() { # set_env KEY VALUE: replace or add KEY=VALUE in ENV_FILE
    tmp=$(mktemp "${ENV_FILE}.XXXXXX")
    chmod 600 "$tmp"
    if [ -f "$ENV_FILE" ]; then grep -v "^$1=" "$ENV_FILE" > "$tmp" || true; fi
    printf '%s=%s\n' "$1" "$2" >> "$tmp"
    mv "$tmp" "$ENV_FILE"
}

case "${1:-status}" in
set-key)
    need_root set-key
    mkdir -p /etc/zerospot
    # Only asked for, never taken as an argument (that would show up in the
    # process list and the shell history).
    key=""
    if [ -n "${2:-}" ]; then
        echo "Don't put the key on the command line; paste it when asked." >&2
        exit 1
    fi
    if true; then
        echo "Paste your Spotify Soloist API key (developer.spotify.com/dashboard/soloist)."
        printf 'API key: '
        stty -echo 2>/dev/null || true
        read -r key
        stty echo 2>/dev/null || true
        echo
    fi
    # Drop whitespace and terminal paste markers (bracketed paste: ESC[200~ ESC[201~).
    key=$(printf '%s' "$key" | tr -d '[:space:]' | sed 's/\x1b\[20[01]~//g; s/\[20[01]~//g' | tr -d '\033')
    if [ -z "$key" ]; then
        echo "No key received: the paste didn't arrive. In a Windows console, right-click to paste, then press Enter." >&2
        exit 1
    fi
    # Anything printable except quotes and backslashes (they would break the
    # settings file). Only the length is ever shown, never the key.
    case "$key" in
        *[\"\'\\]*|*[![:print:]]*)
            echo "The key contains characters it shouldn't (${#key} characters received). Copy it again and retry." >&2
            exit 1 ;;
    esac
    if [ "${#key}" -lt 16 ]; then
        echo "That key is too short (${#key} characters received). Copy the whole key and retry." >&2
        exit 1
    fi
    [ -f "$ENV_FILE" ] || { umask 077; printf '# Spotify Soloist settings for ZeroSpot (root only)\nDEVICE_NAME=Cardputer Zero\nPLAYBACK_DEVICE=auto\nINITIAL_VOLUME=60\nCACHE_SIZE=512\n' > "$ENV_FILE"; }
    set_env API_KEY "$key"
    chmod 600 "$ENV_FILE"
    # A key typed here replaces one saved from the phone.
    rm -f "$PHONE_KEY"
    echo "Saved to $ENV_FILE."
    [ -x "$BIN" ] || "$0" update || true
    systemctl reset-failed zerospot-soloist.service 2>/dev/null || true
    systemctl restart zerospot-soloist.service
    echo "Soloist restarted. Now open Spotify on a phone on the same Wi-Fi, tap the"
    echo "devices icon and pick \"$(sed -n 's/^DEVICE_NAME=//p' "$ENV_FILE" | head -n 1)\" once to link your account."
    ;;
update)
    need_root update
    # systemd runs the download as Soloist's unprivileged user; this waits for it.
    if systemctl start zerospot-soloist-update.service; then
        "$0" status | head -n 1
    else
        journalctl -u zerospot-soloist-update.service -n 15 --no-pager >&2 || true
        exit 1
    fi
    ;;
fetch)
    # Internal: run by zerospot-soloist-update.service. Never as root: the
    # downloaded binary is test-run here.
    if [ "$(id -u)" = 0 ]; then
        echo "Not as root. Use: sudo zerospot-soloist update" >&2
        exit 1
    fi
    case "$(dpkg --print-architecture)" in
        arm64) arch=arm64 ;; armhf) arch=arm32 ;; amd64) arch=x86_64 ;;
        *) echo "unsupported architecture" >&2; exit 1 ;;
    esac
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    url="$CDN/soloist_release_${arch}.tar.gz"
    # https only; -z: only download when Spotify has a build newer than ours.
    if [ -x "$BIN" ]; then
        curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --max-filesize 300M -R -z "$BIN" -o "$tmp/soloist.tar.gz" "$url"
    else
        curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --max-filesize 300M -R -o "$tmp/soloist.tar.gz" "$url"
    fi
    if [ ! -s "$tmp/soloist.tar.gz" ]; then
        echo "Soloist is up to date ($(cat "$DIR/VERSION" 2>/dev/null || echo unknown version))."
        exit 0
    fi
    mkdir -p "$tmp/x"
    # --no-same-owner/permissions: ignore owners and modes from the archive.
    tar -xzf "$tmp/soloist.tar.gz" -C "$tmp/x" --no-same-owner --no-same-permissions
    new=$(find "$tmp/x" -type f -name soloist | head -n 1)
    [ -n "$new" ] || { echo "No soloist binary in the download" >&2; exit 1; }
    chmod 755 "$new"
    if ! version=$(timeout 20 "$new" --version 2>&1 | head -n 1); then
        echo "Downloaded Soloist does not run here: $version" >&2
        exit 1
    fi
    # bin/ and the binary are readable/runnable by any user (it's Spotify's
    # public download, not a secret): Soloist runs it even when its dynamic
    # UID differs from the one that downloaded it. The key and Soloist's data
    # stay private (the state folder itself is 0700).
    mkdir -p "$DIR"
    chmod 755 "$DIR"
    install -m 755 "$new" "$BIN.new"
    touch -r "$tmp/soloist.tar.gz" "$BIN.new"
    printf '%s\n' "$version" > "$DIR/VERSION"
    # Moving it into place wakes zerospot-soloist-installed.path, which starts
    # Soloist if it isn't running; a running Soloist picks it up on its next start.
    mv "$BIN.new" "$BIN"
    echo "Installed $version"
    ;;
status)
    # Never runs the downloaded binary (status may run as root): the version
    # comes from the note the unprivileged update wrote next to it.
    if [ "$(id -u)" != 0 ] && [ -z "${STATE_DIRECTORY:-}" ]; then
        echo "soloist:  run with sudo to see the installed build"
    elif [ -f "$BIN" ]; then
        echo "soloist:  $(cat "$DIR/VERSION" 2>/dev/null || echo unknown version) ($(date -r "$BIN" '+built %Y-%m-%d'))"
    else
        echo "soloist:  not downloaded (sudo zerospot-soloist update)"
    fi
    if [ "$(id -u)" = 0 ]; then
        if grep -q '^API_KEY=.' "$PHONE_KEY" 2>/dev/null; then echo "api key:  set (from the phone setup page)"
        elif grep -q '^API_KEY=.' "$ENV_FILE" 2>/dev/null; then echo "api key:  set"
        else echo "api key:  missing (open ZeroSpot on the Cardputer and scan the QR code)"; fi
    else
        echo "api key:  run with sudo to check the key"
    fi
    echo "service:  $(systemctl is-active zerospot-soloist.service 2>/dev/null || true)"
    echo "updates:  $(systemctl is-active zerospot-soloist-update.timer 2>/dev/null || true)"
    echo "setup:    $(systemctl is-active zerospot-setup.service 2>/dev/null || true) (phone setup page, port 8088)"
    ;;
*)
    sed -n '4,8p' "$0"
    exit 1
    ;;
esac
