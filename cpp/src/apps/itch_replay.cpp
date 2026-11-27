// Replays a raw NASDAQ ITCH 5.0 file (length-prefixed messages) into the book
// manager as fast as possible and reports throughput and final book state.
//
//   itch_replay data/synthetic.itch --book AAPL --depth 5

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>

#include "args.hpp"
#include "lle/book/book_manager.hpp"
#include "lle/core/affinity.hpp"
#include "lle/itch/file_source.hpp"
#include "lle/itch/parser.hpp"

using namespace lle;

namespace {
constexpr const char* kUsage = R"(itch_replay FILE [options]
  --cpu N          pin to CPU N (default 0)
  --book SYMBOL    print the book for SYMBOL at the end
  --depth N        levels to print (default 5)
  --limit BYTES    only replay the first BYTES of the file
  --passes N       replay N times (fresh books each time) and report the best)";

struct Counter {
  uint64_t by_type[128] = {};
  template <class M>
  void on(const M&) {
    ++by_type[static_cast<unsigned char>(M::kType)];
  }
};
}  // namespace

int main(int argc, char** argv) {
  app::Args args(argc, argv, kUsage);
  if (args.positional().empty()) args.fail("missing ITCH file");
  pin_current_thread(static_cast<int>(args.num("cpu", 0)));

  try {
    MappedFile file(args.positional()[0]);
    file.prefault();
    std::size_t len = file.size();
    if (args.has("limit")) len = std::min<std::size_t>(len, static_cast<std::size_t>(args.num("limit", 0)));

    Counter counter;
    itch::parse_stream(file.data(), len, counter);
    std::printf("file: %.1f MB\nmessage mix:", static_cast<double>(len) / 1e6);
    for (int t = 0; t < 128; ++t)
      if (counter.by_type[t]) std::printf(" %c=%llu", t, static_cast<unsigned long long>(counter.by_type[t]));
    std::printf("\n");

    const int passes = static_cast<int>(std::max(1LL, args.num("passes", 1)));
    double best = 1e30;
    std::unique_ptr<book::BookManager> books;
    itch::ParseStats ps;
    for (int i = 0; i < passes; ++i) {
      books = std::make_unique<book::BookManager>();
      ps = {};
      const auto t0 = std::chrono::steady_clock::now();
      itch::parse_stream(file.data(), len, *books, &ps);
      best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("replayed %llu messages in %.3fs: %.2fM msgs/s, %.1f ns/msg (best of %d)\n",
                static_cast<unsigned long long>(ps.messages), best, ps.messages / best / 1e6,
                best * 1e9 / static_cast<double>(ps.messages), passes);
    const auto& s = books->stats();
    std::printf("book: adds=%llu execs=%llu cancels=%llu deletes=%llu replaces=%llu unknown=%llu live=%zu books=%zu\n",
                static_cast<unsigned long long>(s.adds), static_cast<unsigned long long>(s.executions),
                static_cast<unsigned long long>(s.cancels), static_cast<unsigned long long>(s.deletes),
                static_cast<unsigned long long>(s.replaces), static_cast<unsigned long long>(s.unknown_order),
                books->live_orders(), books->active_books().size());

    if (args.has("book")) {
      const std::string sym = args.str("book");
      const int loc = books->locate_of(sym);
      if (loc < 0) {
        std::printf("symbol %s not found\n", sym.c_str());
        return 1;
      }
      const auto& b = books->book(static_cast<uint16_t>(loc));
      const auto depth = static_cast<std::size_t>(args.num("depth", 5));
      const auto bids = b.depth(book::Side::Buy, depth);
      const auto asks = b.depth(book::Side::Sell, depth);
      std::printf("\n%s (locate %d): %zu orders\n%12s %8s %12s | %-12s %8s %12s\n", sym.c_str(), loc, b.order_count(),
                  "bid_qty", "orders", "bid", "ask", "orders", "ask_qty");
      for (std::size_t i = 0; i < std::max(bids.size(), asks.size()); ++i) {
        if (i < bids.size())
          std::printf("%12llu %8u %12s | ", static_cast<unsigned long long>(bids[i].qty), bids[i].count,
                      app::fmt_price(bids[i].price).c_str());
        else
          std::printf("%12s %8s %12s | ", "", "", "");
        if (i < asks.size())
          std::printf("%-12s %8u %12llu\n", app::fmt_price(asks[i].price).c_str(), asks[i].count,
                      static_cast<unsigned long long>(asks[i].qty));
        else
          std::printf("\n");
      }
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "fatal: %s\n", e.what());
    return 1;
  }
  return 0;
}
