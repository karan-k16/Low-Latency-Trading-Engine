#include "lle/backtest/backtester.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>

#include "lle/itch/file_source.hpp"
#include "lle/itch/parser.hpp"

namespace lle::bt {

using book::side_from_itch;

Backtester::Backtester(BacktestConfig cfg, Strategy& strategy)
    : cfg_(std::move(cfg)), strategy_(strategy), books_(cfg_.book), exchange_(books_, cfg_.fees), risk_(cfg_.risk) {
  if (cfg_.locate >= 0) {
    locate_ = cfg_.locate;
    exchange_.set_locate(static_cast<uint16_t>(locate_));
  }
}

BacktestResult Backtester::run_file(const std::string& path) {
  MappedFile f(path);
  return run_stream(f.data(), f.size());
}

BacktestResult Backtester::run_stream(const uint8_t* data, std::size_t len) {
  if (started_) throw std::logic_error("Backtester instances are single-use; create a new one per run");
  started_ = true;
  const auto t0 = std::chrono::steady_clock::now();
  strategy_.on_start(*this);

  itch::ParseStats ps;
  itch::parse_stream(data, len, *this, &ps);
  result_.messages = ps.messages;

  // Drain in-flight events (acks, fills) without generating new timer callbacks.
  timer_armed_ = false;
  strategy_.on_end(*this);
  process_until(std::numeric_limits<uint64_t>::max());
  apply_fills();
  record_sample();

  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  return finish(wall);
}

// ---------------- strategy context ----------------

uint64_t Backtester::send_order(Side side, Price price, uint32_t qty) {
  if (locate_ < 0) {
    last_reject_ = RejectReason::NoMarket;
    ++result_.rejects[static_cast<std::size_t>(last_reject_)];
    return 0;
  }
  RiskInputs in;
  in.bbo = bbo();
  in.position = position_;
  in.open_buy_qty = exchange_.open_qty(Side::Buy);
  in.open_sell_qty = exchange_.open_qty(Side::Sell);
  for (const auto& o : exchange_.orders())
    if (o.status == OrderStatus::Live || o.status == OrderStatus::PendingNew) ++in.open_orders;

  const RejectReason r = risk_.check_new(side, price, qty, now_, in);
  last_reject_ = r;
  if (r != RejectReason::None) {
    ++result_.rejects[static_cast<std::size_t>(r)];
    return 0;
  }
  risk_.on_order_sent(now_);

  SimOrder o;
  o.id = next_order_id_++;
  o.side = side;
  o.price = price;
  o.qty = qty;
  o.sent_ts = now_;
  exchange_.submit(o);
  ++result_.orders_sent;

  Event e{};
  e.ts = now_ + cfg_.latency.md_latency_ns + cfg_.latency.order_latency_ns;
  e.type = EvType::OrderArrive;
  e.order_id = o.id;
  schedule(e);
  return o.id;
}

bool Backtester::cancel_order(uint64_t id) {
  if (!exchange_.mark_cancel_requested(id)) return false;
  ++result_.cancels_sent;
  Event e{};
  e.ts = now_ + cfg_.latency.md_latency_ns + cfg_.latency.order_latency_ns;
  e.type = EvType::CancelArrive;
  e.order_id = id;
  schedule(e);
  return true;
}

void Backtester::cancel_all() {
  std::vector<uint64_t> ids;
  for (const auto& o : exchange_.orders())
    if ((o.status == OrderStatus::Live || o.status == OrderStatus::PendingNew) && !o.cancel_requested)
      ids.push_back(o.id);
  for (uint64_t id : ids) cancel_order(id);
}

double Backtester::pnl() const { return cash_ + static_cast<double>(position_) * last_mid_ - fees_; }

std::vector<SimOrder> Backtester::open_orders() const {
  std::vector<SimOrder> out;
  for (const auto& o : exchange_.orders())
    if (o.status == OrderStatus::Live || o.status == OrderStatus::PendingNew) out.push_back(o);
  return out;
}

// ---------------- event machinery ----------------

void Backtester::schedule(Event e) {
  e.seq = event_seq_++;
  events_.push(e);
}

void Backtester::process_until(uint64_t ts) {
  while (!events_.empty() && events_.top().ts <= ts) {
    const Event e = events_.top();
    events_.pop();
    now_ = std::max(now_, e.ts);
    handle(e);
  }
}

void Backtester::handle(const Event& e) {
  switch (e.type) {
    case EvType::OrderArrive: {
      exchange_.on_arrival(e.order_id, now_, pending_fills_);
      if (const SimOrder* o = exchange_.find(e.order_id); o && o->status == OrderStatus::Live) {
        Event ack{};
        ack.ts = now_ + cfg_.latency.ack_latency_ns;
        ack.type = EvType::DeliverUpdate;
        ack.update = OrderUpdate{o->id, now_, OrderStatus::Live, RejectReason::None, o->leaves};
        schedule(ack);
      }
      apply_fills();
      break;
    }
    case EvType::CancelArrive: {
      const OrderStatus st = exchange_.on_cancel_arrival(e.order_id);
      Event ack{};
      ack.ts = now_ + cfg_.latency.ack_latency_ns;
      ack.type = EvType::DeliverUpdate;
      ack.update.order_id = e.order_id;
      ack.update.ts = now_;
      ack.update.status = st;
      if (st == OrderStatus::Filled) {
        ack.update.reason = RejectReason::TooLateToCancel;
        ++result_.rejects[static_cast<std::size_t>(RejectReason::TooLateToCancel)];
      } else if (st == OrderStatus::Rejected) {
        ack.update.reason = RejectReason::UnknownOrder;
      }
      schedule(ack);
      break;
    }
    case EvType::DeliverFill:
      strategy_.on_fill(*this, e.fill);
      break;
    case EvType::DeliverUpdate:
      strategy_.on_order_update(*this, e.update);
      break;
    case EvType::Timer:
      if (!timer_armed_) break;
      if (active()) strategy_.on_timer(*this, now_);
      {
        Event t{};
        t.ts = now_ + cfg_.timer_interval_ns;
        t.type = EvType::Timer;
        schedule(t);
      }
      break;
  }
  if (exchange_.orders().size() > 256) exchange_.compact();
}

void Backtester::apply_fills() {
  if (pending_fills_.empty()) return;
  for (Fill& f : pending_fills_) {
    const double px = static_cast<double>(f.price) / itch::kPriceScale;
    if (f.side == Side::Buy) {
      position_ += f.qty;
      cash_ -= px * f.qty;
    } else {
      position_ -= f.qty;
      cash_ += px * f.qty;
    }
    fees_ += f.fee;
    result_.volume += f.qty;
    ++(f.maker ? result_.maker_fills : result_.taker_fills);
    f.position_after = position_;
    result_.fills.push_back(f);

    Event e{};
    e.ts = f.ts + cfg_.latency.ack_latency_ns;
    e.type = EvType::DeliverFill;
    e.fill = f;
    schedule(e);
  }
  pending_fills_.clear();
  update_drawdown();
}

void Backtester::update_drawdown() {
  const double p = pnl();
  peak_pnl_ = std::max(peak_pnl_, p);
  max_dd_ = std::max(max_dd_, peak_pnl_ - p);
  if (risk_.on_pnl(p)) cancel_all();
}

void Backtester::record_sample() {
  if (locate_ < 0) return;
  result_.samples.push_back(Sample{now_, last_mid_, position_, pnl()});
}

bool Backtester::active() const {
  if (locate_ < 0) return false;
  if (now_ < cfg_.start_ts || now_ >= cfg_.end_ts) return false;
  if (cfg_.wait_for_market_open && saw_system_events_ && !market_open_) return false;
  return true;
}

void Backtester::begin_message(uint64_t ts) {
  process_until(ts);
  now_ = std::max(now_, ts);
}

void Backtester::end_message(bool symbol_msg, const book::Bbo& before) {
  if (!symbol_msg) return;
  ++result_.symbol_messages;
  apply_fills();
  const book::Bbo after = bbo();
  if (after.two_sided()) last_mid_ = after.mid() / itch::kPriceScale;

  if (!active()) return;
  if (!timer_armed_ && cfg_.timer_interval_ns > 0) {
    timer_armed_ = true;
    Event t{};
    t.ts = now_ + cfg_.timer_interval_ns;
    t.type = EvType::Timer;
    schedule(t);
  }
  if (after.bid_price != before.bid_price || after.ask_price != before.ask_price ||
      after.bid_qty != before.bid_qty || after.ask_qty != before.ask_qty)
    strategy_.on_book_update(*this, after);
  apply_fills();

  if (now_ >= next_sample_ts_) {
    update_drawdown();
    record_sample();
    next_sample_ts_ = now_ + cfg_.sample_interval_ns;
  }
}

// ---------------- ITCH handlers ----------------

void Backtester::on(const itch::SystemEvent& m) {
  begin_message(m.timestamp);
  saw_system_events_ = true;
  if (m.event_code == 'Q') {
    market_open_ = true;
  } else if (m.event_code == 'M') {
    market_open_ = false;
    timer_armed_ = false;
    cancel_all();
  }
}

void Backtester::on(const itch::StockDirectory& m) {
  begin_message(m.timestamp);
  books_.on(m);
  if (locate_ < 0 && !cfg_.symbol.empty() && itch::symbol_view(m.stock) == cfg_.symbol) {
    locate_ = m.stock_locate;
    exchange_.set_locate(m.stock_locate);
  }
}

void Backtester::on(const itch::AddOrder& m) {
  begin_message(m.timestamp);
  const bool tgt = is_target(m.stock_locate);
  book::Bbo before;
  if (tgt) {
    before = bbo();
    exchange_.on_market_add(side_from_itch(m.side), m.price, m.shares, now_, pending_fills_);
  }
  books_.on(m);
  end_message(tgt, before);
}

void Backtester::on(const itch::OrderExecuted& m) {
  begin_message(m.timestamp);
  bool tgt = false;
  book::Bbo before;
  Side side{};
  Price px = 0;
  if (is_target(m.stock_locate)) {
    if (const book::Order* o = books_.find(m.order_ref)) {
      tgt = true;
      before = bbo();
      side = o->side;
      px = o->price;
      exchange_.on_market_execution(o->side, o->price, m.executed_shares, o->seq, now_, pending_fills_);
    }
  }
  books_.on(m);
  if (tgt && active()) strategy_.on_trade(*this, side, px, m.executed_shares);
  end_message(tgt, before);
}

void Backtester::on(const itch::OrderExecutedWithPrice& m) {
  begin_message(m.timestamp);
  bool tgt = false;
  book::Bbo before;
  Side side{};
  if (is_target(m.stock_locate)) {
    if (const book::Order* o = books_.find(m.order_ref)) {
      tgt = true;
      before = bbo();
      side = o->side;
      exchange_.on_market_execution(o->side, o->price, m.executed_shares, o->seq, now_, pending_fills_);
    }
  }
  books_.on(m);
  if (tgt && active() && m.printable == 'Y') strategy_.on_trade(*this, side, m.execution_price, m.executed_shares);
  end_message(tgt, before);
}

void Backtester::on(const itch::OrderCancel& m) {
  begin_message(m.timestamp);
  bool tgt = false;
  book::Bbo before;
  if (is_target(m.stock_locate)) {
    if (const book::Order* o = books_.find(m.order_ref)) {
      tgt = true;
      before = bbo();
      exchange_.on_market_removal(o->side, o->price, std::min(m.cancelled_shares, o->qty), o->seq);
    }
  }
  books_.on(m);
  end_message(tgt, before);
}

void Backtester::on(const itch::OrderDelete& m) {
  begin_message(m.timestamp);
  bool tgt = false;
  book::Bbo before;
  if (is_target(m.stock_locate)) {
    if (const book::Order* o = books_.find(m.order_ref)) {
      tgt = true;
      before = bbo();
      exchange_.on_market_removal(o->side, o->price, o->qty, o->seq);
    }
  }
  books_.on(m);
  end_message(tgt, before);
}

void Backtester::on(const itch::OrderReplace& m) {
  begin_message(m.timestamp);
  bool tgt = false;
  book::Bbo before;
  Side side{};
  if (is_target(m.stock_locate)) {
    if (const book::Order* o = books_.find(m.original_order_ref)) {
      tgt = true;
      before = bbo();
      side = o->side;
      exchange_.on_market_removal(o->side, o->price, o->qty, o->seq);
    }
  }
  books_.on(m);
  if (tgt) exchange_.on_market_add(side, m.price, m.shares, now_, pending_fills_);
  end_message(tgt, before);
}

void Backtester::on(const itch::Trade& m) {
  begin_message(m.timestamp);
  const bool tgt = is_target(m.stock_locate);
  book::Bbo before;
  if (tgt) {
    before = bbo();
    exchange_.on_hidden_trade(side_from_itch(m.side), m.price, m.shares, now_, pending_fills_);
    if (active()) strategy_.on_trade(*this, side_from_itch(m.side), m.price, m.shares);
  }
  end_message(tgt, before);
}

// ---------------- results ----------------

BacktestResult Backtester::finish(double wall_seconds) {
  result_.pnl = pnl();
  result_.fees = fees_;
  result_.max_drawdown = max_dd_;
  result_.position = position_;
  result_.wall_seconds = wall_seconds;
  result_.kill_switch = risk_.killed();
  result_.book_stats = books_.stats();
  return std::move(result_);
}

std::string BacktestResult::summary() const {
  char buf[1024];
  int n = std::snprintf(
      buf, sizeof(buf),
      "pnl=$%.2f fees=$%.2f max_dd=$%.2f position=%lld volume=%llu fills=%llu (maker %llu / taker %llu) "
      "orders=%llu cancels=%llu kill_switch=%s\n"
      "messages=%llu symbol_messages=%llu wall=%.3fs (%.2fM msgs/s)",
      pnl, fees, max_drawdown, static_cast<long long>(position), static_cast<unsigned long long>(volume),
      static_cast<unsigned long long>(fills.size()), static_cast<unsigned long long>(maker_fills),
      static_cast<unsigned long long>(taker_fills), static_cast<unsigned long long>(orders_sent),
      static_cast<unsigned long long>(cancels_sent), kill_switch ? "TRIPPED" : "ok",
      static_cast<unsigned long long>(messages), static_cast<unsigned long long>(symbol_messages), wall_seconds,
      wall_seconds > 0 ? static_cast<double>(messages) / wall_seconds / 1e6 : 0.0);
  std::string s(buf, static_cast<std::size_t>(std::max(n, 0)));
  std::string rej;
  for (std::size_t i = 1; i < rejects.size(); ++i) {
    if (!rejects[i]) continue;
    rej += " " + std::string(to_string(static_cast<RejectReason>(i))) + "=" + std::to_string(rejects[i]);
  }
  if (!rej.empty()) s += "\nrejects:" + rej;
  return s;
}

}  // namespace lle::bt
