#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 ZeroSpot contributors
# SPDX-License-Identifier: MIT
#
# Builds the go-librespot engine for the CardputerZero (linux/arm64) and puts
# it where the CMake packaging picks it up:
#
#   third_party/go-librespot/go-librespot   (+ LICENSE, VERSION)
#
# ZeroSpot needs go-librespot's library, search and track-list API, which is
# newer than the v0.9.1 release, so this pins a tested commit of its main
# branch. By default it builds inside a Debian trixie arm64 container (the
# CardputerZero's OS), so the binary links against the same libraries the
# device has; their package names are written to DEPENDS for the .deb.
#
# Usage:
#   tools/build-engine.sh                 # Docker, debian:trixie arm64 container
#                                         # (on x86_64 hosts first enable emulation:
#                                         #  docker run --privileged --rm tonistiigi/binfmt --install arm64)
#   ENGINE_COMMIT=<sha> tools/build-engine.sh
#   tools/build-engine.sh --native        # on the Cardputer itself (slow)
set -euo pipefail

ENGINE_REPO="${ENGINE_REPO:-https://github.com/devgianlu/go-librespot.git}"
# Tested with ZeroSpot 1.0.0 (go-librespot main, 2026-11-27).
ENGINE_COMMIT="${ENGINE_COMMIT:-15c537ae17d488bdf4ce7a6b465666773f087869}"

# Pulse-to-ALSA shim for Spotify Soloist (MIT, github.com/foonerd/alsa_soloist_connect).
SHIM_REPO="${SHIM_REPO:-https://github.com/foonerd/alsa_soloist_connect.git}"
SHIM_COMMIT="${SHIM_COMMIT:-b39e14b95d537a55a942166667d0ad737b2d8873}" # shim 0.2.13

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SHIM_SRC="${ROOT}/.cache/soloist-shim-src"
SHIM_OUT="${ROOT}/third_party/soloist-shim"
SRC="${ROOT}/.cache/go-librespot-src"
OUT="${ROOT}/third_party/go-librespot"
MODE="container"
[[ "${1:-}" == "--native" ]] && MODE="native"
DEPENDS_FILE="${SRC}/go-librespot.depends"

log() { printf '\n==> %s\n' "$*"; }

log "Fetching go-librespot ${ENGINE_COMMIT:0:12}"
if [[ ! -d "${SRC}/.git" ]]; then
    git init -q "${SRC}"
    git -C "${SRC}" remote add origin "${ENGINE_REPO}"
