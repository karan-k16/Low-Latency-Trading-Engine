#!/usr/bin/env bash
# perf stat counters for a replay of an ITCH file.
#
#   bench/scripts/perf_stat.sh [ITCH_FILE]
#
# Hardware events (cycles, IPC, cache and branch misses, dTLB) need a bare-metal
# Linux host or a VM that exposes the PMU; elsewhere only software events count.
set -euo pipefail
cd "$(dirname "$0")/../.."

FILE="${1:-data/synthetic.itch}"
BUILD="${BUILD:-build/linux-release}"
BIN="$BUILD/cpp/src/apps/itch_replay"

perf stat -r 3 \
  -e task-clock,context-switches,cpu-migrations,page-faults \
  -e cycles,instructions,branches,branch-misses \
  -e cache-references,cache-misses,L1-dcache-load-misses,dTLB-load-misses \
  -- "$BIN" "$FILE" --cpu 1 >/dev/null
