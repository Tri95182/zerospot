#!/bin/sh
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# zerospot-privileged: the only things ZeroSpot runs with sudo. The app asks
# for your Linux password on the Cardputer and runs
#   sudo /usr/lib/zerospot/zerospot-privileged <action>
#
#   restart-soloist  restart Spotify Soloist (e.g. with a key saved from the phone)
#   relogin          sign the library engine out (shows the sign-in QR again)
#   check            do nothing (used to test whether sudo needs a password)
set -eu
PATH=/usr/sbin:/usr/bin:/sbin:/bin
export PATH

if [ "$(id -u)" != 0 ]; then
    echo "zerospot-privileged: must run as root (via sudo)" >&2
    exit 1
fi

case "${1:-}" in
restart-soloist)
    systemctl reset-failed zerospot-soloist.service 2>/dev/null || true
    systemctl restart zerospot-soloist.service
    ;;
relogin)
    # Only the saved login goes; settings, cache and Soloist stay.
    systemctl stop zerospot-engine.service
    rm -f /var/lib/private/zerospot/state.json /var/lib/private/zerospot/credentials.json
    systemctl reset-failed zerospot-engine.service 2>/dev/null || true
    systemctl start zerospot-engine.service
    ;;
check)
    ;;
*)
    echo "usage: zerospot-privileged restart-soloist|relogin|check" >&2
    exit 2
    ;;
esac
