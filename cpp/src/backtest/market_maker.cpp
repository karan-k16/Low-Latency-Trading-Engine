#include "lle/backtest/market_maker.hpp"

#include <algorithm>
#include <cmath>

namespace lle::bt {

void InventoryMarketMaker::on_book_update(StrategyContext& ctx, const book::Bbo& bbo) {
  if (bbo.two_sided()) {
    const double mid = bbo.mid();
    if (last_mid_ > 0) {
      const double alpha = 1.0 - std::exp2(-1.0 / std::max(p_.vol_halflife_updates, 1.0));
      const double d = mid - last_mid_;
      ewma_var_ = (1.0 - alpha) * ewma_var_ + alpha * d * d;
    }
    last_mid_ = mid;
  }
  requote(ctx);
}

void InventoryMarketMaker::on_fill(StrategyContext& ctx, const Fill& f) {
  if (f.leaves == 0) {
    if (f.order_id == bid_.id) bid_ = {};
    if (f.order_id == ask_.id) ask_ = {};
  }
  requote(ctx);
}

void InventoryMarketMaker::on_order_update(StrategyContext& ctx, const OrderUpdate& u) {
  if (u.status == OrderStatus::Cancelled || u.status == OrderStatus::Rejected || u.status == OrderStatus::Filled) {
    if (u.order_id == bid_.id) bid_ = {};
    if (u.order_id == ask_.id) ask_ = {};
    requote(ctx);
  }
}

void InventoryMarketMaker::on_timer(StrategyContext& ctx, uint64_t) { requote(ctx); }

void InventoryMarketMaker::on_end(StrategyContext& ctx) {
  ctx.cancel_all();
  bid_ = {};
  ask_ = {};
}

void InventoryMarketMaker::requote(StrategyContext& ctx) {
  if (ctx.killed()) return;
  const book::Bbo bbo = ctx.bbo();
  if (!bbo.two_sided() || bbo.ask_price <= bbo.bid_price) return;

  const bool have_quotes = bid_.id && ask_.id;
  if (have_quotes && p_.min_requote_ns && ctx.now() - last_requote_ts_ < p_.min_requote_ns) return;

  const double tick = static_cast<double>(p_.tick);
  const int64_t pos = ctx.position();
  const double inventory_units = static_cast<double>(pos) / static_cast<double>(std::max<uint32_t>(p_.quote_size, 1));
  const double reservation = bbo.mid() - p_.skew_ticks * inventory_units * tick;
  const double half = (p_.half_spread_ticks + p_.vol_spread_mult * std::sqrt(ewma_var_) / tick) * tick;

  auto bid_t = static_cast<int64_t>(std::floor((reservation - half) / tick) * tick);
  auto ask_t = static_cast<int64_t>(std::ceil((reservation + half) / tick) * tick);
  if (!p_.improve) {
    bid_t = std::min<int64_t>(bid_t, bbo.bid_price);
    ask_t = std::max<int64_t>(ask_t, bbo.ask_price);
  }
  // Stay passive.
  bid_t = std::min<int64_t>(bid_t, static_cast<int64_t>(bbo.ask_price) - p_.tick);
  ask_t = std::max<int64_t>(ask_t, static_cast<int64_t>(bbo.bid_price) + p_.tick);

  const bool want_bid = pos < p_.max_inventory && bid_t > 0;
  const bool want_ask = pos > -p_.max_inventory;
  work_side(ctx, bid_, Side::Buy, want_bid ? static_cast<Price>(bid_t) : 0);
  work_side(ctx, ask_, Side::Sell, want_ask ? static_cast<Price>(ask_t) : 0);
  last_requote_ts_ = ctx.now();
}

void InventoryMarketMaker::work_side(StrategyContext& ctx, Quote& q, Side side, Price target) {
  if (q.id) {
    if (q.price == target) return;
    ctx.cancel_order(q.id);
    q = {};
  }
  if (target == 0 || ctx.now() < throttled_until_) return;
  const uint64_t id = ctx.send_order(side, target, p_.quote_size);
  if (id) {
    q = {id, target};
    ++requotes_;
  } else if (ctx.last_reject() == RejectReason::OrderRate) {
    throttled_until_ = ctx.now() + p_.rate_limit_backoff_ns;
  }
}

}  // namespace lle::bt
