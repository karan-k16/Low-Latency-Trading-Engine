#pragma once

#include <cstddef>
#include <cstdint>

#include "lle/core/compiler.hpp"
#include "lle/core/endian.hpp"
#include "lle/itch/codec.hpp"
#include "lle/itch/messages.hpp"

namespace lle::itch {

// A handler opts into a message type simply by providing `on(const M&)`
// (an overload taking a base, e.g. on(const AddOrder&) for 'F', also counts).
// Types it does not handle are skipped without being decoded.
template <class H, class M>
concept Handles = requires(H& h, const M& m) { h.on(m); };

// A handler may also expose `prefetch(msg, len)`; stream parsers call it one
// message ahead so the handler can start pulling in state (e.g. the order-table
// slot) while the current message is being applied.
template <class H>
concept Prefetches = requires(H& h, const uint8_t* msg, std::size_t len) { h.prefetch(msg, len); };

// 4 measured best on a real NASDAQ session (1 -> 66.5, 2 -> 62.3, 4 -> 60.0,
// 8 -> 59.2 ns/msg, with 8 slower on synthetic data). A second stage that also
// prefetched the order object cost more in extra probing than it saved.
inline constexpr int kPrefetchDistance = 4;

struct ParseStats {
  uint64_t messages{0};
  uint64_t unknown{0};
  uint64_t truncated{0};
};

namespace detail {
template <class M, class H>
LLE_ALWAYS_INLINE bool dispatch_one(const uint8_t* msg, std::size_t len, H& h) {
  if (LLE_UNLIKELY(len < M::kSize)) return false;
  if constexpr (Handles<H, M>) {
    M m;
    decode(msg, m);
    h.on(m);
  }
  return true;
}
}  // namespace detail

// Decodes one ITCH message (msg points at the type byte, len is its length
// excluding any length prefix) and invokes the matching handler overload.
// Returns false for unknown or truncated messages. No allocation, no virtual
// dispatch: the switch compiles to a jump table and each case is inlined.
template <class H>
LLE_ALWAYS_INLINE bool parse_message(const uint8_t* msg, std::size_t len, H& h) {
  if (LLE_UNLIKELY(len == 0)) return false;
  switch (static_cast<char>(msg[0])) {
    // Order-flow messages first; they are >95% of a real session.
    case AddOrder::kType: return detail::dispatch_one<AddOrder>(msg, len, h);
    case OrderDelete::kType: return detail::dispatch_one<OrderDelete>(msg, len, h);
    case OrderReplace::kType: return detail::dispatch_one<OrderReplace>(msg, len, h);
    case OrderExecuted::kType: return detail::dispatch_one<OrderExecuted>(msg, len, h);
    case OrderCancel::kType: return detail::dispatch_one<OrderCancel>(msg, len, h);
    case AddOrderMpid::kType: return detail::dispatch_one<AddOrderMpid>(msg, len, h);
    case OrderExecutedWithPrice::kType: return detail::dispatch_one<OrderExecutedWithPrice>(msg, len, h);
    case Trade::kType: return detail::dispatch_one<Trade>(msg, len, h);
    case CrossTrade::kType: return detail::dispatch_one<CrossTrade>(msg, len, h);
    case BrokenTrade::kType: return detail::dispatch_one<BrokenTrade>(msg, len, h);
    case Noii::kType: return detail::dispatch_one<Noii>(msg, len, h);
    case SystemEvent::kType: return detail::dispatch_one<SystemEvent>(msg, len, h);
    case StockDirectory::kType: return detail::dispatch_one<StockDirectory>(msg, len, h);
    case StockTradingAction::kType: return detail::dispatch_one<StockTradingAction>(msg, len, h);
    case RegShoRestriction::kType: return detail::dispatch_one<RegShoRestriction>(msg, len, h);
    case MarketParticipantPosition::kType: return detail::dispatch_one<MarketParticipantPosition>(msg, len, h);
    case MwcbDeclineLevel::kType: return detail::dispatch_one<MwcbDeclineLevel>(msg, len, h);
    case MwcbStatus::kType: return detail::dispatch_one<MwcbStatus>(msg, len, h);
    case IpoQuotingPeriodUpdate::kType: return detail::dispatch_one<IpoQuotingPeriodUpdate>(msg, len, h);
    case LuldAuctionCollar::kType: return detail::dispatch_one<LuldAuctionCollar>(msg, len, h);
    case OperationalHalt::kType: return detail::dispatch_one<OperationalHalt>(msg, len, h);
    case RetailPriceImprovement::kType: return detail::dispatch_one<RetailPriceImprovement>(msg, len, h);
    case DirectListingPriceDiscovery::kType: return detail::dispatch_one<DirectListingPriceDiscovery>(msg, len, h);
    default: return false;
  }
}

namespace detail {
// Walks length-prefixed messages ahead of the parse position.
struct StreamCursor {
  std::size_t pos = 0;
  template <class Fn>
  LLE_ALWAYS_INLINE void step(const uint8_t* b, std::size_t total, Fn&& fn) {
    if (pos + 2 > total) return;
    const std::size_t l = load_be16(b + pos);
    if (pos + 2 + l > total) {
      pos = total;
      return;
    }
    fn(b + pos + 2, l);
    pos += 2 + l;
  }
};
}  // namespace detail

// Parses a buffer of length-prefixed messages (the NASDAQ binary file format:
// 2-byte big-endian length followed by the message). Stops at the first
// incomplete trailing message. Returns bytes consumed.
template <class H>
std::size_t parse_stream(const uint8_t* buf, std::size_t n, H& h, ParseStats* stats = nullptr) {
  std::size_t off = 0;
  uint64_t count = 0, bad = 0;
  // Lookahead cursor kPrefetchDistance messages ahead (handlers with prefetch()).
  detail::StreamCursor ahead;
  [[maybe_unused]] auto pf = [&](const uint8_t* m, std::size_t l) {
    if constexpr (Prefetches<H>) h.prefetch(m, l);
  };
  if constexpr (Prefetches<H>)
    for (int i = 0; i < kPrefetchDistance; ++i) ahead.step(buf, n, pf);
  while (off + 2 <= n) {
    const std::size_t len = load_be16(buf + off);
    if (LLE_UNLIKELY(off + 2 + len > n)) break;
    if constexpr (Prefetches<H>) ahead.step(buf, n, pf);
    if (LLE_UNLIKELY(!parse_message(buf + off + 2, len, h))) ++bad;
    off += 2 + len;
    ++count;
  }
  if (stats) {
    stats->messages += count;
    stats->unknown += bad;
    stats->truncated += (off < n) ? 1 : 0;
  }
  return off;
}

// Iterates raw length-prefixed messages without decoding them.
template <class F>
std::size_t for_each_raw(const uint8_t* buf, std::size_t n, F&& f) {
  std::size_t off = 0;
  while (off + 2 <= n) {
    const std::size_t len = load_be16(buf + off);
    if (off + 2 + len > n) break;
    f(buf + off + 2, len);
    off += 2 + len;
  }
  return off;
}

}  // namespace lle::itch
