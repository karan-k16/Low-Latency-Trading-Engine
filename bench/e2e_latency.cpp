// End-to-end feed handler benchmark: MoldUDP64 packets in memory (standing in
// for the NIC / socket) -> MoldUDP64 sequencing -> ITCH decode -> book update.
//
// Reports
//   * inline throughput: one pinned core, timing off, best of N passes
//   * per-message service time: decode + book update for a single message
//   * inline wire-to-book: packet receive stamp -> this message's book update applied
//     (includes earlier messages in the same packet)
//   * pipeline wire-to-book: rx core -> SPSC ring -> book core, paced at --rate
//
//   e2e_latency --messages 5000000 --per-packet 4 --rate 1000000
//   e2e_latency --file data/nasdaq_slice.itch --per-packet 4

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "args.hpp"
#include "lle/book/book_manager.hpp"
#include "lle/core/affinity.hpp"
#include "lle/core/clock.hpp"
#include "lle/feed/feed.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/itch/file_source.hpp"
#include "lle/itch/parser.hpp"
#include "lle/net/moldudp64.hpp"

using namespace lle;

namespace {

constexpr const char* kUsage = R"(e2e_latency [options]
data:
  --messages N      synthetic order-flow messages (default 5000000)
  --symbols N       synthetic instruments (default 16)
  --file PATH       use a raw NASDAQ ITCH file instead of synthetic data
  --limit BYTES     only use the first BYTES of --file
  --per-packet N    max ITCH messages per MoldUDP64 packet (default 4; 0 = fill 1400B)
run:
  --passes N        throughput passes, best reported (default 3)
  --rate R          pipeline pacing in msgs/s (default 1000000; 0 = unpaced)
  --rx-cpu N        (default 2)   --book-cpu N (default 3)
  --rt PRIO         run pinned threads SCHED_FIFO at PRIO (Linux, CAP_SYS_NICE)
  --json PATH       also write results as JSON)";

struct Packets {
  std::vector<uint8_t> buf;
  std::vector<std::pair<std::size_t, std::size_t>> spans;  // offset, length
  uint64_t messages{0};
};

Packets build_packets(const uint8_t* stream, std::size_t len, std::size_t per_packet) {
  Packets pk;
  pk.buf.reserve(len + len / 4);
  mold::PacketBuilder pb("BENCH00001");
  auto flush = [&] {
    const auto p = pb.flush();
    pk.spans.emplace_back(pk.buf.size(), p.size());
    pk.buf.insert(pk.buf.end(), p.begin(), p.end());
  };
  itch::for_each_raw(stream, len, [&](const uint8_t* m, std::size_t mlen) {
    if (!pb.empty() && (!pb.fits(mlen) || (per_packet && pb.count() >= per_packet))) flush();
    pb.add(m, static_cast<uint16_t>(mlen));
    ++pk.messages;
  });
  if (!pb.empty()) flush();
  return pk;
}

std::unique_ptr<book::BookManager> fresh_books() {
  book::BookManagerConfig cfg;
  cfg.expected_orders = 1 << 22;
  cfg.order_pool_chunk = 1 << 22;
  return std::make_unique<book::BookManager>(cfg);
}

struct Pct {
  double p50, p90, p99, p999, p9999, max, mean;
  uint64_t n;
};

Pct to_pct(const LatencyHistogram& h) {
  const double k = TickClock::instance().ns_per_tick();
  return {static_cast<double>(h.percentile(50)) * k,   static_cast<double>(h.percentile(90)) * k,
          static_cast<double>(h.percentile(99)) * k,   static_cast<double>(h.percentile(99.9)) * k,
          static_cast<double>(h.percentile(99.99)) * k, static_cast<double>(h.max()) * k,
          h.mean() * k,                                h.count()};
}

void print_pct(const char* name, const Pct& p) {
  std::printf("%-34s p50=%7.0f p90=%7.0f p99=%7.0f p99.9=%7.0f p99.99=%8.0f max=%9.0f mean=%7.1f ns (n=%llu)\n",
              name, p.p50, p.p90, p.p99, p.p999, p.p9999, p.max, p.mean, static_cast<unsigned long long>(p.n));
}

