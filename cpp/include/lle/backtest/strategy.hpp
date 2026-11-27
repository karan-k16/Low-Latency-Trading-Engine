#pragma once

#include <cstdint>
#include <vector>

#include "lle/backtest/risk.hpp"
#include "lle/backtest/types.hpp"
#include "lle/book/order_book.hpp"

namespace lle::bt {

// What a strategy can see and do. Implemented by the Backtester.
class StrategyContext {
 public:
  virtual ~StrategyContext() = default;

  virtual uint64_t now() const = 0;
  virtual const book::OrderBook& book() const = 0;
  virtual book::Bbo bbo() const = 0;

  // Returns the new order id, or 0 if pre-trade risk rejected it (see last_reject()).
  virtual uint64_t send_order(Side side, Price price, uint32_t qty) = 0;
  virtual bool cancel_order(uint64_t id) = 0;
  virtual void cancel_all() = 0;

  virtual int64_t position() const = 0;
  virtual double pnl() const = 0;  // mark-to-market, net of fees, dollars
  virtual std::vector<SimOrder> open_orders() const = 0;
  virtual RejectReason last_reject() const = 0;
  virtual bool killed() const = 0;
};

// Event-driven strategy interface. All callbacks run on the backtest thread
// with simulated time already advanced to the event.
class Strategy {
 public:
  virtual ~Strategy() = default;
  virtual void on_start(StrategyContext&) {}
  virtual void on_book_update(StrategyContext&, const book::Bbo&) {}
  virtual void on_trade(StrategyContext&, Side /*resting_side*/, Price, uint32_t /*qty*/) {}
  virtual void on_fill(StrategyContext&, const Fill&) {}
  virtual void on_order_update(StrategyContext&, const OrderUpdate&) {}
  virtual void on_timer(StrategyContext&, uint64_t /*ts*/) {}
  virtual void on_end(StrategyContext&) {}
};

}  // namespace lle::bt
