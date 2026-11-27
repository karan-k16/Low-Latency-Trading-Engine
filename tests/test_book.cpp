#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

#include "lle/book/book_manager.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/itch/parser.hpp"

using namespace lle;
using namespace lle::book;

namespace {

BookManagerConfig small_cfg() {
  BookManagerConfig c;
  c.expected_orders = 1 << 12;
  c.order_pool_chunk = 1 << 12;
  c.level_pool_chunk = 1 << 10;
  c.huge_pages = false;
  return c;
}

// Deliberately naive reference book: std::map levels + per-order records.
class RefBook {
 public:
  struct O {
    uint16_t loc;
    Side side;
    Price px;
    uint32_t qty;
  };
  struct L {
    uint64_t qty = 0;
    uint32_t count = 0;
  };

  bool add(uint16_t loc, uint64_t id, Side s, Price px, uint32_t q) {
    if (orders_.count(id)) return false;
    orders_[id] = {loc, s, px, q};
    auto& l = levels_[key(loc, s)][px];
    l.qty += q;
    ++l.count;
    return true;
  }
  bool reduce(uint64_t id, uint32_t q) {
    auto it = orders_.find(id);
    if (it == orders_.end()) return false;
    if (q >= it->second.qty) return remove(id);
    it->second.qty -= q;
    levels_[key(it->second.loc, it->second.side)][it->second.px].qty -= q;
    return true;
  }
  bool remove(uint64_t id) {
    auto it = orders_.find(id);
    if (it == orders_.end()) return false;
    auto& side = levels_[key(it->second.loc, it->second.side)];
    auto& l = side[it->second.px];
    l.qty -= it->second.qty;
    if (--l.count == 0) side.erase(it->second.px);
    orders_.erase(it);
    return true;
  }
  bool replace(uint64_t old_id, uint64_t new_id, uint32_t q, Price px) {
    auto it = orders_.find(old_id);
    if (it == orders_.end()) return false;
    const O o = it->second;
    remove(old_id);
    return add(o.loc, new_id, o.side, px, q);
  }
  std::vector<LevelSummary> depth(uint16_t loc, Side s, std::size_t n) const {
    std::vector<LevelSummary> out;
    auto it = levels_.find(key(loc, s));
    if (it == levels_.end()) return out;
    if (s == Side::Buy) {
      for (auto l = it->second.rbegin(); l != it->second.rend() && out.size() < n; ++l)
        out.push_back({l->first, l->second.qty, l->second.count});
    } else {
      for (auto l = it->second.begin(); l != it->second.end() && out.size() < n; ++l)
        out.push_back({l->first, l->second.qty, l->second.count});
    }
    return out;
  }
  std::size_t size() const { return orders_.size(); }
  const std::unordered_map<uint64_t, O>& orders() const { return orders_; }

 private:
  static uint32_t key(uint16_t loc, Side s) { return (uint32_t(loc) << 1) | uint32_t(s); }
  std::unordered_map<uint64_t, O> orders_;
  std::unordered_map<uint32_t, std::map<Price, L>> levels_;
};

void expect_same_depth(const BookManager& bm, const RefBook& ref, uint16_t loc, std::size_t n = 1000) {
  for (Side s : {Side::Buy, Side::Sell}) {
    const auto a = bm.book(loc).depth(s, n);
    const auto b = ref.depth(loc, s, n);
    ASSERT_EQ(a.size(), b.size()) << "locate " << loc << " side " << int(s);
    for (std::size_t i = 0; i < a.size(); ++i) {
      ASSERT_EQ(a[i].price, b[i].price) << "level " << i;
      ASSERT_EQ(a[i].qty, b[i].qty) << "level " << i;
      ASSERT_EQ(a[i].count, b[i].count) << "level " << i;
    }
  }
}

}  // namespace

