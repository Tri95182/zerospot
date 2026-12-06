#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Creates the key that signs ZeroSpot releases. Run once, on your own
# computer (Git Bash on Windows works), from the repository folder:
#
#   tools/make-signing-key.sh
#
# - The private key goes straight into the GitHub Actions secret
#   ZEROSPOT_SIGNING_KEY (needs the GitHub CLI, signed in: gh auth login).
#   It is never printed and the local copy is deleted.
# - The public key is written to packaging/zerospot-release.pub. Commit and
#   push it. From then on CI signs every release, and every Cardputer that
#   has a build with this key refuses updates that aren't signed with it.
#
# Keep it this way: whoever holds the private key can ship updates. To
# replace a lost or leaked key, run this again and push the new public key
# (Cardputers accept it with the next update that is signed with the old
# key; a Cardputer that missed that must be reinstalled by hand).
set -euo pipefail

cd "$(dirname "$0")/.."
command -v openssl >/dev/null || { echo "openssl not found" >&2; exit 1; }
command -v gh >/dev/null || { echo "GitHub CLI (gh) not found: https://cli.github.com" >&2; exit 1; }
repo="${1:-$(gh repo view --json nameWithOwner -q .nameWithOwner)}"

umask 077
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
openssl genpkey -algorithm ed25519 -out "$tmp/key.pem"
gh secret set ZEROSPOT_SIGNING_KEY --repo "$repo" < "$tmp/key.pem"
openssl pkey -in "$tmp/key.pem" -pubout -out packaging/zerospot-release.pub
# Self-test: sign and verify a message.
printf 'zerospot' > "$tmp/msg"
openssl pkeyutl -sign -inkey "$tmp/key.pem" -rawin -in "$tmp/msg" -out "$tmp/msg.sig"
openssl pkeyutl -verify -pubin -inkey packaging/zerospot-release.pub -rawin -in "$tmp/msg" -sigfile "$tmp/msg.sig" >/dev/null
rm -f "$tmp/key.pem"
echo "Secret ZEROSPOT_SIGNING_KEY set on $repo."
echo "Public key written to packaging/zerospot-release.pub:"
cat packaging/zerospot-release.pub
echo "Now: git add packaging/zerospot-release.pub && git commit -m 'Add release signing key' && git push"
