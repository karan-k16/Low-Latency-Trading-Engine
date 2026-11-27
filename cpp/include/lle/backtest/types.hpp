#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "lle/book/order_book.hpp"

namespace lle::bt {

using book::Side;
using Price = itch::Price;

enum class OrderStatus : uint8_t { PendingNew, Live, Filled, Cancelled, Rejected };

enum class RejectReason : uint8_t {
  None,
  MaxOrderQty,
  MaxNotional,
  MaxPosition,
  OrderRate,
  PriceBand,
  MaxOpenOrders,
  KillSwitch,
  NoMarket,
  TooLateToCancel,
  UnknownOrder,
  Count
};

inline const char* to_string(RejectReason r) {
  switch (r) {
    case RejectReason::None: return "none";
    case RejectReason::MaxOrderQty: return "max_order_qty";
    case RejectReason::MaxNotional: return "max_notional";
    case RejectReason::MaxPosition: return "max_position";
    case RejectReason::OrderRate: return "order_rate";
    case RejectReason::PriceBand: return "price_band";
    case RejectReason::MaxOpenOrders: return "max_open_orders";
    case RejectReason::KillSwitch: return "kill_switch";
    case RejectReason::NoMarket: return "no_market";
    case RejectReason::TooLateToCancel: return "too_late_to_cancel";
    case RejectReason::UnknownOrder: return "unknown_order";
    default: return "?";
  }
}

inline const char* to_string(OrderStatus s) {
  switch (s) {
    case OrderStatus::PendingNew: return "pending_new";
    case OrderStatus::Live: return "live";
    case OrderStatus::Filled: return "filled";
    case OrderStatus::Cancelled: return "cancelled";
    case OrderStatus::Rejected: return "rejected";
  }
  return "?";
}

// Our simulated order as tracked by the exchange simulator.
struct SimOrder {
  uint64_t id{0};
  Side side{Side::Buy};
  Price price{0};
  uint32_t qty{0};
  uint32_t leaves{0};
  OrderStatus status{OrderStatus::PendingNew};
  bool cancel_requested{false};
  uint64_t sent_ts{0};
  uint64_t arrive_ts{0};
  uint64_t queue_ahead{0};  // displayed shares ahead of us at our price level
  uint64_t join_seq{0};     // book sequence at join: real orders with seq < join_seq are ahead of us
};

struct Fill {
  uint64_t order_id{0};
  uint64_t ts{0};  // exchange time of the fill
  Side side{Side::Buy};
  Price price{0};
  uint32_t qty{0};
  uint32_t leaves{0};
  bool maker{true};
  double fee{0.0};  // dollars; negative = rebate received
  int64_t position_after{0};
};

struct OrderUpdate {
  uint64_t order_id{0};
  uint64_t ts{0};
  OrderStatus status{OrderStatus::Live};
  RejectReason reason{RejectReason::None};
  uint32_t leaves{0};
};

struct LatencyModel {
  uint64_t md_latency_ns{2'000};     // exchange event -> strategy sees it
  uint64_t order_latency_ns{3'000};  // strategy sends -> exchange receives
  uint64_t ack_latency_ns{3'000};    // exchange event -> strategy hears about fill/ack
};

struct FeeModel {
  double maker_rebate_per_share{0.0020};  // dollars
  double taker_fee_per_share{0.0030};
};

struct Sample {
  uint64_t ts{0};
  double mid{0};  // dollars
  int64_t position{0};
  double pnl{0};  // mark-to-market, net of fees
};

using RejectCounts = std::array<uint64_t, static_cast<std::size_t>(RejectReason::Count)>;

}  // namespace lle::bt