fi
git -C "${SRC}" fetch -q --depth 1 origin "${ENGINE_COMMIT}"
git -C "${SRC}" checkout -q --force FETCH_HEAD
# ZeroSpot's small changes to go-librespot (GPL-3.0; the patches are in this
# repository): packaging/engine-patches/*.patch, applied in order.
for patch in "${ROOT}"/packaging/engine-patches/*.patch; do
    [[ -e "$patch" ]] || continue
    log "Applying $(basename "$patch")"
    git -C "${SRC}" apply --whitespace=nowarn "$patch"
done

log "Fetching Soloist ALSA shim ${SHIM_COMMIT:0:12}"
if [[ ! -d "${SHIM_SRC}/.git" ]]; then
    git init -q "${SHIM_SRC}"
    git -C "${SHIM_SRC}" remote add origin "${SHIM_REPO}"
fi
git -C "${SHIM_SRC}" fetch -q --depth 1 origin "${SHIM_COMMIT}"
git -C "${SHIM_SRC}" checkout -q --force FETCH_HEAD

# Build + dependency scan, run inside the container (or on the device).
cat > "${SRC}/.zerospot-build.sh" <<'BUILD'
#!/bin/bash
set -euo pipefail
export GOTOOLCHAIN=auto GOFLAGS=-buildvcs=false CGO_ENABLED=1
go version
go build -trimpath -ldflags "-s -w" -o go-librespot ./cmd/daemon
# ZeroSpot's own engine changes have tests: run them.
go test -count=1 -run 'TestParseContextAutoplayQuery|TestZerospotLocalRequest|TestZerospotLocalOnlyBlocks' ./daemon/
# Debian packages providing the shared libraries the binary links against
# (libc6 is always present).
ldd go-librespot | awk '/=>/ {print $3}' | while read -r lib; do
    dpkg-query -S "$(readlink -f "$lib")" 2>/dev/null | cut -d: -f1
done | sort -u | grep -vx 'libc6' | paste -sd, - | sed 's/,/, /g' > go-librespot.depends
echo "runtime packages: $(cat go-librespot.depends)"

# Soloist shim: libpulse.so.0 implemented on ALSA (links libasound + libc only).
if [[ -d /shim/shim ]]; then
    rm -rf /tmp/shim-build /tmp/shim-src
    # Copy the sources and drop -Werror: upstream builds with Debian 12's GCC,
    # and a newer compiler's new warnings must not fail our build.
    cp -r /shim/shim /tmp/shim-src
    sed -i 's/ -Werror//' /tmp/shim-src/CMakeLists.txt
    cmake -S /tmp/shim-src -B /tmp/shim-build -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build /tmp/shim-build -j"$(nproc)" >/dev/null
    mkdir -p shim-out
    cp "$(find /tmp/shim-build -name 'libpulse.so.0*' -type f | head -n 1)" shim-out/libpulse.so.0
    if ldd shim-out/libpulse.so.0 | grep -E 'libpulse\.so|libglib|libpcre'; then
        echo "shim must not link libpulse or glib" >&2
        exit 1
    fi
    echo "shim exports $(nm -D shim-out/libpulse.so.0 | grep -c ' T pa_') pa_* functions"
fi
BUILD
chmod +x "${SRC}/.zerospot-build.sh"

if [[ "${MODE}" == "container" ]]; then
    command -v docker >/dev/null || { echo "docker is required (or use --native on the device)" >&2; exit 1; }
    log "Building for linux/arm64 in debian:trixie (Docker)"
    docker run --rm --platform linux/arm64 \
        -v "${SRC}:/src" -v "${SHIM_SRC}:/shim:ro" -w /src \
        -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
        -e GOCACHE=/src/.gocache/build -e GOMODCACHE=/src/.gocache/mod \
        debian:trixie bash -euc '
            export DEBIAN_FRONTEND=noninteractive
            apt-get update -qq
            apt-get install -y -qq --no-install-recommends \
                golang-go gcc libc6-dev pkg-config ca-certificates cmake make binutils \
                libasound2-dev libflac-dev libmpg123-dev libogg-dev libvorbis-dev >/dev/null
            ./.zerospot-build.sh
            chown -R "$HOST_UID:$HOST_GID" /src'
else
    # On the Cardputer (Debian trixie arm64). Needs ~1 GB of RAM+swap:
    #   sudo apt install golang-go pkg-config libasound2-dev libflac-dev libmpg123-dev \
    #       libogg-dev libvorbis-dev
    # go.mod asks for Go 1.25; GOTOOLCHAIN=auto downloads it when needed.
    command -v go >/dev/null || { echo "go is required: sudo apt install golang-go" >&2; exit 1; }
    log "Building natively (this takes a while on the CM0)"
    (cd "${SRC}" && ./.zerospot-build.sh)
fi
BIN="${SRC}/go-librespot"

[[ -x "${BIN}" ]] || { echo "build did not produce ${BIN}" >&2; exit 1; }
mkdir -p "${OUT}"
install -m 0755 "${BIN}" "${OUT}/go-librespot"
install -m 0644 "${SRC}/LICENSE" "${OUT}/LICENSE"
printf 'go-librespot %s (%s), ZeroSpot patches: %s\n' "${ENGINE_COMMIT}" "${ENGINE_REPO}" \
    "$(cd "${ROOT}/packaging/engine-patches" 2>/dev/null && ls *.patch 2>/dev/null | paste -sd' ' - || echo none)" > "${OUT}/VERSION"
install -m 0644 "${DEPENDS_FILE}" "${OUT}/DEPENDS"

if [[ -f "${SRC}/shim-out/libpulse.so.0" ]]; then
    mkdir -p "${SHIM_OUT}"
    install -m 0644 "${SRC}/shim-out/libpulse.so.0" "${SHIM_OUT}/libpulse.so.0"
    install -m 0644 "${SHIM_SRC}/LICENSE" "${SHIM_OUT}/LICENSE"
    printf 'alsa_soloist_connect shim %s (%s)\n' "${SHIM_COMMIT}" "${SHIM_REPO}" > "${SHIM_OUT}/VERSION"
    log "Soloist shim ready: ${SHIM_OUT}/libpulse.so.0"
fi

log "Engine ready: ${OUT}/go-librespot"
command -v file >/dev/null && file "${OUT}/go-librespot" || true
echo "Now build the package:  cmake --workflow --preset cp0-cross-package"
