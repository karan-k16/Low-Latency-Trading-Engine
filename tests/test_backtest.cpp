#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "lle/backtest/backtester.hpp"
#include "lle/backtest/market_maker.hpp"
#include "lle/backtest/risk.hpp"
#include "lle/backtest/sim_exchange.hpp"
#include "lle/gen/itch_generator.hpp"

using namespace lle;
using namespace lle::bt;
using book::Side;

namespace {

book::BookManagerConfig small_cfg() {
  book::BookManagerConfig c;
  c.expected_orders = 1 << 12;
  c.order_pool_chunk = 1 << 12;
  c.level_pool_chunk = 1 << 10;
  c.huge_pages = false;
  return c;
}

constexpr Price px(double dollars) { return static_cast<Price>(dollars * 10000.0 + 0.5); }

struct SimFixture : ::testing::Test {
  book::BookManager books{small_cfg()};
  FeeModel fees{};
  SimExchange ex{books, fees};
  std::vector<Fill> fills;
  uint64_t next_id = 1000;

  void SetUp() override {
    ex.set_locate(1);
    books.add_order(1, 1, Side::Buy, px(100.00), 300);
    books.add_order(1, 2, Side::Buy, px(100.00), 200);
    books.add_order(1, 3, Side::Sell, px(100.01), 500);
    books.add_order(1, 5, Side::Sell, px(100.02), 100);
  }

  uint64_t send(Side s, Price p, uint32_t q) {
    SimOrder o;
    o.id = next_id++;
    o.side = s;
    o.price = p;
    o.qty = q;
    ex.submit(o);
    ex.on_arrival(o.id, 1, fills);
    return o.id;
  }

  uint64_t seq(uint64_t order_id) { return books.find(order_id)->seq; }
};

}  // namespace

TEST_F(SimFixture, JoinsBackOfQueueAndFillsOnlyAfterQueueAheadIsConsumed) {
  const uint64_t id = send(Side::Buy, px(100.00), 100);
  ASSERT_NE(ex.find(id), nullptr);
  EXPECT_EQ(ex.find(id)->status, OrderStatus::Live);
  EXPECT_EQ(ex.find(id)->queue_ahead, 500u);

  books.add_order(1, 4, Side::Buy, px(100.00), 100);  // arrives behind us

  ex.on_market_execution(Side::Buy, px(100.00), 150, seq(1), 2, fills);
  books.execute(1, 150);
  EXPECT_EQ(ex.find(id)->queue_ahead, 350u);

  ex.on_market_removal(Side::Buy, px(100.00), 200, seq(2));
  books.remove(2);
  EXPECT_EQ(ex.find(id)->queue_ahead, 150u);

  ex.on_market_execution(Side::Buy, px(100.00), 150, seq(1), 3, fills);
  books.execute(1, 150);
  EXPECT_EQ(ex.find(id)->queue_ahead, 0u);
  EXPECT_TRUE(fills.empty());

  // Now an order that was behind us trades: we must have been filled first.
  ex.on_market_execution(Side::Buy, px(100.00), 60, seq(4), 4, fills);
  ASSERT_EQ(fills.size(), 1u);
  EXPECT_EQ(fills[0].qty, 60u);
  EXPECT_EQ(fills[0].leaves, 40u);
  EXPECT_TRUE(fills[0].maker);
  EXPECT_LT(fills[0].fee, 0.0);  // rebate
  EXPECT_EQ(fills[0].price, px(100.00));
}

TEST_F(SimFixture, TradeThroughOurPriceFillsUs) {
  books.add_order(1, 10, Side::Buy, px(99.99), 400);
  const uint64_t id = send(Side::Buy, px(100.00), 100);
  ex.on_market_execution(Side::Buy, px(99.99), 400, seq(10), 2, fills);
  ASSERT_EQ(fills.size(), 1u);
  EXPECT_EQ(fills[0].qty, 100u);
  EXPECT_EQ(ex.find(id)->status, OrderStatus::Filled);
}

TEST_F(SimFixture, CrossingAddFillsRestingQuote) {
  const uint64_t id = send(Side::Sell, px(100.03), 100);
  EXPECT_TRUE(fills.empty());
  ex.on_market_add(Side::Buy, px(100.03), 70, 2, fills);
  ASSERT_EQ(fills.size(), 1u);
  EXPECT_EQ(fills[0].qty, 70u);
  EXPECT_EQ(fills[0].price, px(100.03));
  EXPECT_EQ(ex.find(id)->leaves, 30u);
  ex.on_market_add(Side::Buy, px(100.02), 1000, 3, fills);  // does not reach our price
  EXPECT_EQ(fills.size(), 1u);
}

