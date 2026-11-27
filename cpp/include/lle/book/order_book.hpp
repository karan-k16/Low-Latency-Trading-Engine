#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "lle/core/compiler.hpp"
#include "lle/core/memory_pool.hpp"
#include "lle/itch/messages.hpp"

namespace lle::book {

using Price = itch::Price;

enum class Side : uint8_t { Buy = 0, Sell = 1 };

inline constexpr Side side_from_itch(char c) { return c == 'B' ? Side::Buy : Side::Sell; }
inline constexpr Side opposite(Side s) { return s == Side::Buy ? Side::Sell : Side::Buy; }
inline constexpr std::size_t idx(Side s) { return static_cast<std::size_t>(s); }

// "a is a better price than b" from the perspective of a resting order on side s.
LLE_ALWAYS_INLINE constexpr bool better(Side s, Price a, Price b) { return s == Side::Buy ? a > b : a < b; }

struct Level;

// Resting order. Orders at a level form an intrusive doubly-linked FIFO, so
// queue position is exact and every mutation is O(1) once the order is found.
struct Order {
  uint64_t id;
  uint64_t seq;  // global arrival sequence; lower = earlier = higher time priority
  Order* prev;
  Order* next;
  Level* level;
  uint32_t qty;
  Price price;
  uint16_t locate;
  Side side;
};

struct Level {
  Price price;
  uint32_t count;  // number of orders
  uint64_t qty;    // total displayed shares
  Order* head;     // oldest (front of queue)
  Order* tail;     // newest
};

struct LevelSummary {
  Price price{0};
  uint64_t qty{0};
  uint32_t count{0};
};

struct Bbo {
  Price bid_price{0};
  uint64_t bid_qty{0};
  Price ask_price{0};
  uint64_t ask_qty{0};
  bool has_bid() const noexcept { return bid_qty != 0; }
  bool has_ask() const noexcept { return ask_qty != 0; }
  bool two_sided() const noexcept { return has_bid() && has_ask(); }
  // Mid in price units (4 implied decimals), as a double to keep the half tick.
  double mid() const noexcept { return (static_cast<double>(bid_price) + static_cast<double>(ask_price)) / 2.0; }
  Price spread() const noexcept { return ask_price - bid_price; }
};

// Limit order book for one instrument.
//
// Each side keeps its price levels in a vector sorted from worst to best, so
// the best level is always at the back. Levels are keyed by a side-normalized
// price (bids: price, asks: ~price) so "better" is a plain unsigned > on both
// sides and the search loops carry no side branch. Almost all activity happens within a
// few ticks of the touch, so lookups scan backwards from the best price
// (usually 0-3 steps, binary search after 16) and inserts/erases near the top
// move only a handful of elements. Levels and orders come from shared pools.
class OrderBook {
  struct LevelRef {
    Price key;  // key_of(side, price)
    Level* level;
  };

  static LLE_ALWAYS_INLINE constexpr Price key_of(Side s, Price p) noexcept { return s == Side::Buy ? p : ~p; }

 public:
  OrderBook() = default;
  OrderBook(uint16_t locate, ObjectPool<Level>* level_pool) : locate_(locate), level_pool_(level_pool) {}

  void bind(uint16_t locate, ObjectPool<Level>* level_pool) {
    locate_ = locate;
    level_pool_ = level_pool;
  }

  void set_symbol(std::string_view s) { symbol_.assign(s.begin(), s.end()); }
  const std::string& symbol() const noexcept { return symbol_; }
  uint16_t locate() const noexcept { return locate_; }

  // Appends `o` (side/price/qty already set) to the back of its price level.
  LLE_ALWAYS_INLINE void add(Order* o) {
    Level* lvl = find_or_create_level(o->side, o->price);
    o->level = lvl;
    o->next = nullptr;
    o->prev = lvl->tail;
    if (lvl->tail)
      lvl->tail->next = o;
    else
      lvl->head = o;
    lvl->tail = o;
    ++lvl->count;
    lvl->qty += o->qty;
    ++orders_;
  }

  // Removes `by` shares from a resting order that keeps a positive balance.
  LLE_ALWAYS_INLINE void reduce(Order* o, uint32_t by) {
    o->qty -= by;
    o->level->qty -= by;
  }

  // Unlinks `o` from its level, erasing the level if it becomes empty.
  LLE_ALWAYS_INLINE void remove(Order* o) {
    Level* lvl = o->level;
    if (o->prev)
      o->prev->next = o->next;
    else
      lvl->head = o->next;
    if (o->next)
      o->next->prev = o->prev;
    else
      lvl->tail = o->prev;
    --lvl->count;
    lvl->qty -= o->qty;
    --orders_;
    if (lvl->count == 0) erase_level(o->side, lvl->price);
  }

