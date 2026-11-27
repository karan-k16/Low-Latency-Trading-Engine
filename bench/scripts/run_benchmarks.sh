#!/usr/bin/env bash
# Runs the micro and end-to-end benchmarks and stores the results with a
# description of the machine they ran on.
#
#   bench/scripts/run_benchmarks.sh BUILD_DIR OUT_DIR
#   e.g. bench/scripts/run_benchmarks.sh build/macos-release bench/results/m3pro-macos
#        docker/run.sh bench/scripts/run_benchmarks.sh build/linux-release bench/results/m3pro-docker-linux
#
# Uses data/synthetic.itch-equivalent generated data, and data/01302019.itch
# (tools/download_sample.sh) when present.
set -euo pipefail
cd "$(dirname "$0")/../.."

BUILD="${1:?build dir}"
OUT="${2:?output dir}"
NASDAQ="${NASDAQ_FILE:-data/01302019.itch}"
RX_CPU="${RX_CPU:-2}"
BOOK_CPU="${BOOK_CPU:-3}"
RUNS="${RUNS:-5}"
mkdir -p "$OUT"

{
  echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "uname: $(uname -srm)"
  if [ "$(uname)" = Darwin ]; then
    echo "cpu: $(sysctl -n machdep.cpu.brand_string) ($(sysctl -n hw.perflevel0.physicalcpu) P + $(sysctl -n hw.perflevel1.physicalcpu) E cores)"
    echo "memory: $(( $(sysctl -n hw.memsize) / 1073741824 )) GiB"
    echo "os: $(sw_vers -productName) $(sw_vers -productVersion)"
  else
    echo "cpu: $(lscpu | sed -n 's/^Model name: *//p' | head -1) ($(nproc) cpus visible)"
    echo "memory: $(free -g | awk '/Mem:/{print $2}') GiB"
    echo "os: $(. /etc/os-release && echo "$PRETTY_NAME")"
    [ -f /.dockerenv ] && echo "container: docker"
  fi
  echo "compiler: $(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$BUILD/CMakeCache.txt") $("$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$BUILD/CMakeCache.txt")" -dumpversion)"
  echo "build type: $(sed -n 's/^CMAKE_BUILD_TYPE:[A-Z]*=//p' "$BUILD/CMakeCache.txt")"
} | tee "$OUT/env.txt"

echo; echo "== micro benchmarks"
"$BUILD/bench/lle_bench" --benchmark_min_time=0.3s --benchmark_out="$OUT/micro.json" --benchmark_out_format=json \
  | tee "$OUT/micro.txt"

# End-to-end runs are repeated and summarized by median: on shared or virtualized
# hosts a single descheduling of the book thread can dominate one run's tail.
e2e() {  # name, args...
  local name="$1"; shift
  local jsons=()
  for i in $(seq 1 "$RUNS"); do
    "$BUILD/bench/e2e_latency" "$@" --per-packet 4 --rate 1000000 --passes 1 \
      --rx-cpu "$RX_CPU" --book-cpu "$BOOK_CPU" --json "$OUT/${name}_run$i.json" > "$OUT/${name}_run$i.txt"
    jsons+=("$OUT/${name}_run$i.json")
  done
  python3 bench/scripts/summarize_runs.py "$OUT/$name.json" "${jsons[@]}" | tee "$OUT/$name.txt"
}

echo; echo "== end-to-end, synthetic"
e2e e2e_synthetic --messages 5000000 --symbols 16

if [ -f "$NASDAQ" ]; then
  echo; echo "== replay, NASDAQ $(basename "$NASDAQ")"
  "$BUILD/cpp/src/apps/itch_replay" "$NASDAQ" --cpu "$RX_CPU" --passes 3 | tee "$OUT/replay_nasdaq.txt"
  echo; echo "== end-to-end, NASDAQ $(basename "$NASDAQ")"
  e2e e2e_nasdaq --file "$NASDAQ"
fi