TEST_F(SimFixture, MarketableOrderTakesLiquidityThenRests) {
  const uint64_t id = send(Side::Buy, px(100.02), 800);
  ASSERT_EQ(fills.size(), 2u);
  EXPECT_EQ(fills[0].price, px(100.01));
  EXPECT_EQ(fills[0].qty, 500u);
  EXPECT_FALSE(fills[0].maker);
  EXPECT_GT(fills[0].fee, 0.0);
  EXPECT_EQ(fills[1].price, px(100.02));
  EXPECT_EQ(fills[1].qty, 100u);
  const SimOrder* o = ex.find(id);
  EXPECT_EQ(o->leaves, 200u);
  EXPECT_EQ(o->status, OrderStatus::Live);
  EXPECT_EQ(o->queue_ahead, 0u);  // new best bid level
}

TEST_F(SimFixture, HiddenTradeRespectsDisplayedPriority) {
  const uint64_t id = send(Side::Buy, px(100.00), 100);  // 500 ahead
  ex.on_hidden_trade(Side::Buy, px(100.00), 100, 2, fills);
  EXPECT_TRUE(fills.empty());
  ex.on_hidden_trade(Side::Buy, px(99.98), 50, 3, fills);  // printed below our bid
  ASSERT_EQ(fills.size(), 1u);
  EXPECT_EQ(ex.find(id)->leaves, 50u);
}

TEST_F(SimFixture, OwnOrdersQueueBehindEachOther) {
  const uint64_t a = send(Side::Buy, px(100.00), 100);
  const uint64_t b = send(Side::Buy, px(100.00), 100);
  EXPECT_EQ(ex.find(a)->queue_ahead, 500u);
  EXPECT_EQ(ex.find(b)->queue_ahead, 600u);
}

TEST_F(SimFixture, CancelLifecycle) {
  const uint64_t id = send(Side::Buy, px(100.00), 100);
  EXPECT_TRUE(ex.mark_cancel_requested(id));
  EXPECT_FALSE(ex.mark_cancel_requested(id));
  EXPECT_EQ(ex.on_cancel_arrival(id), OrderStatus::Cancelled);
  EXPECT_EQ(ex.open_qty(Side::Buy), 0u);

  const uint64_t taker = send(Side::Buy, px(100.01), 100);  // fills immediately
  EXPECT_EQ(ex.on_cancel_arrival(taker), OrderStatus::Filled);
  EXPECT_EQ(ex.on_cancel_arrival(424242), OrderStatus::Rejected);
}