  LLE_ALWAYS_INLINE Bbo bbo() const noexcept {
    Bbo b;
    const auto& bids = levels_[idx(Side::Buy)];
    const auto& asks = levels_[idx(Side::Sell)];
    if (!bids.empty()) {
      b.bid_price = bids.back().level->price;
      b.bid_qty = bids.back().level->qty;
    }
    if (!asks.empty()) {
      b.ask_price = asks.back().level->price;
      b.ask_qty = asks.back().level->qty;
    }
    return b;
  }

  const Level* best(Side s) const noexcept {
    const auto& v = levels_[idx(s)];
    return v.empty() ? nullptr : v.back().level;
  }

  const Level* level_at(Side s, Price p) const noexcept {
    const auto& v = levels_[idx(s)];
    const Price k = key_of(s, p);
    const std::size_t i = position(v, k);
    return (i > 0 && v[i - 1].key == k) ? v[i - 1].level : nullptr;
  }

  uint64_t qty_at(Side s, Price p) const noexcept {
    const Level* l = level_at(s, p);
    return l ? l->qty : 0;
  }

  // Top-n levels from best to worse.
  std::vector<LevelSummary> depth(Side s, std::size_t n) const {
    std::vector<LevelSummary> out;
    const auto& v = levels_[idx(s)];
    for (std::size_t k = 0; k < n && k < v.size(); ++k) {
      const Level* l = v[v.size() - 1 - k].level;
      out.push_back({l->price, l->qty, l->count});
    }
    return out;
  }

  // f(const Level&) from best to worst; return false to stop.
  template <class F>
  void for_each_level(Side s, F&& f) const {
    const auto& v = levels_[idx(s)];
    for (std::size_t k = v.size(); k-- > 0;)
      if (!f(*v[k].level)) break;
  }

  std::size_t level_count(Side s) const noexcept { return levels_[idx(s)].size(); }
  std::size_t order_count() const noexcept { return orders_; }
  bool empty() const noexcept { return orders_ == 0; }

  uint64_t last_timestamp() const noexcept { return last_ts_; }
  void set_timestamp(uint64_t ts) noexcept { last_ts_ = ts; }

  // Debug/test helper: verifies sortedness and level aggregates.
  bool check_invariants() const {
    std::size_t total = 0;
    for (Side s : {Side::Buy, Side::Sell}) {
      const auto& v = levels_[idx(s)];
      for (std::size_t i = 0; i < v.size(); ++i) {
        const Level* l = v[i].level;
        if (key_of(s, l->price) != v[i].key || l->count == 0) return false;
        if (i > 0 && v[i].key <= v[i - 1].key) return false;
        uint64_t q = 0;
        uint32_t c = 0;
        const Order* prev = nullptr;
        for (const Order* o = l->head; o; o = o->next) {
          if (o->level != l || o->prev != prev || o->price != l->price || o->side != s || o->qty == 0) return false;
          if (prev && prev->seq >= o->seq) return false;
          q += o->qty;
          ++c;
          prev = o;
        }
        if (prev != l->tail || q != l->qty || c != l->count) return false;
        total += c;
      }
    }
    return total == orders_;
  }

 private:
  // Index of the first level strictly better than key k (levels [0, i) are no better).
  static LLE_ALWAYS_INLINE std::size_t position(const std::vector<LevelRef>& v, Price k) noexcept {
    std::size_t i = v.size();
    const std::size_t stop = i > 16 ? i - 16 : 0;
    while (i > stop && v[i - 1].key > k) --i;
    if (i == stop && stop > 0 && v[i - 1].key > k) {
      // Far from the touch: binary search the remaining prefix.
      const auto it = std::partition_point(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i),
                                           [k](const LevelRef& r) { return r.key <= k; });
      i = static_cast<std::size_t>(it - v.begin());
    }
    return i;
  }

  LLE_ALWAYS_INLINE Level* find_or_create_level(Side s, Price p) {
    auto& v = levels_[idx(s)];
    const Price k = key_of(s, p);
    const std::size_t i = position(v, k);
    if (i > 0 && v[i - 1].key == k) return v[i - 1].level;
    Level* lvl = level_pool_->allocate();
    *lvl = Level{p, 0, 0, nullptr, nullptr};
    v.insert(v.begin() + static_cast<std::ptrdiff_t>(i), LevelRef{k, lvl});
    return lvl;
  }

  LLE_ALWAYS_INLINE void erase_level(Side s, Price p) {
    auto& v = levels_[idx(s)];
    const std::size_t i = position(v, key_of(s, p));
    // Caller guarantees the level exists, so v[i-1].key == key_of(s, p).
    level_pool_->deallocate(v[i - 1].level);
    v.erase(v.begin() + static_cast<std::ptrdiff_t>(i - 1));
  }

  std::vector<LevelRef> levels_[2];
  std::size_t orders_{0};
  uint64_t last_ts_{0};
  uint16_t locate_{0};
  ObjectPool<Level>* level_pool_{nullptr};
  std::string symbol_;
};

}  // namespace lle::book
