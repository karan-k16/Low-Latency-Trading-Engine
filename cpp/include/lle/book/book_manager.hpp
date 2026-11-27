#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "lle/book/order_book.hpp"
#include "lle/core/compiler.hpp"
#include "lle/core/endian.hpp"
#include "lle/core/hash_map.hpp"
#include "lle/core/memory_pool.hpp"
#include "lle/itch/messages.hpp"

namespace lle::book {

struct BookManagerConfig {
  std::size_t expected_orders{1 << 20};      // presizes the order-id hash map
  std::size_t order_pool_chunk{1 << 20};     // orders per pool chunk
  std::size_t level_pool_chunk{1 << 16};
  bool huge_pages{true};
};

struct BookStats {
  uint64_t adds{0};
  uint64_t executions{0};
  uint64_t cancels{0};
  uint64_t deletes{0};
  uint64_t replaces{0};
  uint64_t unknown_order{0};  // references to orders we never saw (e.g. joined mid-session)
  uint64_t duplicate_add{0};
};

// Maintains full-depth order books for every instrument on the feed.
//
// It is itself an ITCH handler (see itch::parse_message): the order-flow
// overloads below are the hot path. Books are addressed directly by ITCH stock
// locate (a dense uint16), orders by an open-addressing id -> Order* map, and
// both orders and price levels are allocated from pre-faulted pools.
class BookManager {
 public:
  static constexpr std::size_t kMaxLocate = 1 << 16;

  explicit BookManager(const BookManagerConfig& cfg = {})
      : orders_(cfg.expected_orders),
        order_pool_(cfg.order_pool_chunk, cfg.huge_pages),
        level_pool_(cfg.level_pool_chunk, cfg.huge_pages),
        books_(kMaxLocate) {
    for (std::size_t i = 0; i < kMaxLocate; ++i) books_[i].bind(static_cast<uint16_t>(i), &level_pool_);
  }

  BookManager(const BookManager&) = delete;
  BookManager& operator=(const BookManager&) = delete;

  // ---------------- ITCH handlers ----------------

  void on(const itch::StockDirectory& m) {
    const std::string_view sym = itch::symbol_view(m.stock);
    books_[m.stock_locate].set_symbol(sym);
    symbols_[std::string(sym)] = m.stock_locate;
  }

  LLE_ALWAYS_INLINE void on(const itch::AddOrder& m) {  // also handles 'F' (AddOrderMpid)
    add_order(m.stock_locate, m.order_ref, side_from_itch(m.side), m.price, m.shares, m.timestamp);
  }

  LLE_ALWAYS_INLINE void on(const itch::OrderExecuted& m) {
    execute(m.order_ref, m.executed_shares, m.timestamp);
  }

  LLE_ALWAYS_INLINE void on(const itch::OrderExecutedWithPrice& m) {
    execute(m.order_ref, m.executed_shares, m.timestamp);
  }

  LLE_ALWAYS_INLINE void on(const itch::OrderCancel& m) { cancel(m.order_ref, m.cancelled_shares, m.timestamp); }

  LLE_ALWAYS_INLINE void on(const itch::OrderDelete& m) { remove(m.order_ref, m.timestamp); }

  LLE_ALWAYS_INLINE void on(const itch::OrderReplace& m) {
    replace(m.original_order_ref, m.new_order_ref, m.shares, m.price, m.timestamp);
  }

  // Called a few messages ahead by the parsers: start loading the order-table slot
  // the next message will probe. All order messages carry their (original)
  // order reference at byte 11, right after the common header.
  LLE_ALWAYS_INLINE void prefetch(const uint8_t* msg, std::size_t len) const noexcept {
    if (LLE_UNLIKELY(len < 19)) return;
    switch (msg[0]) {
      case 'A': case 'F': case 'E': case 'C': case 'X': case 'D': case 'U':
        orders_.prefetch(load_be64(msg + 11));
        break;
      default: break;
    }
  }

  // ---------------- direct API ----------------

  LLE_ALWAYS_INLINE bool add_order(uint16_t locate, uint64_t id, Side side, Price price, uint32_t qty,
                                   uint64_t ts = 0) {
    Order* o = order_pool_.allocate();
    o->id = id;
    o->seq = ++seq_;
    o->qty = qty;
    o->price = price;
    o->locate = locate;
    o->side = side;
    if (LLE_UNLIKELY(!orders_.insert(id, o))) {
      order_pool_.deallocate(o);
      ++stats_.duplicate_add;
      return false;
    }
    OrderBook& b = books_[locate];
    b.add(o);
    b.set_timestamp(ts);
    ++stats_.adds;
    return true;
  }

