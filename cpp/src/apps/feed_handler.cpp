// Live / replay feed handler: MoldUDP64 + ITCH 5.0 -> full-depth order books.
//
//   feed_handler --pcap data/feed.pcap --mode pipeline --latency
//   feed_handler --udp 239.1.1.1:26477 --iface 127.0.0.1
//   feed_handler --dpdk "-l 1 --no-huge --no-pci --vdev=net_pcap0,rx_pcap=data/feed.pcap"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <memory>
#include <sstream>
#include <thread>

#include "args.hpp"
#include "lle/core/affinity.hpp"
#include "lle/feed/feed.hpp"
#include "lle/net/pcap_source.hpp"
#include "lle/net/udp_receiver.hpp"
#if defined(LLE_HAS_DPDK)
#include "lle/net/dpdk_receiver.hpp"
#endif

using namespace lle;

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

constexpr const char* kUsage = R"(feed_handler - NASDAQ ITCH 5.0 / MoldUDP64 feed handler

source (pick one):
  --pcap FILE            replay UDP payloads from a pcap
  --udp GROUP:PORT       join a multicast group with a kernel socket
  --iface ADDR           local interface address for the IGMP join (default 0.0.0.0)
  --dpdk "EAL ARGS"      DPDK poll-mode receive (build with -DLLE_WITH_DPDK=ON)
  --port N               UDP destination port filter for pcap/dpdk (default: any)
  --rate N               pace pcap replay at N msgs/s (default 0 = as fast as possible;
                         unpaced pipeline replay saturates the queue, so latency = queueing)

options:
  --mode inline|pipeline single core, or rx core -> SPSC -> book core (default inline)
  --rx-cpu N             pin the receive thread (default 0; -1 = no pinning)
  --book-cpu N           pin the book thread in pipeline mode (default 1)
  --rt PRIO              run pinned threads SCHED_FIFO at PRIO (Linux, CAP_SYS_NICE)
  --queue N              SPSC capacity in messages (default 65536)
  --latency              record rx -> book-updated latency per message
  --idle-exit-ms N       stop after N ms without packets (udp/dpdk, default 0 = never)
  --top N                print the N busiest books at exit (default 5))";

struct Options {
  std::string mode = "inline";
  int rx_cpu = 0;
  int book_cpu = 1;
  int rt = 0;
  std::size_t queue = 65536;
  bool latency = false;
  long long idle_exit_ms = 0;
  int top = 5;
};

void print_books(const book::BookManager& books, int top) {
  if (top <= 0) return;
  auto ids = books.active_books();
  std::sort(ids.begin(), ids.end(), [&](uint16_t a, uint16_t b) {
    return books.book(a).order_count() > books.book(b).order_count();
  });
  if (ids.size() > static_cast<std::size_t>(top)) ids.resize(static_cast<std::size_t>(top));
  std::printf("%-8s %6s %12s %12s %12s %12s %7s %7s\n", "symbol", "locate", "bid_qty", "bid", "ask", "ask_qty",
              "levels", "orders");
  for (uint16_t id : ids) {
    const auto& b = books.book(id);
    const auto bbo = b.bbo();
    std::printf("%-8s %6u %12llu %12s %12s %12llu %7zu %7zu\n", b.symbol().c_str(), id,
                static_cast<unsigned long long>(bbo.bid_qty), app::fmt_price(bbo.bid_price).c_str(),
                app::fmt_price(bbo.ask_price).c_str(), static_cast<unsigned long long>(bbo.ask_qty),
                b.level_count(book::Side::Buy) + b.level_count(book::Side::Sell), b.order_count());
  }
}

