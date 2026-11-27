#pragma once

// Building blocks of the feed handler hot path, shared by the app and the
// end-to-end benchmark:
//
//   inline mode:   [rx + MoldUDP64 + ITCH decode + book]           one core
//   pipeline mode: [rx + MoldUDP64] --SPSC--> [ITCH decode + book]  two cores
//
// Latency is measured per message from the packet's receive timestamp to the
// moment its book update has been applied, in counter ticks.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "lle/book/book_manager.hpp"
#include "lle/core/clock.hpp"
#include "lle/core/compiler.hpp"
#include "lle/core/histogram.hpp"
#include "lle/core/spsc_queue.hpp"
#include "lle/itch/parser.hpp"
#include "lle/net/moldudp64.hpp"

namespace lle::feed {

// One ITCH message plus its receive timestamp, padded to a 64-byte slot.
struct alignas(64) MsgSlot {
  uint64_t rx_ticks;
  uint16_t len;
  uint8_t data[54];
};
static_assert(sizeof(MsgSlot) == 64);
static_assert(sizeof(MsgSlot::data) >= itch::kMaxMessageSize);

using MsgQueue = SpscQueue<MsgSlot>;

class InlineFeed {
 public:
  InlineFeed(book::BookManager& books, bool measure) : books_(books), measure_(measure) {}

  LLE_ALWAYS_INLINE void on_packet(const uint8_t* data, std::size_t len, uint64_t rx_ticks) {
    // A packet's messages are all here already: start every order-table load
    // up front so the misses overlap instead of being paid one after another.
    if (LLE_LIKELY(len > mold::kHeaderSize))
      itch::for_each_raw(data + mold::kHeaderSize, len - mold::kHeaderSize,
                         [&](const uint8_t* msg, std::size_t mlen) { books_.prefetch(msg, mlen); });
    session_.on_packet(data, len, [&](const uint8_t* msg, uint16_t mlen, uint64_t) {
      itch::parse_message(msg, mlen, books_);
      if (measure_) hist_.record(cycles() - rx_ticks);
    });
  }

  const mold::Session& session() const noexcept { return session_; }
  const LatencyHistogram& histogram() const noexcept { return hist_; }

 private:
  book::BookManager& books_;
  mold::Session session_;
  LatencyHistogram hist_;
  bool measure_;
};

class RxStage {
 public:
  explicit RxStage(MsgQueue& q) : q_(q) {}

  LLE_ALWAYS_INLINE void on_packet(const uint8_t* data, std::size_t len, uint64_t rx_ticks) {
    session_.on_packet(data, len, [&](const uint8_t* msg, uint16_t mlen, uint64_t) {
      if (LLE_UNLIKELY(mlen > sizeof(MsgSlot::data))) {
        ++oversize_;
        return;
      }
      MsgSlot s;
      s.rx_ticks = rx_ticks;
      s.len = mlen;
      std::memcpy(s.data, msg, mlen);
      while (!q_.try_push(s)) ++backpressure_spins_;
    });
  }

  const mold::Session& session() const noexcept { return session_; }
  uint64_t backpressure_spins() const noexcept { return backpressure_spins_; }
  uint64_t oversize() const noexcept { return oversize_; }

 private:
  MsgQueue& q_;
  mold::Session session_;
  uint64_t backpressure_spins_{0};
  uint64_t oversize_{0};
};

class BookStage {
 public:
  BookStage(book::BookManager& books, MsgQueue& q, bool measure) : books_(books), q_(q), measure_(measure) {}

  // Processes up to `max` queued messages; returns how many.
  LLE_ALWAYS_INLINE std::size_t drain(std::size_t max = 64) {
    std::size_t n = 0;
    while (n < max) {
      MsgSlot* s = q_.front();
      if (!s) break;
      if (const MsgSlot* a = q_.peek(itch::kPrefetchDistance)) books_.prefetch(a->data, a->len);
      itch::parse_message(s->data, s->len, books_);
      if (measure_) hist_.record(cycles() - s->rx_ticks);
      q_.pop();
      ++n;
    }
    processed_ += n;
    return n;
  }

  uint64_t processed() const noexcept { return processed_; }
  const LatencyHistogram& histogram() const noexcept { return hist_; }

 private:
  book::BookManager& books_;
  MsgQueue& q_;
  LatencyHistogram hist_;
  uint64_t processed_{0};
  bool measure_;
};

// Converts a tick-domain histogram to a nanosecond summary line.
inline std::string latency_summary_ns(const LatencyHistogram& h) {
  const double k = TickClock::instance().ns_per_tick();
  auto ns = [&](double p) { return static_cast<double>(h.percentile(p)) * k; };
  char buf[320];
  std::snprintf(buf, sizeof(buf),
                "n=%llu p50=%.0fns p90=%.0fns p99=%.0fns p99.9=%.0fns p99.99=%.0fns max=%.0fns mean=%.1fns",
                static_cast<unsigned long long>(h.count()), ns(50), ns(90), ns(99), ns(99.9), ns(99.99),
                static_cast<double>(h.max()) * k, h.mean() * k);
  return buf;
}

}  // namespace lle::feed