TEST(OrderBook, AddBuildsSortedLevelsAndBbo) {
  BookManager bm(small_cfg());
  bm.add_order(1, 1, Side::Buy, 100'0000, 100);
  bm.add_order(1, 2, Side::Buy, 101'0000, 200);
  bm.add_order(1, 3, Side::Buy, 99'0000, 300);
  bm.add_order(1, 4, Side::Sell, 103'0000, 50);
  bm.add_order(1, 5, Side::Sell, 102'0000, 70);
  bm.add_order(1, 6, Side::Buy, 101'0000, 25);
  const auto bbo = bm.book(1).bbo();
  EXPECT_EQ(bbo.bid_price, 101'0000u);
  EXPECT_EQ(bbo.bid_qty, 225u);
  EXPECT_EQ(bbo.ask_price, 102'0000u);
  EXPECT_EQ(bbo.ask_qty, 70u);
  const auto bids = bm.book(1).depth(Side::Buy, 10);
  ASSERT_EQ(bids.size(), 3u);
  EXPECT_EQ(bids[0].price, 101'0000u);
  EXPECT_EQ(bids[0].count, 2u);
  EXPECT_EQ(bids[2].price, 99'0000u);
  EXPECT_TRUE(bm.check_invariants());
}

TEST(OrderBook, FifoQueueOrderWithinLevel) {
  BookManager bm(small_cfg());
  for (uint64_t id = 1; id <= 4; ++id) bm.add_order(7, id, Side::Sell, 50'0000, 100);
  bm.remove(2);
  bm.add_order(7, 9, Side::Sell, 50'0000, 100);
  std::vector<uint64_t> ids;
  for (const Order* o = bm.book(7).best(Side::Sell)->head; o; o = o->next) ids.push_back(o->id);
  EXPECT_EQ(ids, (std::vector<uint64_t>{1, 3, 4, 9}));
}

TEST(OrderBook, ExecuteCancelDeleteReplace) {
  BookManager bm(small_cfg());
  bm.add_order(1, 1, Side::Buy, 10'0000, 500);
  bm.add_order(1, 2, Side::Buy, 10'0000, 300);
  EXPECT_TRUE(bm.execute(1, 200));
  EXPECT_EQ(bm.find(1)->qty, 300u);
  EXPECT_EQ(bm.book(1).bbo().bid_qty, 600u);
  EXPECT_TRUE(bm.cancel(2, 100));
  EXPECT_EQ(bm.book(1).bbo().bid_qty, 500u);
  EXPECT_TRUE(bm.execute(1, 300));  // fully executed -> removed
  EXPECT_EQ(bm.find(1), nullptr);
  EXPECT_EQ(bm.book(1).level_count(Side::Buy), 1u);

  // Replace keeps the side, moves price, and loses time priority.
  bm.add_order(1, 3, Side::Buy, 10'0000, 100);
  const uint64_t seq_before = bm.find(2)->seq;
  EXPECT_TRUE(bm.replace(2, 20, 400, 10'0000));
  EXPECT_EQ(bm.find(2), nullptr);
  ASSERT_NE(bm.find(20), nullptr);
  EXPECT_GT(bm.find(20)->seq, seq_before);
  EXPECT_EQ(bm.book(1).best(Side::Buy)->head->id, 3u);
  EXPECT_EQ(bm.find(20)->side, Side::Buy);

  EXPECT_TRUE(bm.remove(3));
  EXPECT_TRUE(bm.remove(20));
  EXPECT_TRUE(bm.book(1).empty());
  EXPECT_EQ(bm.book(1).level_count(Side::Buy), 0u);
  EXPECT_FALSE(bm.remove(999));
  EXPECT_EQ(bm.stats().unknown_order, 1u);
  EXPECT_TRUE(bm.check_invariants());
}

TEST(OrderBook, DuplicateAddIsRejected) {
  BookManager bm(small_cfg());
  EXPECT_TRUE(bm.add_order(1, 5, Side::Buy, 1, 1));
  EXPECT_FALSE(bm.add_order(1, 5, Side::Sell, 2, 2));
  EXPECT_EQ(bm.stats().duplicate_add, 1u);
  EXPECT_EQ(bm.live_orders(), 1u);
}

TEST(OrderBook, FarFromTouchLevelsUseBinarySearchPath) {
  BookManager bm(small_cfg());
  // 200 levels on each side, inserted in random order.
  std::vector<Price> px;
  for (Price p = 1; p <= 200; ++p) px.push_back(p * 100);
  std::shuffle(px.begin(), px.end(), std::mt19937(3));
  uint64_t id = 1;
  for (Price p : px) {
    bm.add_order(2, id++, Side::Buy, p, 10);
    bm.add_order(2, id++, Side::Sell, 100'000 + p, 10);
  }
  EXPECT_EQ(bm.book(2).level_count(Side::Buy), 200u);
  EXPECT_EQ(bm.book(2).bbo().bid_price, 20'000u);
  EXPECT_EQ(bm.book(2).bbo().ask_price, 100'100u);
  EXPECT_EQ(bm.book(2).qty_at(Side::Buy, 100), 10u);
  EXPECT_EQ(bm.book(2).qty_at(Side::Buy, 150), 0u);
  EXPECT_TRUE(bm.check_invariants());
}

// Random operation sequences across several instruments, checked against the
// naive reference after every step for the touched instrument.
TEST(OrderBook, DifferentialFuzzAgainstReference) {
  BookManager bm(small_cfg());
  RefBook ref;
  std::mt19937_64 rng(12345);
  std::vector<uint64_t> live;
  uint64_t next_id = 1;
  for (int step = 0; step < 60'000; ++step) {
    const int op = static_cast<int>(rng() % 10);
    if (live.empty() || op < 4) {
      const auto loc = static_cast<uint16_t>(1 + rng() % 5);
      const Side s = (rng() & 1) ? Side::Buy : Side::Sell;
      const Price p = static_cast<Price>(10'000 + (rng() % 60) * 100);
      const auto q = static_cast<uint32_t>(1 + rng() % 1000);
      ASSERT_EQ(bm.add_order(loc, next_id, s, p, q), ref.add(loc, next_id, s, p, q));
      live.push_back(next_id++);
      expect_same_depth(bm, ref, loc);
      continue;
    }
    const std::size_t idx = rng() % live.size();
    const uint64_t id = live[idx];
    const uint16_t loc = ref.orders().at(id).loc;
    const uint32_t qty = ref.orders().at(id).qty;
    bool gone = false;
    switch (op) {
      case 4:
      case 5: {
        const auto q = static_cast<uint32_t>(1 + rng() % (qty + 50));
        ASSERT_EQ(bm.execute(id, q), ref.reduce(id, q));
        gone = q >= qty;
        break;
      }
      case 6: {
        const auto q = static_cast<uint32_t>(1 + rng() % qty);
        ASSERT_EQ(bm.cancel(id, q), ref.reduce(id, q));
        gone = q >= qty;
        break;
      }
      case 7:
      case 8:
        ASSERT_EQ(bm.remove(id), ref.remove(id));
        gone = true;
        break;
      default: {
        const Price p = static_cast<Price>(10'000 + (rng() % 60) * 100);
        const auto q = static_cast<uint32_t>(1 + rng() % 1000);
        ASSERT_EQ(bm.replace(id, next_id, q, p), ref.replace(id, next_id, q, p));
        live[idx] = next_id++;
        break;
      }
    }
    if (gone) {
      live[idx] = live.back();
      live.pop_back();
    }
    expect_same_depth(bm, ref, loc);
    if (step % 5000 == 0) {
      ASSERT_TRUE(bm.check_invariants());
    }
  }
  EXPECT_EQ(bm.live_orders(), ref.size());
  EXPECT_TRUE(bm.check_invariants());
}

namespace {
// Applies the same ITCH stream to the reference book.
struct RefHandler {
  RefBook& ref;
  void on(const itch::AddOrder& m) { ref.add(m.stock_locate, m.order_ref, side_from_itch(m.side), m.price, m.shares); }
  void on(const itch::OrderExecuted& m) { ref.reduce(m.order_ref, m.executed_shares); }
  void on(const itch::OrderExecutedWithPrice& m) { ref.reduce(m.order_ref, m.executed_shares); }
  void on(const itch::OrderCancel& m) { ref.reduce(m.order_ref, m.cancelled_shares); }
  void on(const itch::OrderDelete& m) { ref.remove(m.order_ref); }
  void on(const itch::OrderReplace& m) { ref.replace(m.original_order_ref, m.new_order_ref, m.shares, m.price); }
};
}  // namespace

TEST(BookManager, GeneratedSessionMatchesReferenceAndIsConsistent) {
  gen::GeneratorConfig cfg;
  cfg.num_messages = 300'000;
  cfg.num_symbols = 6;
  gen::ItchGenerator g(cfg);
  const auto stream = g.generate_stream();

  BookManager bm(small_cfg());
  itch::parse_stream(stream.data(), stream.size(), bm);
  RefBook ref;
  RefHandler rh{ref};
  itch::parse_stream(stream.data(), stream.size(), rh);

  EXPECT_EQ(bm.stats().unknown_order, 0u);
  EXPECT_EQ(bm.stats().duplicate_add, 0u);
  EXPECT_EQ(bm.live_orders(), ref.size());
  EXPECT_TRUE(bm.check_invariants());
  for (uint16_t loc = 1; loc <= cfg.num_symbols; ++loc) {
    expect_same_depth(bm, ref, loc);
    const auto bbo = bm.book(loc).bbo();
    ASSERT_TRUE(bbo.two_sided()) << loc;
    EXPECT_LT(bbo.bid_price, bbo.ask_price) << "generator must never produce a crossed book";
  }
  EXPECT_EQ(bm.locate_of("AAPL"), 1);
  EXPECT_EQ(bm.book(1).symbol(), "AAPL");
}

TEST(BookManager, GeneratedBooksStayNearTargetDepthForAnySeed) {
  for (uint64_t seed = 1; seed <= 6; ++seed) {
    gen::GeneratorConfig cfg;
    cfg.seed = seed;
    cfg.num_messages = 200'000;
    cfg.num_symbols = 6;
    gen::ItchGenerator g(cfg);
    const auto stream = g.generate_stream();
    BookManager bm(small_cfg());
    itch::parse_stream(stream.data(), stream.size(), bm);
    for (uint16_t loc = 1; loc <= cfg.num_symbols; ++loc) {
      const auto& b = bm.book(loc);
      EXPECT_LE(b.order_count(), 3 * cfg.target_orders_per_symbol) << "seed " << seed << " locate " << loc;
      uint32_t biggest = 0;
      for (Side s : {Side::Buy, Side::Sell})
        b.for_each_level(s, [&](const Level& l) { biggest = std::max(biggest, l.count); return true; });
      EXPECT_LE(biggest, 100u) << "seed " << seed << " locate " << loc;
    }
  }
}
