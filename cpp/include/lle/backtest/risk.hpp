#pragma once

#include <cstdint>
#include <deque>

#include "lle/backtest/types.hpp"

namespace lle::bt {

struct RiskLimits {
  uint32_t max_order_qty{2'000};
  double max_order_notional{250'000.0};  // dollars
  int64_t max_position{5'000};           // shares, absolute, worst case incl. open orders
  uint32_t max_orders_per_sec{500};
  uint32_t max_open_orders{20};
  double price_band_bps{500.0};          // max distance from mid
  double max_loss{25'000.0};             // kill switch on mark-to-market drawdown from start
};

struct RiskInputs {
  book::Bbo bbo;
  int64_t position{0};
  uint64_t open_buy_qty{0};
  uint64_t open_sell_qty{0};
  uint32_t open_orders{0};
};

// Pre-trade risk checks plus a P&L kill switch. Once tripped, the kill switch
// rejects every new order until reset().
class RiskManager {
 public:
  explicit RiskManager(RiskLimits limits = {}) : limits_(limits) {}

  RejectReason check_new(Side side, Price price, uint32_t qty, uint64_t now_ns, const RiskInputs& in);

  // Records an accepted order for rate limiting.
  void on_order_sent(uint64_t now_ns);

  // Returns true if this update tripped the kill switch.
  bool on_pnl(double pnl);

  bool killed() const noexcept { return killed_; }
  void reset() {
    killed_ = false;
    sends_.clear();
  }

  const RiskLimits& limits() const noexcept { return limits_; }
  RiskLimits& limits() noexcept { return limits_; }

 private:
  RiskLimits limits_;
  std::deque<uint64_t> sends_;  // send timestamps within the last second
  bool killed_{false};
};

}  // namespace lle::bt
