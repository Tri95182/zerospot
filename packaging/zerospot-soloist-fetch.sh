#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Downloads Spotify Soloist (Spotify's official player) into DIR, as you.
# ZeroSpot runs this when Soloist is missing, and once a day when it opens
# (builds expire after 90 days). Soloist may not be redistributed, so each
# device downloads it from Spotify. https only; only a newer build is
# downloaded (If-Modified-Since). Nothing runs as root.
#   zerospot-soloist-fetch DIR
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

DIR="${1:-}"
if [ -z "$DIR" ]; then
    echo "usage: zerospot-soloist-fetch DIR" >&2
    exit 2
fi
if [ "$(id -u)" = 0 ]; then
    echo "Not as root." >&2
    exit 1
fi
CDN=https://soloist-builds.spotifycdn.com
BIN="$DIR/soloist"

case "$(uname -m)" in
    aarch64|arm64) arch=arm64 ;;
    armv7l|armv6l|armhf) arch=arm32 ;;
    x86_64|amd64) arch=x86_64 ;;
    *) echo "unsupported processor: $(uname -m)" >&2; exit 1 ;;
esac
mkdir -p "$DIR"
tmp=$(mktemp -d "$DIR/.download.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
url="$CDN/soloist_release_${arch}.tar.gz"
echo "checking $url"
if [ -x "$BIN" ]; then
    curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --max-filesize 300M -R -z "$BIN" -o "$tmp/soloist.tar.gz" "$url"
else
    echo "downloading Spotify Soloist (about 50 MB)"
    curl -fsSL --proto '=https' --tlsv1.2 --retry 3 --max-filesize 300M -R -o "$tmp/soloist.tar.gz" "$url"
fi
if [ ! -s "$tmp/soloist.tar.gz" ]; then
    echo "Soloist is up to date ($(cat "$DIR/VERSION" 2>/dev/null || echo unknown version))"
    exit 0
fi
mkdir -p "$tmp/x"
# --no-same-owner/permissions: ignore owners and modes from the archive.
tar -xzf "$tmp/soloist.tar.gz" -C "$tmp/x" --no-same-owner --no-same-permissions
new=$(find "$tmp/x" -type f -name soloist | head -n 1)
[ -n "$new" ] || { echo "no soloist program in the download" >&2; exit 1; }
chmod 700 "$new"
if ! version=$(timeout 20 "$new" --version 2>&1 | head -n 1); then
    echo "the downloaded Soloist doesn't run here: $version" >&2
    exit 1
fi
mv "$new" "$BIN.new"
touch -r "$tmp/soloist.tar.gz" "$BIN.new"
printf '%s\n' "$version" > "$DIR/VERSION.new"
mv "$DIR/VERSION.new" "$DIR/VERSION"
# A running Soloist keeps the old file open; the new one is used next start.
mv "$BIN.new" "$BIN"
echo "Installed $version"
