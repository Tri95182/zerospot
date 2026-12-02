#!/bin/sh
# Stand-in for sudo in the headless harness (ZEROSPOT_SUDO): accepts the
# password "letmein" and records what it would have run in $FAKE_SUDO_LOG.
log=/tmp/fake_sudo.log # ZeroSpot runs sudo with a clean environment
if [ "$1" = "-n" ]; then
    exit 1 # a password is needed
fi
IFS= read -r pw || pw=""
if [ "$pw" != "letmein" ]; then
    echo "Sorry, try again." >&2
    echo "sudo: 1 incorrect password attempt" >&2
    exit 1
fi
shift 5 # -S -k -p "" --
echo "ran: $*" >> "$log"
exit 0
