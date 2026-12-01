#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroTune contributors
# SPDX-License-Identifier: MIT
#
# Builds the go-librespot engine for the CardputerZero (linux/arm64) and puts
# it where the CMake packaging picks it up:
#
#   third_party/go-librespot/go-librespot   (+ LICENSE, VERSION)
#
# ZeroTune needs go-librespot's library, search and track-list API, which is
# newer than the v0.9.1 release, so this pins a tested commit of its main
# branch. Uses go-librespot's own Docker cross-compile setup (crosscompile.sh),
# so it needs Docker on an x86_64 Linux host (or WSL2 / Docker Desktop).
#
# Usage:
#   tools/build-engine.sh                 # pinned commit, Docker cross build
#   ENGINE_COMMIT=<sha> tools/build-engine.sh
#   tools/build-engine.sh --native        # on the Cardputer itself (slow)
set -euo pipefail

ENGINE_REPO="${ENGINE_REPO:-https://github.com/devgianlu/go-librespot.git}"
# Tested with ZeroTune 1.0.0 (go-librespot main, 2026-11-27).
ENGINE_COMMIT="${ENGINE_COMMIT:-15c537ae17d488bdf4ce7a6b465666773f087869}"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${ROOT}/.cache/go-librespot-src"
OUT="${ROOT}/third_party/go-librespot"
MODE="docker"
[[ "${1:-}" == "--native" ]] && MODE="native"

log() { printf '\n==> %s\n' "$*"; }

log "Fetching go-librespot ${ENGINE_COMMIT:0:12}"
if [[ ! -d "${SRC}/.git" ]]; then
    git init -q "${SRC}"
    git -C "${SRC}" remote add origin "${ENGINE_REPO}"
fi
git -C "${SRC}" fetch -q --depth 1 origin "${ENGINE_COMMIT}"
git -C "${SRC}" checkout -q --force FETCH_HEAD

if [[ "${MODE}" == "docker" ]]; then
    command -v docker >/dev/null || { echo "docker is required (or use --native on the device)" >&2; exit 1; }
    log "Cross-compiling for arm64 in Docker (first run builds vcpkg deps, ~15-30 min)"
    (cd "${SRC}" && ./crosscompile.sh arm64)
    BIN="${SRC}/go-librespot-arm64"
else
    # On the Cardputer (Debian trixie arm64). Needs ~1 GB of RAM+swap:
    #   sudo apt install golang-go pkg-config libasound2-dev libvorbis-dev \
    #       libogg-dev libflac-dev libmpg123-dev
    #   sudo dphys-swapfile setup  # or another swap file, if RAM is short
    # go.mod asks for Go 1.25; GOTOOLCHAIN=auto downloads it when needed.
    command -v go >/dev/null || { echo "go is required: sudo apt install golang-go" >&2; exit 1; }
    log "Building natively (this takes a while on the CM0)"
    (cd "${SRC}" && GOTOOLCHAIN=auto CGO_ENABLED=1 go build -trimpath -ldflags "-s -w" -o go-librespot ./cmd/daemon)
    BIN="${SRC}/go-librespot"
fi

[[ -x "${BIN}" ]] || { echo "build did not produce ${BIN}" >&2; exit 1; }
mkdir -p "${OUT}"
install -m 0755 "${BIN}" "${OUT}/go-librespot"
install -m 0644 "${SRC}/LICENSE" "${OUT}/LICENSE"
printf 'go-librespot %s (%s)\n' "${ENGINE_COMMIT}" "${ENGINE_REPO}" > "${OUT}/VERSION"

log "Engine ready: ${OUT}/go-librespot"
command -v file >/dev/null && file "${OUT}/go-librespot" || true
echo "Now build the package:  cmake --workflow --preset cp0-cross-package"
