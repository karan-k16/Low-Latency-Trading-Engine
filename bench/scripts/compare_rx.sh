#!/usr/bin/env bash
# Same MoldUDP64 feed through each receive path, inline mode (rx + book on one
# pinned core), reporting packet-receive -> book-updated latency.
#
#   docker/run.sh bench/scripts/compare_rx.sh [OUT_DIR]
#
#   dpdk   DPDK net_pcap poll-mode driver (kernel bypass, zero-copy mbufs)
#   pcap   in-process pcap reader (no I/O stack at all; lower bound)
#   socket kernel UDP multicast over loopback, recvmmsg, paced by mcast_publisher
#
# The socket run is paced (RATE msgs/s) because the kernel drops datagrams when
# the receive buffer overflows; dpdk and pcap replay as fast as they can poll.
set -euo pipefail
cd "$(dirname "$0")/../.."

OUT="${1:-bench/results/m3pro-docker-linux}"
BUILD="${BUILD:-build/linux-dpdk}"
PCAP="${PCAP:-data/feed_small.pcap}"
RATE="${RATE:-500000}"
FH="$BUILD/cpp/src/apps/feed_handler"
mkdir -p "$OUT"
[ -f "$PCAP" ] || "$BUILD/tools/itch_gen" --pcap "$PCAP" --messages 1000000 --per-packet 4 >/dev/null

run() {
  echo "== $1"
  shift
  "$@" --mode inline --rx-cpu 2 --latency --top 0 2>&1 | grep -E "processed|mold:|latency|ipackets|datagrams"
  echo
}

{
  run "dpdk (net_pcap PMD)" "$FH" --idle-exit-ms 500 \
    --dpdk "-l 2 --no-huge --no-pci -m 512 --log-level=lib.eal:warning --vdev=net_pcap0,rx_pcap=$PCAP"
  run "pcap reader" "$FH" --pcap "$PCAP"
  "$BUILD/tools/mcast_publisher" --pcap "$PCAP" --group 239.1.1.1:26477 --iface 127.0.0.1 \
    --rate "$RATE" --start-delay-ms 700 >/dev/null &
  run "kernel UDP multicast socket @ ${RATE} msgs/s" "$FH" --udp 239.1.1.1:26477 --iface 127.0.0.1 --idle-exit-ms 1000
  wait
} | tee "$OUT/rx_compare.txt"