std::string pct_json(const Pct& p) {
  char buf[256];
  std::snprintf(buf, sizeof(buf),
                "{\"p50\":%.0f,\"p90\":%.0f,\"p99\":%.0f,\"p99_9\":%.0f,\"p99_99\":%.0f,\"max\":%.0f,\"mean\":%.1f,"
                "\"n\":%llu}",
                p.p50, p.p90, p.p99, p.p999, p.p9999, p.max, p.mean, static_cast<unsigned long long>(p.n));
  return buf;
}

// Single core, timing disabled: raw msgs/s through Mold + decode + book.
double inline_throughput(const Packets& pk, int passes) {
  double best = 0;
  for (int i = 0; i < passes; ++i) {
    auto books = fresh_books();
    feed::InlineFeed f(*books, false);
    const uint64_t t0 = now_ns();
    for (const auto& [off, len] : pk.spans) f.on_packet(pk.buf.data() + off, len, 0);
    const double secs = static_cast<double>(now_ns() - t0) / 1e9;
    best = std::max(best, static_cast<double>(f.session().stats().messages) / secs);
  }
  return best;
}

// Time to decode and apply one message, measured around each message.
LatencyHistogram service_time(const Packets& pk) {
  auto books = fresh_books();
  mold::Session s;
  LatencyHistogram h;
  for (const auto& [off, len] : pk.spans) {
    s.on_packet(pk.buf.data() + off, len, [&](const uint8_t* m, uint16_t mlen, uint64_t) {
      const uint64_t t0 = cycles();
      itch::parse_message(m, mlen, *books);
      h.record(cycles() - t0);
    });
  }
  return h;
}

LatencyHistogram inline_wire_to_book(const Packets& pk) {
  auto books = fresh_books();
  feed::InlineFeed f(*books, true);
  for (const auto& [off, len] : pk.spans) f.on_packet(pk.buf.data() + off, len, cycles());
  return f.histogram();
}

struct PipelineResult {
  LatencyHistogram hist;
  double msgs_per_sec{0};
  uint64_t backpressure{0};
};

