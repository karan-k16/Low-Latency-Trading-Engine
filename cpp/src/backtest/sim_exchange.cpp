#include "lle/backtest/sim_exchange.hpp"

#include <algorithm>

namespace lle::bt {

SimOrder& SimExchange::submit(const SimOrder& o) {
  orders_.push_back(o);
  orders_.back().status = OrderStatus::PendingNew;
  orders_.back().leaves = o.qty;
  return orders_.back();
}

SimOrder* SimExchange::find_mut(uint64_t id) {
  for (auto& o : orders_)
    if (o.id == id) return &o;
  return nullptr;
}

const SimOrder* SimExchange::find(uint64_t id) const { return const_cast<SimExchange*>(this)->find_mut(id); }

uint64_t SimExchange::open_qty(Side s) const {
  uint64_t q = 0;
  for (const auto& o : orders_)
    if (o.side == s && (o.status == OrderStatus::Live || o.status == OrderStatus::PendingNew)) q += o.leaves;
  return q;
}

void SimExchange::compact() {
  orders_.erase(std::remove_if(orders_.begin(), orders_.end(),
                               [](const SimOrder& o) {
                                 return o.status == OrderStatus::Filled || o.status == OrderStatus::Cancelled ||
                                        o.status == OrderStatus::Rejected;
                               }),
                orders_.end());
}

void SimExchange::fill(SimOrder& o, Price px, uint32_t qty, bool maker, uint64_t ts, std::vector<Fill>& fills) {
  o.leaves -= qty;
  Fill f;
  f.order_id = o.id;
  f.ts = ts;
  f.side = o.side;
  f.price = px;
  f.qty = qty;
  f.leaves = o.leaves;
  f.maker = maker;
  f.fee = maker ? -fees_.maker_rebate_per_share * qty : fees_.taker_fee_per_share * qty;
  fills.push_back(f);
  if (o.leaves == 0) o.status = OrderStatus::Filled;

  // Our own later orders at the same level were queued behind this one.
  if (maker) {
    for (auto& other : orders_) {
      if (&other != &o && other.status == OrderStatus::Live && other.side == o.side && other.price == o.price &&
          other.join_seq >= o.join_seq)
        other.queue_ahead -= std::min<uint64_t>(other.queue_ahead, qty);
    }
  }
}

void SimExchange::on_arrival(uint64_t id, uint64_t ts, std::vector<Fill>& fills) {
  SimOrder* o = find_mut(id);
  if (!o || o->status != OrderStatus::PendingNew) return;
  o->arrive_ts = ts;
  o->status = OrderStatus::Live;

  // Aggressive part: walk the opposite side while it is marketable.
  const book::OrderBook& b = books_.book(locate_);
  const Side opp = book::opposite(o->side);
  std::vector<std::pair<Price, uint64_t>> takes;
  b.for_each_level(opp, [&](const book::Level& l) {
    const bool marketable = o->side == Side::Buy ? l.price <= o->price : l.price >= o->price;
    if (!marketable) return false;
    takes.emplace_back(l.price, l.qty);
    return true;
  });
  for (const auto& [px, avail] : takes) {
    if (o->leaves == 0) break;
    const uint32_t q = static_cast<uint32_t>(std::min<uint64_t>(o->leaves, avail));
    fill(*o, px, q, /*maker=*/false, ts, fills);
  }
  if (o->leaves == 0) return;

  // Passive remainder joins the back of the queue (behind our own earlier orders too).
  o->queue_ahead = b.qty_at(o->side, o->price);
  for (const auto& other : orders_)
    if (&other != o && other.status == OrderStatus::Live && other.side == o->side && other.price == o->price)
      o->queue_ahead += other.leaves;
  o->join_seq = books_.last_seq() + 1;
}

OrderStatus SimExchange::on_cancel_arrival(uint64_t id) {
  SimOrder* o = find_mut(id);
  if (!o) return OrderStatus::Rejected;
  if (o->status == OrderStatus::Live || o->status == OrderStatus::PendingNew) {
    o->status = OrderStatus::Cancelled;
    return OrderStatus::Cancelled;
  }
  return o->status;
}

bool SimExchange::mark_cancel_requested(uint64_t id) {
  SimOrder* o = find_mut(id);
  if (!o || (o->status != OrderStatus::Live && o->status != OrderStatus::PendingNew) || o->cancel_requested)
    return false;
  o->cancel_requested = true;
  return true;
}

void SimExchange::on_market_execution(Side resting_side, Price price, uint32_t qty, uint64_t order_seq, uint64_t ts,
                                      std::vector<Fill>& fills) {
  uint64_t avail = qty;  // aggressor quantity that could have reached us instead
  for (auto& o : orders_) {
    if (o.status != OrderStatus::Live || o.side != resting_side) continue;
    if (book::better(resting_side, o.price, price)) {
      // We were quoting a better price than where the trade printed: the aggressor would have hit us first.
      const uint32_t f = static_cast<uint32_t>(std::min<uint64_t>(o.leaves, avail));
      if (f) fill(o, o.price, f, true, ts, fills);
      avail -= f;
    } else if (o.price == price) {
      if (order_seq < o.join_seq) {
        o.queue_ahead -= std::min<uint64_t>(o.queue_ahead, qty);
      } else {
        // An order behind us traded, so everything ahead of us (and we) must have traded first.
        o.queue_ahead = 0;
        const uint32_t f = static_cast<uint32_t>(std::min<uint64_t>(o.leaves, avail));
        if (f) fill(o, o.price, f, true, ts, fills);
        avail -= f;
      }
    }
  }
}

void SimExchange::on_market_removal(Side side, Price price, uint32_t qty, uint64_t order_seq) {
  for (auto& o : orders_) {
    if (o.status != OrderStatus::Live || o.side != side || o.price != price) continue;
    if (order_seq < o.join_seq) o.queue_ahead -= std::min<uint64_t>(o.queue_ahead, qty);
  }
}

void SimExchange::on_market_add(Side side, Price price, uint32_t qty, uint64_t ts, std::vector<Fill>& fills) {
  // A new order on the opposite side priced through our resting quote would have matched us.
  const Side ours = book::opposite(side);
  uint64_t avail = qty;
  for (auto& o : orders_) {
    if (avail == 0) break;
    if (o.status != OrderStatus::Live || o.side != ours) continue;
    const bool crosses = ours == Side::Buy ? price <= o.price : price >= o.price;
    if (!crosses) continue;
    const uint32_t f = static_cast<uint32_t>(std::min<uint64_t>(o.leaves, avail));
    fill(o, o.price, f, true, ts, fills);
    avail -= f;
  }
}

void SimExchange::on_hidden_trade(Side resting_side, Price price, uint32_t qty, uint64_t ts,
                                  std::vector<Fill>& fills) {
  uint64_t avail = qty;
  for (auto& o : orders_) {
    if (avail == 0) break;
    if (o.status != OrderStatus::Live || o.side != resting_side) continue;
    // Displayed orders outrank hidden ones at the same price; a better price always does.
    const bool ahead = book::better(resting_side, o.price, price) || (o.price == price && o.queue_ahead == 0);
    if (!ahead) continue;
    const uint32_t f = static_cast<uint32_t>(std::min<uint64_t>(o.leaves, avail));
    fill(o, o.price, f, true, ts, fills);
    avail -= f;
  }
}

}  // namespace lle::bt