void print_mold(const mold::Stats& s) {
  std::printf("mold: packets=%llu messages=%llu heartbeats=%llu gaps=%llu missed=%llu dups=%llu malformed=%llu eos=%d\n",
              static_cast<unsigned long long>(s.packets), static_cast<unsigned long long>(s.messages),
              static_cast<unsigned long long>(s.heartbeats), static_cast<unsigned long long>(s.gaps),
              static_cast<unsigned long long>(s.missed), static_cast<unsigned long long>(s.duplicates),
              static_cast<unsigned long long>(s.malformed), s.end_of_session ? 1 : 0);
}

void print_book_stats(const book::BookManager& books) {
  const auto& s = books.stats();
  std::printf("book: adds=%llu execs=%llu cancels=%llu deletes=%llu replaces=%llu unknown=%llu live_orders=%zu "
              "huge_pages=%d\n",
              static_cast<unsigned long long>(s.adds), static_cast<unsigned long long>(s.executions),
              static_cast<unsigned long long>(s.cancels), static_cast<unsigned long long>(s.deletes),
              static_cast<unsigned long long>(s.replaces), static_cast<unsigned long long>(s.unknown_order),
              books.live_orders(), books.huge_pages() ? 1 : 0);
}

// Runs `src` until end of session / end of file / idle timeout / Ctrl-C.
template <class Source, class PollOnce>
void run(Source& src, const Options& opt, PollOnce&& poll_once, bool is_replay) {
  book::BookManager books;
  using clock = std::chrono::steady_clock;
  const auto t0 = clock::now();
  auto last_rx = t0;
  uint64_t messages = 0;
  mold::Stats mstats;
  std::string lat;

  auto should_stop = [&](std::size_t n, const mold::Session& s) {
    if (g_stop.load(std::memory_order_relaxed) || s.stats().end_of_session) return true;
    if (n) {
      if (opt.idle_exit_ms) last_rx = clock::now();
      return false;
    }
    if (is_replay) return true;
    if (opt.idle_exit_ms) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - last_rx).count() >=
             opt.idle_exit_ms;
    }
    return false;
  };

  if (opt.mode == "inline") {
    app::pin_thread(opt.rx_cpu, opt.rt, "lle-feed");
    feed::InlineFeed f(books, opt.latency);
    while (true) {
      const std::size_t n = poll_once(src, [&](const uint8_t* p, std::size_t len, uint64_t ts) { f.on_packet(p, len, ts); });
      if (should_stop(n, f.session())) break;
    }
    mstats = f.session().stats();
    messages = mstats.messages;
    if (opt.latency) lat = feed::latency_summary_ns(f.histogram());
  } else if (opt.mode == "pipeline") {
    feed::MsgQueue q(opt.queue);
    feed::RxStage rx(q);
    feed::BookStage bk(books, q, opt.latency);
    std::atomic<bool> rx_done{false};
    std::thread book_thread([&] {
      app::pin_thread(opt.book_cpu, opt.rt, "lle-book");
      while (true) {
        if (bk.drain() == 0 && rx_done.load(std::memory_order_acquire) && q.empty()) break;
      }
    });
    app::pin_thread(opt.rx_cpu, opt.rt, "lle-rx");
    while (true) {
      const std::size_t n = poll_once(src, [&](const uint8_t* p, std::size_t len, uint64_t ts) { rx.on_packet(p, len, ts); });
      if (should_stop(n, rx.session())) break;
    }
    rx_done.store(true, std::memory_order_release);
    book_thread.join();
    mstats = rx.session().stats();
    messages = bk.processed();
    if (opt.latency) lat = feed::latency_summary_ns(bk.histogram());
    std::printf("pipeline: queue=%zu backpressure_spins=%llu\n", q.capacity(),
                static_cast<unsigned long long>(rx.backpressure_spins()));
  } else {
    std::fprintf(stderr, "unknown --mode %s\n", opt.mode.c_str());
    std::exit(2);
  }

  const double secs = std::chrono::duration<double>(clock::now() - t0).count();
  std::printf("processed %llu messages in %.3fs (%.2fM msgs/s), mode=%s, affinity=%s, sched=%s\n",
              static_cast<unsigned long long>(messages), secs, secs > 0 ? messages / secs / 1e6 : 0.0,
              opt.mode.c_str(), affinity_support().c_str(), opt.rt > 0 ? "SCHED_FIFO" : "default");
  print_mold(mstats);
  print_book_stats(books);
  if (!lat.empty()) std::printf("latency (rx -> book updated): %s\n", lat.c_str());
  print_books(books, opt.top);
}

}  // namespace

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  Options opt;
  opt.mode = args.str("mode", "inline");
  opt.rx_cpu = static_cast<int>(args.num("rx-cpu", 0));
  opt.book_cpu = static_cast<int>(args.num("book-cpu", 1));
  opt.rt = static_cast<int>(args.num("rt", 0));
  opt.queue = static_cast<std::size_t>(args.num("queue", 65536));
  opt.latency = args.has("latency");
  opt.idle_exit_ms = args.num("idle-exit-ms", 0);
  opt.top = static_cast<int>(args.num("top", 5));
  const auto port_filter = static_cast<uint16_t>(args.num("port", 0));

  try {
    if (args.has("pcap")) {
      net::PcapUdpSource src(args.str("pcap"), port_filter);
      const double rate = args.real("rate", 0.0);
      if (rate <= 0) {
        run(src, opt, [](auto& s, auto&& cb) { return s.poll(cb); }, /*is_replay=*/true);
      } else {
        // Paced replay: release each packet when its first message is due, then stamp it.
        const double ns_per_msg = 1e9 / rate;
        uint64_t t0 = 0, released = 0;
        run(src, opt,
            [&](auto& s, auto&& cb) {
              return s.poll(
                  [&](const uint8_t* p, std::size_t n, uint64_t) {
                    if (!t0) t0 = now_ns();
                    const uint64_t due = t0 + static_cast<uint64_t>(static_cast<double>(released) * ns_per_msg);
                    while (now_ns() < due) {
                    }
                    cb(p, n, cycles());
                    mold::Header h{};
                    if (mold::read_header(p, n, h) && h.count != mold::kEndOfSession) released += h.count;
                  },
                  1);
            },
            /*is_replay=*/true);
      }
    } else if (args.has("udp")) {
      const std::string spec = args.str("udp");
      const auto colon = spec.rfind(':');
      if (colon == std::string::npos) args.fail("--udp expects GROUP:PORT");
      net::UdpReceiverConfig cfg;
      cfg.group = spec.substr(0, colon);
      cfg.port = static_cast<uint16_t>(std::stoi(spec.substr(colon + 1)));
      cfg.interface = args.str("iface", "0.0.0.0");
      net::UdpMulticastReceiver src(cfg);
      std::printf("listening on %s:%u (iface %s)\n", cfg.group.c_str(), cfg.port, cfg.interface.c_str());
      run(src, opt, [](auto& s, auto&& cb) { return s.poll(cb); }, /*is_replay=*/false);
    } else if (args.has("dpdk")) {
#if defined(LLE_HAS_DPDK)
      net::DpdkConfig cfg;
      std::istringstream iss(args.str("dpdk"));
      for (std::string tok; iss >> tok;) cfg.eal_args.push_back(tok);
      cfg.dst_port_filter = port_filter;
      net::DpdkReceiver src(cfg);
      std::printf("dpdk port %s up\n", src.port_name().c_str());
      if (opt.idle_exit_ms == 0) opt.idle_exit_ms = 2000;  // pcap vdevs never signal EOF
      run(src, opt, [](auto& s, auto&& cb) { return s.poll(cb); }, /*is_replay=*/false);
      src.print_stats();
#else
      args.fail("this build has no DPDK support; reconfigure with -DLLE_WITH_DPDK=ON on Linux");
#endif
    } else {
      args.fail("choose a source: --pcap, --udp or --dpdk");
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 1;
  }
  return 0;
}