  // Execution or partial cancel: reduces the order, removing it at zero.
  LLE_ALWAYS_INLINE bool execute(uint64_t id, uint32_t qty, uint64_t ts = 0) {
    ++stats_.executions;
    return reduce_or_remove(id, qty, ts);
  }

  LLE_ALWAYS_INLINE bool cancel(uint64_t id, uint32_t qty, uint64_t ts = 0) {
    ++stats_.cancels;
    return reduce_or_remove(id, qty, ts);
  }

  LLE_ALWAYS_INLINE bool remove(uint64_t id, uint64_t ts = 0) {
    ++stats_.deletes;
    Order* o;
    if (LLE_UNLIKELY(!orders_.take(id, o))) {
      ++stats_.unknown_order;
      return false;
    }
    OrderBook& b = books_[o->locate];
    b.remove(o);
    b.set_timestamp(ts);
    order_pool_.deallocate(o);
    return true;
  }

  // Cancel-replace: the new order keeps side and instrument but loses time priority.
  LLE_ALWAYS_INLINE bool replace(uint64_t old_id, uint64_t new_id, uint32_t qty, Price price, uint64_t ts = 0) {
    ++stats_.replaces;
    Order* o;
    if (LLE_UNLIKELY(!orders_.take(old_id, o))) {
      ++stats_.unknown_order;
      return false;
    }
    OrderBook& b = books_[o->locate];
    b.remove(o);
    o->id = new_id;
    o->seq = ++seq_;
    o->qty = qty;
    o->price = price;
    if (LLE_UNLIKELY(!orders_.insert(new_id, o))) {
      order_pool_.deallocate(o);
      ++stats_.duplicate_add;
      return false;
    }
    b.add(o);
    b.set_timestamp(ts);
    return true;
  }

  // ---------------- queries ----------------

  const Order* find(uint64_t id) const noexcept {
    Order* const* p = orders_.find(id);
    return p ? *p : nullptr;
  }

  OrderBook& book(uint16_t locate) noexcept { return books_[locate]; }
  const OrderBook& book(uint16_t locate) const noexcept { return books_[locate]; }

  // Returns -1 if the symbol has not appeared in a Stock Directory message.
  int locate_of(std::string_view symbol) const {
    auto it = symbols_.find(std::string(symbol));
    return it == symbols_.end() ? -1 : it->second;
  }

  const std::unordered_map<std::string, uint16_t>& symbols() const noexcept { return symbols_; }

  std::vector<uint16_t> active_books() const {
    std::vector<uint16_t> out;
    for (std::size_t i = 0; i < kMaxLocate; ++i)
      if (!books_[i].empty()) out.push_back(static_cast<uint16_t>(i));
    return out;
  }

  const BookStats& stats() const noexcept { return stats_; }
  std::size_t live_orders() const noexcept { return orders_.size(); }
  uint64_t last_seq() const noexcept { return seq_; }
  std::size_t order_pool_capacity() const noexcept { return order_pool_.capacity(); }
  bool huge_pages() const noexcept { return order_pool_.huge_pages(); }

  bool check_invariants() const {
    std::size_t total = 0;
    for (const auto& b : books_) {
      if (!b.check_invariants()) return false;
      total += b.order_count();
    }
    return total == orders_.size();
  }

 private:
  LLE_ALWAYS_INLINE bool reduce_or_remove(uint64_t id, uint32_t qty, uint64_t ts) {
    Order** pp = orders_.find(id);
    if (LLE_UNLIKELY(!pp)) {
      ++stats_.unknown_order;
      return false;
    }
    Order* o = *pp;
    OrderBook& b = books_[o->locate];
    b.set_timestamp(ts);
    if (qty < o->qty) {
      b.reduce(o, qty);
      return true;
    }
    orders_.erase(id);
    b.remove(o);
    order_pool_.deallocate(o);
    return true;
  }

  U64HashMap<Order*> orders_;
  ObjectPool<Order> order_pool_;
  ObjectPool<Level> level_pool_;
  std::vector<OrderBook> books_;
  std::unordered_map<std::string, uint16_t> symbols_;
  BookStats stats_{};
  uint64_t seq_{0};
};

}  // namespace lle::book
