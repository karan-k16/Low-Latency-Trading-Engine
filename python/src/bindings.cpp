// Python bindings: order books, ITCH replay, synthetic data, and the
// event-driven backtester (strategies can be written in C++ or Python).
//
// Prices cross the boundary as float dollars; internally they stay as ITCH
// fixed-point integers (4 implied decimals).

#include <pybind11/numpy.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <chrono>
#include <cmath>
#include <memory>
#include <string>

#include "lle/backtest/backtester.hpp"
#include "lle/backtest/market_maker.hpp"
#include "lle/book/book_manager.hpp"
#include "lle/gen/itch_generator.hpp"
#include "lle/itch/file_source.hpp"
#include "lle/itch/parser.hpp"

namespace py = pybind11;
using namespace lle;

namespace {

double to_dollars(itch::Price p) { return static_cast<double>(p) / itch::kPriceScale; }

itch::Price from_dollars(double d) {
  if (!(d > 0) || d > 400'000.0) throw py::value_error("price must be in (0, 400000] dollars");
  return static_cast<itch::Price>(std::llround(d * itch::kPriceScale));
}

py::list depth_list(const book::OrderBook& b, book::Side s, std::size_t n) {
  py::list out;
  for (const auto& l : b.depth(s, n)) out.append(py::make_tuple(to_dollars(l.price), l.qty, l.count));
  return out;
}

py::dict book_stats_dict(const book::BookStats& s) {
  py::dict d;
  d["adds"] = s.adds;
  d["executions"] = s.executions;
  d["cancels"] = s.cancels;
  d["deletes"] = s.deletes;
  d["replaces"] = s.replaces;
  d["unknown_order"] = s.unknown_order;
  d["duplicate_add"] = s.duplicate_add;
  return d;
}

template <class T>
py::array_t<T> to_array(const std::vector<T>& v) {
  py::array_t<T> a(static_cast<py::ssize_t>(v.size()));
  std::copy(v.begin(), v.end(), a.mutable_data());
  return a;
}

// Owns the BookManager plus the bookkeeping needed for Python-friendly replay.
class PyBookManager {
 public:
  explicit PyBookManager(std::size_t expected_orders) {
    book::BookManagerConfig cfg;
    cfg.expected_orders = expected_orders;
    cfg.order_pool_chunk = std::max<std::size_t>(expected_orders, 1 << 12);
    books_ = std::make_unique<book::BookManager>(cfg);
  }

  py::dict process(const uint8_t* data, std::size_t len) {
    itch::ParseStats ps;
    const auto t0 = std::chrono::steady_clock::now();
    {
      py::gil_scoped_release release;
      itch::parse_stream(data, len, *books_, &ps);
    }
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    py::dict d;
    d["messages"] = ps.messages;
    d["unknown_types"] = ps.unknown;
    d["seconds"] = secs;
    d["msgs_per_sec"] = secs > 0 ? static_cast<double>(ps.messages) / secs : 0.0;
    return d;
  }

  py::dict process_file(const std::string& path, std::size_t limit) {
    MappedFile f(path);
    return process(f.data(), limit ? std::min(limit, f.size()) : f.size());
  }

  py::dict process_bytes(const py::bytes& b) {
    const std::string_view sv = b;  // no copy
    return process(reinterpret_cast<const uint8_t*>(sv.data()), sv.size());
  }

  book::BookManager& get() { return *books_; }

 private:
  std::unique_ptr<book::BookManager> books_;
};

// Steps through a session incrementally so Python can inspect the books
// mid-replay (e.g. snapshot the top of book once a minute).
class PyItchReplay {
 public:
  PyItchReplay(PyBookManager& books, const std::string& path)
      : books_(books.get()), file_(std::make_unique<MappedFile>(path)), data_(file_->data()), size_(file_->size()) {}

  PyItchReplay(PyBookManager& books, const py::bytes& b) : books_(books.get()), owned_(b) {
    const std::string_view sv = owned_;
    data_ = reinterpret_cast<const uint8_t*>(sv.data());
    size_ = sv.size();
  }

  // Applies up to n messages; returns how many were applied.
  uint64_t step(uint64_t n) {
    return advance([&](const uint8_t*, uint64_t done) { return done < n; });
  }

  // Applies every message timestamped before ts_ns (nanoseconds since midnight).
  uint64_t run_until(uint64_t ts_ns) {
    return advance([&](const uint8_t* msg, uint64_t) { return load_be48(msg + 5) < ts_ns; });
  }

  uint64_t run() { return step(~0ull); }

  uint64_t messages() const noexcept { return messages_; }
  uint64_t timestamp() const noexcept { return last_ts_; }
  std::size_t offset() const noexcept { return off_; }
  std::size_t size() const noexcept { return size_; }
  bool done() const noexcept { return off_ + 2 > size_ || off_ + 2 + load_be16(data_ + off_) > size_; }

 private:
  template <class Continue>
  uint64_t advance(Continue&& keep_going) {
    py::gil_scoped_release release;
    uint64_t n = 0;
    while (off_ + 2 <= size_) {
      const std::size_t len = load_be16(data_ + off_);
      if (off_ + 2 + len > size_) break;
      const uint8_t* msg = data_ + off_ + 2;
      if (len >= 11 && !keep_going(msg, n)) break;
      itch::parse_message(msg, len, books_);
      if (len >= 11) last_ts_ = load_be48(msg + 5);
      off_ += 2 + len;
      ++n;
    }
    messages_ += n;
    return n;
  }

  book::BookManager& books_;
  std::unique_ptr<MappedFile> file_;
  py::bytes owned_;
  const uint8_t* data_{nullptr};
  std::size_t size_{0};
  std::size_t off_{0};
  uint64_t messages_{0};
  uint64_t last_ts_{0};
};

class PyStrategy : public bt::Strategy {
 public:
  using bt::Strategy::Strategy;
  void on_start(bt::StrategyContext& ctx) override { PYBIND11_OVERRIDE(void, bt::Strategy, on_start, ctx); }
  void on_book_update(bt::StrategyContext& ctx, const book::Bbo& bbo) override {
    PYBIND11_OVERRIDE(void, bt::Strategy, on_book_update, ctx, bbo);
  }
  void on_trade(bt::StrategyContext& ctx, book::Side side, itch::Price price, uint32_t qty) override {
    // Overridden by hand so Python receives the price in dollars.
    py::gil_scoped_acquire gil;
    py::function f = py::get_override(static_cast<const bt::Strategy*>(this), "on_trade");
    if (f) f(&ctx, side, to_dollars(price), qty);
  }
  void on_fill(bt::StrategyContext& ctx, const bt::Fill& f) override {
    PYBIND11_OVERRIDE(void, bt::Strategy, on_fill, ctx, f);
  }
  void on_order_update(bt::StrategyContext& ctx, const bt::OrderUpdate& u) override {
    PYBIND11_OVERRIDE(void, bt::Strategy, on_order_update, ctx, u);
  }
  void on_timer(bt::StrategyContext& ctx, uint64_t ts) override {
    PYBIND11_OVERRIDE(void, bt::Strategy, on_timer, ctx, ts);
  }
  void on_end(bt::StrategyContext& ctx) override { PYBIND11_OVERRIDE(void, bt::Strategy, on_end, ctx); }
};

py::dict fills_dict(const std::vector<bt::Fill>& fills) {
  std::vector<uint64_t> ts, id;
  std::vector<int8_t> side;
  std::vector<double> price, fee;
  std::vector<uint32_t> qty, leaves;
  std::vector<bool> maker_b;
  std::vector<int64_t> pos;
  for (const auto& f : fills) {
    ts.push_back(f.ts);
    id.push_back(f.order_id);
    side.push_back(f.side == book::Side::Buy ? 1 : -1);
    price.push_back(to_dollars(f.price));
    qty.push_back(f.qty);
    leaves.push_back(f.leaves);
    maker_b.push_back(f.maker);
    fee.push_back(f.fee);
    pos.push_back(f.position_after);
  }
  py::array_t<bool> maker(static_cast<py::ssize_t>(maker_b.size()));
  for (std::size_t i = 0; i < maker_b.size(); ++i) maker.mutable_data()[i] = maker_b[i];
  py::dict d;
  d["ts"] = to_array(ts);
  d["order_id"] = to_array(id);
  d["side"] = to_array(side);
  d["price"] = to_array(price);
  d["qty"] = to_array(qty);
  d["leaves"] = to_array(leaves);
  d["maker"] = maker;
  d["fee"] = to_array(fee);
  d["position"] = to_array(pos);
  return d;
}

py::dict samples_dict(const std::vector<bt::Sample>& samples) {
  std::vector<uint64_t> ts;
  std::vector<double> mid, pnl;
  std::vector<int64_t> pos;
  for (const auto& s : samples) {
    ts.push_back(s.ts);
    mid.push_back(s.mid);
    pos.push_back(s.position);
    pnl.push_back(s.pnl);
  }
  py::dict d;
  d["ts"] = to_array(ts);
  d["mid"] = to_array(mid);
  d["position"] = to_array(pos);
  d["pnl"] = to_array(pnl);
  return d;
}

}  // namespace

PYBIND11_MODULE(_core, m) {
  m.doc() = "Low-latency NASDAQ ITCH 5.0 engine: order books, replay, and market-making backtester";

  py::enum_<book::Side>(m, "Side").value("Buy", book::Side::Buy).value("Sell", book::Side::Sell);

  py::class_<book::Bbo>(m, "Bbo")
      .def_property_readonly("bid_price", [](const book::Bbo& b) { return to_dollars(b.bid_price); })
      .def_property_readonly("ask_price", [](const book::Bbo& b) { return to_dollars(b.ask_price); })
      .def_readonly("bid_qty", &book::Bbo::bid_qty)
      .def_readonly("ask_qty", &book::Bbo::ask_qty)
      .def_property_readonly("mid", [](const book::Bbo& b) { return b.mid() / itch::kPriceScale; })
      .def_property_readonly("spread", [](const book::Bbo& b) { return to_dollars(b.spread()); })
      .def_property_readonly("two_sided", &book::Bbo::two_sided)
      .def("__repr__", [](const book::Bbo& b) {
        char buf[160];
        std::snprintf(buf, sizeof(buf), "Bbo(%llu @ %.4f | %.4f @ %llu)", static_cast<unsigned long long>(b.bid_qty),
                      to_dollars(b.bid_price), to_dollars(b.ask_price), static_cast<unsigned long long>(b.ask_qty));
        return std::string(buf);
      });

  py::class_<book::OrderBook>(m, "OrderBook")
      .def_property_readonly("symbol", &book::OrderBook::symbol)
      .def_property_readonly("locate", &book::OrderBook::locate)
      .def_property_readonly("order_count", &book::OrderBook::order_count)
      .def_property_readonly("last_timestamp", &book::OrderBook::last_timestamp)
      .def("bbo", &book::OrderBook::bbo)
      .def("level_count", &book::OrderBook::level_count)
      .def("depth", &depth_list, py::arg("side"), py::arg("levels") = 10,
           "List of (price, shares, orders) from the best level outward.")
      .def("qty_at", [](const book::OrderBook& b, book::Side s, double px) { return b.qty_at(s, from_dollars(px)); });

  py::class_<PyBookManager>(m, "BookManager")
      .def(py::init<std::size_t>(), py::arg("expected_orders") = std::size_t{1} << 20)
      .def("process_file", &PyBookManager::process_file, py::arg("path"), py::arg("limit_bytes") = 0,
           "Replay a raw length-prefixed ITCH 5.0 file into the books.")
      .def("process_bytes", &PyBookManager::process_bytes, py::arg("data"))
      .def(
          "book", [](PyBookManager& self, int locate) -> book::OrderBook& {
            if (locate < 0 || locate >= static_cast<int>(book::BookManager::kMaxLocate))
              throw py::index_error("locate out of range");
            return self.get().book(static_cast<uint16_t>(locate));
          },
          py::return_value_policy::reference_internal)
      .def(
          "book_by_symbol",
          [](PyBookManager& self, const std::string& sym) -> book::OrderBook& {
            const int loc = self.get().locate_of(sym);
            if (loc < 0) throw py::key_error(sym);
            return self.get().book(static_cast<uint16_t>(loc));
          },
          py::return_value_policy::reference_internal)
      .def("symbols", [](PyBookManager& self) { return self.get().symbols(); })
      .def("active_books", [](PyBookManager& self) { return self.get().active_books(); })
      .def_property_readonly("live_orders", [](PyBookManager& self) { return self.get().live_orders(); })
      .def("stats", [](PyBookManager& self) { return book_stats_dict(self.get().stats()); })
      .def("check_invariants", [](PyBookManager& self) { return self.get().check_invariants(); });

  py::class_<PyItchReplay>(m, "ItchReplay",
                           "Incremental replay of a raw ITCH 5.0 file (path) or buffer (bytes) into a BookManager.")
      // bytes first: the std::string overload would also accept bytes and treat them as a path.
      .def(py::init<PyBookManager&, const py::bytes&>(), py::arg("books"), py::arg("data"), py::keep_alive<1, 2>())
      .def(py::init<PyBookManager&, const std::string&>(), py::arg("books"), py::arg("path"), py::keep_alive<1, 2>())
      .def("step", &PyItchReplay::step, py::arg("messages"), "Apply up to N messages; returns how many were applied.")
      .def("run_until", &PyItchReplay::run_until, py::arg("ts_ns"),
           "Apply every message timestamped before ts_ns (nanoseconds since midnight).")
      .def("run", &PyItchReplay::run, "Apply the rest of the session.")
      .def_property_readonly("messages", &PyItchReplay::messages)
      .def_property_readonly("timestamp", &PyItchReplay::timestamp, "Timestamp of the last applied message (ns).")
      .def_property_readonly("offset", &PyItchReplay::offset)
      .def_property_readonly("size", &PyItchReplay::size)
      .def_property_readonly("done", &PyItchReplay::done);

  m.def(
      "generate_itch",
      [](const std::string& path, std::size_t messages, std::size_t symbols, uint64_t seed, double rate, bool pcap) {
        gen::GeneratorConfig cfg;
        cfg.num_messages = messages;
        cfg.num_symbols = symbols;
        cfg.seed = seed;
        cfg.msgs_per_sec = rate;
        gen::ItchGenerator g(cfg);
        if (pcap)
          g.write_pcap(path);
        else
          g.write_file(path);
        py::dict d;
        d["messages"] = g.stats().total;
        d["bytes"] = g.stats().bytes;
        d["symbols"] = g.symbols();
        return d;
      },
      py::arg("path"), py::arg("messages") = 1'000'000, py::arg("symbols") = 8, py::arg("seed") = 42,
      py::arg("rate") = 2'000'000.0, py::arg("pcap") = false,
      "Write a synthetic ITCH 5.0 session (raw file, or MoldUDP64 pcap with pcap=True).");

  m.def(
      "generate_itch_bytes",
      [](std::size_t messages, std::size_t symbols, uint64_t seed, double rate) {
        gen::GeneratorConfig cfg;
        cfg.num_messages = messages;
        cfg.num_symbols = symbols;
        cfg.seed = seed;
        cfg.msgs_per_sec = rate;
        const auto v = gen::ItchGenerator(cfg).generate_stream();
        return py::bytes(reinterpret_cast<const char*>(v.data()), v.size());
      },
      py::arg("messages") = 100'000, py::arg("symbols") = 8, py::arg("seed") = 42, py::arg("rate") = 2'000'000.0);

  // ---------------- backtester ----------------

  py::enum_<bt::OrderStatus>(m, "OrderStatus")
      .value("PendingNew", bt::OrderStatus::PendingNew)
      .value("Live", bt::OrderStatus::Live)
      .value("Filled", bt::OrderStatus::Filled)
      .value("Cancelled", bt::OrderStatus::Cancelled)
      .value("Rejected", bt::OrderStatus::Rejected);

  py::class_<bt::Fill>(m, "Fill")
      .def_readonly("order_id", &bt::Fill::order_id)
      .def_readonly("ts", &bt::Fill::ts)
      .def_readonly("side", &bt::Fill::side)
      .def_property_readonly("price", [](const bt::Fill& f) { return to_dollars(f.price); })
      .def_readonly("qty", &bt::Fill::qty)
      .def_readonly("leaves", &bt::Fill::leaves)
      .def_readonly("maker", &bt::Fill::maker)
      .def_readonly("fee", &bt::Fill::fee)
      .def_readonly("position_after", &bt::Fill::position_after);

  py::class_<bt::OrderUpdate>(m, "OrderUpdate")
      .def_readonly("order_id", &bt::OrderUpdate::order_id)
      .def_readonly("ts", &bt::OrderUpdate::ts)
      .def_readonly("status", &bt::OrderUpdate::status)
      .def_property_readonly("reason", [](const bt::OrderUpdate& u) { return std::string(bt::to_string(u.reason)); })
      .def_readonly("leaves", &bt::OrderUpdate::leaves);

  py::class_<bt::SimOrder>(m, "SimOrder")
      .def_readonly("id", &bt::SimOrder::id)
      .def_readonly("side", &bt::SimOrder::side)
      .def_property_readonly("price", [](const bt::SimOrder& o) { return to_dollars(o.price); })
      .def_readonly("qty", &bt::SimOrder::qty)
      .def_readonly("leaves", &bt::SimOrder::leaves)
      .def_readonly("status", &bt::SimOrder::status)
      .def_readonly("queue_ahead", &bt::SimOrder::queue_ahead)
      .def_readonly("cancel_requested", &bt::SimOrder::cancel_requested);

  py::class_<bt::LatencyModel>(m, "LatencyModel")
      .def(py::init<>())
      .def_readwrite("md_latency_ns", &bt::LatencyModel::md_latency_ns)
      .def_readwrite("order_latency_ns", &bt::LatencyModel::order_latency_ns)
      .def_readwrite("ack_latency_ns", &bt::LatencyModel::ack_latency_ns);

  py::class_<bt::FeeModel>(m, "FeeModel")
      .def(py::init<>())
      .def_readwrite("maker_rebate_per_share", &bt::FeeModel::maker_rebate_per_share)
      .def_readwrite("taker_fee_per_share", &bt::FeeModel::taker_fee_per_share);

  py::class_<bt::RiskLimits>(m, "RiskLimits")
      .def(py::init<>())
      .def_readwrite("max_order_qty", &bt::RiskLimits::max_order_qty)
      .def_readwrite("max_order_notional", &bt::RiskLimits::max_order_notional)
      .def_readwrite("max_position", &bt::RiskLimits::max_position)
      .def_readwrite("max_orders_per_sec", &bt::RiskLimits::max_orders_per_sec)
      .def_readwrite("max_open_orders", &bt::RiskLimits::max_open_orders)
      .def_readwrite("price_band_bps", &bt::RiskLimits::price_band_bps)
      .def_readwrite("max_loss", &bt::RiskLimits::max_loss);

  py::class_<bt::BacktestConfig>(m, "BacktestConfig")
      .def(py::init<>())
      .def_readwrite("symbol", &bt::BacktestConfig::symbol)
      .def_readwrite("locate", &bt::BacktestConfig::locate)
      .def_readwrite("latency", &bt::BacktestConfig::latency)
      .def_readwrite("fees", &bt::BacktestConfig::fees)
      .def_readwrite("risk", &bt::BacktestConfig::risk)
      .def_readwrite("timer_interval_ns", &bt::BacktestConfig::timer_interval_ns)
      .def_readwrite("sample_interval_ns", &bt::BacktestConfig::sample_interval_ns)
      .def_readwrite("start_ts", &bt::BacktestConfig::start_ts)
      .def_readwrite("end_ts", &bt::BacktestConfig::end_ts)
      .def_readwrite("wait_for_market_open", &bt::BacktestConfig::wait_for_market_open)
      .def_property(
          "expected_orders", [](const bt::BacktestConfig& c) { return c.book.expected_orders; },
          [](bt::BacktestConfig& c, std::size_t n) {
            c.book.expected_orders = n;
            c.book.order_pool_chunk = std::max<std::size_t>(n, 1 << 12);
          });

  py::class_<bt::StrategyContext>(m, "StrategyContext")
      .def_property_readonly("now", &bt::StrategyContext::now)
      .def("bbo", &bt::StrategyContext::bbo)
      .def("book", &bt::StrategyContext::book, py::return_value_policy::reference)
      .def(
          "send_order",
          [](bt::StrategyContext& c, book::Side s, double price, uint32_t qty) {
            return c.send_order(s, from_dollars(price), qty);
          },
          py::arg("side"), py::arg("price"), py::arg("qty"),
          "Returns the order id, or 0 if pre-trade risk rejected it (see last_reject).")
      .def("cancel_order", &bt::StrategyContext::cancel_order)
      .def("cancel_all", &bt::StrategyContext::cancel_all)
      .def_property_readonly("position", &bt::StrategyContext::position)
      .def_property_readonly("pnl", &bt::StrategyContext::pnl)
      .def("open_orders", &bt::StrategyContext::open_orders)
      .def_property_readonly("last_reject",
                             [](const bt::StrategyContext& c) { return std::string(bt::to_string(c.last_reject())); })
      .def_property_readonly("killed", &bt::StrategyContext::killed);

  py::class_<bt::Strategy, PyStrategy>(m, "Strategy")
      .def(py::init<>())
      .def("on_start", &bt::Strategy::on_start)
      .def("on_book_update", &bt::Strategy::on_book_update)
      .def("on_trade", [](bt::Strategy&, bt::StrategyContext&, book::Side, double, uint32_t) {})
      .def("on_fill", &bt::Strategy::on_fill)
      .def("on_order_update", &bt::Strategy::on_order_update)
      .def("on_timer", &bt::Strategy::on_timer)
      .def("on_end", &bt::Strategy::on_end);

  py::class_<bt::MarketMakerParams>(m, "MarketMakerParams")
      .def(py::init<>())
      .def_readwrite("quote_size", &bt::MarketMakerParams::quote_size)
      .def_readwrite("half_spread_ticks", &bt::MarketMakerParams::half_spread_ticks)
      .def_readwrite("skew_ticks", &bt::MarketMakerParams::skew_ticks)
      .def_readwrite("vol_spread_mult", &bt::MarketMakerParams::vol_spread_mult)
      .def_readwrite("vol_halflife_updates", &bt::MarketMakerParams::vol_halflife_updates)
      .def_readwrite("max_inventory", &bt::MarketMakerParams::max_inventory)
      .def_readwrite("tick", &bt::MarketMakerParams::tick)
      .def_readwrite("min_requote_ns", &bt::MarketMakerParams::min_requote_ns)
      .def_readwrite("rate_limit_backoff_ns", &bt::MarketMakerParams::rate_limit_backoff_ns)
      .def_readwrite("improve", &bt::MarketMakerParams::improve);

  py::class_<bt::InventoryMarketMaker, bt::Strategy>(m, "InventoryMarketMaker")
      .def(py::init<bt::MarketMakerParams>(), py::arg("params") = bt::MarketMakerParams{})
      .def_property_readonly("params", &bt::InventoryMarketMaker::params)
      .def_property_readonly("requotes", &bt::InventoryMarketMaker::requotes);

  py::class_<bt::BacktestResult>(m, "BacktestResult")
      .def_readonly("pnl", &bt::BacktestResult::pnl)
      .def_readonly("fees", &bt::BacktestResult::fees)
      .def_readonly("max_drawdown", &bt::BacktestResult::max_drawdown)
      .def_readonly("position", &bt::BacktestResult::position)
      .def_readonly("volume", &bt::BacktestResult::volume)
      .def_readonly("maker_fills", &bt::BacktestResult::maker_fills)
      .def_readonly("taker_fills", &bt::BacktestResult::taker_fills)
      .def_readonly("orders_sent", &bt::BacktestResult::orders_sent)
      .def_readonly("cancels_sent", &bt::BacktestResult::cancels_sent)
      .def_readonly("messages", &bt::BacktestResult::messages)
      .def_readonly("symbol_messages", &bt::BacktestResult::symbol_messages)
      .def_readonly("wall_seconds", &bt::BacktestResult::wall_seconds)
      .def_readonly("kill_switch", &bt::BacktestResult::kill_switch)
      .def_property_readonly("num_fills", [](const bt::BacktestResult& r) { return r.fills.size(); })
      .def_property_readonly("fills", [](const bt::BacktestResult& r) { return fills_dict(r.fills); },
                             "Dict of numpy arrays: ts, order_id, side (+1/-1), price, qty, leaves, maker, fee, position")
      .def_property_readonly("samples", [](const bt::BacktestResult& r) { return samples_dict(r.samples); },
                             "Dict of numpy arrays: ts, mid, position, pnl")
      .def_property_readonly("rejects",
                             [](const bt::BacktestResult& r) {
                               py::dict d;
                               for (std::size_t i = 1; i < r.rejects.size(); ++i)
                                 if (r.rejects[i]) d[bt::to_string(static_cast<bt::RejectReason>(i))] = r.rejects[i];
                               return d;
                             })
      .def_property_readonly("book_stats", [](const bt::BacktestResult& r) { return book_stats_dict(r.book_stats); })
      .def("summary", &bt::BacktestResult::summary)
      .def("__repr__", &bt::BacktestResult::summary);

  py::class_<bt::Backtester, bt::StrategyContext>(m, "Backtester")
      .def(py::init<bt::BacktestConfig, bt::Strategy&>(), py::arg("config"), py::arg("strategy"),
           py::keep_alive<1, 3>())
      .def("run_file", &bt::Backtester::run_file, py::arg("path"))
      .def(
          "run_bytes",
          [](bt::Backtester& self, const py::bytes& b) {
            const std::string_view sv = b;
            return self.run_stream(reinterpret_cast<const uint8_t*>(sv.data()), sv.size());
          },
          py::arg("data"));
}
