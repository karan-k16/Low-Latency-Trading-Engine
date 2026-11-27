#include "lle/backtest/risk.hpp"

#include <cmath>

namespace lle::bt {

namespace {
constexpr uint64_t kSecond = 1'000'000'000ull;
}

RejectReason RiskManager::check_new(Side side, Price price, uint32_t qty, uint64_t now_ns, const RiskInputs& in) {
  if (killed_) return RejectReason::KillSwitch;
  if (qty == 0 || qty > limits_.max_order_qty) return RejectReason::MaxOrderQty;
  const double px = static_cast<double>(price) / itch::kPriceScale;
  if (px * qty > limits_.max_order_notional) return RejectReason::MaxNotional;
  if (in.open_orders >= limits_.max_open_orders) return RejectReason::MaxOpenOrders;

  // Worst case: every open order on this side fills along with this one.
  if (side == Side::Buy) {
    if (in.position + static_cast<int64_t>(in.open_buy_qty + qty) > limits_.max_position)
      return RejectReason::MaxPosition;
  } else {
    if (in.position - static_cast<int64_t>(in.open_sell_qty + qty) < -limits_.max_position)
      return RejectReason::MaxPosition;
  }

  if (!in.bbo.has_bid() && !in.bbo.has_ask()) return RejectReason::NoMarket;
  double ref;
  if (in.bbo.two_sided())
    ref = in.bbo.mid();
  else
    ref = static_cast<double>(in.bbo.has_bid() ? in.bbo.bid_price : in.bbo.ask_price);
  if (ref > 0) {
    const double dist_bps = std::fabs(static_cast<double>(price) - ref) / ref * 1e4;
    if (dist_bps > limits_.price_band_bps) return RejectReason::PriceBand;
  }

  while (!sends_.empty() && sends_.front() + kSecond <= now_ns) sends_.pop_front();
  if (sends_.size() >= limits_.max_orders_per_sec) return RejectReason::OrderRate;
  return RejectReason::None;
}

void RiskManager::on_order_sent(uint64_t now_ns) { sends_.push_back(now_ns); }

bool RiskManager::on_pnl(double pnl) {
  if (!killed_ && pnl <= -limits_.max_loss) {
    killed_ = true;
    return true;
  }
  return false;
}

}  // namespace lle::bt