TEST(Risk, PreTradeChecks) {
  RiskLimits lim;
  lim.max_order_qty = 500;
  lim.max_order_notional = 40'000;
  lim.max_position = 1000;
  lim.max_open_orders = 3;
  lim.price_band_bps = 100;
  lim.max_orders_per_sec = 2;
  RiskManager rm(lim);
  RiskInputs in;
  in.bbo = book::Bbo{px(100.00), 100, px(100.02), 100};

  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 600, 0, in), RejectReason::MaxOrderQty);
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 450, 0, in), RejectReason::MaxNotional);
  in.position = 900;
  in.open_buy_qty = 50;
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 0, in), RejectReason::MaxPosition);
  EXPECT_EQ(rm.check_new(Side::Sell, px(100.02), 100, 0, in), RejectReason::None);
  in.position = 0;
  in.open_buy_qty = 0;
  EXPECT_EQ(rm.check_new(Side::Buy, px(98.00), 100, 0, in), RejectReason::PriceBand);
  in.open_orders = 3;
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 0, in), RejectReason::MaxOpenOrders);
  in.open_orders = 0;

  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 0, in), RejectReason::None);
  rm.on_order_sent(0);
  rm.on_order_sent(10);
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 20, in), RejectReason::OrderRate);
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 1'000'000'001, in), RejectReason::None);

  in.bbo = book::Bbo{};
  EXPECT_EQ(rm.check_new(Side::Buy, px(100.00), 100, 2'000'000'000, in), RejectReason::NoMarket);
}

TEST(Risk, KillSwitchLatches) {
  RiskLimits lim;
  lim.max_loss = 100;
  RiskManager rm(lim);
  EXPECT_FALSE(rm.on_pnl(-50));
  EXPECT_TRUE(rm.on_pnl(-100));
  EXPECT_FALSE(rm.on_pnl(500));  // stays killed, does not re-trip
  EXPECT_TRUE(rm.killed());
  RiskInputs in;
  in.bbo = book::Bbo{px(1), 1, px(1.01), 1};
  EXPECT_EQ(rm.check_new(Side::Buy, px(1), 1, 0, in), RejectReason::KillSwitch);
  rm.reset();
  EXPECT_FALSE(rm.killed());
}

namespace {

std::vector<uint8_t> session(std::size_t messages, uint64_t seed = 42) {
  gen::GeneratorConfig cfg;
  cfg.num_messages = messages;
  cfg.num_symbols = 4;
  cfg.seed = seed;
  gen::ItchGenerator g(cfg);
  return g.generate_stream();
}

// Sends one order on the first two-sided book and records when things happen.
class ProbeStrategy : public Strategy {
 public:
  uint64_t sent_at = 0, order_id = 0;
  std::vector<std::pair<uint64_t, OrderUpdate>> updates;  // (strategy time, update)
  void on_book_update(StrategyContext& ctx, const book::Bbo& bbo) override {
    if (order_id || !bbo.two_sided()) return;
    sent_at = ctx.now();
    order_id = ctx.send_order(Side::Buy, bbo.bid_price, 100);
  }
  void on_order_update(StrategyContext& ctx, const OrderUpdate& u) override { updates.emplace_back(ctx.now(), u); }
};

}  // namespace

TEST(Backtester, LatencyModelDelaysArrivalAndAcks) {
  const auto s = session(50'000);
  BacktestConfig cfg;
  cfg.symbol = "AAPL";
  cfg.book = small_cfg();
  cfg.latency = {1'000, 4'000, 7'000};
  ProbeStrategy probe;
  Backtester bt(cfg, probe);
  bt.run_stream(s.data(), s.size());
  ASSERT_NE(probe.order_id, 0u);
  ASSERT_FALSE(probe.updates.empty());
  const auto& [seen_at, ack] = probe.updates.front();
  EXPECT_EQ(ack.order_id, probe.order_id);
  EXPECT_EQ(ack.ts, probe.sent_at + 1'000 + 4'000);  // reached the exchange
  EXPECT_EQ(seen_at, ack.ts + 7'000);                 // strategy heard about it
}

TEST(Backtester, MarketMakerEndToEndAccountingIsConsistent) {
  const auto s = session(400'000);
  BacktestConfig cfg;
  cfg.symbol = "AAPL";
  cfg.book = small_cfg();
  cfg.timer_interval_ns = 1'000'000;
  MarketMakerParams mp;
  mp.max_inventory = 500;
  InventoryMarketMaker mm(mp);
  Backtester bt(cfg, mm);
  const BacktestResult r = bt.run_stream(s.data(), s.size());

  EXPECT_GT(r.messages, 400'000u);
  EXPECT_GT(r.symbol_messages, 0u);
  EXPECT_GT(r.orders_sent, 10u);
  EXPECT_GT(r.fills.size(), 0u);
  EXPECT_FALSE(r.samples.empty());
  EXPECT_TRUE(std::isfinite(r.pnl));

  int64_t pos = 0;
  double cash = 0, fees = 0;
  uint64_t prev_ts = 0;
  for (const Fill& f : r.fills) {
    pos += f.side == Side::Buy ? int64_t(f.qty) : -int64_t(f.qty);
    cash += (f.side == Side::Buy ? -1.0 : 1.0) * f.price / 1e4 * f.qty;
    fees += f.fee;
    EXPECT_EQ(f.position_after, pos);
    EXPECT_GE(f.ts, prev_ts);
    prev_ts = f.ts;
    EXPECT_LE(std::llabs(pos), cfg.risk.max_position);
  }
  EXPECT_EQ(pos, r.position);
  EXPECT_NEAR(fees, r.fees, 1e-6);
  EXPECT_NEAR(cash + pos * r.samples.back().mid - fees, r.pnl, 1e-6);
  EXPECT_EQ(r.maker_fills + r.taker_fills, r.fills.size());
}

TEST(Backtester, KillSwitchStopsTrading) {
  const auto s = session(200'000);
  BacktestConfig cfg;
  cfg.symbol = "AAPL";
  cfg.book = small_cfg();
  cfg.risk.max_loss = -1.0;  // threshold above zero P&L: trips on the very first mark
  InventoryMarketMaker mm;
  Backtester bt(cfg, mm);
  const BacktestResult r = bt.run_stream(s.data(), s.size());
  EXPECT_TRUE(r.kill_switch);
  EXPECT_EQ(r.orders_sent, 0u);
  EXPECT_TRUE(r.fills.empty());
}

TEST(Backtester, UnknownSymbolNeverTrades) {
  const auto s = session(20'000);
  BacktestConfig cfg;
  cfg.symbol = "NOPE";
  cfg.book = small_cfg();
  InventoryMarketMaker mm;
  Backtester bt(cfg, mm);
  const BacktestResult r = bt.run_stream(s.data(), s.size());
  EXPECT_EQ(r.orders_sent, 0u);
  EXPECT_TRUE(r.fills.empty());
}