PipelineResult pipeline(const Packets& pk, double rate, int rx_cpu, int book_cpu, int rt) {
  auto books = fresh_books();
  feed::MsgQueue q(1 << 16);
  feed::RxStage rx(q);
  feed::BookStage bk(*books, q, true);
  std::atomic<bool> done{false};
  std::atomic<bool> ready{false};
  std::thread consumer([&] {
    app::pin_thread(book_cpu, rt, "bench-book");
    ready.store(true);
    while (true)
      if (bk.drain() == 0 && done.load(std::memory_order_acquire) && q.empty()) break;
  });
  app::pin_thread(rx_cpu, rt, "bench-rx");
  // The consumer starts with our affinity and FIFO priority; yield so it can run
  // long enough to move itself to book_cpu.
  while (!ready.load()) std::this_thread::yield();

  const double ticks_per_msg = rate > 0 ? 1e9 / rate / TickClock::instance().ns_per_tick() : 0.0;
  const uint64_t t0 = cycles();
  const uint64_t wall0 = now_ns();
  uint64_t sent = 0;
  for (const auto& [off, len] : pk.spans) {
    if (ticks_per_msg > 0) {
      const uint64_t due = t0 + static_cast<uint64_t>(static_cast<double>(sent) * ticks_per_msg);
      while (cycles() < due) {
      }
    }
    const uint8_t* p = pk.buf.data() + off;
    rx.on_packet(p, len, cycles());
    sent += load_be16(p + 18);
  }
  done.store(true, std::memory_order_release);
  consumer.join();
  const double secs = static_cast<double>(now_ns() - wall0) / 1e9;
  return {bk.histogram(), static_cast<double>(bk.processed()) / secs, rx.backpressure_spins()};
}

}  // namespace

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  const auto per_packet = static_cast<std::size_t>(args.num("per-packet", 4));
  const int passes = static_cast<int>(args.num("passes", 3));
  const double rate = args.real("rate", 1'000'000.0);
  const int rx_cpu = static_cast<int>(args.num("rx-cpu", 2));
  const int book_cpu = static_cast<int>(args.num("book-cpu", 3));
  const int rt = static_cast<int>(args.num("rt", 0));

  std::vector<uint8_t> synthetic;
  std::unique_ptr<MappedFile> file;
  const uint8_t* stream;
  std::size_t stream_len;
  std::string source;
  if (args.has("file")) {
    file = std::make_unique<MappedFile>(args.str("file"));
    stream = file->data();
    stream_len = file->size();
    if (args.has("limit")) stream_len = std::min<std::size_t>(stream_len, static_cast<std::size_t>(args.num("limit", 0)));
    source = args.str("file");
  } else {
    gen::GeneratorConfig cfg;
    cfg.num_messages = static_cast<std::size_t>(args.num("messages", 5'000'000));
    cfg.num_symbols = static_cast<std::size_t>(args.num("symbols", 16));
    synthetic = gen::ItchGenerator(cfg).generate_stream();
    stream = synthetic.data();
    stream_len = synthetic.size();
    source = "synthetic(" + std::to_string(cfg.num_messages) + " msgs, " + std::to_string(cfg.num_symbols) + " symbols)";
  }

  const Packets pk = build_packets(stream, stream_len, per_packet);
  const auto& clk = TickClock::instance();
  std::printf("source: %s\n", source.c_str());
  std::printf("messages=%llu packets=%zu (%.2f msgs/packet), %.1f MB\n", static_cast<unsigned long long>(pk.messages),
              pk.spans.size(), static_cast<double>(pk.messages) / static_cast<double>(pk.spans.size()),
              static_cast<double>(pk.buf.size()) / 1e6);
  std::printf("clock: %.3f ns/tick (resolution ~%.1f ns), affinity: %s, sched: %s, cpus=%d\n", clk.ns_per_tick(),
              clk.resolution_ns(), affinity_support().c_str(), rt > 0 ? "SCHED_FIFO" : "default", num_cpus());

  app::pin_thread(rx_cpu, rt, "bench-main");
  const double tput = inline_throughput(pk, passes);
  std::printf("%-34s %.2fM msgs/s (%.1f ns/msg, best of %d)\n", "inline throughput:", tput / 1e6, 1e9 / tput, passes);

  const Pct svc = to_pct(service_time(pk));
  print_pct("per-message service time:", svc);
  const Pct inl = to_pct(inline_wire_to_book(pk));
  print_pct("inline wire-to-book:", inl);

  const PipelineResult pr = pipeline(pk, rate, rx_cpu, book_cpu, rt);
  const Pct pip = to_pct(pr.hist);
  char name[64];
  std::snprintf(name, sizeof(name), "pipeline wire-to-book @%.1fM/s:", rate / 1e6);
  print_pct(name, pip);
  std::printf("%-34s %.2fM msgs/s, backpressure spins=%llu\n", "pipeline delivered rate:", pr.msgs_per_sec / 1e6,
              static_cast<unsigned long long>(pr.backpressure));

  const PipelineResult unpaced = pipeline(pk, 0, rx_cpu, book_cpu, rt);
  std::printf("%-34s %.2fM msgs/s\n", "pipeline max throughput:", unpaced.msgs_per_sec / 1e6);

  if (args.has("json")) {
    std::FILE* f = std::fopen(args.str("json").c_str(), "w");
    std::fprintf(f,
                 "{\"source\":\"%s\",\"messages\":%llu,\"msgs_per_packet\":%.2f,\"ns_per_tick\":%.4f,"
                 "\"inline_throughput_mps\":%.0f,\"pipeline_max_throughput_mps\":%.0f,\"pipeline_rate\":%.0f,"
                 "\"service_time\":%s,\"inline_wire_to_book\":%s,\"pipeline_wire_to_book\":%s}\n",
                 source.c_str(), static_cast<unsigned long long>(pk.messages),
                 static_cast<double>(pk.messages) / static_cast<double>(pk.spans.size()), clk.ns_per_tick(), tput,
                 unpaced.msgs_per_sec, rate, pct_json(svc).c_str(), pct_json(inl).c_str(), pct_json(pip).c_str());
    std::fclose(f);
  }
  return 0;
}
