#!/usr/bin/env bash
# Inside the container: generate a MoldUDP64 pcap and receive it through
# DPDK's net_pcap poll-mode driver -> MoldUDP64 -> ITCH -> order books, then
# run the same file through the plain pcap reader for comparison.
#
# No NIC or hugepages are needed: --no-huge backs DPDK memory with normal pages
# and the net_pcap vdev replays the file as if it were arriving on a port.
set -euo pipefail
cd /src

BUILD=build/linux-dpdk
MSGS="${MSGS:-1000000}"
PCAP=data/dpdk_feed.pcap
EAL="-l 1-2 --no-huge --no-pci -m 512 --log-level=lib.eal:warning --vdev=net_pcap0,rx_pcap=$PCAP"
mkdir -p data

if [ ! -x "$BUILD/cpp/src/apps/feed_handler" ]; then
  cmake --preset linux-dpdk >/dev/null
  cmake --build --preset linux-dpdk -j"$(nproc)" --target feed_handler itch_gen
fi

"$BUILD/tools/itch_gen" --pcap "$PCAP" --messages "$MSGS" --per-packet 4 | head -2

echo
echo "== DPDK net_pcap PMD, inline (rx + book on core 1)"
"$BUILD/cpp/src/apps/feed_handler" --dpdk "$EAL" --mode inline --rx-cpu 1 \
  --latency --idle-exit-ms 500 --top 3

echo
echo "== DPDK net_pcap PMD, pipeline (rx core 1 -> SPSC -> book core 2, unpaced: latency is queueing)"
"$BUILD/cpp/src/apps/feed_handler" --dpdk "$EAL" --mode pipeline --rx-cpu 1 --book-cpu 2 \
  --idle-exit-ms 500 --top 0

echo
echo "== pcap reader, inline (same file, no DPDK)"
"$BUILD/cpp/src/apps/feed_handler" --pcap "$PCAP" --mode inline --rx-cpu 1 --latency --top 0
