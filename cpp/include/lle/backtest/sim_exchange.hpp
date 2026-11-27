#pragma once

#include <cstdint>
#include <vector>

#include "lle/backtest/types.hpp"
#include "lle/book/book_manager.hpp"

namespace lle::bt {

// Queue-aware matching simulator for our own orders against a replayed book.
//
// Our orders never enter the real book; instead each resting order remembers
// how many displayed shares were ahead of it when it arrived (queue_ahead) and
// the book sequence at that moment (join_seq). Real orders with a smaller
// sequence were ahead of us in time priority:
//   - executions/cancels of orders ahead of us shrink queue_ahead;
//   - an execution of an order *behind* us at our price, or any execution at a
//     worse price than ours, means the aggressor would have hit us first, so
//     we fill (up to the executed quantity);
//   - a new opposite-side order priced through our resting price would have
//     traded with us, so we fill against it;
//   - an incoming order of ours that crosses the touch takes visible liquidity
//     level by level (taker), and any remainder rests at the back of the queue.
class SimExchange {
 public:
  SimExchange(const book::BookManager& books, FeeModel fees) : books_(books), fees_(fees) {}

  void set_locate(uint16_t locate) noexcept { locate_ = locate; }
  uint16_t locate() const noexcept { return locate_; }

  // Registers an order sent by the strategy (status PendingNew until it arrives).
  SimOrder& submit(const SimOrder& o);

  // The order reaches the exchange: match aggressively, then rest the remainder.
  void on_arrival(uint64_t id, uint64_t ts, std::vector<Fill>& fills);

  // Returns the final status: Cancelled on success, otherwise the order's
  // current status (Filled = too late, Rejected = unknown).
  OrderStatus on_cancel_arrival(uint64_t id);

  // Flags an order as having a cancel in flight; false if unknown or already done.
  bool mark_cancel_requested(uint64_t id);

  // ---- market events for our instrument (call before the book applies them) ----
  void on_market_execution(Side resting_side, Price price, uint32_t qty, uint64_t order_seq, uint64_t ts,
                           std::vector<Fill>& fills);
  void on_market_removal(Side side, Price price, uint32_t qty, uint64_t order_seq);
  void on_market_add(Side side, Price price, uint32_t qty, uint64_t ts, std::vector<Fill>& fills);
  void on_hidden_trade(Side resting_side, Price price, uint32_t qty, uint64_t ts, std::vector<Fill>& fills);

  // Live or pending orders, in submission order.
  const std::vector<SimOrder>& orders() const noexcept { return orders_; }
  const SimOrder* find(uint64_t id) const;
  uint64_t open_qty(Side s) const;

  // Drops orders in a terminal state.
  void compact();

 private:
  SimOrder* find_mut(uint64_t id);
  void fill(SimOrder& o, Price px, uint32_t qty, bool maker, uint64_t ts, std::vector<Fill>& fills);

  const book::BookManager& books_;
  FeeModel fees_;
  uint16_t locate_{0};
  std::vector<SimOrder> orders_;
};

}  // namespace lle::bt
