#pragma once

#include <cstdint>

#include "lle/backtest/strategy.hpp"

namespace lle::bt {

struct MarketMakerParams {
  uint32_t quote_size{100};
  double half_spread_ticks{1.0};   // base half-spread around the reservation price
  double skew_ticks{0.5};          // reservation shift per quote_size of inventory
  double vol_spread_mult{1.0};     // extra half-spread per tick of EWMA mid-price volatility
  double vol_halflife_updates{200};
  int64_t max_inventory{1'000};    // stop quoting the side that would grow |position| past this
  uint32_t tick{100};              // $0.01
  uint64_t min_requote_ns{0};      // throttle price changes
  uint64_t rate_limit_backoff_ns{10'000'000};  // pause sending after an order-rate reject
  bool improve{false};             // allow quoting inside the current spread
};

// Inventory-skewed market maker in the spirit of Avellaneda-Stoikov: quotes
// symmetrically around a reservation price r = mid - skew * inventory, with a
// half-spread that widens with short-horizon volatility. Keeps at most one
// working order per side and cancel/replaces when its target price moves.
class InventoryMarketMaker : public Strategy {
 public:
  explicit InventoryMarketMaker(MarketMakerParams p = {}) : p_(p) {}

  void on_book_update(StrategyContext& ctx, const book::Bbo& bbo) override;
  void on_fill(StrategyContext& ctx, const Fill& f) override;
  void on_order_update(StrategyContext& ctx, const OrderUpdate& u) override;
  void on_timer(StrategyContext& ctx, uint64_t ts) override;
  void on_end(StrategyContext& ctx) override;

  const MarketMakerParams& params() const noexcept { return p_; }
  uint64_t requotes() const noexcept { return requotes_; }

 private:
  struct Quote {
    uint64_t id{0};
    Price price{0};
  };

  void requote(StrategyContext& ctx);
  void work_side(StrategyContext& ctx, Quote& q, Side side, Price target);

  MarketMakerParams p_;
  Quote bid_, ask_;
  double last_mid_{0};
  double ewma_var_{0};
  uint64_t last_requote_ts_{0};
  uint64_t throttled_until_{0};
  uint64_t requotes_{0};
};

}  // namespace lle::bt
