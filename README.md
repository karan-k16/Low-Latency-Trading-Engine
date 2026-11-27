# Low-Latency Trading Engine

C++20 market data engine and market-making backtester for NASDAQ TotalView-ITCH 5.0, with a DPDK
kernel-bypass receive path and Python bindings.

- **Feed handler**: MoldUDP64 over UDP multicast (socket, DPDK poll-mode driver, or pcap replay) →
  zero-copy ITCH 5.0 decode (all 23 message types) → full-depth limit order books for every symbol.
- **Fast path**: lock-free SPSC ring between pinned rx and book cores, pre-faulted memory pools for
  orders and levels, open-addressing order table with lookahead prefetching, no allocation or
  virtual dispatch per message.
- **Backtester**: event-driven, queue-position-aware fill simulation with a latency model, pre-trade
  risk controls and a kill switch, and an inventory-skewing market maker. Strategies can be written
  in C++ or subclassed in Python (pybind11), with results returned as NumPy arrays.
- **Data**: deterministic synthetic ITCH/MoldUDP64 generator and a script that streams a slice of a
  real NASDAQ session from NASDAQ's public sample files.

## Results

All numbers below were measured on an **Apple M3 Pro (5P + 6E cores, 18 GiB)**, either natively on
macOS 27 (Apple clang 17, `-O3 -mcpu=native`) or in an Ubuntu 24.04 arm64 container under Docker
Desktop (GCC 13, `-O3`, threads pinned with `pthread_setaffinity_np`). There is no bare-metal Linux
host or physical NIC behind these numbers; see [Measurement notes](#measurement-notes).

"Real NASDAQ" is the first 1 GiB of the 2019-01-30 TotalView-ITCH 5.0 session (34.3M messages,
8,693 instruments, 09:30 to about 09:48, the busiest part of the day). "Synthetic" is 5M generated
messages over 16 symbols. Latency is wire-to-book: from the packet's receive timestamp until that
message's book update has been applied, with 4 ITCH messages per MoldUDP64 packet. Latency rows are
the median of 5 runs. Raw output for every run is in [`bench/results/`](bench/results).

| Metric | Data | macOS native | Linux (Docker) |
|---|---|---|---|
| Replay throughput, 1 core (`itch_replay`) | real NASDAQ | **18.0M msgs/s** (55.5 ns/msg) | **17.9M msgs/s** (56.0 ns/msg) |
| Feed throughput, 1 core, MoldUDP64 + ITCH + book | synthetic | 30.1M msgs/s | 29.0M msgs/s |
| Feed throughput, 1 core, MoldUDP64 + ITCH + book | real NASDAQ | 14.0M msgs/s | 13.4M msgs/s |
| Pipeline throughput, rx core → SPSC → book core | real NASDAQ | 11.1M msgs/s | 8.6M msgs/s |
| Wire-to-book, inline (p50 / p99 / p99.9) | synthetic | 125 / **334** / 502 ns | 167 / **375** / 542 ns |
| Wire-to-book, inline (p50 / p99 / p99.9) | real NASDAQ | 209 / **916** / 1,752 ns | 208 / **917** / 2,667 ns |
| Wire-to-book, 2-core pipeline at 1M msgs/s (p50 / p99) | synthetic | 294 / 1,880 ns | 333 / 1,042 ns |
| Wire-to-book, 2-core pipeline at 1M msgs/s (p50 / p99) | real NASDAQ | 394 / 3,568 ns | 500 ns / 17 ms* |
| Per-message decode + book update (p50 / p99) | real NASDAQ | 125 / 540 ns | 125 / 542 ns |

\* The 34-second real-data pipeline run in the VM catches several multi-millisecond host stalls of
the book core. The tail is the same at 250k msgs/s, so this is not a throughput limit. See
[Measurement notes](#measurement-notes).

Receive paths compared on the same 1M-message feed, inline on one pinned core in the container
([`compare_rx.sh`](bench/scripts/compare_rx.sh)):

| Receive path | p50 | p99 | p99.9 |
|---|---|---|---|
| DPDK `net_pcap` poll-mode driver (zero-copy mbufs) | 167 ns | 542 ns | 4.6 µs |
| In-process pcap reader (no I/O stack, lower bound) | 167 ns | 458 ns | 7.0 µs |
| Kernel UDP multicast socket (`recvmmsg`, paced at 500k msgs/s) | 208 ns | 667 ns | 67 µs |

Selected microbenchmarks ([`bench_micro.cpp`](bench/bench_micro.cpp), Linux container):

| Benchmark | Result |
|---|---|
| Decode one AddOrder | 1.8 ns |
| Parse + decode a 5M-message stream | 178M msgs/s (5.2 GiB/s) |
| `ObjectPool` allocate + free vs `new`/`delete` | 0.38 ns vs 8.1 ns |
| `U64HashMap` insert + erase vs `std::unordered_map` | 12.8 ns vs 17.7 ns |
| SPSC ring, 64-byte messages across two cores | 50M msgs/s (136M msgs/s on macOS) |

The backtester replays the same real session at 12M msgs/s with the market maker quoting AAPL
(717 fills, 714 of them passive):

![Market maker on AAPL, 2019-01-30](docs/mm_aapl_20190130.png)

## Architecture

```mermaid
flowchart LR
  subgraph sources [Packet sources]
    NIC["DPDK PMD<br/>rte_eth_rx_burst"]
    SOCK["UDP multicast<br/>recvmmsg"]
    PCAP["pcap replay"]
  end
  subgraph rx [rx core]
    MOLD["MoldUDP64 session<br/>sequencing, gap / dup detection"]
  end
  subgraph book [book core]
    PARSE["ITCH 5.0 decode<br/>switch dispatch, lookahead prefetch"]
    BM["BookManager<br/>order table + pools"]
    OB["OrderBook per locate<br/>sorted levels, FIFO queues"]
  end
  NIC --> MOLD
  SOCK --> MOLD
  PCAP --> MOLD
  MOLD -->|"inline: same core"| PARSE
  MOLD -->|"pipeline: SPSC ring, 64B slots"| PARSE
  PARSE --> BM --> OB
  OB --> BT["Backtester<br/>sim exchange, risk, strategy"]
  BT --> PY["Python: lle module<br/>Strategy subclasses, NumPy results"]
```

| Component | Where |
|---|---|
| Core primitives: SPSC ring, object pool, hash map, clock, latency histogram, CPU affinity | [`cpp/include/lle/core/`](cpp/include/lle/core) |
| ITCH 5.0 messages (one field list drives decode, encode, and size checks), parser | [`cpp/include/lle/itch/`](cpp/include/lle/itch) |
| MoldUDP64, Ethernet/IPv4/UDP, pcap I/O, UDP multicast, DPDK receiver | [`cpp/include/lle/net/`](cpp/include/lle/net), [`cpp/src/net/`](cpp/src/net) |
| Order book and book manager | [`cpp/include/lle/book/`](cpp/include/lle/book) |
| Feed pipeline stages (inline, rx stage, book stage) | [`cpp/include/lle/feed/feed.hpp`](cpp/include/lle/feed/feed.hpp) |
| Backtester: sim exchange, risk manager, strategy API, market maker | [`cpp/include/lle/backtest/`](cpp/include/lle/backtest), [`cpp/src/backtest/`](cpp/src/backtest) |
| Synthetic ITCH generator | [`cpp/src/gen/`](cpp/src/gen) |
| Apps: `feed_handler`, `itch_replay`, `backtest_cli` | [`cpp/src/apps/`](cpp/src/apps) |
| Tools: `itch_gen`, `mcast_publisher`, `download_sample.sh` | [`tools/`](tools) |
| Python bindings, package, examples, tests | [`python/`](python) |
| Benchmarks and perf scripts | [`bench/`](bench) |

## Building and running

Requirements: CMake 3.25+ (for presets v6), a C++20 compiler (Apple clang 15+ or GCC 13+). GoogleTest, Google
Benchmark, and pybind11 are fetched automatically.

### macOS (or any Linux) natively

```bash
cmake --preset macos-release          # linux-release on Linux
cmake --build --preset macos-release -j
ctest --preset macos-release          # 53 unit tests
```

### Linux container with DPDK and perf (any host with Docker)

```bash
docker/run.sh docker/linux_build.sh   # DPDK build + tests, then ASan/UBSan build + tests
docker/run.sh docker/dpdk_demo.sh     # DPDK net_pcap PMD -> MoldUDP64 -> ITCH -> books
docker/run.sh                         # interactive shell, repo mounted at /src
```

On a Linux host with a DPDK-capable NIC, build the `linux-dpdk` preset and point the EAL at the
port instead of the pcap vdev, e.g. `--dpdk "-l 2-3 -a 0000:3b:00.0"`.

### Data

```bash
B=build/macos-release
$B/tools/itch_gen --out data/synthetic.itch --messages 5000000 --symbols 16      # raw ITCH file
$B/tools/itch_gen --pcap data/feed.pcap --messages 1000000 --per-packet 4       # MoldUDP64 pcap
tools/download_sample.sh 01302019.NASDAQ_ITCH50.gz 1073741824 data/01302019.itch  # real, first 1 GiB
```

The download script streams NASDAQ's public sample file through `gunzip` and stops after the
requested number of bytes, so it never needs the full multi-gigabyte archive on disk.

### Apps

```bash
# Replay a file into books as fast as possible
$B/cpp/src/apps/itch_replay data/01302019.itch --book AAPL --depth 5

# Feed handler: pcap replay, live multicast, or DPDK; inline or two-core pipeline
$B/cpp/src/apps/feed_handler --pcap data/feed.pcap --mode pipeline --rx-cpu 2 --book-cpu 3 --latency
$B/tools/mcast_publisher --pcap data/feed.pcap --group 239.1.1.1:26477 --iface 127.0.0.1 --rate 500000 &
$B/cpp/src/apps/feed_handler --udp 239.1.1.1:26477 --iface 127.0.0.1 --latency --idle-exit-ms 1000

# Market-making backtest
$B/cpp/src/apps/backtest_cli data/01302019.itch --symbol AAPL --half-spread 1 --skew 0.5 --fills fills.csv
```

### Python

```bash
python -m venv .venv && .venv/bin/pip install ".[test,plot]"
.venv/bin/python -m pytest -q
.venv/bin/python python/examples/backtest_market_maker.py data/01302019.itch --symbol AAPL --plot mm.png
.venv/bin/python python/examples/replay_books.py data/01302019.itch --depth AAPL --every-sec 60
```

```python
import lle

class JoinTheTouch(lle.Strategy):
    def on_book_update(self, ctx, bbo):
        if bbo.two_sided and not ctx.open_orders():
            ctx.send_order(lle.Buy, bbo.bid_price, 100)    # prices are float dollars

    def on_fill(self, ctx, fill):
        print(fill.price, fill.qty, ctx.position)

result = lle.backtest("data/01302019.itch", "AAPL", JoinTheTouch(), timer_interval_ns=1_000_000)
print(result.summary())
result.fills["price"], result.samples["pnl"]               # NumPy arrays
```

### Benchmarks and profiling

```bash
bench/scripts/run_benchmarks.sh build/macos-release bench/results/m3pro-macos
docker/run.sh bench/scripts/run_benchmarks.sh build/linux-release bench/results/m3pro-docker-linux
docker/run.sh bench/scripts/compare_rx.sh                   # DPDK vs pcap vs kernel socket
docker/run.sh bench/scripts/perf_stat.sh data/01302019.itch
docker/run.sh bench/scripts/perf_flamegraph.sh data/01302019.itch docs/flamegraph_nasdaq_replay.svg
```

`e2e_latency` is the end-to-end harness used for the tables above. It builds MoldUDP64 packets in
memory and reports single-core throughput, per-message service time, inline wire-to-book latency,
paced two-core pipeline latency, and unpaced pipeline throughput. `--rt PRIO` runs the pinned
threads under `SCHED_FIFO`.

## Design decisions

**Order book layout.** Each side is a vector of `(key, Level*)` sorted worst to best, so the best
level is at the back. Lookups scan backwards from the touch and switch to binary search after 16
steps, and inserts or erases near the top shift only a few elements. Each level holds an intrusive
doubly-linked FIFO of orders, so cancels are O(1) once the order is found. The original plan called
for an array-indexed price ladder. Real sessions made that a poor fit: 8,693 books whose prices
range from sub-penny to sentinel values far from the touch would need re-centering or large sparse
arrays. The sorted vector stays compact, and the levels that matter stay in a few cache lines. Keys
are side-normalized (bids store the price, asks store `~price`), so "better" is one unsigned `>`
with no side branch in the loop.

**Order table.** An open-addressing map from order reference to `Order*` with linear probing,
Fibonacci hashing, and backward-shift deletion, so there are no tombstones under heavy add/delete
churn. Identity hashing looked attractive because order references are assigned sequentially, and
it was faster on synthetic data. On the real session it was 2.3× slower: NASDAQ hands out
references from several interleaved +4 sequences, which pile into long probe clusters.

**Lookahead prefetch.** Every order message carries its reference at byte 11. The file parser
prefetches the order-table slot 4 messages ahead. The inline feed prefetches all of a packet's
messages before applying any of them, and the pipeline's book stage peeks 4 slots ahead in the SPSC
ring. On the real session this took replay from 66.5 to 60.0 ns/msg; distance 8 was marginally
faster on real data but slower on synthetic. A second prefetch stage for the `Order` object cost
more in extra probing than it saved. The [flame graph](docs/flamegraph_nasdaq_replay.svg) (made with
the `linux-profile` preset, which keeps hot functions as real frames) shows the remaining time:
level search about 26%, order-table insert 17%, unlinking from a level 12%, and table lookup/erase
12%. That is mostly cache misses into a 1.5M-order working set.

**Memory.** Orders and levels come from `ObjectPool`s: chunked `mmap` regions that are pre-faulted
at startup, using `MAP_HUGETLB` with a `MADV_HUGEPAGE` fallback on Linux, with an intrusive LIFO
free list. Nothing on the hot path calls `malloc`.

**SPSC ring.** Power-of-two capacity, head and tail on separate cache lines (128 bytes on Apple
silicon, 64 elsewhere), and each side caches the other's index so the shared line is touched only
when the ring looks full or empty. Slots are 64 bytes, so an ITCH message plus its timestamp fits in
one line.

**DPDK.** `DpdkReceiver` sets up the EAL, an mbuf pool, and one rx queue, then polls with
`rte_eth_rx_burst` and parses Ethernet/IPv4/UDP directly out of the mbufs. It is compiled only with
`-DLLE_WITH_DPDK=ON` (the `linux-dpdk` preset). In Docker it runs against the `net_pcap` virtual
device with `--no-huge`. That exercises the real PMD API, burst handling, and zero-copy parsing, but
not NIC DMA or interrupt-free wire latency, which needs a physical NIC on a Linux host.

**Timestamps.** Latency is measured with the arm64 generic timer (`cntvct_el0`), or `rdtsc` on
x86. On Apple silicon the timer ticks at 24 MHz, so every latency figure here is quantized to steps
of about 41.7 ns, and a reported 375 ns means 9 ticks. Packets are stamped individually as they are
dequeued; DPDK bursts are not stamped once per burst, which would charge each message for the ones
processed before it.

**Backtester fill model.** When a simulated order arrives (after market-data plus order latency),
it either takes liquidity against the reconstructed book or rests. A resting order records the
displayed quantity ahead of it at its price, plus our own earlier orders. It fills only when that
queue has been consumed by executions or cancels ahead of it, when a trade prints through its
price, when a crossing order arrives, or when a hidden execution trades at its price. Acks and fills
reach the strategy after an ack latency. Pre-trade risk checks cover order size, notional,
worst-case position, open orders, a price band around the mid, and a one-second rate limit. A max
loss latches a kill switch that cancels everything and blocks new orders.

## Measurement notes

- **Not bare metal.** Docker Desktop runs Linux in a VM whose virtual CPUs are ordinary host threads.
  Threads can be pinned to a virtual CPU, but macOS still deschedules those virtual CPUs now and then
  for milliseconds. Single-core numbers are stable from run to run (inline p99 was 375 ns in all 5
  runs). The two-core pipeline is stable through about p99, but beyond that it shows multi-millisecond
  stalls. Those stalls persisted under `SCHED_FIFO` with RT throttling disabled, so they come from
  the host and not the code. Native macOS has no hard affinity at all, so its pipeline tail is
  similar. Clean pipeline tails need a Linux host with isolated cores (`isolcpus`, `nohz_full`).
- **No hardware counters in the VM.** `perf stat` only reports software events, and flame graphs
  use `cpu-clock` sampling. The scripts use hardware events automatically where the PMU is exposed.
- **Real data is harder than synthetic.** The synthetic generator keeps about 400 live orders per
  symbol, so its working set fits in cache. The real session has 1.5M live orders, which is why its
  per-message cost and tails are higher. Both are reported.

## Testing

- 53 GoogleTest tests ([`tests/`](tests)), including: round trips for every ITCH message type; a
  MoldUDP64 gap/duplicate/heartbeat state machine; a 60k-step differential fuzz of the order book
  against a naive reference book; generated sessions replayed through the pcap reader, the
  two-thread pipeline, and real loopback multicast, all checked against the same books; a 5M-item
  two-thread SPSC stress test; queue-position fill scenarios; risk limits and the kill switch.
- 8 pytest tests ([`python/tests/`](python/tests)) covering the bindings, including Python strategy
  callbacks, exception propagation out of callbacks, and NumPy result consistency.
- Sanitizers: UBSan on macOS (`macos-ubsan` preset), and ASan plus UBSan on Linux (`linux-asan`,
  run by `docker/linux_build.sh` and CI). Apple's ASan runtime deadlocks during startup on macOS 27
  before reaching any project code, so ASan runs on Linux only.
- CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)): Linux build, tests, and tool smoke
  runs; ASan/UBSan; a DPDK build with a `net_pcap` replay through the feed handler; a macOS build
  and tests; and the Python package with pytest on Linux and macOS.
