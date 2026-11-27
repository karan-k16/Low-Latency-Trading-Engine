#!/usr/bin/env bash
# Builds the dev image (cached) and runs a command in it with the repo mounted at /src.
#
#   docker/run.sh                         # interactive shell
#   docker/run.sh docker/linux_build.sh   # build + test (incl. DPDK) inside Linux
#   docker/run.sh docker/dpdk_demo.sh     # DPDK net_pcap replay through the feed handler
#
# --privileged is needed for perf_event_open, SCHED_FIFO and DPDK's memory setup.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IMAGE="${LLE_IMAGE:-lle-dev}"

docker build -q -t "$IMAGE" -f "$ROOT/docker/Dockerfile" "$ROOT/docker" >/dev/null

TTY_FLAGS=()
if [ -t 0 ] && [ -t 1 ]; then TTY_FLAGS=(-it); fi

exec docker run --rm ${TTY_FLAGS[@]+"${TTY_FLAGS[@]}"} \
  --privileged \
  --ulimit memlock=-1 \
  -e LLE_SKIP_ASAN -e MSGS \
  -v "$ROOT":/src -w /src \
  "$IMAGE" "${@:-bash}"
