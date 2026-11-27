#!/usr/bin/env bash
# Sample a replay of an ITCH file with perf and render a flame graph.
#
#   bench/scripts/perf_flamegraph.sh [ITCH_FILE] [OUT_SVG]
#
# Linux only (docker/run.sh works). Uses the linux-profile preset: RelWithDebInfo
# with frame pointers and the hot path not force-inlined, so time is attributed
# to parse / book / hash-map frames instead of all landing in main(). That build
# is slower overall; use it for proportions, never for latency numbers.
# FlameGraph scripts come from FLAMEGRAPH_DIR (default /opt/FlameGraph).
# Uses the hardware cycles event when the PMU is exposed, otherwise falls back
# to the cpu-clock timer (e.g. inside Docker Desktop / most VMs).
set -euo pipefail
cd "$(dirname "$0")/../.."

FILE="${1:-data/synthetic.itch}"
OUT="${2:-docs/flamegraph_itch_replay.svg}"
BUILD="${BUILD:-build/linux-profile}"
FG="${FLAMEGRAPH_DIR:-/opt/FlameGraph}"
BIN="$BUILD/cpp/src/apps/itch_replay"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

if [ ! -x "$BIN" ] && [ "$BUILD" = build/linux-profile ]; then
  cmake --preset linux-profile >/dev/null
  cmake --build --preset linux-profile -j"$(nproc)" --target itch_replay >/dev/null
fi
[ -x "$BIN" ] || { echo "missing $BIN" >&2; exit 1; }

EVENT=cycles
if ! perf stat -e cycles true >/dev/null 2>&1 || perf stat -e cycles true 2>&1 | grep -q "not supported"; then
  EVENT=cpu-clock
fi
echo "sampling event: $EVENT"

# Run a local copy: on Docker Desktop the bind mount shows up in mmap events under
# a host virtiofs path that perf cannot open, which loses every symbol.
cp "$BIN" "$TMP/itch_replay"
perf record -e "$EVENT" -F 4999 -g --call-graph fp -o "$TMP/perf.data" -- "$TMP/itch_replay" "$FILE" --cpu 1 --passes 3 >/dev/null
perf report -i "$TMP/perf.data" --no-children -g none --stdio --percent-limit 1 --sort symbol 2>/dev/null | grep -E "^ +[0-9]" | cut -c1-160 | head -25
perf script -i "$TMP/perf.data" 2>/dev/null | "$FG/stackcollapse-perf.pl" | "$FG/flamegraph.pl" \
  --title "itch_replay $(basename "$FILE") ($EVENT)" --width 1400 > "$OUT"
echo "wrote $OUT"
