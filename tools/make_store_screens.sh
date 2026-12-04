#!/bin/sh
# Renders the CardputerZero store screenshots from the headless harness:
# mock engine + mock Soloist (with made-up covers), the Up Next service and
# `zerospot_headless --scenario store`, then tools/make_store_assets.py.
#
#   tools/make_store_screens.sh [build-dir]     (default build/headless)
#
# Needs: a headless build (README "Tests"), python3 with Pillow, g++.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build/headless}
OUT=$(mktemp -d)
PORT=7601 SOLOIST=7602 QUEUE=7603

g++ -std=c++17 -O1 -I"$ROOT/src/spotify" -I"$ROOT/src/queue" "$ROOT"/src/queue/*.cpp "$ROOT"/src/spotify/*.cpp \
    -lpthread -o "$OUT/zerospot-queue"
python3 "$ROOT/tools/make_store_assets.py" --covers "$OUT/art"

ZEROSPOT_MOCK_COVERS=1 python3 "$ROOT/tools/mock_engine.py" --port $PORT --soloist-port $SOLOIST >/dev/null 2>&1 &
MOCK=$!
sleep 1.2
"$OUT/zerospot-queue" --port $QUEUE --engine-port $PORT --soloist-port $SOLOIST 2>/dev/null &
QUEUED=$!
trap 'kill $MOCK $QUEUED 2>/dev/null || true' EXIT
sleep 0.5
ZEROSPOT_HEADLESS_ART=1 "$BUILD/zerospot_headless" --port $PORT --soloist-port $SOLOIST --queue-port $QUEUE \
    --scenario store --out "$OUT" >/dev/null
python3 "$ROOT/tools/make_store_assets.py" "$OUT"
echo "frames: $OUT"
