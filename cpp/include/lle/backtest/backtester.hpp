#pragma once

#include <cstdint>
#include <limits>
#include <queue>
#include <string>
#include <vector>

#include "lle/backtest/risk.hpp"
#include "lle/backtest/sim_exchange.hpp"
#include "lle/backtest/strategy.hpp"
#include "lle/backtest/types.hpp"
#include "lle/book/book_manager.hpp"
#include "lle/itch/messages.hpp"

namespace lle::bt {

struct BacktestConfig {
  std::string symbol;                   // instrument to trade (resolved via Stock Directory)
  int locate{-1};                       // or force a stock locate directly
  LatencyModel latency{};
  FeeModel fees{};
  RiskLimits risk{};
  uint64_t timer_interval_ns{0};        // 0 disables on_timer
  uint64_t sample_interval_ns{10'000'000};
  uint64_t start_ts{0};                 // ns since midnight; trading window
  uint64_t end_ts{std::numeric_limits<uint64_t>::max()};
  bool wait_for_market_open{true};      // only trade between System Event 'Q' and 'M' when present
  book::BookManagerConfig book{};
};

struct BacktestResult {
  std::vector<Fill> fills;
  std::vector<Sample> samples;
  RejectCounts rejects{};
  double pnl{0};
  double fees{0};  // net dollars paid (negative = net rebates)
  double max_drawdown{0};
  int64_t position{0};
  uint64_t volume{0};
  uint64_t maker_fills{0};
  uint64_t taker_fills{0};
  uint64_t orders_sent{0};
  uint64_t cancels_sent{0};
  uint64_t messages{0};
  uint64_t symbol_messages{0};
  double wall_seconds{0};
  bool kill_switch{false};
  book::BookStats book_stats{};

  std::string summary() const;
};

// Event-driven backtester. ITCH messages drive simulated time; our own
// order/cancel arrivals, acks, fills and timers are kept in a time-ordered
// heap and interleaved with market data. Strategy decisions made on the book
// at time t reach the exchange at t + md_latency + order_latency, and fills/
// acks reach the strategy ack_latency after they happen.
class Backtester final : public StrategyContext {
 public:
  Backtester(BacktestConfig cfg, Strategy& strategy);

  BacktestResult run_file(const std::string& path);
  BacktestResult run_stream(const uint8_t* data, std::size_t len);

  // ---- StrategyContext ----
  uint64_t now() const override { return now_; }
  const book::OrderBook& book() const override { return books_.book(locate_); }
  book::Bbo bbo() const override { return books_.book(locate_).bbo(); }
  uint64_t send_order(Side side, Price price, uint32_t qty) override;
  bool cancel_order(uint64_t id) override;
  void cancel_all() override;
  int64_t position() const override { return position_; }
  double pnl() const override;
  std::vector<SimOrder> open_orders() const override;
  RejectReason last_reject() const override { return last_reject_; }
  bool killed() const override { return risk_.killed(); }

  // ---- ITCH handlers (driven by itch::parse_message) ----
  void on(const itch::SystemEvent& m);
  void on(const itch::StockDirectory& m);
  void on(const itch::AddOrder& m);
  void on(const itch::OrderExecuted& m);
  void on(const itch::OrderExecutedWithPrice& m);
  void on(const itch::OrderCancel& m);
  void on(const itch::OrderDelete& m);
  void on(const itch::OrderReplace& m);
  void on(const itch::Trade& m);

  const book::BookManager& books() const noexcept { return books_; }

 private:
  enum class EvType : uint8_t { OrderArrive, CancelArrive, DeliverFill, DeliverUpdate, Timer };
  struct Event {
    uint64_t ts;
    uint64_t seq;
    EvType type;
    uint64_t order_id;
    Fill fill;
    OrderUpdate update;
    bool operator>(const Event& o) const { return ts != o.ts ? ts > o.ts : seq > o.seq; }
  };

  void reset();
  void begin_message(uint64_t ts);
  void end_message(bool symbol_msg, const book::Bbo& before);
  void process_until(uint64_t ts);
  void handle(const Event& e);
  void schedule(Event e);
  void apply_fills();
  void record_sample();
  void update_drawdown();
  bool active() const;
  void set_market_state(bool open);
  BacktestResult finish(double wall_seconds);
  bool is_target(uint16_t locate) const { return locate_ >= 0 && locate == static_cast<uint16_t>(locate_); }

  BacktestConfig cfg_;
  Strategy& strategy_;
  book::BookManager books_;
  SimExchange exchange_;
  RiskManager risk_;
  std::priority_queue<Event, std::vector<Event>, std::greater<Event>> events_;
  std::vector<Fill> pending_fills_;

  int locate_{-1};
  uint64_t now_{0};
  uint64_t event_seq_{0};
  uint64_t next_order_id_{1};
  uint64_t next_sample_ts_{0};
  bool started_{false};
  bool saw_system_events_{false};
  bool market_open_{false};
  bool timer_armed_{false};
  RejectReason last_reject_{RejectReason::None};

  // accounting
  int64_t position_{0};
  double cash_{0};
  double fees_{0};
  double peak_pnl_{0};
  double max_dd_{0};
  double last_mid_{0};

  BacktestResult result_;
};

}  // namespace lle::bt
